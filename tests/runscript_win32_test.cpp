/*
 * runscript_win32_test — tests the MS Windows process launching of RunScript (RunScript/RunScriptWin32.cpp):
 * argument quoting (checked with CommandLineToArgvW), running a program directly, a batch file through
 * cmd.exe, and a script with a shebang line; stderr capture and exit code (the Windows support of RunScript, #70, and
 * its hardening, 53156203).
 *
 * The test runs itself as the child program: when RUNSCRIPT_TEST_OUT is set, it writes its arguments
 * (parsed from GetCommandLineW() with the MSVC runtime rules, as UTF-8, each followed by a NUL) to that file,
 * prints two lines to stderr, and exits with code 3. It also checks command-injection canaries in batch files,
 * the interpreter search (PATH only, not the current directory), "x.bat." (CVE-2024-43402), a process started
 * with "start" that keeps stderr open, and abort. When RUNSCRIPT_TEST_MODE is set, the child instead floods stderr
 * ("flood"), or prints "\r"-only progress output ("cr"), to test abort and the line splitting (#111), or prints the
 * DACL of a directory ("acl"), or where NoDefaultCurrentDirectoryInExePath is in its environment block ("env").
 * PowerShell scripts, wsl, CR line endings and the private temporary directory (#126). The child's environment
 * block is sorted, and WSL's bash.exe (in the system directory) is skipped by "#!bash" and rejected by its full path,
 * also through an alias of the system directory, which a Unix-style name skips in the PATH too (#131). The leftovers
 * of #131: stderr that is not valid UTF-8 is read in the OEM code page; the private directory is removed with what the
 * script wrote in it (a read-only file, a subdirectory, a junction, whose target is kept); removeStaleDirectories()
 * removes the private directory of a dead process, and only that (not the current process's, not a running process's,
 * not one with an inherited DACL, not a junction); Windows PowerShell 5.1 takes only its allowlisted options, each
 * checked with the real powershell.exe (every shortest form is accepted by it as an option, not run as a command); and
 * a control character on the shebang line is an error.
 *
 * MS Windows only (RunScript uses RunScriptPosix.h elsewhere): it does not compile on other systems, where
 * tests/CMakeLists.txt does not build it (#309).
 */

#if defined(_WIN32) || defined(__WIN32__) || defined(WIN32)

// CompareStringOrdinal (the "env" child mode) is Vista's (as in RunScriptWin32.cpp)
#if !defined(_WIN32_WINNT) || (_WIN32_WINNT < 0x0600)
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
// shellapi.h (CommandLineToArgvW) and sddl.h (ConvertSidToStringSidW, ConvertStringSecurityDescriptorToSecurityDescriptorW)
// need windows.h first
#include <shellapi.h>
#include <sddl.h>

#include <cstdio>
#include <cwchar> // wcslen
#include <cwctype>
#include <string>
#include <vector>

#include "RunScriptWin32.h"

using namespace RunScriptWin32;
using std::string;
using std::vector;
using std::wstring;

static int gFailures = 0;

#define CHECK(cond, what)                      \
    do {                                       \
        if (cond) {                            \
            std::printf("  ok: %s\n", what);   \
        } else {                               \
            std::printf("  FAIL: %s\n", what); \
            ++gFailures;                       \
        }                                      \
    } while (0)

static vector<wstring>
parseCommandLine(const wstring& cmd)
{
    vector<wstring> out;
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(cmd.c_str(), &argc);
    if (argv) {
        for (int i = 0; i < argc; ++i) {
            out.push_back(argv[i]);
        }
        LocalFree(argv);
    }

    return out;
}

// The command-line parsing of the MSVC runtime (UCRT, and msvcrt since 2008), which, unlike CommandLineToArgvW,
// documents that "" within a quoted argument is a literal ". Batch files pass a '"' in an argument as "".
static vector<wstring>
parseCommandLineCRT(const wstring& cmd)
{
    vector<wstring> out;
    const wchar_t* p = cmd.c_str();
    // program name: no escapes
    wstring prog;
    if (*p == L'"') {
        ++p;
        while (*p && *p != L'"') {
            prog.push_back(*p++);
        }
        if (*p) {
            ++p;
        }
    } else {
        while (*p && *p != L' ' && *p != L'\t') {
            prog.push_back(*p++);
        }
    }
    out.push_back(prog);
    for (;;) {
        while (*p == L' ' || *p == L'\t') {
            ++p;
        }
        if (!*p) {
            break;
        }
        wstring arg;
        bool inquote = false;
        for (;;) {
            bool copy = true;
            size_t slashes = 0;
            while (*p == L'\\') {
                ++p;
                ++slashes;
            }
            if (*p == L'"') {
                if (slashes % 2 == 0) {
                    if (inquote && p[1] == L'"') {
                        ++p; // "" within quotes: a literal "
                    } else {
                        copy = false;
                        inquote = !inquote;
                    }
                }
                slashes /= 2;
            }
            arg.append(slashes, L'\\');
            if (!*p || (!inquote && (*p == L' ' || *p == L'\t'))) {
                break;
            }
            if (copy) {
                arg.push_back(*p);
            }
            ++p;
        }
        out.push_back(arg);
    }

    return out;
}

static string
show(const vector<string>& v)
{
    string s;
    for (size_t i = 0; i < v.size(); ++i) {
        s += (i ? ", [" : "[") + v[i] + "]";
    }

    return s;
}

static int
childMain(const wstring& outFile)
{
    vector<wstring> args = parseCommandLineCRT(GetCommandLineW());
    FILE* f = _wfopen(outFile.c_str(), L"wb");
    if (!f) {
        return 2;
    }
    for (size_t i = 1; i < args.size(); ++i) {
        string a = wideToUtf8(args[i]);
        std::fwrite(a.data(), 1, a.size(), f);
        std::fputc('\0', f);
    }
    std::fclose(f);
    std::fprintf(stderr, "child stderr line 1\nchild stderr line 2\n");
    std::fflush(stderr);

    return 3;
}

// RUNSCRIPT_TEST_MODE=flood: write to stderr as fast as possible, until killed
// RUNSCRIPT_TEST_MODE=cr: 100000 "\r"-terminated progress lines then "frame=last" without a line break, a 200 KB line,
// and "after"; exit code 1
static int
childModeMain(const wstring& mode)
{
    if (mode == L"flood") {
        static char buf[65536];
        for (size_t i = 0; i < sizeof(buf); ++i) {
            buf[i] = (i % 2) ? '\n' : 'y';
        }
        for (;;) {
            if (std::fwrite(buf, 1, sizeof(buf), stderr) != sizeof(buf)) {
                return 1;
            }
        }
    }
    if (mode == L"cr") {
        std::setvbuf(stderr, NULL, _IOFBF, 65536);
        std::fputs(string(200000, 'x').c_str(), stderr);
        std::fputs("\nafter\n", stderr);
        for (int i = 0; i < 100000; ++i) {
            std::fprintf(stderr, "frame=%d\r", i);
        }
        std::fputs("frame=last", stderr);
        std::fflush(stderr);

        return 1;
    }
    if (mode == L"acl") {
        // print the number of ACEs of the DACL of the directory given as argument 1, and whether it is protected
        vector<wstring> args = parseCommandLineCRT(GetCommandLineW());
        if (args.size() < 2) {
            return 2;
        }
        DWORD size = 0;
        GetFileSecurityW(args[1].c_str(), DACL_SECURITY_INFORMATION, NULL, 0, &size);
        vector<char> sd(size ? size : 1);
        BOOL present = FALSE;
        BOOL defaulted = FALSE;
        PACL dacl = NULL;
        SECURITY_DESCRIPTOR_CONTROL control = 0;
        DWORD revision = 0;
        if (!size || !GetFileSecurityW(args[1].c_str(), DACL_SECURITY_INFORMATION, &sd[0], size, &size)
            || !GetSecurityDescriptorDacl(&sd[0], &present, &dacl, &defaulted)
            || !GetSecurityDescriptorControl(&sd[0], &control, &revision)) {
            std::fprintf(stderr, "cannot get the DACL\n");

            return 2;
        }
        std::fprintf(stderr, "aces=%d protected=%d\n", (present && dacl) ? (int)dacl->AceCount : -1, (control & SE_DACL_PROTECTED) ? 1 : 0);

        return 0;
    }
    if (mode == L"env") {
        // print where NoDefaultCurrentDirectoryInExePath is in the environment block: "in order" if the names before
        // and after it sort before and after it (case-insensitive, ordinal: the order of a sorted block, #131)
        const wstring name = L"NoDefaultCurrentDirectoryInExePath";
        vector<wstring> names;
        wchar_t* block = GetEnvironmentStringsW();
        for (const wchar_t* e = block; e && *e; e += wcslen(e) + 1) {
            const wstring entry(e);
            names.push_back(entry.substr(0, entry.find(L'=', 1)));
        }
        if (block) {
            FreeEnvironmentStringsW(block);
        }
        auto compare = [](const wstring& a, const wstring& b) {
            return CompareStringOrdinal(a.c_str(), static_cast<int>(a.size()), b.c_str(), static_cast<int>(b.size()), TRUE);
        };
        for (size_t i = 0; i < names.size(); ++i) {
            if (compare(names[i], name) == CSTR_EQUAL) {
                const bool before = (i == 0) || (compare(names[i - 1], name) == CSTR_LESS_THAN);
                const bool after = (i + 1 == names.size()) || (compare(names[i + 1], name) == CSTR_GREATER_THAN);
                std::fprintf(stderr, "%s %s (after %s, before %s)\n", wideToUtf8(name).c_str(), (before && after) ? "in order" : "out of order",
                             (i == 0) ? "-" : wideToUtf8(names[i - 1]).c_str(), (i + 1 == names.size()) ? "-" : wideToUtf8(names[i + 1]).c_str());

                return 0;
            }
        }
        std::fprintf(stderr, "%s is not set\n", wideToUtf8(name).c_str());

        return 0;
    }

    return 2;
}

static int gModeAbortPolls = 0;
static DWORD gAbortTick = 0;

// abort 300 ms after gAbortTick
static bool
abortAfter300ms(void*)
{
    ++gModeAbortPolls;

    return (GetTickCount() - gAbortTick) > 300;
}

static vector<string>
readChildArgs(const wstring& outFile)
{
    vector<string> out;
    string data;
    FILE* f = _wfopen(outFile.c_str(), L"rb");
    if (f) {
        char buf[4096];
        size_t n;
        while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) {
            data.append(buf, n);
        }
        std::fclose(f);
    }
    size_t start = 0;
    for (size_t i = 0; i < data.size(); ++i) {
        if (data[i] == '\0') {
            out.push_back(data.substr(start, i - start));
            start = i + 1;
        }
    }
    DeleteFileW(outFile.c_str());

    return out;
}

// command injection canaries (CVE-2024-24576): if one is interpreted by cmd.exe, the marker file is created or
// the exit code is 9
static const char* kCanaryMarker = "x\" & echo PWNED> \"%TEMP%\\rs_marker\" & \"";
static const char* kCanaryExit = "\" & exit /b 9 & \"";
static const char* kCanaryBackslash = "a\\\"&echo PWNED>\"%TEMP%\\rs_marker\"&\\";

static vector<string>
commonArgs(bool batch)
{
    vector<string> a;
    a.push_back("plain");
    a.push_back("with space");
    a.push_back("");
    a.push_back("a&b|c<d>e^f");
    a.push_back("100%");
    a.push_back("%PATH%");
    a.push_back("%%cd%%");
    a.push_back("!x!");
    a.push_back("(paren) [b] {c}");
    a.push_back("semi;colon,comma=eq");
    a.push_back("C:\\dir\\");
    a.push_back("back\\\\slashes\\\\");
    a.push_back("tab\tchar");
    a.push_back("*.exr");
    a.push_back("a[1].png");
    a.push_back("@args.txt");
    a.push_back("\xC3\xA9\xE6\x97\xA5\xE6\x9C\xAC \xF0\x9F\x8E\xAC"); // é日本 🎬
    a.push_back("quote\"inside");
    a.push_back("\\\"backslash quote\\\"");
    a.push_back(kCanaryMarker);
    a.push_back(kCanaryExit);
    a.push_back(kCanaryBackslash);
    if (!batch) {
        a.push_back("line\nbreak"); // cannot be passed to a batch file
    }

    return a;
}

static wstring gMarker;

static bool
markerExists()
{
    return GetFileAttributesW(gMarker.c_str()) != INVALID_FILE_ATTRIBUTES;
}

// clear the error message before each run, so that a failure message does not show a previous run's error
static string&
cleared(string& s)
{
    s.clear();

    return s;
}

static int gAbortPolls = 0;

static wstring
toLowerW(const wstring& s)
{
    wstring l(s);
    for (size_t i = 0; i < l.size(); ++i) {
        l[i] = (wchar_t)towlower(l[i]);
    }

    return l;
}

static bool
abortAfterAFewPolls(void*)
{
    return ++gAbortPolls > 10;
}

static bool
exists(const wstring& path)
{
    return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

static bool
writeSmallFile(const wstring& path)
{
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    DWORD w = 0;
    const bool ok = WriteFile(h, "x", 1, &w, NULL) && (w == 1);
    CloseHandle(h);

    return ok;
}

// create a directory as RunScriptWin32.cpp's writeTempFile() does: a protected DACL that gives full access to the user
// and SYSTEM only (and the token's default owner)
static bool
createPrivateDirectory(const wstring& path)
{
    HANDLE token = NULL;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        return false;
    }
    DWORD size = 0;
    GetTokenInformation(token, TokenUser, NULL, 0, &size);
    vector<char> user(size ? size : 1);
    const bool gotUser = size && GetTokenInformation(token, TokenUser, &user[0], size, &size);
    CloseHandle(token);
    wchar_t* sid = NULL;
    if (!gotUser || !ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(&user[0])->User.Sid, &sid)) {
        return false;
    }
    const wstring sddl = wstring(L"D:P(A;OICI;FA;;;") + sid + L")(A;OICI;FA;;;SY)";
    LocalFree(sid);
    PSECURITY_DESCRIPTOR sd = NULL;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sd, NULL)) {
        return false;
    }
    SECURITY_ATTRIBUTES sa;
    ZeroMemory(&sa, sizeof(sa));
    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = sd;
    const bool ok = CreateDirectoryW(path.c_str(), &sa) != 0;
    LocalFree(sd);

    return ok;
}

// Start this program with an unknown test mode (it exits at once with code 2), or suspended (it runs until it is
// terminated); NULL on failure. Close the handle only after the test: while it is open, the process id is not reused,
// so that a process that has exited is still known to have exited, and not taken for another process that got its id.
static HANDLE
startChild(const wstring& self,
           bool suspended,
           DWORD* pid)
{
    SetEnvironmentVariableW(L"RUNSCRIPT_TEST_MODE", L"exit");
    vector<wchar_t> cmd(self.begin(), self.end());
    cmd.push_back(L'\0');
    STARTUPINFOW si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));
    const bool created = CreateProcessW(self.c_str(), &cmd[0], NULL, NULL, FALSE, CREATE_NO_WINDOW | (suspended ? CREATE_SUSPENDED : 0), NULL, NULL,
                                        &si, &pi) != 0;
    SetEnvironmentVariableW(L"RUNSCRIPT_TEST_MODE", NULL);
    if (!created) {
        return NULL;
    }
    CloseHandle(pi.hThread);
    if (!suspended) {
        WaitForSingleObject(pi.hProcess, 30000);
    }
    *pid = pi.dwProcessId;

    return pi.hProcess;
}

// make a junction link to the directory target, with cmd.exe's mklink (no privilege is needed for a junction)
static bool
makeJunction(const wstring& link,
             const wstring& target)
{
    vector<string> errLines;
    unsigned long code = 1;
    string error;

    return (runScript("@mklink /J \"" + wideToUtf8(link) + "\" \"" + wideToUtf8(target) + "\" >NUL\n", vector<string>(), &errLines, &code, &error) == eRunOK)
        && (code == 0) && exists(link);
}

int
main()
{
    wchar_t buf[32768];
    DWORD n = GetEnvironmentVariableW(L"RUNSCRIPT_TEST_MODE", buf, 32768);
    if (n > 0 && n < 32768) {
        return childModeMain(wstring(buf, n));
    }
    n = GetEnvironmentVariableW(L"RUNSCRIPT_TEST_OUT", buf, 32768);
    if (n > 0 && n < 32768) {
        return childMain(wstring(buf, n));
    }

    n = GetModuleFileNameW(NULL, buf, 32768);
    const wstring self(buf, n);
    n = GetTempPathW(32768, buf);
    const wstring tmp(buf, n);
    const wstring outFile = tmp + L"runscript_win32_test_out.bin";
    n = GetEnvironmentVariableW(L"TEMP", buf, 32768);
    gMarker = wstring(buf, n) + L"\\rs_marker";
    DeleteFileW(gMarker.c_str());
    SetEnvironmentVariableW(L"RUNSCRIPT_TEST_EXE", self.c_str());

    // 1. quoting, without running anything
    std::printf("quoteArg/CommandLineToArgvW:\n");
    {
        vector<string> args = commonArgs(false);
        wstring cmd = L"\"C:\\Program Files\\x\\prog.exe\"";
        for (size_t i = 0; i < args.size(); ++i) {
            cmd += L" " + quoteArg(utf8ToWide(args[i]));
        }
        vector<wstring> parsed = parseCommandLine(cmd);
        vector<string> got;
        for (size_t i = 1; i < parsed.size(); ++i) {
            got.push_back(wideToUtf8(parsed[i]));
        }
        CHECK(!parsed.empty() && parsed[0] == L"C:\\Program Files\\x\\prog.exe", "program name");
        CHECK(got == args, ("arguments: " + show(got)).c_str());
        CHECK(parseCommandLineCRT(cmd) == parsed, "same parsing by the MSVC runtime rules");
        CHECK(quoteArg(L"plain") == L"\"plain\"", "always quoted");
        wstring q;
        CHECK(!quoteBatchArg(L"a\nb", &q), "quoteBatchArg rejects a line break");
        CHECK(isBatchFile(L"C:\\x\\a.BAT") && isBatchFile(L"b.cmd") && !isBatchFile(L"c.exe"), "isBatchFile");
        CHECK(isBatchFile(L"x.bat.") && isBatchFile(L"x.bat ") && isBatchFile(L"x.CMD. .") && !isBatchFile(L"x.bat.exe"),
              "isBatchFile ignores trailing dots and spaces (CVE-2024-43402)");
        wstring path;
        string error;
        CHECK(!resolveProgram(L"sub\\prog.exe", false, &path, &error), ("relative path with a directory is rejected: " + error).c_str());
        CHECK(!resolveProgram(L"prog.exe:stream", false, &path, &error), ("':' is rejected: " + error).c_str());
        CHECK(resolveProgram(self + L". ", false, &path, &error) && path == self, "full path with trailing dots and spaces");
    }

    SetEnvironmentVariableW(L"RUNSCRIPT_TEST_OUT", outFile.c_str());

    // 2. run a program directly
    std::printf("direct:\n");
    {
        vector<string> args = commonArgs(false);
        vector<wstring> wargs;
        for (size_t i = 0; i < args.size(); ++i) {
            wargs.push_back(utf8ToWide(args[i]));
        }
        wstring app, cmd;
        string error;
        vector<string> errLines;
        unsigned long code = 0;
        bool ok = buildCommandLine(self, L"", wargs, &app, &cmd, &cleared(error)) && runProcess(app, cmd, &errLines, &code, &cleared(error)) == eRunOK;
        CHECK(ok, ("started" + (ok ? string() : ": " + error)).c_str());
        vector<string> got = readChildArgs(outFile);
        CHECK(got == args, ("arguments: " + show(got)).c_str());
        CHECK(code == 3, "exit code 3");
        CHECK(errLines.size() == 2 && errLines[0] == "child stderr line 1" && errLines[1] == "child stderr line 2",
              ("stderr: " + show(errLines)).c_str());
    }

    // 3. a batch script, run by cmd.exe, passing %* to a program
    std::printf("batch, %%*:\n");
    {
        vector<string> args = commonArgs(true);
        string error;
        vector<string> errLines;
        unsigned long code = 0;
        RunResult r = runScript("@echo off\n\"%RUNSCRIPT_TEST_EXE%\" %*\nexit /b %ERRORLEVEL%\n", args, &errLines, &code, &cleared(error));
        CHECK(r == eRunOK, ("started" + (r == eRunOK ? string() : ": " + error)).c_str());
        vector<string> got = readChildArgs(outFile);
        CHECK(got == args, ("arguments: " + show(got)).c_str());
        CHECK(code == 3, ("exit code 3 (got " + std::to_string(code) + ")").c_str());
        CHECK(!markerExists(), "no command injection (marker file absent)");
        CHECK(errLines.size() == 2 && errLines[0] == "child stderr line 1" && errLines[1] == "child stderr line 2",
              ("stderr: " + show(errLines)).c_str());
        vector<string> bad(1, "line\nbreak");
        CHECK(runScript("@echo off\n", bad, &errLines, &code, &cleared(error)) == eRunFailed, "a line break in a batch argument is an error");
    }

    // 4. a batch script using the documented "%~1" form
    std::printf("batch, \"%%~1\":\n");
    {
        vector<string> args;
        args.push_back("with space");
        args.push_back("a&b|c<d>e^f");
        args.push_back("100% %PATH%");
        args.push_back("C:\\dir\\");
        args.push_back("quote\"inside");
        args.push_back(kCanaryMarker);
        args.push_back(kCanaryExit);
        args.push_back(kCanaryBackslash);
        args.push_back("\xC3\xA9\xE6\x97\xA5\xE6\x9C\xAC");
        string error;
        vector<string> errLines;
        unsigned long code = 0;
        RunResult r = runScript("@echo off\n\"%RUNSCRIPT_TEST_EXE%\" \"%~1\" \"%~2\" \"%~3\" \"%~4\" \"%~5\" \"%~6\" \"%~7\" \"%~8\" \"%~9\"\n"
                                "exit /b %ERRORLEVEL%\n",
                                args, &errLines, &code, &cleared(error));
        CHECK(r == eRunOK, ("started" + (r == eRunOK ? string() : ": " + error)).c_str());
        vector<string> got = readChildArgs(outFile);
        CHECK(got == args, ("arguments: " + show(got)).c_str());
        CHECK(code == 3, ("exit code 3 (got " + std::to_string(code) + ")").c_str());
        CHECK(!markerExists(), "no command injection (marker file absent)");
    }

    // 5. a script with a shebang line: run by the interpreter (here, this program)
    std::printf("shebang:\n");
    {
        vector<string> args = commonArgs(false);
        string error;
        vector<string> errLines;
        unsigned long code = 0;
        RunResult r = runScript("#!\"" + wideToUtf8(self) + "\" --opt\nprint('hello')\n", args, &errLines, &code, &cleared(error));
        CHECK(r == eRunOK, ("started" + (r == eRunOK ? string() : ": " + error)).c_str());
        vector<string> got = readChildArgs(outFile);
        CHECK(got.size() == args.size() + 2 && got[0] == "--opt" && got[1].size() > 4 && got[1].compare(got[1].size() - 4, 4, ".txt") == 0
                  && vector<string>(got.begin() + 2, got.end()) == args,
              ("arguments: " + show(got)).c_str());
        CHECK(code == 3, "exit code 3");
        CHECK(runScript("#!\"C:\\does\\not\\exist.exe\"\n", args, &errLines, &code, &cleared(error)) == eRunFailed, ("missing interpreter is an error: " + error).c_str());
        CHECK(runScript("#!sub\\prog.exe\n", args, &errLines, &code, &cleared(error)) == eRunFailed, ("relative interpreter is an error: " + error).c_str());
    }

    // 6. interpreter search: in %PATH% only, not in the current directory
    std::printf("interpreter search:\n");
    {
        const wstring dirPath = tmp + L"rs_test_path";
        const wstring dirCwd = tmp + L"rs_test_cwd";
        CreateDirectoryW(dirPath.c_str(), NULL);
        CreateDirectoryW(dirCwd.c_str(), NULL);
        CopyFileW(self.c_str(), (dirPath + L"\\rs_onpath.exe").c_str(), FALSE);
        CopyFileW(self.c_str(), (dirCwd + L"\\rs_planted.exe").c_str(), FALSE);
        // a batch file that the trailing dot of "fake.bat." must not hide (CVE-2024-43402)
        {
            FILE* f = _wfopen((dirPath + L"\\fake.bat").c_str(), L"wb");
            std::fputs("@echo off\r\n\"%RUNSCRIPT_TEST_EXE%\" %*\r\nexit /b %ERRORLEVEL%\r\n", f);
            std::fclose(f);
        }
        n = GetEnvironmentVariableW(L"PATH", buf, 32768);
        const wstring oldPath(buf, n);
        SetEnvironmentVariableW(L"PATH", (dirPath + L";" + oldPath).c_str());
        GetCurrentDirectoryW(32768, buf);
        const wstring oldCwd(buf);
        SetCurrentDirectoryW(dirCwd.c_str());

        vector<string> args(1, "arg");
        string error;
        vector<string> errLines;
        unsigned long code = 0;
        RunResult r = runScript("#!rs_onpath\n", args, &errLines, &code, &cleared(error));
        vector<string> got = readChildArgs(outFile);
        CHECK(r == eRunOK && got.size() == 2 && got[1] == "arg", ("a program in the PATH is found: " + error).c_str());
        r = runScript("#!/usr/bin/env rs_onpath\n", args, &errLines, &code, &cleared(error));
        got = readChildArgs(outFile);
        CHECK(r == eRunOK && got.size() == 2 && got[1] == "arg", ("#!/usr/bin/env name: " + error).c_str());
        r = runScript("#!rs_planted\n", args, &errLines, &code, &cleared(error));
        CHECK(r == eRunFailed && readChildArgs(outFile).empty(), ("a program in the current directory is not run: " + error).c_str());

        vector<string> cargs;
        cargs.push_back(kCanaryMarker);
        cargs.push_back(kCanaryBackslash);
        r = runScript("#!\"" + wideToUtf8(dirPath) + "\\fake.bat.\"\n", cargs, &errLines, &code, &cleared(error));
        got = readChildArgs(outFile);
        CHECK(r == eRunOK && got.size() == 3 && got[1] == kCanaryMarker && got[2] == kCanaryBackslash, ("\"x.bat.\" is run as a batch file: " + show(got) + error).c_str());
        CHECK(code == 3 && !markerExists(), "no command injection through \"x.bat.\"");

        SetCurrentDirectoryW(oldCwd.c_str());
        SetEnvironmentVariableW(L"PATH", oldPath.c_str());
        DeleteFileW((dirPath + L"\\rs_onpath.exe").c_str());
        DeleteFileW((dirPath + L"\\fake.bat").c_str());
        DeleteFileW((dirCwd + L"\\rs_planted.exe").c_str());
        RemoveDirectoryW(dirPath.c_str());
        RemoveDirectoryW(dirCwd.c_str());
    }

    // 7. no hang when a process started by the script keeps stderr open, and abort
    std::printf("start and abort:\n");
    {
        vector<string> args;
        string error;
        vector<string> errLines;
        unsigned long code = 0;
        DWORD t0 = GetTickCount();
        RunResult r = runScript("@echo off\nstart \"\" /b ping -n 8 127.0.0.1 >NUL\n>&2 echo done\n", args, &errLines, &code, &cleared(error));
        DWORD dt = GetTickCount() - t0;
        CHECK(r == eRunOK && code == 0, ("started: " + error).c_str());
        CHECK(dt < 4000, ("does not wait for a started process that keeps stderr open (" + std::to_string(dt) + " ms)").c_str());
        CHECK(!errLines.empty() && errLines[0] == "done", ("stderr: " + show(errLines)).c_str());

        errLines.clear();
        t0 = GetTickCount();
        r = runScript("@echo off\nping -n 30 127.0.0.1 >NUL\n", args, &errLines, &code, &cleared(error), &abortAfterAFewPolls, NULL);
        dt = GetTickCount() - t0;
        CHECK(r == eRunAborted, "aborted");
        CHECK(dt < 5000, ("abort is quick (" + std::to_string(dt) + " ms)").c_str());
    }

    // 8. abort while the child floods stderr, and "\r"-only progress output (#111)
    std::printf("stderr flood and progress output:\n");
    {
        wstring app, cmd;
        string error;
        vector<string> errLines;
        unsigned long code = 0;
        SetEnvironmentVariableW(L"RUNSCRIPT_TEST_MODE", L"flood");
        bool built = buildCommandLine(self, L"", vector<wstring>(), &app, &cmd, &cleared(error));
        CHECK(built, ("command line: " + error).c_str());
        gAbortTick = GetTickCount();
        RunResult r = built ? runProcess(app, cmd, &errLines, &code, &cleared(error), &abortAfter300ms, NULL) : eRunFailed;
        DWORD dt = GetTickCount() - gAbortTick;
        CHECK(r == eRunAborted, ("aborted while flooding stderr: " + error).c_str());
        CHECK(dt < 3000, ("abort is honoured within 3 s while flooding stderr (" + std::to_string(dt) + " ms, " + std::to_string(gModeAbortPolls) + " polls)").c_str());
        CHECK(!errLines.empty() && errLines.size() <= 2000 && errLines.back().size() <= 1,
              ("stderr lines kept are bounded (" + std::to_string(errLines.size()) + ")").c_str());

        errLines.clear();
        SetEnvironmentVariableW(L"RUNSCRIPT_TEST_MODE", L"cr");
        r = built ? runProcess(app, cmd, &errLines, &code, &cleared(error)) : eRunFailed;
        CHECK(r == eRunOK && code == 1, ("progress output: started: " + error).c_str());
        CHECK(errLines.size() == 3 && errLines[0] == string(64 * 1024, 'x') + "..." && errLines[1] == "after" && errLines[2] == "frame=last",
              ("long line cut, lone \\r keeps the last segment: " + std::to_string(errLines.size()) + " lines"
               + (errLines.empty() ? string() : ", last [" + errLines.back().substr(0, 40) + "]"))
                  .c_str());
        SetEnvironmentVariableW(L"RUNSCRIPT_TEST_MODE", NULL);
    }

    // 9. "#!/usr/bin/env cmd": cmd.exe from the system directory (#111), running the rest as a batch file
    std::printf("#!/usr/bin/env cmd:\n");
    {
        wchar_t sysdir[MAX_PATH + 1];
        UINT sn = GetSystemDirectoryW(sysdir, MAX_PATH + 1);
        const wstring sys(sysdir, sn);
        wstring path;
        string error;
        bool ok = resolveProgram(L"cmd", true, &path, &cleared(error));
        CHECK(ok && lstrcmpiW(path.c_str(), (sys + L"\\cmd.exe").c_str()) == 0, ("a Unix-style \"cmd\" is the system's cmd.exe: " + wideToUtf8(path) + error).c_str());
        ok = resolveProgram(L"powershell", true, &path, &cleared(error));
        CHECK(ok && lstrcmpiW(path.c_str(), (sys + L"\\WindowsPowerShell\\v1.0\\powershell.exe").c_str()) == 0,
              ("a Unix-style \"powershell\" is the system's powershell.exe: " + wideToUtf8(path) + error).c_str());
        // bash is still not taken from the system directory (WSL's bash.exe)
        ok = resolveProgram(L"bash", true, &path, &cleared(error));
        CHECK(!ok || toLowerW(path).compare(0, sys.size() + 1, toLowerW(sys + L"\\")) != 0,
              ("a Unix-style \"bash\" is not taken from the system directory: " + (ok ? wideToUtf8(path) : error)).c_str());

        // a cmd.exe planted earlier in the PATH is not used
        const wstring dirPath = tmp + L"rs_test_cmd";
        CreateDirectoryW(dirPath.c_str(), NULL);
        CopyFileW(self.c_str(), (dirPath + L"\\cmd.exe").c_str(), FALSE);
        n = GetEnvironmentVariableW(L"PATH", buf, 32768);
        const wstring oldPath(buf, n);
        SetEnvironmentVariableW(L"PATH", (dirPath + L";" + oldPath).c_str());
        ok = resolveProgram(L"cmd", true, &path, &cleared(error));
        CHECK(ok && lstrcmpiW(path.c_str(), (sys + L"\\cmd.exe").c_str()) == 0, ("not a cmd.exe earlier in the PATH: " + wideToUtf8(path) + error).c_str());

        vector<string> args = commonArgs(true);
        vector<string> errLines;
        unsigned long code = 0;
        RunResult r = runScript("#!/usr/bin/env cmd /c\n@echo off\n\"%RUNSCRIPT_TEST_EXE%\" %*\nexit /b %ERRORLEVEL%\n", args, &errLines, &code, &cleared(error));
        CHECK(r == eRunOK, ("started" + (r == eRunOK ? string() : ": " + error)).c_str());
        vector<string> got = readChildArgs(outFile);
        CHECK(got == args, ("run as a batch file, arguments: " + show(got)).c_str());
        CHECK(code == 3, ("exit code 3 (got " + std::to_string(code) + ")").c_str());
        CHECK(!markerExists(), "no command injection (marker file absent)");

        SetEnvironmentVariableW(L"PATH", oldPath.c_str());
        DeleteFileW((dirPath + L"\\cmd.exe").c_str());
        RemoveDirectoryW(dirPath.c_str());
    }

    // 10. review of #126: PowerShell runs the script with -File, wsl is rejected, CR-only line endings, cmd and
    // powershell from the system directory even if it is not in the PATH, private temporary directory
    std::printf("powershell, wsl, CR line endings, system programs, private directory:\n");
    {
        wchar_t sysdir[MAX_PATH + 1];
        UINT sn = GetSystemDirectoryW(sysdir, MAX_PATH + 1);
        const wstring sys(sysdir, sn);
        n = GetEnvironmentVariableW(L"PATH", buf, 32768);
        const wstring oldPath(buf, n);
        string error;
        wstring path;

        // the arguments are literal strings, even with $(...), ';' or spaces, and the script path has a space
        const string marker = wideToUtf8(gMarker);
        vector<string> args;
        args.push_back("plain");
        args.push_back("with space");
        args.push_back("x; Set-Content -LiteralPath '" + marker + "' -Value PWNED");
        args.push_back("$(Set-Content -LiteralPath '" + marker + "' -Value PWNED)");
        args.push_back("a'b");
        args.push_back("100% $env:PATH");
        n = GetEnvironmentVariableW(L"TMP", buf, 32768);
        const wstring oldTmp(buf, n);
        n = GetEnvironmentVariableW(L"TEMP", buf, 32768);
        const wstring oldTemp(buf, n);
        const wstring spaceTmp = tmp + L"rs test tmp";
        CreateDirectoryW(spaceTmp.c_str(), NULL);
        SetEnvironmentVariableW(L"TMP", spaceTmp.c_str());
        SetEnvironmentVariableW(L"TEMP", spaceTmp.c_str());
        const string psScript = "[IO.File]::WriteAllText($env:RUNSCRIPT_TEST_OUT, ($args -join \"`0\") + \"`0\")\nexit 3\n";
        for (int unixStyle = 0; unixStyle < 2; ++unixStyle) {
            vector<string> errLines;
            unsigned long code = 0;
            const string shebang = unixStyle ? "#!/usr/bin/env powershell -NoProfile -ExecutionPolicy Bypass\n" : "#!powershell -NoProfile -ExecutionPolicy Bypass\n";
            RunResult r = runScript(shebang + psScript, args, &errLines, &code, &cleared(error));
            vector<string> got = readChildArgs(outFile);
            CHECK(r == eRunOK && code == 3, (shebang.substr(0, shebang.size() - 1) + ": started, exit code 3 (got " + std::to_string(code) + "): " + error + show(errLines)).c_str());
            CHECK(got == args, ("arguments passed as literal strings (-File): " + show(got)).c_str());
            CHECK(!markerExists(), "no code run from the arguments (marker file absent)");
            DeleteFileW(gMarker.c_str());
        }
        SetEnvironmentVariableW(L"TMP", oldTmp.c_str());
        SetEnvironmentVariableW(L"TEMP", oldTemp.c_str());
        RemoveDirectoryW(spaceTmp.c_str());
        {
            vector<string> errLines;
            unsigned long code = 0;
            CHECK(runScript("#!powershell -Command\n", args, &errLines, &code, &cleared(error)) == eRunFailed, ("powershell -Command is an error: " + error).c_str());
            CHECK(runScript("#!/usr/bin/env powershell -EncodedCommand\n", args, &errLines, &code, &cleared(error)) == eRunFailed, ("powershell -EncodedCommand is an error: " + error).c_str());
            CHECK(runScript("#!powershell -File -NoProfile\n", args, &errLines, &code, &cleared(error)) == eRunFailed, ("-File not last is an error: " + error).c_str());
            CHECK(runScript("#!wsl\n", args, &errLines, &code, &cleared(error)) == eRunFailed, ("#!wsl is an error: " + error).c_str());
            // the dashes that PowerShell accepts
            const char* const badOptions[] = { "--command", "/Command", "\xE2\x80\x93" "Command", "\xE2\x80\x94" "c", "\xE2\x80\x95" "EncodedCommand",
                                               "\xE2\x80\x93-command", "--ec", "--file -NoProfile", "\xE2\x80\x94" "File -NoProfile" };
            for (size_t i = 0; i < sizeof(badOptions) / sizeof(badOptions[0]); ++i) {
                CHECK(runScript(string("#!powershell ") + badOptions[i] + "\n", args, &errLines, &code, &cleared(error)) == eRunFailed,
                      ("#!powershell " + string(badOptions[i]) + " is an error: " + error).c_str());
            }
        }
        // pwsh (here, a copy of this program), with any dash: -File is appended unless the last option is -File
        {
            const wstring dirPath = tmp + L"rs_test_pwsh";
            CreateDirectoryW(dirPath.c_str(), NULL);
            CopyFileW(self.c_str(), (dirPath + L"\\pwsh.exe").c_str(), FALSE);
            const string pwsh = "#!\"" + wideToUtf8(dirPath) + "\\pwsh.exe\" ";
            vector<string> pargs(1, "arg");
            vector<string> errLines;
            unsigned long code = 0;
            CHECK(runScript(pwsh + "--command\n", pargs, &errLines, &code, &cleared(error)) == eRunFailed && readChildArgs(outFile).empty(),
                  ("#!pwsh --command is an error: " + error).c_str());
            CHECK(runScript(pwsh + "\xE2\x80\x93" "Command\n", pargs, &errLines, &code, &cleared(error)) == eRunFailed && readChildArgs(outFile).empty(),
                  ("#!pwsh \xE2\x80\x93" "Command is an error: " + error).c_str());
            RunResult r = runScript(pwsh + "\xE2\x80\x93NoProfile\n", pargs, &errLines, &code, &cleared(error));
            vector<string> got = readChildArgs(outFile);
            CHECK(r == eRunOK && got.size() == 4 && got[0] == "\xE2\x80\x93NoProfile" && got[1] == "-File" && got[3] == "arg",
                  ("#!pwsh \xE2\x80\x93NoProfile: -File appended: " + show(got) + error).c_str());
            r = runScript(pwsh + "--file\n", pargs, &errLines, &code, &cleared(error));
            got = readChildArgs(outFile);
            CHECK(r == eRunOK && got.size() == 3 && got[0] == "--file" && got[2] == "arg", ("#!pwsh --file: nothing appended: " + show(got) + error).c_str());
            DeleteFileW((dirPath + L"\\pwsh.exe").c_str());
            RemoveDirectoryW(dirPath.c_str());
        }
        {
            vector<string> errLines;
            unsigned long code = 0;
            CHECK(runScript("#!/usr/bin/env wsl\n", args, &errLines, &code, &cleared(error)) == eRunFailed, ("#!/usr/bin/env wsl is an error: " + error).c_str());
        }

        // CR-only line endings (classic Mac OS)
        {
            vector<string> cargs = commonArgs(true);
            vector<string> errLines;
            unsigned long code = 0;
            RunResult r = runScript("#!/usr/bin/env cmd\r@echo off\r\"%RUNSCRIPT_TEST_EXE%\" %*\rexit /b %ERRORLEVEL%\r", cargs, &errLines, &code, &cleared(error));
            vector<string> got = readChildArgs(outFile);
            CHECK(r == eRunOK && code == 3 && got == cargs, ("#!/usr/bin/env cmd with CR line endings: " + std::to_string(code) + " " + show(got) + error).c_str());
            r = runScript("@echo off\r\"%RUNSCRIPT_TEST_EXE%\" %*\rexit /b %ERRORLEVEL%\r", cargs, &errLines, &code, &cleared(error));
            got = readChildArgs(outFile);
            CHECK(r == eRunOK && code == 3 && got == cargs, ("batch file with CR line endings: " + std::to_string(code) + " " + show(got) + error).c_str());
            CHECK(!markerExists(), "no command injection (marker file absent)");
        }

        // cmd and powershell from the system directory, even if it is not in the PATH, and not a cmd.exe in the PATH
        {
            const wstring dirPath = tmp + L"rs_test_cmd2";
            CreateDirectoryW(dirPath.c_str(), NULL);
            CopyFileW(self.c_str(), (dirPath + L"\\cmd.exe").c_str(), FALSE);
            CopyFileW(self.c_str(), (dirPath + L"\\powershell.exe").c_str(), FALSE);
            SetEnvironmentVariableW(L"PATH", dirPath.c_str());
            bool ok = resolveProgram(L"cmd", false, &path, &cleared(error));
            CHECK(ok && lstrcmpiW(path.c_str(), (sys + L"\\cmd.exe").c_str()) == 0, ("#!cmd is the system's cmd.exe: " + wideToUtf8(path) + error).c_str());
            ok = resolveProgram(L"powershell.exe", false, &path, &cleared(error));
            CHECK(ok && lstrcmpiW(path.c_str(), (sys + L"\\WindowsPowerShell\\v1.0\\powershell.exe").c_str()) == 0,
                  ("#!powershell.exe is the system's powershell.exe: " + wideToUtf8(path) + error).c_str());
            ok = resolveProgram(L"powershell.com", false, &path, &cleared(error));
            CHECK(ok && lstrcmpiW(path.c_str(), (sys + L"\\WindowsPowerShell\\v1.0\\powershell.exe").c_str()) == 0,
                  ("#!powershell.com is the system's powershell.exe: " + wideToUtf8(path) + error).c_str());
            ok = resolveProgram(L"CMD.COM", true, &path, &cleared(error));
            CHECK(ok && lstrcmpiW(path.c_str(), (sys + L"\\cmd.exe").c_str()) == 0, ("#!/usr/bin/env CMD.COM is the system's cmd.exe: " + wideToUtf8(path) + error).c_str());
            SetEnvironmentVariableW(L"PATH", oldPath.c_str());
            DeleteFileW((dirPath + L"\\cmd.exe").c_str());
            DeleteFileW((dirPath + L"\\powershell.exe").c_str());
            RemoveDirectoryW(dirPath.c_str());
        }

        // #131: the child's environment block, with NoDefaultCurrentDirectoryInExePath, is sorted, as CreateProcess
        // wants it (the variable was appended at the end)
        {
            SetEnvironmentVariableW(L"RUNSCRIPT_TEST_MODE", L"env");
            wstring app, cmd;
            vector<string> errLines;
            unsigned long code = 0;
            const bool ok = buildCommandLine(self, L"", vector<wstring>(), &app, &cmd, &cleared(error))
                && (runProcess(app, cmd, &errLines, &code, &cleared(error)) == eRunOK);
            SetEnvironmentVariableW(L"RUNSCRIPT_TEST_MODE", NULL);
            CHECK(ok && (code == 0) && (errLines.size() == 1) && (errLines[0].find("NoDefaultCurrentDirectoryInExePath in order") == 0),
                  ("the environment block of the child is sorted: " + error + show(errLines)).c_str());
        }

        // #131: WSL's bash.exe, in the system directory, is skipped by "#!bash" (another bash in the PATH, or none, is
        // found), and rejected by its full path, as wsl is (skipped if WSL is not installed)
        {
            const wstring wslBash = sys + L"\\bash.exe";
            if (GetFileAttributesW(wslBash.c_str()) == INVALID_FILE_ATTRIBUTES) {
                std::printf("  SKIPPED: no %s (WSL)\n", wideToUtf8(wslBash).c_str());
            } else {
                SetEnvironmentVariableW(L"PATH", sys.c_str());
                const bool found = resolveProgram(L"bash", false, &path, &cleared(error));
                CHECK(!found, ("#!bash does not find WSL's bash.exe in the system directory: " + (found ? wideToUtf8(path) : error)).c_str());
                SetEnvironmentVariableW(L"PATH", oldPath.c_str());
                // also through an alias of the system directory ("System32\.")
                for (const wstring& bash : { wslBash, sys + L"\\.\\bash.exe" }) {
                    vector<string> errLines;
                    unsigned long code = 0;
                    CHECK(runScript("#!" + wideToUtf8(bash) + "\n", args, &errLines, &code, &cleared(error)) == eRunFailed,
                          ("#!" + wideToUtf8(bash) + " is an error: " + error).c_str());
                }
            }
        }

        // #131: an alias of the system directory in the PATH ("System32\.", a "..", a "\\?\" prefix, and its 8.3 name
        // when it differs, which it does not on a standard install: C:\Windows\System32 is already 8.3) is skipped for
        // a Unix-style name, as the system directory is: whoami.exe, which is only there, is not found (the
        // directories were compared as paths, and the alias was searched)
        {
            vector<wstring> aliases = { sys + L"\\.", sys + L"\\..\\" + sys.substr(sys.find_last_of(L'\\') + 1), L"\\\\?\\" + sys };
            wchar_t shortSys[MAX_PATH + 1];
            const DWORD shortLength = GetShortPathNameW(sys.c_str(), shortSys, MAX_PATH + 1);
            if ((shortLength > 0) && (shortLength <= MAX_PATH) && (lstrcmpiW(shortSys, sys.c_str()) != 0)) {
                aliases.push_back(wstring(shortSys, shortLength));
            }
            for (const wstring& alias : aliases) {
                SetEnvironmentVariableW(L"PATH", alias.c_str());
                bool found = resolveProgram(L"whoami", false, &path, &cleared(error));
                CHECK(found, ("a Windows name is found in " + wideToUtf8(alias) + ": " + error).c_str());
                found = resolveProgram(L"whoami", true, &path, &cleared(error));
                CHECK(!found, ("a Unix-style name skips " + wideToUtf8(alias) + ": " + (found ? wideToUtf8(path) : error)).c_str());
            }
            SetEnvironmentVariableW(L"PATH", oldPath.c_str());
        }

        // the script is in a private directory, removed afterwards
        {
            SetEnvironmentVariableW(L"RUNSCRIPT_TEST_MODE", L"acl");
            vector<string> errLines;
            unsigned long code = 0;
            RunResult r = runScript("@echo off\n>&2 echo %~dp0\n\"%RUNSCRIPT_TEST_EXE%\" \"%~dp0.\"\n", vector<string>(), &errLines, &code, &cleared(error));
            SetEnvironmentVariableW(L"RUNSCRIPT_TEST_MODE", NULL);
            CHECK(r == eRunOK && code == 0 && errLines.size() == 2, ("started: " + error + show(errLines)).c_str());
            if (errLines.size() == 2) {
                const wstring dir = utf8ToWide(errLines[0]);
                CHECK(lstrcmpiW(dir.substr(0, tmp.size()).c_str(), tmp.c_str()) == 0 && dir.size() > tmp.size() + 1,
                      ("in a subdirectory of the temporary directory: " + errLines[0]).c_str());
                CHECK(errLines[1] == "aces=2 protected=1", ("private DACL (the user and SYSTEM, not inherited): " + errLines[1]).c_str());
                CHECK(GetFileAttributesW(dir.c_str()) == INVALID_FILE_ATTRIBUTES, "the directory is removed afterwards");
            }
        }
    }

    // 11. the leftovers of #131
    std::printf("stderr code page, removal of the private directory, stale directories, Windows PowerShell options:\n");
    {
        string error;
        // stderr: valid UTF-8 as it is, else the OEM code page (the bytes were passed on as they were)
        CHECK(stderrLineToUtf8("") == "" && stderrLineToUtf8("plain ascii") == "plain ascii" && stderrLineToUtf8("caf\xC3\xA9 \xE6\x97\xA5") == "caf\xC3\xA9 \xE6\x97\xA5",
              "stderrLineToUtf8 leaves ASCII and valid UTF-8 unchanged");
        const UINT oem = GetOEMCP();
        const bool oemHasE82 = (oem == 437) || (oem == 850) || (oem == 858); // 0x82 is "\u00e9" in these
        if (!oemHasE82) {
            std::printf("  SKIPPED: the OEM code page is %u, not 437, 850 or 858\n", oem);
        } else {
            CHECK(stderrLineToUtf8("caf\x82") == "caf\xC3\xA9", ("stderrLineToUtf8 reads an invalid UTF-8 line in the OEM code page: " + stderrLineToUtf8("caf\x82")).c_str());
            vector<string> errLines;
            unsigned long code = 0;
            // cmd.exe reads the batch file and writes to the pipe in the OEM code page
            RunResult r = runScript("@echo off\n>&2 echo caf\x82\n", vector<string>(), &errLines, &code, &cleared(error));
            CHECK(r == eRunOK && errLines.size() == 1 && errLines[0] == "caf\xC3\xA9", ("the OEM stderr of cmd.exe is read as UTF-8: " + error + show(errLines)).c_str());
        }
        {
            vector<string> errLines;
            unsigned long code = 0;
            RunResult r = runScript("@echo off\nchcp 65001 >NUL\n>&2 echo caf\xC3\xA9\n", vector<string>(), &errLines, &code, &cleared(error));
            CHECK(r == eRunOK && errLines.size() == 1 && errLines[0] == "caf\xC3\xA9", ("the UTF-8 stderr of cmd.exe after chcp 65001 is unchanged: " + error + show(errLines)).c_str());
        }

        // the private directory is removed with what the script wrote in it, and a junction in it is removed itself, not
        // what is in its target (it was left: RemoveDirectoryW only removes an empty directory)
        const wstring outside = tmp + L"rs_test_outside";
        CreateDirectoryW(outside.c_str(), NULL);
        writeSmallFile(outside + L"\\keep.txt");
        {
            vector<string> errLines;
            unsigned long code = 0;
            const string script = "@echo off\n>&2 echo %~dp0\n"
                                  "echo x> \"%~dp0written.txt\"\n"
                                  "echo x> \"%~dp0readonly.txt\"\n"
                                  "attrib +r \"%~dp0readonly.txt\"\n"
                                  "mkdir \"%~dp0sub\\deeper\"\n"
                                  "echo x> \"%~dp0sub\\deeper\\f.txt\"\n"
                                  "mklink /J \"%~dp0junction\" \"" + wideToUtf8(outside) + "\" >NUL\n"
                                  "if errorlevel 1 exit /b 5\n"
                                  "if not exist \"%~dp0junction\\keep.txt\" exit /b 6\n";
            RunResult r = runScript(script, vector<string>(), &errLines, &code, &cleared(error));
            CHECK(r == eRunOK && code == 0 && errLines.size() == 1, ("the script wrote files, a directory and a junction next to it: " + std::to_string(code) + " " + error + show(errLines)).c_str());
            if (errLines.size() == 1) {
                CHECK(!exists(utf8ToWide(errLines[0])), ("its directory is removed with what it contains: " + errLines[0]).c_str());
            }
            CHECK(exists(outside + L"\\keep.txt"), "the target of the junction is kept");
        }

        // removeStaleDirectories(): only the private directory of a process that has exited
        {
            HANDLE th = CreateFileW(tmp.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                                    FILE_FLAG_BACKUP_SEMANTICS, NULL);
            DWORD fsFlags = 0;
            const bool acls = (th != INVALID_HANDLE_VALUE) && GetVolumeInformationByHandleW(th, NULL, 0, NULL, NULL, &fsFlags, NULL, 0) && (fsFlags & FILE_PERSISTENT_ACLS);
            if (th != INVALID_HANDLE_VALUE) {
                CloseHandle(th);
            }
            DWORD dead = 0;
            DWORD live = 0;
            HANDLE deadProcess = startChild(self, false, &dead);
            HANDLE liveProcess = startChild(self, true, &live);
            if (!acls || !deadProcess || !liveProcess) {
                std::printf("  SKIPPED: the temporary directory has no ACLs, or no process could be run\n");
            } else {
                const wstring prefix = tmp + L"runscript" + std::to_wstring(dead);
                const wstring stale = prefix + L"_1_1";
                const wstring inherited = prefix + L"_2_1";
                const wstring link = prefix + L"_3_1";
                const wstring current = tmp + L"runscript" + std::to_wstring(GetCurrentProcessId()) + L"_999999_1";
                const wstring running = tmp + L"runscript" + std::to_wstring(live) + L"_4_1";
                bool made = createPrivateDirectory(stale) && writeSmallFile(stale + L"\\f.txt") && writeSmallFile(stale + L"\\ro.txt")
                    && SetFileAttributesW((stale + L"\\ro.txt").c_str(), FILE_ATTRIBUTE_READONLY) && CreateDirectoryW((stale + L"\\sub").c_str(), NULL)
                    && writeSmallFile(stale + L"\\sub\\g.txt") && makeJunction(stale + L"\\junction", outside);
                made = made && CreateDirectoryW(inherited.c_str(), NULL) && writeSmallFile(inherited + L"\\f.txt");
                made = made && makeJunction(link, outside);
                made = made && createPrivateDirectory(current) && writeSmallFile(current + L"\\f.txt");
                made = made && createPrivateDirectory(running) && writeSmallFile(running + L"\\f.txt");
                CHECK(made, "stale directories made");
                removeStaleDirectories(tmp);
                CHECK(!exists(stale), "the private directory of a process that has exited is removed, with what it contains");
                CHECK(exists(outside + L"\\keep.txt"), "the target of a junction in it is kept");
                CHECK(exists(inherited + L"\\f.txt"), "a directory with an inherited DACL (not a private one) is kept");
                CHECK(exists(link), "a junction named runscript<pid>_* is kept, and not followed");
                CHECK(exists(current + L"\\f.txt"), "a directory of the current process is kept");
                CHECK(exists(running + L"\\f.txt"), "a directory of another process that is running is kept");
                DeleteFileW((inherited + L"\\f.txt").c_str());
                RemoveDirectoryW(inherited.c_str());
                RemoveDirectoryW(link.c_str()); // (the junction itself)
                DeleteFileW((current + L"\\f.txt").c_str());
                RemoveDirectoryW(current.c_str());
                DeleteFileW((running + L"\\f.txt").c_str());
                RemoveDirectoryW(running.c_str());
            }
            if (liveProcess) {
                TerminateProcess(liveProcess, 1);
                WaitForSingleObject(liveProcess, 30000);
                CloseHandle(liveProcess);
            }
            if (deadProcess) {
                CloseHandle(deadProcess);
            }
        }
        DeleteFileW((outside + L"\\keep.txt").c_str());
        RemoveDirectoryW(outside.c_str());

        // Windows PowerShell 5.1: the allowed options, checked with the real powershell.exe: each one (its shortest
        // form, its full name, other dashes and case) is taken as an option, and the script runs with -File with the
        // arguments as literal strings (if powershell.exe did not know one, it would run it and the rest as a command)
        const string marker = wideToUtf8(gMarker);
        vector<string> args;
        args.push_back("plain");
        args.push_back("x; Set-Content -LiteralPath '" + marker + "' -Value PWNED");
        args.push_back("$(Set-Content -LiteralPath '" + marker + "' -Value PWNED)");
        const string psScript = "[IO.File]::WriteAllText($env:RUNSCRIPT_TEST_OUT, ($args -join \"`0\") + \"`0\")\nexit 3\n";
        const char* const allowed[] = {
            "-NoProfile -ExecutionPolicy Bypass -NoLogo", "-NoProfile -ExecutionPolicy Bypass -nol", "-NoProfile -ExecutionPolicy Bypass /nologo",
            "-nop -ExecutionPolicy Bypass", "-NOPROFILE -ExecutionPolicy Bypass", "/nop -ExecutionPolicy Bypass",
            "-NoProfile -ExecutionPolicy Bypass -NonInteractive", "-NoProfile -ExecutionPolicy Bypass -noni",
            "-NoProfile -ex Bypass", "-NoProfile -ep Bypass", "-NoProfile /ep Bypass", "-NoProfile -EXECUTIONPOLICY bypass",
            "-NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden", "-NoProfile -ExecutionPolicy Bypass -w hidden",
            "-NoProfile -ExecutionPolicy Bypass -Sta", "-NoProfile -ExecutionPolicy Bypass -Mta",
            "-NoProfile -ExecutionPolicy Bypass -InputFormat Text", "-NoProfile -ExecutionPolicy Bypass -in text",
            "-NoProfile -ExecutionPolicy Bypass -OutputFormat Text", "-NoProfile -ExecutionPolicy Bypass -o text",
            "-NoProfile -ExecutionPolicy Bypass -File", "-NoProfile -ExecutionPolicy Bypass -f", "-NoProfile -ExecutionPolicy Bypass /file",
        };
        for (size_t i = 0; i < sizeof(allowed) / sizeof(allowed[0]); ++i) {
            vector<string> errLines;
            unsigned long code = 0;
            const RunResult r = runScript(string("#!powershell ") + allowed[i] + "\n" + psScript, args, &errLines, &code, &cleared(error));
            const vector<string> got = readChildArgs(outFile);
            CHECK(r == eRunOK && code == 3 && got == args && !markerExists(),
                  ("#!powershell " + string(allowed[i]) + ": run with -File (exit code " + std::to_string(code) + "): " + error + show(got) + show(errLines)).c_str());
            DeleteFileW(gMarker.c_str());
        }
        // the others are an error, and nothing runs
        const char* const rejected[] = {
            "-NoProfiles", "--NoProfile", "--file", "\xE2\x80\x93NoProfile", "\xE2\x80\x94" "File", "-no", "-s", "-non", "-NoExit", "-Help", "-?",
            "-Version 5.1", "-PSConsoleFile x.psc1", "-ConfigurationName x", "-ExecutionPolicy", "-ExecutionPolicy -File", "-w", "-w -nop",
            "Bypass", "-ExecutionPolicy \"Bypass\"", "-NoProfile -", "-NoProfile -File -NoLogo",
        };
        // a control character on the shebang line (a NUL would end the command line before the script path)
        {
            vector<string> errLines;
            unsigned long code = 0;
            string withNul = "#!powershell -NoProfile -ep Bypass";
            withNul.push_back('\0');
            withNul += "x\n";
            CHECK(runScript(withNul + psScript, args, &errLines, &code, &cleared(error)) == eRunFailed
                      && readChildArgs(outFile).empty(),
                  ("a NUL on the shebang line is an error: " + error).c_str());
            CHECK(runScript("#!powershell -NoProfile\x01\n" + psScript, args, &errLines, &code, &cleared(error)) == eRunFailed, ("a control character on the shebang line is an error: " + error).c_str());
        }
        for (size_t i = 0; i < sizeof(rejected) / sizeof(rejected[0]); ++i) {
            vector<string> errLines;
            unsigned long code = 0;
            const RunResult r = runScript(string("#!powershell ") + rejected[i] + "\n" + psScript, args, &errLines, &code, &cleared(error));
            CHECK(r == eRunFailed && readChildArgs(outFile).empty() && !markerExists(), ("#!powershell " + string(rejected[i]) + " is an error: " + error).c_str());
            DeleteFileW(gMarker.c_str());
        }
    }

    DeleteFileW(gMarker.c_str());
    std::printf("Result: failures=%d\n", gFailures);

    return gFailures ? 1 : 0;
} // main

#else // !_WIN32

#error "MS Windows only (RunScript uses RunScriptPosix.h elsewhere): tests/CMakeLists.txt builds it there only (#309)"

#endif
