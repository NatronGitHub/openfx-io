/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of openfx-io <https://github.com/NatronGitHub/openfx-io>,
 * (C) 2018-2021 The Natron Developers
 * (C) 2013-2018 INRIA
 *
 * openfx-io is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * openfx-io is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with openfx-io.  If not, see <http://www.gnu.org/licenses/gpl-2.0.html>
 * ***** END LICENSE BLOCK ***** */

/*
 * OFX RunScript plugin.
 * Run a shell script.
 */

#include "RunScript.h"
#include "IOUtility.h" // persistentErrorAndThrow()
#include "ofxsMacros.h"

#undef DEBUG
#ifdef DEBUG
#include <iostream>
#define DBG(x) x
#else
#define DBG(x) (void)0
#endif
#include <algorithm> // std::min(), std::max()
#include <cerrno>
#include <cstdlib> // mkostemp (glibc)
#include <iterator> // std::begin(), std::end()
#include <memory>
#include <stdio.h> // for snprintf & _snprintf
#include <string>
#if defined(_WIN32) || defined(__WIN32__) || defined(WIN32)
#define RUNSCRIPT_WIN32
#if defined(_MSC_VER) && _MSC_VER < 1900
#define snprintf _snprintf
#endif
#else
#include <fcntl.h> // O_CLOEXEC
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h> // WIFEXITED, WEXITSTATUS
#include <unistd.h> // mkostemp (macOS)
#endif // defined(_WIN32) || defined(__WIN32__) || defined(WIN32)

#include "ofxsCopier.h"
#include "ofxsTime.h" // ofxsTimeDomainUnionOfConnectedClips()

#include "RunScriptOutput.h"

#ifdef RUNSCRIPT_WIN32
#include "RunScriptWin32.h"
#else
#include "RunScriptPosix.h"
#endif

using namespace OFX;

using std::string;
using std::vector;

OFXS_NAMESPACE_ANONYMOUS_ENTER

#define kPluginName "RunScriptOFX"

#define kPluginDescriptionWindows \
    "Under Windows, the script is a batch file, which is run by cmd.exe (`cmd.exe /c script.bat arguments...`). " \
    "Each argument is passed within double quotes: `%~1` is argument 1 without the quotes, and it must always be used within double quotes, as `\"%~1\"`. " \
    "An unquoted `%~1`, passing it to `call`, or delayed expansion (`!var!`, `setlocal enabledelayedexpansion`) lets a file name or string containing `&`, `|`, `>` or `%` run commands, not only split words. " \
    "In a batch file, a double quote in an argument arrives doubled (`\"\"`), and a trailing backslash too (`C:\\dir\\` arrives as `C:\\dir\\\\`), so that `\"%~1\"` or `%*` passed to a program gives it back the original argument. " \
    "An argument passed to a batch file cannot contain a line break. " \
    "Start the script with `@echo off` to avoid echoing each command, and with `chcp 65001 >NUL` if it contains non-ASCII characters (cmd.exe reads batch files in the console code page). " \
    "The example above would be:\n" \
    "\n" \
    "```\n" \
    "@echo off\n" \
    "del \"%~1\" \"%~2\"\n" \
    "```\n" \
    "\n" \
    "Under Windows, a script that begins with a shebang line is instead run by the given interpreter, as `interpreter [options] scriptfile arguments...`, " \
    "so the interpreter must take a script file followed by literal arguments (e.g. `#!python`, `#!py -3`, `#!powershell -NoProfile -ExecutionPolicy Bypass`, but not `powershell -Command`). " \
    "For `powershell` and `pwsh`, `-File` is added after the options if they do not end with it (Windows PowerShell would otherwise run the arguments as code), and `-Command` is not allowed; " \
    "`-NoProfile` and `-ExecutionPolicy Bypass` are not added (the default execution policy may not allow running a script file). " \
    "Windows PowerShell (`powershell`) runs as a command what follows an option it does not know, so only these options are allowed for it, with a single `-` (or `/`), each as its full name or a prefix of it no shorter than the form in parentheses: " \
    "`-NoLogo` (`-nol`), `-NoProfile` (`-nop`), `-NonInteractive` (`-noni`), `-ExecutionPolicy` (`-ex`, or `-ep`), `-WindowStyle` (`-w`), `-Sta`, `-Mta`, `-InputFormat` (`-in`), `-OutputFormat` (`-o`), then `-File` (`-f`), and a value-taking option must be followed by its value. The shebang line cannot contain control characters (other than tabs). " \
    "With `-File`, Windows PowerShell 5.1 may bind an argument that begins with `-` to a parameter of the script (declared with `param()`), rather than pass it in `$args`. " \
    "`wsl` cannot be the interpreter (it passes the arguments to the Linux shell, which would interpret them). " \
    "A path that contains spaces must be quoted: `#!\"C:\\Program Files\\Git\\bin\\bash.exe\"`. " \
    "A program name without a directory is searched for in the directories of the PATH only (not in the current directory), with `.exe` or `.com` appended if needed; a relative path such as `bin\\prog.exe` is not allowed. " \
    "A Unix path is reduced to its file name, and `#!/usr/bin/env name` to `name`, and the system directory is then skipped, so that `#!/bin/sh` or `#!/bin/bash` runs the one found in the PATH, not the WSL `bash.exe`. " \
    "`cmd` and `powershell` are always taken from the system directory, whether the name is Unix-style or not, and even if it is not in the PATH. " \
    "With `#!cmd` or `#!/usr/bin/env cmd`, the rest of the script is run as a batch file (see above), and the options are ignored. " \
    "Git for Windows does not put its `sh` and `bash` in the PATH by default: add `C:\\Program Files\\Git\\bin` (or `Git\\usr\\bin`) to the PATH, or give the full path on the shebang line. " \
    "A `bash.exe` alias in `%LOCALAPPDATA%\\Microsoft\\WindowsApps` (WSL) may also be found in the PATH. " \
    "`python3` or `python` in the PATH may be the Microsoft Store installer stub: prefer `#!py -3` (the Python launcher) or a full path. " \
    "Arguments are always quoted, so that MSYS2/Cygwin programs do not expand wildcards in them, but some programs read an argument that begins with `@` as a file of arguments.\n" \
    "The standard error of the script is read as UTF-8 if it is valid UTF-8, else in the OEM code page (that of cmd.exe and the console programs). " \
    "The script is written in a private directory of the temporary directory, which is removed when the script exits, with what the script wrote in it: a program started with `start` must not rely on files in that directory. " \
    "The script runs without a console window, with no standard input. Rendering waits for the script to exit (not for the programs it started with `start`), and aborting the render kills the script and the programs it started.\n"
#define kPluginGrouping "Image"
#define kPluginDescription                                                                                                                                                                                                         \
    "Run a script with the given arguments.\n"                                                                                                                                                                                     \
    "This is mostly useful to execute an external program on a set of input images files, which outputs image files.\n"                                                                                                            \
    "Writers should be connected to each input, so that the image files are written before running the script, and the output of this node should be fed into one or more Readers, which read the images written by the script.\n" \
    "\n"                                                                                                                                                                                                                           \
    "Sample section of a node graph which uses RunScript:\n"                                                                                                                                                                       \
    "\n"                                                                                                                                                                                                                           \
    "```\n"                                                                                                                                                                                                                        \
    "              ...\n"                                                                                                                                                                                                          \
    "               ^\n"                                                                                                                                                                                                           \
    "               |\n"                                                                                                                                                                                                           \
    "Write([Project]/scriptinput#####.png)\n"                                                                                                                                                                                      \
    "               ^\n"                                                                                                                                                                                                           \
    "               |\n"                                                                                                                                                                                                           \
    "RunScript1(processes [Project]/scriptinput#####.png, output is [Project]/scriptoutput#####.png)\n"                                                                                                                            \
    "               ^\n"                                                                                                                                                                                                           \
    "               |\n"                                                                                                                                                                                                           \
    "Read([Project]/scriptoutput#####.png, set the frame range manually)\n"                                                                                                                                                        \
    "               ^\n"                                                                                                                                                                                                           \
    "               |\n"                                                                                                                                                                                                           \
    "RunScript2(deletes temporary files [Project]/scriptinput#####.png and [Project]/scriptoutput#####.png, optional)\n"                                                                                                           \
    "               ^\n"                                                                                                                                                                                                           \
    "               |\n"                                                                                                                                                                                                           \
    "              ...\n"                                                                                                                                                                                                          \
    "```\n"                                                                                                                                                                                                                        \
    "Keep in mind that the input and output files are never removed in the above graph.\n"                                                                                                                                         \
    "The output of RunScript is a copy of its first input.\n"                                                                                                                                                                      \
    "\n"                                                                                                                                                                                                                           \
    "Each argument may be:\n"                                                                                                                                                                                                      \
    "\n"                                                                                                                                                                                                                           \
    "- A filename (RunScript1 and RunScript2 in the example above should have `[Project]/scriptinput#####.png` and `[Project]/scriptoutput#####.png` as filename parameters 1 and 2)\n"                                            \
    "- A floating-point value (which can be linked to any plugin)\n"                                                                                                                                                               \
    "- An integer\n"                                                                                                                                                                                                               \
    "- A string\n"                                                                                                                                                                                                                 \
    "\n"                                                                                                                                                                                                                           \
    "Under Unix, the script should begin with a traditional shebang line, e.g. '#!/bin/sh' or '#!/usr/bin/env python'\n"                                                                                                           \
    "The arguments can be accessed as usual from the script (in a Unix shell-script, argument 1 would be accessed as \"$1\" - use double quotes to avoid problems with spaces).\n"                                                 \
    "For example, the script in RunScript2 in the above example would be:\n"                                                                                                                                                       \
    "\n"                                                                                                                                                                                                                           \
    "```\n"                                                                                                                                                                                                                        \
    "#!/bin/sh\n"                                                                                                                                                                                                                  \
    "rm \"$1\" \"$2\"\n"                                                                                                                                                                                                           \
    "```\n"                                                                                                                                                                                                                        \
    "\n"                                                                                                                                                                                                                           \
    "Under Unix, the script runs in a new process group, with no standard input (/dev/null). Rendering waits for the script to exit and for its standard error to be closed (a program that it started in the background may keep it open), and aborting the render kills the script and the programs of its process group.\n" \
    "\n" \
    kPluginDescriptionWindows

#define kPluginIdentifier "fr.inria.openfx.RunScript"
// History:
// version 1.0: initial version
// version 1.1: in the general context, the time domain is the union of the frame ranges of the connected inputs (1 to
//      10, all optional; an input unlimited on one side makes it unlimited on that side); a host that follows the OFX
//      spec made it infinite; with no input connected, the host decides (Natron#3010)
#define kPluginVersionMajor 1 // Incrementing this number means that you have broken backwards compatibility of the plug-in.
#define kPluginVersionMinor 1 // Increment this when you have fixed a bug or made it faster.

#define kSupportsTiles 0
#define kSupportsMultiResolution 0
#define kSupportsRenderScale 0
#define kRenderThreadSafety eRenderInstanceSafe

#define kRunScriptPluginSourceClipCount 10
#define kRunScriptPluginArgumentsCount 10

#define kGroupRunScriptPlugin "scriptParameters"
#define kGroupRunScriptPluginLabel "Script Parameters"
#define kGroupRunScriptPluginHint "The list of command-line parameters passed to the script."

#define kParamCount "paramCount"
#define kParamCountLabel "Number of Parameters"

#define kParamType "type"
#define kParamTypeLabel "Type of Parameter "

#define kParamTypeFilenameName "filename"
#define kParamTypeFilenameLabel "File Name"
#define kParamTypeFilenameHint "A constant or animated string containing a filename.\nIf the string contains hashes (like ####) or a printf token (like %04d), they will be replaced by the frame number, and if it contains %v or %V, it will be replaced by the view ID (\"l\" or \"r\" for %v, \"left\" or \"right\" for %V).\nThis is usually linked to the output filename of an upstream Writer node, or to the input filename of a downstream Reader node."
#define kParamTypeStringName "string"
#define kParamTypeStringLabel "String"
#define kParamTypeStringHint "A string (or sequence of characters)."
#define kParamTypeDoubleName "double"
#define kParamTypeDoubleLabel "Floating Point"
#define kParamTypeDoubleHint "A floating point numerical value."
#define kParamTypeIntName "integer"
#define kParamTypeIntLabel "Integer"
#define kParamTypeIntHint "An integer numerical value."

#define kNukeWarnTcl "On Nuke, the characters '$', '[' ']' must be preceded with a backslash (as '\\$', '\\[', '\\]') to avoid TCL variable and expression substitution."

#define kParamScript "script"
#define kParamScriptLabel "Script"
#define kParamScriptHint                                                                                                                         \
    "Contents of the script. Under Unix, the script should begin with a traditional shebang line, e.g. '#!/bin/sh' or '#!/usr/bin/env python'\n" \
    "The arguments can be accessed as usual from the script (in a Unix shell-script, argument 1 would be accessed as \"$1\" - use double quotes to avoid problems with spaces).\n" \
    "Under Windows, the script is a batch file run by cmd.exe (argument 1 is \"%~1\", always within double quotes: unquoted, it allows command injection), unless it begins with a shebang line (see the plug-in description).\n" \
    "If the script exits with a non-zero code, a warning shows the code and the last lines of its standard error."

#ifdef RUNSCRIPT_WIN32
#define kParamScriptDefault "@echo off\n"
#else
#define kParamScriptDefault "#!/bin/sh\n"
#endif

#define kParamValidate "validate"
#define kParamValidateLabel "Validate"
#define kParamValidateHint "Validate the script contents and execute it on next render. This locks the script and all its parameters."

enum ERunScriptPluginParamType {
    eRunScriptPluginParamTypeFilename = 0,
    eRunScriptPluginParamTypeString,
    eRunScriptPluginParamTypeDouble,
    eRunScriptPluginParamTypeInteger
};

// polled while the script runs
static bool
runScriptAborted(void* effect)
{
    return static_cast<const ImageEffect*>(effect)->abort();
}

#ifndef RUNSCRIPT_WIN32
// removes the script file when it goes out of scope
class ScriptFileRemover
{
public:
    explicit ScriptFileRemover(const char* name)
        : _name(name)
    {
    }
    ~ScriptFileRemover() { (void)unlink(_name); }
    ScriptFileRemover(const ScriptFileRemover&) = delete;
    ScriptFileRemover& operator=(const ScriptFileRemover&) = delete;

private:
    const char* const _name;
};
#endif

static string
unsignedToString(unsigned i)
{
    if (i == 0) {
        return "0";
    }
    string nb;
    for (unsigned j = i; j != 0; j /= 10) {
        nb = (char)('0' + (j % 10)) + nb;
    }

    return nb;
}

////////////////////////////////////////////////////////////////////////////////
/** @brief The plugin that does our work */
class RunScriptPlugin
    : public ImageEffect {
public:
    /** @brief ctor */
    RunScriptPlugin(OfxImageEffectHandle handle);

    /* Override the render */
    virtual void render(const RenderArguments& args) OVERRIDE FINAL;

    /* override is identity */
    virtual bool isIdentity(const IsIdentityArguments& /*args*/,
                            Clip*& /*identityClip*/,
                            double& /*identityTime*/, int& /*view*/, std::string& /*plane*/) OVERRIDE FINAL
    {
        return false;
    }

    /* override changedParam */
    virtual void changedParam(const InstanceChangedArgs& args, const string& paramName) OVERRIDE FINAL;

    // override the rod call
    virtual bool getRegionOfDefinition(const RegionOfDefinitionArguments& args, OfxRectD& rod) OVERRIDE FINAL;

    // override the roi call
    virtual void getRegionsOfInterest(const RegionsOfInterestArguments& args, RegionOfInterestSetter& rois) OVERRIDE FINAL;

    // the time domain, in the general context, where every input is optional: the spec's default (the union of the
    // non-optional inputs) would be infinite, so it is the union of the connected inputs; the host decides with no
    // input connected, and in the other contexts (Natron#3010)
    virtual bool getTimeDomain(OfxRangeD& range) OVERRIDE FINAL
    {
        if (getContext() != eContextGeneral) {
            return false;
        }

        return ofxsTimeDomainUnionOfConnectedClips(std::begin(_srcClip), std::end(_srcClip), range);
    }

    /** @brief The sync private data action, called when the effect needs to sync any private data to persistent parameters */
    virtual void syncPrivateData(void) OVERRIDE FINAL
    {
        updateVisibility();
    }

private:
    void updateVisibility(void);

    // the number of arguments, clamped to the range of its param, 0 to kRunScriptPluginArgumentsCount (a project or a
    // script can set any int), for the actions other than the render, which fails on a value out of the range
    int paramCount() const
    {
        return (std::max)( 0, (std::min)(_param_count->getValue(), kRunScriptPluginArgumentsCount) );
    }

private:
    Clip* _srcClip[kRunScriptPluginSourceClipCount]{};
    Clip* _dstClip;
    IntParam* _param_count;
    ChoiceParam* _type[kRunScriptPluginArgumentsCount];
    StringParam* _filename[kRunScriptPluginArgumentsCount];
    StringParam* _string[kRunScriptPluginArgumentsCount];
    DoubleParam* _double[kRunScriptPluginArgumentsCount];
    IntParam* _int[kRunScriptPluginArgumentsCount];
    StringParam* _script;
    BooleanParam* _validate;
};

RunScriptPlugin::RunScriptPlugin(OfxImageEffectHandle handle)
    : ImageEffect(handle)
{
    // the inputs, defined in every context (describeInContext), the generator context included
    for (int i = 0; i < kRunScriptPluginSourceClipCount; ++i) {
        if ((i == 0) && (getContext() == eContextFilter)) {
            _srcClip[i] = fetchClip(kOfxImageEffectSimpleSourceClipName);
        } else {
            const string istr = unsignedToString(i + 1);
            _srcClip[i] = fetchClip(istr);
        }
        assert(_srcClip[i]);
    }
    _dstClip = fetchClip(kOfxImageEffectOutputClipName);
    assert(_dstClip);

    _param_count = fetchIntParam(kParamCount);

    for (int i = 0; i < kRunScriptPluginArgumentsCount; ++i) {
        const string istr = unsignedToString(i + 1);
        _type[i] = fetchChoiceParam(kParamType + istr);
        _filename[i] = fetchStringParam(kParamTypeFilenameName + istr);
        _string[i] = fetchStringParam(kParamTypeStringName + istr);
        _double[i] = fetchDoubleParam(kParamTypeDoubleName + istr);
        _int[i] = fetchIntParam(kParamTypeIntName + istr);
        assert(_type[i] && _filename[i] && _string[i] && _double[i] && _int[i]);
    }
    _script = fetchStringParam(kParamScript);
    _validate = fetchBooleanParam(kParamValidate);
    assert(_script && _validate);

    // finally
    syncPrivateData();
}

void
RunScriptPlugin::render(const RenderArguments& args)
{
    DBG(std::cout << "rendering time " << args.time << " scale " << args.renderScale.x << ',' << args.renderScale.y << " window " << args.renderWindow.x1 << ',' << args.renderWindow.y1 << " - " << args.renderWindow.x2 << ',' << args.renderWindow.y2 << " field " << (int)args.fieldToRender << " view " << args.renderView << std::endl);

    if (!kSupportsRenderScale && ((args.renderScale.x != 1.) || (args.renderScale.y != 1.))) {
        // only the render action says why (#438): getRegionOfDefinition and getRegionsOfInterest fail silently,
        // because a host may call them at another scale to find out whether the plug-in supports render scales
        // (Natron calls getRegionOfDefinition at scale 0.5, then never renders it at a scale other than 1)
        OFX::IO::renderScaleError(*this, "RunScript renders", args.renderScale);
    }

    bool validated;
    _validate->getValue(validated);
    if (!validated) {
        OFX::IO::persistentErrorAndThrow(*this, "Validate the script before rendering/running.");
    }
    // the arguments of the script, checked before it runs: a Number of Parameters out of its range, or a Type out of
    // its options (a project or a script can set any int), fails rather than run the script with other arguments
    const int param_count = _param_count->getValue();
    if ( (param_count < 0) || (param_count > kRunScriptPluginArgumentsCount) ) {
        std::ostringstream ss;
        ss << kParamCountLabel << ": the value " << param_count << " is out of its range (0 to " << kRunScriptPluginArgumentsCount << ").";
        OFX::IO::persistentErrorAndThrow(*this, ss.str());
    }
    for (int i = 0; i < param_count; ++i) {
        OFX::IO::checkChoiceValue(*this, *_type[i], _type[i]->getValue());
    }

    // fetch images corresponding to all connected inputs,
    // since it may trigger render actions upstream
    for (int i = 0; i < kRunScriptPluginSourceClipCount; ++i) {
        if (_srcClip[i]->isConnected()) {
            std::unique_ptr<const Image> srcImg(_srcClip[i]->fetchImage(args.time));
            if (!srcImg.get()) {
                throwSuiteStatusException(kOfxStatFailed);

                return;
            }
            checkBadRenderScaleOrField(srcImg, args);
        }
    }

    // We must at least fetch the output image, even if we don't touch it,
    // or the host may think we couldn't render.
    // Nuke executes hundreds of render() if we don't.
    if (!_dstClip) {
        throwSuiteStatusException(kOfxStatFailed);

        return;
    }
    assert(_dstClip);
    std::unique_ptr<Image> dstImg(_dstClip->fetchImage(args.time));
    if (!dstImg.get()) {
        throwSuiteStatusException(kOfxStatFailed);

        return;
    }
    checkBadRenderScaleOrField(dstImg, args);

#ifdef RUNSCRIPT_WIN32
    // the script file is created by RunScriptWin32::runScript()
    vector<string> argv; // the script arguments
#else
    // create the script
    char scriptname[] = "/tmp/runscriptXXXXXX";
    // Coverity suggests to call umask here for compatibility with POSIX<2008 systems,
    // but umask affects the whole process. We prefer to ignore this.
    // coverity[secure_temp]
    // close-on-exec: a script spawned by a concurrent render must not inherit it (exec() would fail with ETXTBSY)
    RunScriptPosix::UniqueFd fd(mkostemp(scriptname, O_CLOEXEC)); // modifies template
    if (fd.get() < 0) {
        const int err = errno;
        OFX::IO::persistentErrorAndThrow(*this, string("RunScript: cannot create the script file in /tmp: ") + RunScriptPosix::errorString(err));
    }
    const ScriptFileRemover scriptRemover(scriptname);
    string script;
    _script->getValue(script);
    // the whole script, or the render fails: a short write (e.g. disk full, or RLIMIT_FSIZE) would run a truncated
    // script. A partial write is a failure, and it is not retried: the rest would usually fail too, with the error
    // (and SIGXFSZ, which kills the host by default), although it may succeed after a signal interrupted the write.
    ssize_t s;
    do {
        s = write(fd.get(), script.c_str(), script.size());
    } while ((s < 0) && (errno == EINTR));
    const int writeError = errno;
    fd.reset(); // closed before it is executed (else ETXTBSY on Linux)
    if (s != (ssize_t)script.size()) {
        OFX::IO::persistentErrorAndThrow(*this, string("RunScript: cannot write the script to ") + scriptname + ": " + ((s < 0) ? RunScriptPosix::errorString(writeError) : string("short write (disk full, or a file size limit)")));
    }

    // make the script executable
    if (chmod(scriptname, S_IRWXU) != 0) {
        const int err = errno;
        OFX::IO::persistentErrorAndThrow(*this, string("RunScript: cannot make the script ") + scriptname + " executable: " + RunScriptPosix::errorString(err));
    }

    // build the command-line
    vector<string> argv;
    argv.push_back(scriptname);
#endif // RUNSCRIPT_WIN32

    char name[256];
    for (int i = 0; i < param_count; ++i) {
        int t_int;
        _type[i]->getValue(t_int);
        ERunScriptPluginParamType t = (ERunScriptPluginParamType)t_int;
        ValueParam* p = NULL;
        switch (t) {
        case eRunScriptPluginParamTypeFilename: {
            string s;
            _filename[i]->getValue(s);
            p = _filename[i];
            DBG(std::cout << p->getName() << "=" << s);
            argv.push_back(s);
            break;
        }
        case eRunScriptPluginParamTypeString: {
            string s;
            _string[i]->getValue(s);
            p = _string[i];
            DBG(std::cout << p->getName() << "=" << s);
            argv.push_back(s);
            break;
        }
        case eRunScriptPluginParamTypeDouble: {
            double v;
            _double[i]->getValue(v);
            p = _double[i];
            DBG(std::cout << p->getName() << "=" << v);
            snprintf(name, sizeof(name), "%g", v);
            argv.push_back(name);
            break;
        }
        case eRunScriptPluginParamTypeInteger: {
            int v;
            _int[i]->getValue(v);
            p = _int[i];
            DBG(std::cout << p->getName() << "=" << v);
            snprintf(name, sizeof(name), "%d", v);
            argv.push_back(name);
            break;
        }
        }
        if (p) {
            DBG(std::cout << "; IsAnimating=" << (p->getIsAnimating() ? "true" : "false"));
            DBG(std::cout << "; IsAutoKeying=" << (p->getIsAutoKeying() ? "true" : "false"));
            DBG(std::cout << "; NumKeys=" << p->getNumKeys());
        }
        DBG(std::cout << std::endl);
    }

    // execute the script
    vector<string> errors;
    // a non-empty failure is reported as a warning (the render still succeeds): "exited with code 2"
    string failure;
#ifdef RUNSCRIPT_WIN32
    {
        string script;
        _script->getValue(script);
        unsigned long exitCode = 0;
        string error;
        RunScriptWin32::RunResult r = RunScriptWin32::runScript(script, argv, &errors, &exitCode, &error, &runScriptAborted, static_cast<ImageEffect*>(this));
        if (r == RunScriptWin32::eRunAborted) {
            throwSuiteStatusException(kOfxStatFailed);

            return;
        }
        if (r != RunScriptWin32::eRunOK) {
            OFX::IO::persistentErrorAndThrow(*this, "RunScript: " + error);
        }
        DBG(for (size_t i = 0; i < errors.size(); ++i) std::cout << "output: " << errors[i] << std::endl);
        DBG(std::cout << "exit code: " << exitCode << std::endl);
        if (exitCode != 0) {
            failure = "exited with code " + std::to_string(exitCode);
            if (exitCode >= 0xC0000000UL) {
                // an NTSTATUS error code, e.g. 0xC0000005 (access violation) if it crashed
                char hex[16];
                snprintf(hex, sizeof(hex), "%08lX", exitCode);
                failure += string(" (0x") + hex + ")";
            }
        }
    }
#else
    RunScriptPosix::Process process(scriptname, argv);
    if (!process.started()) {
        // posix_spawn() failed (it returns the error of exec()): e.g. the interpreter on the shebang line does not
        // exist (ENOENT), or /tmp is mounted noexec (EACCES)
        const int err = process.error();
        string msg = string("RunScript: cannot execute ") + scriptname + ": " + (err ? RunScriptPosix::errorString(err) : string("unknown error"));
        if (err == ENOENT) {
            msg += " (check the interpreter on the first line of the script)";
        }
        OFX::IO::persistentErrorAndThrow(*this, msg);
    }
    {
        // not std::getline(): a lone '\r' (progress output) starts the line again, and a long line is cut
        RunScriptOutput::LineCollector lines(&errors);
        // reads stderr until its end and waits for the script to exit, or kills it if the render is aborted
        if (process.run(lines, &runScriptAborted, static_cast<ImageEffect*>(this)) == RunScriptPosix::eRunAborted) {
            throwSuiteStatusException(kOfxStatFailed);

            return;
        }
    }
    DBG(for (size_t i = 0; i < errors.size(); ++i) std::cout << "output: " << errors[i] << std::endl);
    const int status = process.status();
    if (status != -1) {
        if (WIFEXITED(status) && WEXITSTATUS(status) != 0) {
            failure = "exited with code " + std::to_string(WEXITSTATUS(status));
        } else if (WIFSIGNALED(status)) {
            failure = "was killed by signal " + std::to_string(WTERMSIG(status));
        }
    }
#endif // RUNSCRIPT_WIN32
    if (failure.empty()) {
        clearPersistentMessage(); // a warning from a previous run
    } else {
        string msg = "The script " + failure + ".";
        if (!errors.empty()) {
            const size_t kLastLines = 5;
            const size_t kMaxLineBytes = 500;
            msg += " Last lines of its standard error:";
            for (size_t i = errors.size() > kLastLines ? errors.size() - kLastLines : 0; i < errors.size(); ++i) {
                msg += "\n" + RunScriptOutput::truncateUtf8(errors[i], kMaxLineBytes);
            }
        }
        setPersistentMessage(Message::eMessageWarning, "", msg);
    }

    // now copy the first input to output

    if (_dstClip->isConnected()) {
        std::unique_ptr<Image> dstImg(_dstClip->fetchImage(args.time));
        if (!dstImg.get()) {
            throwSuiteStatusException(kOfxStatFailed);

            return;
        }
        checkBadRenderScaleOrField(dstImg, args);

        std::unique_ptr<const Image> srcImg(_srcClip[0]->fetchImage(args.time));

        if (!srcImg.get()) {
            // fill output with black
            fillBlack(*this, args.renderWindow, args.renderScale, dstImg.get());
        } else {
            checkBadRenderScaleOrField(srcImg, args);

            // copy the source image (the writer is a no-op)
            copyPixels(*this, args.renderWindow, args.renderScale, srcImg.get(), dstImg.get());
        }
    }
} // RunScriptPlugin::render

void
RunScriptPlugin::changedParam(const InstanceChangedArgs& args,
                              const string& paramName)
{
    DBG(std::cout << "changed param " << paramName << " at time " << args.time << " reason = " << (int)args.reason << std::endl);

    // must clear persistent message, or render() is not called by Nuke after an error
    clearPersistentMessage();

    // (any render scale: this action only updates the params, and fetches no image, #194)

    const int param_count = paramCount();

    if (paramName == kParamCount) {
        // update the parameters visibility
        updateVisibility();
    } else if (paramName == kParamValidate) {
        bool validated;
        _validate->getValue(validated);
        _param_count->setEnabled(!validated);
        _param_count->setEvaluateOnChange(validated);
        for (int i = 0; i < param_count; ++i) {
            _type[i]->setEnabled(!validated);
            _type[i]->setEvaluateOnChange(validated);
            _filename[i]->setEnabled(!validated);
            _filename[i]->setEvaluateOnChange(validated);
            _string[i]->setEnabled(!validated);
            _string[i]->setEvaluateOnChange(validated);
            _double[i]->setEnabled(!validated);
            _double[i]->setEvaluateOnChange(validated);
            _int[i]->setEnabled(!validated);
            _int[i]->setEvaluateOnChange(validated);
        }
        _script->setEnabled(!validated);
        _script->setEvaluateOnChange(validated);
        clearPersistentMessage();
    } else {
        for (int i = 0; i < param_count; ++i) {
            if ((paramName == _type[i]->getName()) && (args.reason == eChangeUserEdit)) {
                int t_int;
                _type[i]->getValue(t_int);
                // (compared as an int: a value out of range shows none of them)
                _filename[i]->setIsSecretAndDisabled(t_int != eRunScriptPluginParamTypeFilename);
                _string[i]->setIsSecretAndDisabled(t_int != eRunScriptPluginParamTypeString);
                _double[i]->setIsSecretAndDisabled(t_int != eRunScriptPluginParamTypeDouble);
                _int[i]->setIsSecretAndDisabled(t_int != eRunScriptPluginParamTypeInteger);
            }
        }
    }

    for (int i = 0; i < param_count; ++i) {
        // (a value out of range: the default)
        const ERunScriptPluginParamType t = ofxsChoiceToEnum(_type[i]->getValue(), eRunScriptPluginParamTypeInteger).value_or(eRunScriptPluginParamTypeFilename);
        ValueParam* p = NULL;
        switch (t) {
        case eRunScriptPluginParamTypeFilename: {
            string s;
            _filename[i]->getValue(s);
            p = _filename[i];
            DBG(std::cout << p->getName() << "=" << s);
            break;
        }
        case eRunScriptPluginParamTypeString: {
            string s;
            _string[i]->getValue(s);
            p = _string[i];
            DBG(std::cout << p->getName() << "=" << s);
            break;
        }
        case eRunScriptPluginParamTypeDouble: {
            double v;
            _double[i]->getValue(v);
            p = _double[i];
            DBG(std::cout << p->getName() << "=" << v);
            break;
        }
        case eRunScriptPluginParamTypeInteger: {
            int v;
            _int[i]->getValue(v);
            p = _int[i];
            DBG(std::cout << p->getName() << "=" << v);
            break;
        }
        }
        if (p) {
            DBG(std::cout << "; IsAnimating=" << (p->getIsAnimating() ? "true" : "false"));
            DBG(std::cout << "; IsAutoKeying=" << (p->getIsAutoKeying() ? "true" : "false"));
            DBG(std::cout << "; NumKeys=" << p->getNumKeys());
        }
        DBG(std::cout << std::endl);
    }
} // RunScriptPlugin::changedParam

void
RunScriptPlugin::updateVisibility(void)
{
    // Due to a bug in Nuke, all visibility changes have to be done after instance creation.
    // It is not possible in Nuke to show a parameter that was set as secret/hidden in describeInContext()

    const int param_count = paramCount();

    bool validated;
    _validate->getValue(validated);

    _param_count->setEnabled(!validated);
    _param_count->setEvaluateOnChange(validated);
    for (int i = 0; i < kRunScriptPluginArgumentsCount; ++i) {
        if (i >= param_count) {
            _type[i]->setIsSecret(true);
            _filename[i]->setIsSecret(true);
            _string[i]->setIsSecret(true);
            _double[i]->setIsSecret(true);
            _int[i]->setIsSecret(true);
        } else {
            _type[i]->setIsSecret(false);
            int t_int;
            _type[i]->getValue(t_int);
            // (compared as an int: a value out of range shows none of them)
            _filename[i]->setIsSecret(t_int != eRunScriptPluginParamTypeFilename);
            _string[i]->setIsSecret(t_int != eRunScriptPluginParamTypeString);
            _double[i]->setIsSecret(t_int != eRunScriptPluginParamTypeDouble);
            _int[i]->setIsSecret(t_int != eRunScriptPluginParamTypeInteger);
        }
        _type[i]->setEnabled(!validated);
        _type[i]->setEvaluateOnChange(validated);
        _filename[i]->setEnabled(!validated);
        _filename[i]->setEvaluateOnChange(validated);
        _string[i]->setEnabled(!validated);
        _string[i]->setEvaluateOnChange(validated);
        _double[i]->setEnabled(!validated);
        _double[i]->setEvaluateOnChange(validated);
        _int[i]->setEnabled(!validated);
        _int[i]->setEvaluateOnChange(validated);
    }
    _script->setEnabled(!validated);
    _script->setEvaluateOnChange(validated);
}

// override the roi call
void
RunScriptPlugin::getRegionsOfInterest(const RegionsOfInterestArguments& args,
                                      RegionOfInterestSetter& rois)
{
    // (any render scale: the RoIs are the source clips' RoDs, in canonical coordinates, and render says why it refuses
    // a render scale other than 1, #194)
    if (!kSupportsTiles) {
        // The effect requires full images to render any region
        for (int i = 0; i < kRunScriptPluginSourceClipCount; ++i) {
            OfxRectD srcRoI;

            if (_srcClip[i] && _srcClip[i]->isConnected()) {
                srcRoI = _srcClip[i]->getRegionOfDefinition(args.time);
                rois.setRegionOfInterest(*_srcClip[i], srcRoI);
            }
        }
    }
}

bool
RunScriptPlugin::getRegionOfDefinition(const RegionOfDefinitionArguments& args,
                                       OfxRectD& /*rod*/)
{
    if (!kSupportsRenderScale && ((args.renderScale.x != 1.) || (args.renderScale.y != 1.))) {
        throwSuiteStatusException(kOfxStatFailed);
    }

    // use the default RoD
    return false;
}

mDeclarePluginFactory(RunScriptPluginFactory, { ofxsThreadSuiteCheck(); }, {});
void
RunScriptPluginFactory::describe(ImageEffectDescriptor& desc)
{
    DBG(std::cout << "describing!\n");
    // basic labels
    desc.setLabel(kPluginName);
    desc.setPluginGrouping(kPluginGrouping);
    desc.setPluginDescription(kPluginDescription);
#ifdef OFX_EXTENSIONS_NATRON
    desc.setDescriptionIsMarkdown(true);
#endif

    // add the supported contexts
    desc.addSupportedContext(eContextFilter);
    desc.addSupportedContext(eContextGeneral);
    desc.addSupportedContext(eContextGenerator);

    // add supported pixel depths
    desc.addSupportedBitDepth(eBitDepthUByte);
    desc.addSupportedBitDepth(eBitDepthUShort);
    desc.addSupportedBitDepth(eBitDepthHalf);
    desc.addSupportedBitDepth(eBitDepthFloat);
    desc.addSupportedBitDepth(eBitDepthCustom);

    // set a few flags
    desc.setSingleInstance(false);
    desc.setHostFrameThreading(false);
    desc.setSupportsTiles(kSupportsTiles);
    desc.setSupportsMultiResolution(kSupportsMultiResolution);
    desc.setRenderThreadSafety(kRenderThreadSafety);
    desc.setTemporalClipAccess(false);
    desc.setRenderTwiceAlways(false);
    desc.setSupportsMultipleClipPARs(false);
}

void
RunScriptPluginFactory::describeInContext(ImageEffectDescriptor& desc,
                                          ContextEnum context)
{
    DBG(std::cout << "describing in context " << (int)context << std::endl);

    const ImageEffectHostDescription& gHostDescription = *getImageEffectHostDescription();
    bool hostIsNuke = (gHostDescription.hostName.find("nuke") != string::npos || gHostDescription.hostName.find("Nuke") != string::npos);

    // the inputs "1".."N", optional, in every context; input 1 is the Source clip, mandated, in the filter context
    for (int i = 0; i < kRunScriptPluginSourceClipCount; ++i) {
        ClipDescriptor* srcClip;
        if ((i == 0) && (context == eContextFilter)) {
            srcClip = desc.defineClip(kOfxImageEffectSimpleSourceClipName); // mandatory clip for the filter context
        } else {
            const string istr = unsignedToString(i + 1);
            srcClip = desc.defineClip(istr);
        }
        srcClip->addSupportedComponent(ePixelComponentRGB);
        srcClip->addSupportedComponent(ePixelComponentRGBA);
        srcClip->addSupportedComponent(ePixelComponentAlpha);
        srcClip->addSupportedComponent(ePixelComponentCustom);
        srcClip->setTemporalClipAccess(false);
        srcClip->setSupportsTiles(false);
        srcClip->setIsMask(false);
        srcClip->setOptional(true);
    }

    // create the mandated output clip
    ClipDescriptor* dstClip = desc.defineClip(kOfxImageEffectOutputClipName);
    dstClip->addSupportedComponent(ePixelComponentRGB);
    dstClip->addSupportedComponent(ePixelComponentRGBA);
    dstClip->addSupportedComponent(ePixelComponentAlpha);
    dstClip->addSupportedComponent(ePixelComponentCustom);
    dstClip->setSupportsTiles(false);

    // make some pages and to things in
    PageParamDescriptor* page = desc.definePageParam("Controls");

    {
        GroupParamDescriptor* group = desc.defineGroupParam(kGroupRunScriptPlugin);
        if (group) {
            group->setHint(kGroupRunScriptPluginHint);
            group->setLabel(kGroupRunScriptPluginLabel);
            if (page) {
                page->addChild(*group);
            }
        }
        {
            IntParamDescriptor* param = desc.defineIntParam(kParamCount);
            param->setLabel(kParamCountLabel);
            param->setAnimates(true);
            param->setRange(0, kRunScriptPluginArgumentsCount);
            param->setDisplayRange(0, kRunScriptPluginArgumentsCount);
            if (group) {
                param->setParent(*group);
            }
            if (page) {
                page->addChild(*param);
            }
        }

        // Note: if we use setIsSecret() here, the parameters cannot be shown again in Nuke.
        // We thus hide them in updateVisibility(), which is called after instance creation
        for (int i = 0; i < kRunScriptPluginArgumentsCount; ++i) {
            const string istr = unsignedToString(i + 1);
            {
                ChoiceParamDescriptor* param = desc.defineChoiceParam(kParamType + istr);
                param->setLabel(kParamTypeLabel + istr);
                param->setAnimates(true);
                param->appendOption(kParamTypeFilenameLabel, kParamTypeFilenameHint);
                param->appendOption(kParamTypeStringLabel, kParamTypeStringHint);
                param->appendOption(kParamTypeDoubleLabel, kParamTypeDoubleHint);
                param->appendOption(kParamTypeIntLabel, kParamTypeIntHint);
                // param->setIsSecretAndDisabled(true); // done in the plugin constructor
                if (group) {
                    param->setParent(*group);
                }
                if (page) {
                    page->addChild(*param);
                }
            }

            {
                StringParamDescriptor* param = desc.defineStringParam(kParamTypeFilenameName + istr);
                param->setLabel(kParamTypeFilenameLabel + istr);
                param->setHint(kParamTypeFilenameHint);
                param->setStringType(eStringTypeFilePath);
                param->setFilePathExists(false); // the file may or may not exist
                param->setAnimates(true); // the file name may change with time
                // param->setIsSecretAndDisabled(true); // done in the plugin constructor
                if (group) {
                    param->setParent(*group);
                }
                if (page) {
                    page->addChild(*param);
                }
            }

            {
                StringParamDescriptor* param = desc.defineStringParam(kParamTypeStringName + istr);
                param->setLabel(kParamTypeStringLabel + istr);
                param->setHint(kParamTypeStringHint);
                param->setAnimates(true);
                // param->setIsSecretAndDisabled(true); // done in the plugin constructor
                if (group) {
                    param->setParent(*group);
                }
                if (page) {
                    page->addChild(*param);
                }
            }

            {
                DoubleParamDescriptor* param = desc.defineDoubleParam(kParamTypeDoubleName + istr);
                param->setLabel(kParamTypeDoubleLabel + istr);
                param->setHint(kParamTypeDoubleHint);
                param->setAnimates(true);
                // param->setIsSecretAndDisabled(true); // done in the plugin constructor
                param->setDisplayRange(-1000., 1000.);
                if (group) {
                    param->setParent(*group);
                }
                if (page) {
                    page->addChild(*param);
                }
            }

            {
                IntParamDescriptor* param = desc.defineIntParam(kParamTypeIntName + istr);
                param->setLabel(kParamTypeIntLabel + istr);
                param->setHint(kParamTypeIntHint);
                param->setDisplayRange(-1000, 1000);
                param->setAnimates(true);
                // param->setIsSecretAndDisabled(true); // done in the plugin constructor
                if (group) {
                    param->setParent(*group);
                }
                if (page) {
                    page->addChild(*param);
                }
            }
        }
    }

    {
        StringParamDescriptor* param = desc.defineStringParam(kParamScript);
        param->setLabel(kParamScriptLabel);
        if (hostIsNuke) {
            param->setHint(string(kParamScriptHint) + " " kNukeWarnTcl);
        } else {
            param->setHint(kParamScriptHint);
        }
        param->setStringType(eStringTypeMultiLine);
        param->setAnimates(true);
        param->setDefault(kParamScriptDefault);
        if (page) {
            page->addChild(*param);
        }
    }

    {
        BooleanParamDescriptor* param = desc.defineBooleanParam(kParamValidate);
        param->setLabel(kParamValidateLabel);
        param->setHint(kParamValidateHint);
        param->setEvaluateOnChange(true);
        if (page) {
            page->addChild(*param);
        }
    }
} // RunScriptPluginFactory::describeInContext

ImageEffect*
RunScriptPluginFactory::createInstance(OfxImageEffectHandle handle,
                                       ContextEnum /*context*/)
{
    return new RunScriptPlugin(handle);
}

static RunScriptPluginFactory p(kPluginIdentifier, kPluginVersionMajor, kPluginVersionMinor);
mRegisterPluginFactoryInstance(p)

    OFXS_NAMESPACE_ANONYMOUS_EXIT
