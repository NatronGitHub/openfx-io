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
 * OFX GenericOCIO plugin add-on.
 * Adds OpenColorIO functionality to any plugin.
 */

#include "GenericOCIO.h"

/*
   http://opencolorio.org/userguide/config_syntax.html#roles

   A description of all roles. Note that applications may interpret or use these differently.

   color_picking - Colors in a color-selection UI can be displayed in this space, while selecting colors in a different working space (e.g scene_linear or texture_paint)
   color_timing - colorspace used for applying color corrections, e.g user-specified grade within an image viewer (if the application uses the DisplayTransform::setDisplayCC API method)
   compositing_log - a log colorspace used for certain processing operations (plate resizing, pulling keys, degrain, etc). Used by the OCIOLogConvert Nuke node.
   data - used when writing data outputs such as normals, depth data, and other “non color” data. The colorspace in this role should typically have data: true specified, so no color transforms are applied.
   default - when strictparsing: false, this colorspace is used as a fallback. If not defined, the scene_linear role is used
   matte_paint - Colorspace which matte-paintings are created in (for more information, see the guide on baking ICC profiles for Photoshop, and spi-vfx)
   reference - Colorspace used for reference imagery (e.g sRGB images from the internet)
   scene_linear - The scene-referred linear-to-light colorspace, typically used as reference space (see Terminology)
   texture_paint - Similar to matte_paint but for painting textures for 3D objects (see the description of texture painting in SPI’s pipeline)
 */

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <utility> // std::swap
#ifdef DEBUG
#include <cstdio>
#define DBG(x) x
#else
#define DBG(x) (void)0
#endif
#include "ofxsFileOpen.h"
#include "ofxsMacros.h"
#include <ofxNatron.h>
#include <ofxsImageEffect.h>
#include <ofxsLog.h>
#include <ofxsParam.h>
#include <stdexcept>
#include <string>
#include <vector>

#ifdef OFX_IO_USING_OCIO
#include <OpenColorIO/OpenColorIO.h>
namespace OCIO = OCIO_NAMESPACE;
#endif

using std::string;

NAMESPACE_OFX_ENTER
NAMESPACE_OFX_IO_ENTER

#ifdef OFX_IO_USING_OCIO
static bool gHostIsNatron = false;

// the file of the current config (OCIO::GetCurrentConfig()): $OCIO in UTF-8, "" if it is not set or empty. On Windows, it
// is read as OpenColorIO does: getenv() would give it in the ANSI code page, which can't hold every character of a path.
static string
currentConfigFileName()
{
#ifdef _WIN32
    std::wstring value;
    const DWORD size = GetEnvironmentVariableW(L"OCIO", NULL, 0); // with the terminating null, 0 if it is not set
    if (size > 0) {
        value.resize(size);
        const DWORD length = GetEnvironmentVariableW(L"OCIO", &value[0], size); // without it
        value.resize( (length < size) ? length : 0 ); // (length >= size: it was changed in between)
    }

    return OFX::utf16_to_utf8(value);
#else
    const char* file = std::getenv("OCIO");

    return file ? string(file) : string();
#endif
}
#endif

// define to disable hiding parameters (useful for debugging)
//#define OFX_OCIO_NOSECRET

static string
trim(string const& str)
{
    const string whitespace = " \t\f\v\n\r";

    std::size_t first = str.find_first_not_of(whitespace);

    // If there is no non-whitespace character, both first and last will be string::npos (-1)
    // There is no point in checking both, since if either doesn't work, the
    // other won't work, either.
    if (first == string::npos) {
        return "";
    }

    std::size_t last = str.find_last_not_of(whitespace);

    return str.substr(first, last - first + 1);
}

static string
whitespacify(string str)
{
    std::replace(str.begin(), str.end(), '\t', ' ');
    std::replace(str.begin(), str.end(), '\f', ' ');
    std::replace(str.begin(), str.end(), '\v', ' ');
    std::replace(str.begin(), str.end(), '\n', ' ');
    std::replace(str.begin(), str.end(), '\r', ' ');

    return str;
}

#ifdef OFX_IO_USING_OCIO
static const char*
colorSpaceName(OCIO::ConstConfigRcPtr config,
               const char* colorSpaceNameDefault)
{
    OCIO::ConstColorSpaceRcPtr cs;
    if (!strcmp(colorSpaceNameDefault, "sRGB") || !strcmp(colorSpaceNameDefault, "srgb")) {
        if ((cs = config->getColorSpace("sRGB"))) {
            // nuke-default, blender
            return cs->getName();
        } else if ((cs = config->getColorSpace("sRGB D65"))) {
            // blender-cycles, natron
            return cs->getName();
        } else if ((cs = config->getColorSpace("sRGB (D60 sim.)"))) {
            // out_srgbd60sim or "sRGB (D60 sim.)" in aces 1.0.0
            return cs->getName();
        } else if ((cs = config->getColorSpace("out_srgbd60sim"))) {
            // out_srgbd60sim or "sRGB (D60 sim.)" in aces 1.0.0
            return cs->getName();
        } else if ((cs = config->getColorSpace("rrt_Gamma2.2"))) {
            // rrt_Gamma2.2 in aces 0.7.1
            return cs->getName();
        } else if ((cs = config->getColorSpace("rrt_srgb"))) {
            // rrt_srgb in aces 0.1.1
            return cs->getName();
        } else if ((cs = config->getColorSpace("srgb8"))) {
            // srgb8 in spi-vfx
            return cs->getName();
        } else if ((cs = config->getColorSpace("Gamma2.2"))) {
            // Gamma2.2 in nuke-default
            return cs->getName();
        } else if ((cs = config->getColorSpace("vd16"))) {
            // vd16 in spi-anim
            return cs->getName();
        } else if ((cs = config->getColorSpace("VD16"))) {
            // VD16 in blender
            return cs->getName();
        }
    } else if (!strcmp(colorSpaceNameDefault, "AdobeRGB") || !strcmp(colorSpaceNameDefault, "adobergb")) {
        if ((cs = config->getColorSpace("AdobeRGB"))) {
            // a config that uses OpenImageIO 2's name
            return cs->getName();
        } else if ((cs = config->getColorSpace("AdobeRGB D65 Compatible Space"))) {
            // natron
            return cs->getName();
        }
    } else if (!strcmp(colorSpaceNameDefault, "Rec709") || !strcmp(colorSpaceNameDefault, "rec709")) {
        if ((cs = config->getColorSpace("Rec709"))) {
            // nuke-default
            return cs->getName();
        } else if ((cs = config->getColorSpace("nuke_rec709"))) {
            // blender
            return cs->getName();
        } else if ((cs = config->getColorSpace("Rec 709 Curve"))) {
            // natron
            return cs->getName();
        } else if ((cs = config->getColorSpace("Rec.709 - Full"))) {
            // out_rec709full or "Rec.709 - Full" in aces 1.0.0
            return cs->getName();
        } else if ((cs = config->getColorSpace("out_rec709full"))) {
            // out_rec709full or "Rec.709 - Full" in aces 1.0.0
            return cs->getName();
        } else if ((cs = config->getColorSpace("rrt_rec709_full_100nits"))) {
            // rrt_rec709_full_100nits in aces 0.7.1
            return cs->getName();
        } else if ((cs = config->getColorSpace("rrt_rec709"))) {
            // rrt_rec709 in aces 0.1.1
            return cs->getName();
        } else if ((cs = config->getColorSpace("hd10"))) {
            // hd10 in spi-anim and spi-vfx
            return cs->getName();
        }
    } else if (!strcmp(colorSpaceNameDefault, "KodakLog") || !strcmp(colorSpaceNameDefault, "kodaklog")) {
        if ((cs = config->getColorSpace("Cineon"))) {
            // Cineon in nuke-default, blender
            return cs->getName();
        } else if ((cs = config->getColorSpace("Cineon Log Curve"))) {
            // natron
            return cs->getName();
        } else if ((cs = config->getColorSpace("REDlogFilm"))) {
            // REDlogFilm in aces 1.0.0
            return cs->getName();
        } else if ((cs = config->getColorSpace("cineon"))) {
            // cineon in aces 0.7.1
            return cs->getName();
        } else if ((cs = config->getColorSpace("adx10"))) {
            // adx10 in aces 0.1.1
            return cs->getName();
        } else if ((cs = config->getColorSpace("lg10"))) {
            // lg10 in spi-vfx
            return cs->getName();
        } else if ((cs = config->getColorSpace("lm10"))) {
            // lm10 in spi-anim
            return cs->getName();
        } else {
            return OCIO::ROLE_COMPOSITING_LOG; // reasonable default
        }
    } else if (!strcmp(colorSpaceNameDefault, "Linear") || !strcmp(colorSpaceNameDefault, "linear")) {
        return OCIO::ROLE_SCENE_LINEAR;
        // lnf in spi-vfx
    } else if ((cs = config->getColorSpace(colorSpaceNameDefault))) {
        // maybe we're lucky
        return cs->getName();
    }

    // unlucky
    return colorSpaceNameDefault;
} // colorSpaceName

static string
canonicalizeColorSpace(OCIO::ConstConfigRcPtr config,
                       const string& csname)
{
    if (!config) {
        return csname;
    }
    const int defaultcs = config->getIndexForColorSpace(OCIO::ROLE_DEFAULT);
    const int referencecs = config->getIndexForColorSpace(OCIO::ROLE_REFERENCE);
    const int datacs = config->getIndexForColorSpace(OCIO::ROLE_DATA);
    const int colorpickingcs = config->getIndexForColorSpace(OCIO::ROLE_COLOR_PICKING);
    const int scenelinearcs = config->getIndexForColorSpace(OCIO::ROLE_SCENE_LINEAR);
    const int compositinglogcs = config->getIndexForColorSpace(OCIO::ROLE_COMPOSITING_LOG);
    const int colortimingcs = config->getIndexForColorSpace(OCIO::ROLE_COLOR_TIMING);
    const int texturepaintcs = config->getIndexForColorSpace(OCIO::ROLE_TEXTURE_PAINT);
    const int mattepaintcs = config->getIndexForColorSpace(OCIO::ROLE_MATTE_PAINT);
    const int inputSpaceIndex = config->getIndexForColorSpace(csname.c_str());
    if (inputSpaceIndex < 0) {
        // not an active colorspace (e.g. a named transform, #354): a role that the config doesn't have has the index -1
        // too, and is not its canonical name
        return csname;
    }
    if (inputSpaceIndex == scenelinearcs) {
        return OCIO::ROLE_SCENE_LINEAR;
    } else if (inputSpaceIndex == defaultcs) {
        return OCIO::ROLE_DEFAULT;
    } else if (inputSpaceIndex == referencecs) {
        return OCIO::ROLE_REFERENCE;
    } else if (inputSpaceIndex == datacs) {
        return OCIO::ROLE_DATA;
    } else if (inputSpaceIndex == colorpickingcs) {
        return OCIO::ROLE_COLOR_PICKING;
    } else if (inputSpaceIndex == compositinglogcs) {
        return OCIO::ROLE_COMPOSITING_LOG;
    } else if (inputSpaceIndex == colortimingcs) {
        return OCIO::ROLE_COLOR_TIMING;
    } else if (inputSpaceIndex == texturepaintcs) {
        return OCIO::ROLE_TEXTURE_PAINT;
    } else if (inputSpaceIndex == mattepaintcs) {
        return OCIO::ROLE_MATTE_PAINT;
    }

    return csname;
}

// The colorspace that GenericOCIO gives a colorspace param that is not in the config: the config's default role, else
// its first colorspace
static string
fallbackColorspaceName(const OCIO::ConstConfigRcPtr& config)
{
    OCIO::ConstColorSpaceRcPtr cs = config->getColorSpace(OCIO::ROLE_DEFAULT);
    if (!cs) {
        // no default colorspace, fallback to the first one
        cs = config->getColorSpace(config->getColorSpaceNameByIndex(0));
    }

    return cs ? string(cs->getName()) : string(OCIO::ROLE_DEFAULT);
}

// The colorspace of an empty colorspace param (OCIONewColorspace): the canonical name of the colorspace of name
// (colorSpaceName(): a usual name such as rec709 first, then a role or a colorspace; the other order than
// GenericOCIO::colorspaceNameInConfig(), see OCIONewColorspace::name) if the config has it, as the declared
// default that the readers and writers had in the config of $OCIO; else, with fallback, fallbackColorspaceName(), and
// without, that name as it is (it works again with a config that has it). Without a config (a config file that
// doesn't load), the name as it is: a config that loads later resolves it (fixColorspaceAtTime()).
static string
newColorspaceName(const OCIO::ConstConfigRcPtr& config,
                  const string& name,
                  bool fallback)
{
    assert(!name.empty());
    if (!config) {
        return name;
    }
    const string resolved = colorSpaceName(config, name.c_str());
    if (config->getColorSpace(resolved.c_str())) {
        return canonicalizeColorSpace(config, resolved);
    }

    // (the canonical name, as a menu edit gives it: one choice is always saved under one name)
    return fallback ? canonicalizeColorSpace(config, fallbackColorspaceName(config)) : resolved;
}

// The entry of a colorspace menu that its default selects (buildChoiceMenu() compares names), with config: the
// colorspace that an empty param gets (newColorspaceName(), a role is its colorspace's name), so that a reset of the
// menu gives the string param the same colorspace as a reset of the string param (#720); if the config doesn't have
// it (no fallback), the one that a user edit gives an unknown name, fallbackColorspaceName() (before, the first
// colorspace, #783)
static string
menuDefault(const OCIO::ConstConfigRcPtr& config,
            const string& name,
            bool fallback)
{
    assert(config);
    const OCIO::ConstColorSpaceRcPtr cs = name.empty() ? OCIO::ConstColorSpaceRcPtr() : config->getColorSpace(newColorspaceName(config, name, fallback).c_str());

    return cs ? string(cs->getName()) : fallbackColorspaceName(config);
}

// The number of keys of a string or choice param, 0 if the host doesn't animate this type of param (a host may
// fail to give the keys of a param that doesn't animate)
static unsigned int
numKeys(StringParam* p)
{
    return getImageEffectHostDescription()->supportsStringAnimation ? p->getNumKeys() : 0;
}

static unsigned int
numKeys(ChoiceParam* p)
{
    return getImageEffectHostDescription()->supportsChoiceAnimation ? p->getNumKeys() : 0;
}

#endif // ifdef OFX_IO_USING_OCIO

GenericOCIO::GenericOCIO(ImageEffect* parent,
                         OCIOColorspaceMenu menu,
                         OCIONewColorspace newColorspace)
    : _parent(parent)
    , _created(false)
    , _instanceChangedDepth(0)
#ifdef OFX_IO_USING_OCIO
    , _menu(menu)
    , _settingColorspaces(false)
    , _ocioConfigFileName()
    , _ocioConfigFile(NULL)
    , _inputSpace(NULL)
    , _outputSpace(NULL)
    , _inverse(NULL)
#ifdef OFX_OCIO_CHOICE
    , _choiceIsOk(true)
    , _choiceFileName()
#endif
    , _contextKeys()
    , _contextValues()
#endif
{
#ifdef OFX_IO_USING_OCIO
    if (_parent->paramExists(kOCIOParamConfigFile)) {
        _ocioConfigFile = _parent->fetchStringParam(kOCIOParamConfigFile);
    }
    if (_parent->paramExists(kOCIOParamInputSpace)) {
        _inputSpace = _parent->fetchStringParam(kOCIOParamInputSpace);
    }
    if (_parent->paramExists(kOCIOParamOutputSpace)) {
        _outputSpace = _parent->fetchStringParam(kOCIOParamOutputSpace);
    }
    if (_parent->paramExists(kOCIOParamInverse)) {
        _inverse = _parent->fetchBooleanParam(kOCIOParamInverse);
    }
#ifdef OFX_OCIO_CHOICE
    // (the file of the config that describeInContext() gave the menus: the config of $OCIO, the default of the config
    // file param)
    if (_ocioConfigFile) {
        _ocioConfigFile->getDefault(_choiceFileName);
    } else {
        _choiceFileName = currentConfigFileName();
    }
    for (int i = 0; i < 2; ++i) {
        Side& side = _sides[i];
        side.str = i ? _outputSpace : _inputSpace;
        side.choice = side.str ? _parent->fetchChoiceParam(i ? kOCIOParamOutputSpaceChoice : kOCIOParamInputSpaceChoice) : NULL;
        side.strExpression.reset();
        side.choiceExpression.reset();
        // (the readers and writers: recorded by describeInContextInput() and describeInContextOutput(), inParam)
        const char* const newParam = i ? kOCIOParamOutputSpaceNew : kOCIOParamInputSpaceNew;
        if (newColorspace.name) {
            side.newColorspace = newColorspace.name;
            side.newColorspaceFallback = newColorspace.fallback;
        } else if (_parent->paramExists(newParam)) {
            _parent->fetchStringParam(newParam)->getDefault(side.newColorspace);
        }
    }
#endif
    loadConfig();
#ifdef OFX_OCIO_CHOICE
    if (!mainConfig()) {
#ifndef OFX_OCIO_NOSECRET
        for (int i = 0; i < 2; ++i) {
            if (_sides[i].choice) {
                _sides[i].choice->setIsSecretAndDisabled(true);
            }
        }
#endif
    }
#endif
    fetchContextParams(*_parent, _contextKeys, _contextValues);
#endif
#ifdef OFX_IO_USING_OCIO
    // the keys that a project saved when these params animated may have (#544, see removeSavedKeys())
    removeSavedKeys(_inputSpace);
    removeSavedKeys(_outputSpace);
#ifdef OFX_OCIO_CHOICE
    for (int i = 0; i < 2; ++i) {
        removeSavedKeys(_sides[i].choice);
    }
#endif
    for (int i = 0; i < kContextVariables; ++i) {
        removeSavedKeys(_contextKeys[i]);
        removeSavedKeys(_contextValues[i]);
    }
#endif
    // setup the GUI
    // setValue() may be called from createInstance (OFX ofxParameter.rst, "Setting Parameters")
#if defined(OFX_IO_USING_OCIO) && defined(OFX_OCIO_CHOICE)
    // a new instance, or a project that didn't save the colorspaces (#720, #783): an empty param gets the colorspace of
    // its side's NewColorspace
    fillEmptyColorspaces(0.);
#endif
    // (this only sets the values of the menus, see Side in GenericOCIO.h)
    refreshInputAndOutputState(0.);
#ifndef OFX_IO_USING_OCIO
    (void)menu;
    (void)newColorspace;
#endif
    _created = true;
}

#ifdef OFX_IO_USING_OCIO
#ifdef OFX_OCIO_CHOICE

// The entries of a colorspace menu (see OCIOColorspaceMenu): the active colorspaces of config, in the config's order,
// then, with withNamedTransforms, its active named transforms (#354). The colorspaces come first, so that they keep the
// indices that they had before the named transforms were added (Nuke and Resolve restore a menu by its index).
struct OCIOMenuEntries {
    OCIO::ConstConfigRcPtr config;
    OCIOColorspaceMenu menu;

    int numNamedTransforms() const
    {
        return ((menu == OCIOColorspaceMenu::withNamedTransforms) && config) ? config->getNumNamedTransforms() : 0;
    }
};

OCIOMenuEntries
GenericOCIO::menuEntries() const
{
    return OCIOMenuEntries { mainConfig(), _menu };
}

// ChoiceParamType may be ChoiceParamDescriptor or ChoiceParam
template <typename ChoiceParamType>
static void
buildChoiceMenu(const OCIOMenuEntries& entries,
                ChoiceParamType* choice,
                bool cascading,
                const string& name = "")
{
    const OCIO::ConstConfigRcPtr& config = entries.config;
    // DBG(std::printf("%p->resetOptions\n", (void*)choice));
    choice->resetOptions();
    assert(choice->getNOptions() == 0);
    if (!config) {
        return;
    }
    int def = -1;
    int defaultcs = config->getIndexForColorSpace(OCIO::ROLE_DEFAULT);
    int referencecs = config->getIndexForColorSpace(OCIO::ROLE_REFERENCE);
    int datacs = config->getIndexForColorSpace(OCIO::ROLE_DATA);
    int colorpickingcs = config->getIndexForColorSpace(OCIO::ROLE_COLOR_PICKING);
    int scenelinearcs = config->getIndexForColorSpace(OCIO::ROLE_SCENE_LINEAR);
    int compositinglogcs = config->getIndexForColorSpace(OCIO::ROLE_COMPOSITING_LOG);
    int colortimingcs = config->getIndexForColorSpace(OCIO::ROLE_COLOR_TIMING);
    int texturepaintcs = config->getIndexForColorSpace(OCIO::ROLE_TEXTURE_PAINT);
    int mattepaintcs = config->getIndexForColorSpace(OCIO::ROLE_MATTE_PAINT);
    for (int i = 0; i < config->getNumColorSpaces(); ++i) {
        string csname = config->getColorSpaceNameByIndex(i);
        string msg;
        // set the default value, in case the GUI uses it
        if (!name.empty() && (csname == name)) {
            def = i;
        }
        OCIO::ConstColorSpaceRcPtr cs = config->getColorSpace(csname.c_str());
        const string label = GenericOCIO::menuLabel(cs ? cs->getFamily() : "", config->getFamilySeparator(), csname, cascading);
        string csdesc = cs ? cs->getDescription() : "(no colorspace)";
        csdesc = GenericOCIO::oneLine(csdesc);
        int csdesclen = csdesc.size();
        if (csdesclen > 0) {
            msg += csdesc;
        }
        bool first = true;
        int roles = 0;
        if (i == defaultcs) {
            msg += first ? " (" : ", ";
            msg += OCIO::ROLE_DEFAULT;
            first = false;
            ++roles;
        }
        if (i == referencecs) {
            msg += first ? " (" : ", ";
            msg += OCIO::ROLE_REFERENCE;
            first = false;
            ++roles;
        }
        if (i == datacs) {
            msg += first ? " (" : ", ";
            msg += OCIO::ROLE_DATA;
            first = false;
            ++roles;
        }
        if (i == colorpickingcs) {
            msg += first ? " (" : ", ";
            msg += OCIO::ROLE_COLOR_PICKING;
            first = false;
            ++roles;
        }
        if (i == scenelinearcs) {
            msg += first ? " (" : ", ";
            msg += OCIO::ROLE_SCENE_LINEAR;
            first = false;
            ++roles;
        }
        if (i == compositinglogcs) {
            msg += first ? " (" : ", ";
            msg += OCIO::ROLE_COMPOSITING_LOG;
            first = false;
            ++roles;
        }
        if (i == colortimingcs) {
            msg += first ? " (" : ", ";
            msg += OCIO::ROLE_COLOR_TIMING;
            first = false;
            ++roles;
        }
        if (i == texturepaintcs) {
            msg += first ? " (" : ", ";
            msg += OCIO::ROLE_TEXTURE_PAINT;
            first = false;
            ++roles;
        }
        if (i == mattepaintcs) {
            msg += first ? " (" : ", ";
            msg += OCIO::ROLE_MATTE_PAINT;
            first = false;
            ++roles;
        }
        if (roles > 0) {
            msg += ')';
        }
        // DBG(printf("%p->appendOption(\"%s\",\"%s\") (%d->%d options)\n", (void*)choice, csname.c_str(), msg.c_str(), i, i+1));
        assert(choice->getNOptions() == i);
        choice->appendOption(label, msg);
        assert(choice->getNOptions() == i + 1);
    }
    const int numColorSpaces = config->getNumColorSpaces();
    for (int i = 0; i < entries.numNamedTransforms(); ++i) {
        string ntname = config->getNamedTransformNameByIndex(i);
        if (!name.empty() && (ntname == name)) {
            def = numColorSpaces + i;
        }
        const OCIO::ConstNamedTransformRcPtr nt = config->getNamedTransform(ntname.c_str());
        string msg = nt ? GenericOCIO::oneLine(nt->getDescription()) : string();
        msg += msg.empty() ? "(named transform)" : " (named transform)";
        assert(choice->getNOptions() == numColorSpaces + i);
        choice->appendOption(GenericOCIO::menuLabel(nt ? nt->getFamily() : "", config->getFamilySeparator(), ntname, cascading), msg);
    }
    if (def != -1) {
        choice->setDefault(def);
    }
} // buildChoiceMenu

#endif // ifdef OFX_OCIO_CHOICE
#endif // ifdef OFX_IO_USING_OCIO

void
GenericOCIO::loadConfig()
{
#ifdef OFX_IO_USING_OCIO
    string filename;
    if (_ocioConfigFile) {
        _ocioConfigFile->getValue(filename);
        if (filename == _ocioConfigFileName) {
            return;
        }
    } else {
        // the current config, loaded once (purgeCaches(), which the effect forwards, replaces it with a copy)
        if (mainConfig()) {
            return;
        }
        filename = currentConfigFileName();
    }
    AutoSetAndRestoreThreadLocale locale;
    // the new config is built into config, then exchanged under the lock: renders keep using the copy of the old one
    // that they took (getConfig()), and the old one is released without the lock, here or by the last render using it
    OCIO::ConstConfigRcPtr config;
    try {
        _ocioConfigFileName = filename;
        // (the current config: OCIO::GetCurrentConfig() reads $OCIO, and is the raw config if it is not set)
        config = _ocioConfigFile ? OCIO::Config::CreateFromFile(_ocioConfigFileName.c_str()) : OCIO::GetCurrentConfig();
    } catch (OCIO::Exception& e) {
        _ocioConfigFileName.clear();
        if (_inputSpace) {
            _inputSpace->setEnabled(false);
        }
        if (_outputSpace) {
            _outputSpace->setEnabled(false);
        }
#ifdef OFX_OCIO_CHOICE
        for (int i = 0; i < 2; ++i) {
            if (_sides[i].choice) {
                _sides[i].choice->setEnabled(false);
            }
        }
#endif
    }
    // (with the error of a file that didn't load, for the renders that take this config: getConfig(error))
    const string error = config ? string() : configFileError();
    (void)_config.exchange(std::move(config), error); // (the old one is released here)
#ifdef OFX_OCIO_CHOICE
    if (mainConfig()) {
        if (gHostIsNatron) {
            // the choice menu can only be modified in Natron
            // Natron supports changing the entries in a choiceparam
            // Nuke (at least up to 8.0v3) does not
            // (the default entry of each menu is that of the new colorspace in this config, not in that of $OCIO, #783)
            for (int i = 0; i < 2; ++i) {
                const Side& side = _sides[i];
                if (side.choice) {
                    buildChoiceMenu(menuEntries(), side.choice, side.choice->getIsCascading(),
                                    side.newColorspace.empty() ? string() : menuDefault(mainConfig(), side.newColorspace, side.newColorspaceFallback));
                }
            }
            _choiceFileName = _ocioConfigFileName;
        }
        _choiceIsOk = (_ocioConfigFileName == _choiceFileName);
    }
#endif
#endif
} // GenericOCIO::loadConfig

#ifdef OFX_IO_USING_OCIO
OCIO::ConstConfigRcPtr
GenericOCIO::getConfig(string* error) const
{
    OCIO::ConstConfigRcPtr config = _config.get(error);
    if (!config && error->empty()) {
        *error = configFileError();
    }

    return config;
}
#endif

bool
GenericOCIO::configIsDefault() const
{
#ifdef OFX_IO_USING_OCIO
    if (!_ocioConfigFile) {
        return true; // (the current config)
    }
    string filename;
    _ocioConfigFile->getValue(filename);
    string defaultFilename;
    _ocioConfigFile->getDefault(defaultFilename);

    return (filename == defaultFilename);
#else

    return true;
#endif
}

string
GenericOCIO::configFileError() const
{
    string filename;
#ifdef OFX_IO_USING_OCIO
    if (!_ocioConfigFile) {
        return "Invalid OCIO config file \"" + currentConfigFileName() + "\" (the OCIO environment variable)";
    }
    _ocioConfigFile->getValue(filename);
#endif

    return "Invalid OCIO config file \"" + filename + "\"";
}

string
GenericOCIO::configError() const
{
#ifdef OFX_IO_USING_OCIO
    if (!mainConfig()) {
        return configFileError();
    }
#endif

    return string();
}

#ifdef OFX_IO_USING_OCIO
// static
string
GenericOCIO::oneLine(const string& text)
{
    return whitespacify(trim(text));
}

// static
string
GenericOCIO::helpHeader(const OCIO::ConstConfigRcPtr& config)
{
    string msg = "OpenColorIO Help\n"
                 "The OCIO configuration file can be set using the \"OCIO\" environment variable, which should contain the full path to the .ocio file.\n"
                 "OpenColorIO version (compiled with / running with): " OCIO_VERSION "/";
    msg += OCIO::GetVersion();
    msg += '\n';
    if (config) {
        const string configdesc = oneLine(config->getDescription());
        if (!configdesc.empty()) {
            msg += "\nThis OCIO configuration is " + configdesc + '\n';
        }
    }

    return msg;
}

// static
string
GenericOCIO::menuLabel(const string& family,
                       char familySeparator,
                       const string& name,
                       bool cascading)
{
    if (!cascading) {
        return name;
    }
    const char* const divisionSlash = "\xE2\x88\x95"; // U+2215 DIVISION SLASH, in UTF-8 (the encoding of OFX strings)
    string label;
    for (const char c : family) {
        if (c == familySeparator) {
            label += '/';
        } else if (c == '/') {
            label += divisionSlash;
        } else {
            label += c;
        }
    }
    if (!family.empty()) {
        label += '/';
    }
    for (const char c : name) {
        if (c == '/') {
            label += divisionSlash;
        } else {
            label += c;
        }
    }

    return label;
}

// static
void
GenericOCIO::fetchContextParams(ImageEffect& effect,
                                StringParam* (&keys)[kContextVariables],
                                StringParam* (&values)[kContextVariables])
{
    static const char* const keyNames[kContextVariables] = { kOCIOParamContextKey1, kOCIOParamContextKey2, kOCIOParamContextKey3, kOCIOParamContextKey4 };
    static const char* const valueNames[kContextVariables] = { kOCIOParamContextValue1, kOCIOParamContextValue2, kOCIOParamContextValue3, kOCIOParamContextValue4 };
    const bool has = effect.paramExists(kOCIOParamContextKey1);
    for (int i = 0; i < kContextVariables; ++i) {
        keys[i] = has ? effect.fetchStringParam(keyNames[i]) : NULL;
        values[i] = has ? effect.fetchStringParam(valueNames[i]) : NULL;
        assert(!has || (keys[i] && values[i]));
    }
}

// static
OCIO::ConstContextRcPtr
GenericOCIO::localContext(const OCIO::ConstConfigRcPtr& config,
                          StringParam* const (&keys)[kContextVariables],
                          StringParam* const (&values)[kContextVariables],
                          double time)
{
    assert(config);
    AutoSetAndRestoreThreadLocale locale;
    OCIO::ConstContextRcPtr context = config->getCurrentContext();
    OCIO::ContextRcPtr mutableContext;

    for (int i = 0; i < kContextVariables; ++i) {
        if (!keys[i]) {
            continue;
        }
        string contextKey;
        keys[i]->getValueAtTime(time, contextKey);
        if (!contextKey.empty()) {
            string contextValue;
            values[i]->getValueAtTime(time, contextValue);

            if (!mutableContext) {
                mutableContext = context->createEditableCopy();
            }
            mutableContext->setStringVar(contextKey.c_str(), contextValue.c_str());
        }
    }

    if (mutableContext) {
        context = mutableContext;
    }

    return context;
} // GenericOCIO::localContext

OCIO::ConstContextRcPtr
GenericOCIO::getLocalContext(const OCIO::ConstConfigRcPtr& config,
                             double time) const
{
    return localContext(config, _contextKeys, _contextValues, time);
}

#endif // ifdef OFX_IO_USING_OCIO

bool
GenericOCIO::isIdentity(double time) const
{
    assert(_created);
#ifdef OFX_IO_USING_OCIO
    string error;
    const OCIO::ConstConfigRcPtr config = getConfig(&error); // (may be called on a render thread)
    if (!config) {
        persistentErrorAndThrow(*_parent, error);
    }
    string inputSpace;
    string outputSpace;
    processingColorspaces(config, time, inputSpace, outputSpace);
    if (inputSpace == outputSpace) {
        return true;
    }
    try {
        // maybe the names are not the same, but it's still a no-op (e.g. "scene_linear" and "linear"); the processor
        // is cached: apply() then uses the same one
        return processorFor(config, time, inputSpace, outputSpace)->isNoOp();
    } catch (const std::exception& e) {
        persistentErrorAndThrow(*_parent, e.what());
    }
#else

    return true;
#endif
}

// sets the correct choice menu items from the string values
void
GenericOCIO::refreshInputAndOutputState(double time)
{
#if defined(OFX_IO_USING_OCIO) && defined(OFX_OCIO_CHOICE)
    for (int i = 0; i < 2; ++i) {
        if (_sides[i].str) {
            colorspaceCheck(_sides[i], time);
        }
    }
#else
    (void)time;
#endif
}

void
GenericOCIO::resetExpressionCache()
{
#if defined(OFX_IO_USING_OCIO) && defined(OFX_OCIO_CHOICE)
    for (int i = 0; i < 2; ++i) {
        _sides[i].strExpression.reset();
        _sides[i].choiceExpression.reset();
    }
#endif
}

#ifdef OFX_IO_USING_OCIO
namespace {

// Natron reports two keys, at times 0 and 1, for a param that has an expression (e.g. that of "Link to"), whatever
// its keys (so that a plug-in sees that its value may vary), even if the param doesn't animate. (A param linked by
// paste-link or clone has the keys of its master.) String and choice values are held from a key to the next one: if
// the value is not that of the key at 0 before time 0.5, or that of the key at 1 after it, the param has an
// expression. (Natron reads a string param at floor(time + 0.5), see
// OfxStringInstance::get(): no sample is in [0.5, 1). An expression that has these values at the times sampled here
// is not detected: e.g. the value of a "Link to" choice param doesn't depend on the time (NatronGitHub/Natron#1336), so
// that its menu gets keys at 0 and 1, with that value, which changes nothing.)
template <typename T, typename ParamT>
bool
hasExpressionKeysT(ParamT* p,
                   bool animates)
{
    if (!animates || (p->getNumKeys() != 2) || (p->getKeyTime(0) != 0.) || (p->getKeyTime(1) != 1.)) {
        return false;
    }
    T v0, v1, v;
    p->getValueAtTime(0., v0);
    p->getValueAtTime(1., v1);
    const double before[] = { -1000., -10., -1., -0.5, 0.25, 0.4 };
    const double after[] = { 1.25, 1.5, 2., 3., 10., 100., 1000. };
    for (size_t i = 0; i < sizeof(before) / sizeof(before[0]); ++i) {
        p->getValueAtTime(before[i], v);
        if (v != v0) {
            return true;
        }
    }
    for (size_t i = 0; i < sizeof(after) / sizeof(after[0]); ++i) {
        p->getValueAtTime(after[i], v);
        if (v != v1) {
            return true;
        }
    }

    return false;
}

bool
hasExpressionKeys(StringParam* str)
{
    return hasExpressionKeysT<string>(str, getImageEffectHostDescription()->supportsStringAnimation);
}

bool
hasExpressionKeys(ChoiceParam* choice)
{
    return hasExpressionKeysT<int>(choice, getImageEffectHostDescription()->supportsChoiceAnimation);
}

// the index of a colorspace (or a named transform) in the choice menu (built from the config, see OCIOMenuEntries), or -1
int
colorspaceIndex(const OCIOMenuEntries& menu,
                const string& name)
{
    const int index = menu.config->getIndexForColorSpace(name.c_str());
    if ((index >= 0) || (menu.numNamedTransforms() == 0)) {
        return index;
    }
    const int ntIndex = menu.config->getIndexForNamedTransform(name.c_str());

    return (ntIndex >= 0) ? menu.config->getNumColorSpaces() + ntIndex : -1;
}

// the colorspace (or named transform) of a menu entry, or "" if there is none
string
colorspaceOfIndex(const OCIOMenuEntries& menu,
                  int index)
{
    const int numColorSpaces = menu.config->getNumColorSpaces();
    if ((0 <= index) && (index < numColorSpaces)) {
        return canonicalizeColorSpace(menu.config, menu.config->getColorSpaceNameByIndex(index));
    }
    if ((numColorSpaces <= index) && (index < numColorSpaces + menu.numNamedTransforms())) {
        return menu.config->getNamedTransformNameByIndex(index - numColorSpaces);
    }

    return string();
}

// Before #544, the colorspace params and the like (see removeSavedKeys() in GenericOCIO.h) animated. A project saved
// then may have keys for them, which Natron (RB-2.6) restores whatever kOfxParamPropAnimates: Node::loadKnob()
// (Engine/Node.cpp) clones the saved knob's curves (Knob<T>::cloneAndUpdateGui(), Engine/KnobImpl.h), before
// kOfxActionCreateInstance (OfxEffectInstance::createOfxImageEffectInstance(), Engine/OfxEffectInstance.cpp). The
// param then follows its keys, which the user can neither edit (with animation disabled, Knob<T>::setValue() sets no
// key, Engine/KnobImpl.h) nor delete (Natron shows no animation menu, Gui/KnobGui.cpp), NatronGitHub/Natron#2341
// (fixed by NatronGitHub/Natron#2342, which drops them on load). OFX says nothing about this case (ofxParameter.rst,
// "Parameter Persistence"). The param gets the value of its first key, which doesn't depend on the time at which the
// project is loaded (a string or choice value before the first key is that of the first key; Natron reads a string
// param at floor(time + 0.5), still before it), and its keys are deleted.
// This is best effort: ofxParameter.rst ("Setting Parameters") lets a plug-in set params in kOfxActionCreateInstance,
// but ofxParam.h says of paramDeleteAllKeys "V1.4: This function can be called the ::kOfxActionInstanceChanged
// action". Natron accepts it there (deleteAllKeys(), Engine/OfxParamInstance.cpp); a host that refuses it (an error
// status, or no paramDeleteAllKeys) keeps the keys, and the instance is still created.
// A param with an expression (see hasExpressionKeys()) is not changed. (During a Natron project load, expressions
// and links are restored after every node is created, Engine/NodeGroupSerialization.cpp: a saved param has none yet,
// its keys are deleted, and its expression then works as before. This case is that of a duplicated node.)
template <typename T, typename ParamT>
void
removeSavedKeysT(ParamT* p)
{
    if (!p) {
        return;
    }
    try {
        if ((numKeys(p) == 0) || hasExpressionKeys(p)) {
            return;
        }
        T v {};
        p->getValueAtTime(p->getKeyTime(0) - 1., v);
        p->deleteAllKeys();
        p->setValue(v);
    } catch (const OFX::Exception::Suite&) {
        // (the host refused: the param keeps its keys)
    } catch (const OFX::Exception::HostInadequate&) {
    } catch (const std::out_of_range&) {
        // (getKeyTime(): the host reported a key that it doesn't have)
    }
}

} // namespace

// static
bool
GenericOCIO::stringHasExpression(StringParam* str)
{
    return hasExpressionKeys(str);
}

void
GenericOCIO::removeSavedKeys(StringParam* p)
{
    removeSavedKeysT<string>(p);
}

void
GenericOCIO::removeSavedKeys(ChoiceParam* p)
{
    removeSavedKeysT<int>(p);
}

bool
GenericOCIO::isUserInputColorspaceEdit(const InstanceChangedArgs& args,
                                       const string& paramName) const
{
    return ((paramName == kOCIOParamInputSpace) || (paramName == kOCIOParamInputSpaceChoice)) && (args.reason == eChangeUserEdit) && !isSettingColorspaces();
}

bool
GenericOCIO::isUserOutputColorspaceEdit(const InstanceChangedArgs& args,
                                        const string& paramName) const
{
    return ((paramName == kOCIOParamOutputSpace) || (paramName == kOCIOParamOutputSpaceChoice)) && (args.reason == eChangeUserEdit) && !isSettingColorspaces();
}
#endif // ifdef OFX_IO_USING_OCIO

#if defined(OFX_IO_USING_OCIO) && defined(OFX_OCIO_CHOICE)
GenericOCIO::Side*
GenericOCIO::sideOfParam(const string& paramName,
                         bool* isChoice)
{
    for (int i = 0; i < 2; ++i) {
        if (!_sides[i].str) {
            continue;
        }
        if (paramName == (i ? kOCIOParamOutputSpace : kOCIOParamInputSpace)) {
            *isChoice = false;

            return &_sides[i];
        }
        if (paramName == (i ? kOCIOParamOutputSpaceChoice : kOCIOParamInputSpaceChoice)) {
            *isChoice = true;

            return &_sides[i];
        }
    }

    return NULL;
}

// hasExpressionKeys(p), cached in cache in an instance changed action (inInstanceChanged)
template <typename ParamT>
static bool
cachedExpression(bool inInstanceChanged,
                 std::optional<bool>& cache,
                 ParamT* p)
{
    if (inInstanceChanged && cache) {
        return *cache;
    }
    const bool e = hasExpressionKeys(p);
    if (inInstanceChanged) {
        cache = e;
    }

    return e;
}

bool
GenericOCIO::strHasExpression(Side& side)
{
    return cachedExpression(_instanceChangedDepth > 0, side.strExpression, side.str);
}

bool
GenericOCIO::choiceHasExpression(Side& side)
{
    return cachedExpression(_instanceChangedDepth > 0, side.choiceExpression, side.choice);
}

// Show the menu of a colorspace and hide its string param, or (if !menu) the other way round
static void
showColorspaceMenu(StringParam* str,
                   ChoiceParam* choice,
                   bool menu)
{
#ifdef OFX_OCIO_NOSECRET
    str->setEnabled(!menu);
    choice->setEnabled(menu);
#else
    str->setIsSecretAndDisabled(menu);
    choice->setIsSecretAndDisabled(!menu);
#endif
}

// Show the menu (and hide the string param) if the string's colorspace at time is in the menu, and set the menu's value
// to it, only if it differs (to avoid an infinite loop on bad hosts, for examples those which don't set args.reason
// correctly), and not if the menu has an expression (see hasExpressionKeys(): its value is that of the expression)
void
GenericOCIO::colorspaceCheck(Side& side,
                             double time)
{
    StringParam* str = side.str;
    ChoiceParam* choice = side.choice;
    if (!mainConfig()) {
        return;
    }
    // (the output colorspace is not used while it is forced to ACES2065-1, see setOutputForcedToACES2065_1())
    const bool disabled = (&side == &_sides[1]) && _outputForcedToACES2065_1 && _outputForcedToACES2065_1(time);
    if (!_choiceIsOk) {
        // choice menu is dirty, only use the text entry
        showColorspaceMenu(str, choice, false);
        if (disabled) {
            str->setEnabled(false);
        }

        return;
    }
    string name;
    str->getValueAtTime(time, name);
    const int index = colorspaceIndex(menuEntries(), name);
    if (index >= 0) {
        int indexOld;
        choice->getValueAtTime(time, indexOld);
        if ((indexOld != index) && !choiceHasExpression(side)) {
            SettingColorspaces setting(this);
            choice->setValue(index);
        }
    }
    // (the string param if the colorspace name is not valid)
    showColorspaceMenu(str, choice, index >= 0);
    if (disabled) {
        str->setEnabled(false);
        choice->setEnabled(false);
    }
}
#endif // defined(OFX_IO_USING_OCIO) && defined(OFX_OCIO_CHOICE)

#ifdef OFX_IO_USING_OCIO
#if OCIO_VERSION_HEX < 0x02060000
// the mutex of OCIOOptimizedProcessorLock (GenericOCIO.h): it guards OpenColorIO's static GetEnvVariable() string
static std::mutex&
ocioOptimizedProcessorMutex()
{
    static std::mutex m; // (a function-local static: initialized once, thread-safely, C++11 [stmt.dcl]/4)
    return m;
}
#endif

OCIOOptimizedProcessorLock::OCIOOptimizedProcessorLock()
#if OCIO_VERSION_HEX < 0x02060000
    : _lock(ocioOptimizedProcessorMutex())
#endif
{
}

// The image is RGBA or RGB, the components that OCIO::PackedImageDesc takes here. Otherwise the render fails with
// kOfxStatFailed and a message, the code that the OFX spec lists for render (it failed with kOfxStatErrFormat, and no
// message, #494). Checked on the render thread, before multiThreadProcessImages() runs on the processing threads; the
// only check of the components of GenericOCIO::apply() and OCIOPluginBase::apply(). (Alpha is refused, although
// checkCopyImage() accepts it: the OCIO plug-ins declare RGBA and RGB clips only.)
void
OCIOProcessor::preProcess()
{
    if ((_dstPixelComponents != ePixelComponentRGBA) && (_dstPixelComponents != ePixelComponentRGB)) {
        persistentErrorAndThrow(*_instance, string("OCIO: invalid components (only RGB and RGBA are supported): ") + mapPixelComponentEnumToStr(_dstPixelComponents));
    }
}

// The pixels of a block of the keep-alpha path (OCIOProcessor::setKeepAlpha()): its buffer is at most 64 KB (RGBA,
// the saved alpha) or 256 KB (RGB, a packed RGBA copy), except for a wider row (#735)
constexpr int kKeepAlphaBlockPixels = 16384;

void
OCIOProcessor::multiThreadProcessImages(const OfxRectI& renderWindow, const OfxPointD& renderScale)
{
    unused(renderScale);
    assert(_dstBounds.x1 <= renderWindow.x1 && renderWindow.x1 <= renderWindow.x2 && renderWindow.x2 <= _dstBounds.x2);
    assert(_dstBounds.y1 <= renderWindow.y1 && renderWindow.y1 <= renderWindow.y2 && renderWindow.y2 <= _dstBounds.y2);
    // Ensure there are pixels to render otherwise OCIO::PackedImageDesc will throw an exception.
    if ((renderWindow.y2 <= renderWindow.y1) || (renderWindow.x2 <= renderWindow.x1)) {
        return;
    }
    if (!_proc) {
        throw std::logic_error("OCIO configuration not loaded");
    }
    int numChannels;
    int pixelBytes;
    switch (_dstPixelComponents) {
    case ePixelComponentRGBA:
        numChannels = 4;
        break;
    case ePixelComponentRGB:
        numChannels = 3;
        break;
    default:
        // (preProcess() posted the message)
        throwSuiteStatusException(kOfxStatFailed);

        return;
    }

    pixelBytes = numChannels * sizeof(float);
    // signed: _dstRowBytes may be negative (OFX images may be stored top-down)
    ptrdiff_t pixelDataOffset = (ptrdiff_t)(renderWindow.y1 - _dstBounds.y1) * (ptrdiff_t)_dstRowBytes + (ptrdiff_t)(renderWindow.x1 - _dstBounds.x1) * pixelBytes;
    float* pix = (float*)(((char*)_dstPixelData) + pixelDataOffset); // (char*)dstImg->getPixelAddress(renderWindow.x1, renderWindow.y1);
    try {
        AutoSetAndRestoreThreadLocale locale;
        const int w = renderWindow.x2 - renderWindow.x1;
        const int h = renderWindow.y2 - renderWindow.y1;
        OCIO::ConstCPUProcessorRcPtr cpuproc;
        {
            OCIOOptimizedProcessorLock lock;
            cpuproc = _proc->getOptimizedCPUProcessor(OCIO::BIT_DEPTH_F32, OCIO::BIT_DEPTH_F32, OCIO::OPTIMIZATION_DEFAULT);
        }
        auto row = [&](int y) { return reinterpret_cast<float*>(reinterpret_cast<char*>(pix) + (ptrdiff_t)y * (ptrdiff_t)_dstRowBytes); };
        if (!_keepAlpha) {
            OCIO::PackedImageDesc img(pix, w, h, numChannels,
                                      OCIO::BIT_DEPTH_F32, // For now, only float
                                      sizeof(float), pixelBytes, _dstRowBytes);
            cpuproc->apply(img);
        } else {
            // _keepAlpha: the tile is processed in blocks of rows, through one buffer of at most
            // kKeepAlphaBlockPixels pixels (at least one row), reused for each block (#735). RGBA: the alpha of the
            // block is saved, OCIO sees 1, and the alpha is restored (memcpy: bit for bit, NaN included), whatever the
            // transform does to it. RGB: the block is processed as packed RGBA pixels whose alpha is 1, then its RGB is
            // copied back. (OCIO's CPU processor transforms each pixel on its own: the blocks don't change the output.)
            const int blockRows = std::min(h, std::max(1, kKeepAlphaBlockPixels / w));
            std::vector<float> buffer((size_t)blockRows * (size_t)w * ((numChannels == 4) ? 1 : 4));
            for (int y0 = 0; y0 < h; y0 += blockRows) {
                const int rows = std::min(blockRows, h - y0);
                if (numChannels == 4) {
                    for (int y = 0; y < rows; ++y) {
                        float* p = row(y0 + y);
                        float* a = &buffer[(size_t)y * w];
                        for (int x = 0; x < w; ++x, p += 4) {
                            std::memcpy(&a[x], &p[3], sizeof(float));
                            p[3] = 1.f;
                        }
                    }
                    OCIO::PackedImageDesc img(row(y0), w, rows, 4, OCIO::BIT_DEPTH_F32, sizeof(float), pixelBytes, _dstRowBytes);
                    cpuproc->apply(img);
                    for (int y = 0; y < rows; ++y) {
                        float* p = row(y0 + y);
                        const float* a = &buffer[(size_t)y * w];
                        for (int x = 0; x < w; ++x, p += 4) {
                            std::memcpy(&p[3], &a[x], sizeof(float));
                        }
                    }
                } else {
                    for (int y = 0; y < rows; ++y) {
                        const float* p = row(y0 + y);
                        float* q = &buffer[(size_t)y * w * 4];
                        for (int x = 0; x < w; ++x, p += 3, q += 4) {
                            q[0] = p[0];
                            q[1] = p[1];
                            q[2] = p[2];
                            q[3] = 1.f;
                        }
                    }
                    OCIO::PackedImageDesc img(buffer.data(), w, rows, 4, OCIO::BIT_DEPTH_F32, sizeof(float), 4 * sizeof(float), (ptrdiff_t)w * 4 * sizeof(float));
                    cpuproc->apply(img);
                    for (int y = 0; y < rows; ++y) {
                        float* p = row(y0 + y);
                        const float* q = &buffer[(size_t)y * w * 4];
                        for (int x = 0; x < w; ++x, p += 3, q += 4) {
                            p[0] = q[0];
                            p[1] = q[1];
                            p[2] = q[2];
                        }
                    }
                }
            }
        }
    } catch (OCIO::Exception& e) {
        _instance->setPersistentMessage(Message::eMessageError, "", string("OpenColorIO error: ") + e.what());
        throw std::runtime_error(string("OpenColorIO error: ") + e.what());
    }
}

#endif // OFX_IO_USING_OCIO

#ifdef OFX_IO_USING_OCIO
OCIO::ConstProcessorRcPtr
GenericOCIO::processorFor(const OCIO::ConstConfigRcPtr& config,
                          double time,
                          const string& inputSpace,
                          const string& outputSpace) const
{
    const OCIO::ConstContextRcPtr context = getLocalContext(config, time);
    const ProcKey key { OCIOConfigContextKey(config, context), inputSpace, outputSpace };

    return _procCache.get(key, [&] { return config->getProcessor(context, inputSpace.c_str(), outputSpace.c_str()); });
}

OCIO::ConstProcessorRcPtr
GenericOCIO::getOrCreateProcessor(double time) const
{
    // one copy of the config for the whole call: the main thread may load another one meanwhile (#275)
    const OCIO::ConstConfigRcPtr config = getConfig();
    if (!config) {
        return OCIO::ConstProcessorRcPtr();
    }
    string inputSpace;
    string outputSpace;
    processingColorspaces(config, time, inputSpace, outputSpace);

    return processorFor(config, time, inputSpace, outputSpace);
}

#endif // OFX_IO_USING_OCIO

void
GenericOCIO::apply(double time,
                   const OfxRectI& renderWindow,
                   const OfxPointD& renderScale,
                   float* pixelData,
                   const OfxRectI& bounds,
                   PixelComponentEnum pixelComponents,
                   int pixelComponentCount,
                   int rowBytes)
{
    assert(_created);
#ifdef OFX_IO_USING_OCIO

    if (!_created) {
        return;
    }

    if (isIdentity(time)) {
        return;
    }
    // are we in the image bounds
    if (!renderWindowInBounds(renderWindow, bounds)) {
        persistentErrorAndThrow(*_parent, "OCIO: render window outside of image bounds");
    }
    // (OCIOProcessor::preProcess() checks the components)

    OCIO::ConstProcessorRcPtr proc = getOrCreateProcessor(time);
    if (!proc) {
        persistentErrorAndThrow(*_parent, "Cannot create OCIO processor");
    }

    applyProcessor(*_parent, proc, /*keepAlpha=*/false, renderWindow, renderScale, pixelData, bounds, pixelComponents, pixelComponentCount, rowBytes);
#endif
}

#ifdef OFX_IO_USING_OCIO
// static
void
GenericOCIO::applyProcessor(ImageEffect& effect,
                            const OCIO::ConstProcessorRcPtr& processor,
                            bool keepAlpha,
                            const OfxRectI& renderWindow,
                            const OfxPointD& renderScale,
                            float* pixelData,
                            const OfxRectI& bounds,
                            PixelComponentEnum pixelComponents,
                            int pixelComponentCount,
                            int rowBytes)
{
    OCIOProcessor ocioProcessor(effect);
    // set the images
    ocioProcessor.setDstImg(pixelData, bounds, pixelComponents, pixelComponentCount, eBitDepthFloat, rowBytes);

    ocioProcessor.setProcessor(processor);
    ocioProcessor.setKeepAlpha(keepAlpha);

    // set the render window
    ocioProcessor.setRenderWindow(renderWindow, renderScale);

    // Call the base class process member, this will call the derived templated process code
    ocioProcessor.process();
}
#endif

#if defined(OFX_IO_USING_OCIO) && defined(OFX_OCIO_CHOICE)
// Set the string param of a side from its menu, after a user edit of the menu at time, if the menu's colorspace
// differs (compared by menu entry, to avoid an infinite loop on bad hosts, for examples those which don't set
// args.reason correctly). The menu may have an expression (see hasExpressionKeys()), whose changes Natron reports as
// user edits (but not the setting of the expression, NatronGitHub/Natron#1336, so that the string param doesn't get
// its value until then). A string param with an expression is not set (its value is that of the expression;
// colorspaceCheck() then gives the menu the expression's value at that time).
void
GenericOCIO::changedChoice(Side& side,
                           double time)
{
    StringParam* str = side.str;
    ChoiceParam* choice = side.choice;
    int index;
    choice->getValueAtTime(time, index);
    const string colorspace = colorspaceOfIndex(menuEntries(), index);
    if (colorspace.empty() || !_choiceIsOk) {
        return;
    }
    SettingColorspaces setting(this);
    if (!strHasExpression(side)) {
        string old;
        str->getValueAtTime(time, old);
        if (colorspaceIndex(menuEntries(), old) != index) {
            str->setValue(colorspace);
        }
    }
    refreshInputAndOutputState(time);
}

// Fix a colorspace string param that changed at time: with canonicalize, give it the canonical name of its colorspace;
// with fallback, if its colorspace is not in the config, give it the default colorspace (or the first one), with a
// warning with warn. A string param with an expression is not set.
void
GenericOCIO::fixColorspaceAtTime(Side& side,
                                 double time,
                                 FixColorspace what)
{
    StringParam* str = side.str;
    if (strHasExpression(side)) {
        return;
    }
    string colorspace;
    str->getValueAtTime(time, colorspace);
    if (has(what, FixColorspace::canonicalize)) {
        const string canonical = canonicalizeColorSpace(mainConfig(), colorspace);
        if (canonical != colorspace) {
            str->setValue(canonical);
            colorspace = canonical;
        }
    }
    const OCIO::ConstConfigRcPtr config = mainConfig();
    if (!has(what, FixColorspace::fallback) || !config || (colorspaceIndex(menuEntries(), colorspace) >= 0)) {
        return;
    }
    if (!side.newColorspace.empty() && (colorspace.empty() || (colorspace == side.newColorspace))) {
        // a param without a default, reset, or empty when the config loads (#720); or the name of the new colorspace,
        // as it is without a config (newColorspaceName()), resolved in the config that loads (#783), else (no
        // fallback) replaced as an unknown name
        const string name = newColorspaceName(config, side.newColorspace, side.newColorspaceFallback);
        if (colorspace.empty() || (colorspaceIndex(menuEntries(), name) >= 0)) {
            if (name != colorspace) {
                str->setValue(name);
            }

            return;
        }
    }
    if (has(what, FixColorspace::warn)) {
        _parent->sendMessage(Message::eMessageWarning, "", string("Unknown OCIO colorspace \"") + colorspace + "\"");
    }
    str->setValue(canonicalizeColorSpace(config, fallbackColorspaceName(config))); // (as a menu edit names it)
}

void
GenericOCIO::fillEmptyColorspaces(double time)
{
    const OCIO::ConstConfigRcPtr config = mainConfig(); // (may be NULL)
    SettingColorspaces setting(this);
    for (int i = 0; i < 2; ++i) {
        Side& side = _sides[i];
        if (!side.str || side.newColorspace.empty() || strHasExpression(side)) {
            continue;
        }
        string colorspace;
        side.str->getValueAtTime(time, colorspace);
        if (colorspace.empty()) {
            side.str->setValue(newColorspaceName(config, side.newColorspace, side.newColorspaceFallback));
        }
    }
}
#endif

void
GenericOCIO::changedParam(const InstanceChangedArgs& args,
                          const string& paramName)
{
    assert(_created);
    InstanceChanged instanceChanged(this);
#ifdef OFX_IO_USING_OCIO
    if (_settingColorspaces && ((paramName == kOCIOParamInputSpace) || (paramName == kOCIOParamOutputSpace)
#ifdef OFX_OCIO_CHOICE
                                || (paramName == kOCIOParamInputSpaceChoice) || (paramName == kOCIOParamOutputSpaceChoice)
#endif
                                    )) {
        // GenericOCIO is setting them (see SettingColorspaces)
        return;
    }
    if ((paramName == kOCIOParamConfigFile) && (args.reason != eChangeTime)) {
        SettingColorspaces setting(this);
        // must clear persistent message, or render() is not called by Nuke after an error
        _parent->clearPersistentMessage();
        // compute canonical inputSpace and outputSpace before changing the config,
        // if different from inputSpace and outputSpace they must be set to the canonical value after changing ocio config
        for (int i = 0; i < 2; ++i) {
            if (_sides[i].str) {
                fixColorspaceAtTime(_sides[i], args.time, FixColorspace::canonicalize);
            }
        }

        loadConfig(); // re-load the new OCIO config
        // if inputspace or outputspace are not valid in the new config, reset them to "default"
        for (int i = 0; i < 2; ++i) {
            if (_sides[i].str) {
                fixColorspaceAtTime(_sides[i], args.time, FixColorspace::fallback);
            }
        }
        refreshInputAndOutputState(args.time);

        if (!mainConfig() && (args.reason == eChangeUserEdit)) {
            string filename;
            _ocioConfigFile->getValue(filename);
            _parent->sendMessage(Message::eMessageError, "", string("Cannot load OCIO config file \"") + filename + '"');
        }
    } else if ((paramName == kOCIOHelpButton) || (paramName == kOCIOHelpLooksButton) || (paramName == kOCIOHelpDisplaysButton)) {
        const OCIO::ConstConfigRcPtr config = mainConfig();
        string msg = helpHeader(config);
        if (config) {
            msg += '\n';
            if (paramName == kOCIOHelpLooksButton) {
                msg += (config->getNumLooks() <= 0 ? "No look available in this OCIO configuration.\n" : "Available looks in this OCIO Configuration (applied in the given colorspace):\n");
                for (int i = 0; i < config->getNumLooks(); ++i) {
                    const char* lkname = config->getLookNameByIndex(i);
                    OCIO::ConstLookRcPtr lk = config->getLook(lkname);
                    msg += "- ";
                    msg += lkname;
                    string lkspace = lk->getProcessSpace();
                    msg += " (" + lkspace + ")\n";
                }
                msg += '\n';
            }
            if (paramName == kOCIOHelpDisplaysButton) {
                if (config->getNumDisplays() <= 0) {
                    msg += "No display available in this OCIO configuration.\n";
                } else {
                    msg += "Available displays and views in this OCIO Configuration:\n";
                    string defaultdisplay = config->getDefaultDisplay();
                    for (int i = 0; i < config->getNumDisplays(); ++i) {
                        const char* display = config->getDisplay(i);
                        msg += "- ";
                        msg += display;
                        if (display == defaultdisplay) {
                            msg += " (default)";
                        }
                        int numViews = config->getNumViews(display);
                        if (numViews <= 0) {
                            msg += ", no view available.\n";
                        } else {
                            msg += ", views: ";
                            string defaultview = config->getDefaultView(display);
                            for (int j = 0; j < numViews; ++j) {
                                const char* view = config->getView(display, j);
                                msg += view;
                                if (view == defaultview) {
                                    msg += " (default)";
                                }
                                if (j < numViews - 1) {
                                    msg += ", ";
                                }
                            }
                            msg += '\n';
                        }
                    }
                }
                msg += '\n';
            }
            msg += "Available colorspaces in this OCIO Configuration:\n";
            int defaultcs = config->getIndexForColorSpace(OCIO::ROLE_DEFAULT);
            int referencecs = config->getIndexForColorSpace(OCIO::ROLE_REFERENCE);
            int datacs = config->getIndexForColorSpace(OCIO::ROLE_DATA);
            int colorpickingcs = config->getIndexForColorSpace(OCIO::ROLE_COLOR_PICKING);
            int scenelinearcs = config->getIndexForColorSpace(OCIO::ROLE_SCENE_LINEAR);
            int compositinglogcs = config->getIndexForColorSpace(OCIO::ROLE_COMPOSITING_LOG);
            int colortimingcs = config->getIndexForColorSpace(OCIO::ROLE_COLOR_TIMING);
            int texturepaintcs = config->getIndexForColorSpace(OCIO::ROLE_TEXTURE_PAINT);
            int mattepaintcs = config->getIndexForColorSpace(OCIO::ROLE_MATTE_PAINT);

            for (int i = 0; i < config->getNumColorSpaces(); ++i) {
                const char* csname = config->getColorSpaceNameByIndex(i);
                ;
                OCIO::ConstColorSpaceRcPtr cs = config->getColorSpace(csname);
                msg += "- ";
                msg += csname;
                bool first = true;
                // int roles = 0;
                if (i == defaultcs) {
                    msg += first ? " (" : ", ";
                    msg += OCIO::ROLE_DEFAULT;
                    first = false;
                    //++roles;
                }
                if (i == referencecs) {
                    msg += first ? " (" : ", ";
                    msg += OCIO::ROLE_REFERENCE;
                    first = false;
                    //++roles;
                }
                if (i == datacs) {
                    msg += first ? " (" : ", ";
                    msg += OCIO::ROLE_DATA;
                    first = false;
                    //++roles;
                }
                if (i == colorpickingcs) {
                    msg += first ? " (" : ", ";
                    msg += OCIO::ROLE_COLOR_PICKING;
                    first = false;
                    //++roles;
                }
                if (i == scenelinearcs) {
                    msg += first ? " (" : ", ";
                    msg += OCIO::ROLE_SCENE_LINEAR;
                    first = false;
                    //++roles;
                }
                if (i == compositinglogcs) {
                    msg += first ? " (" : ", ";
                    msg += OCIO::ROLE_COMPOSITING_LOG;
                    first = false;
                    //++roles;
                }
                if (i == colortimingcs) {
                    msg += first ? " (" : ", ";
                    msg += OCIO::ROLE_COLOR_TIMING;
                    first = false;
                    //++roles;
                }
                if (i == texturepaintcs) {
                    msg += first ? " (" : ", ";
                    msg += OCIO::ROLE_TEXTURE_PAINT;
                    first = false;
                    //++roles;
                }
                if (i == mattepaintcs) {
                    msg += first ? " (" : ", ";
                    msg += OCIO::ROLE_MATTE_PAINT;
                    first = false;
                    //++roles;
                }
                if (!first /*&& roles > 0*/) {
                    msg += ')';
                }
                string csdesc = cs ? cs->getDescription() : "(no colorspace)";
                csdesc = oneLine(csdesc);
                if (!csdesc.empty()) {
                    msg += ": ";
                    msg += csdesc;
                    msg += '\n';
                } else {
                    msg += '\n';
                }
            }
            if (config->getNumNamedTransforms() > 0) {
                msg += "\nAvailable named transforms in this OCIO Configuration";
                msg += (_menu == OCIOColorspaceMenu::withNamedTransforms) ? " (also in the colorspace menus):\n" : ":\n";
                for (int i = 0; i < config->getNumNamedTransforms(); ++i) {
                    const char* ntname = config->getNamedTransformNameByIndex(i);
                    const OCIO::ConstNamedTransformRcPtr nt = config->getNamedTransform(ntname);
                    const string ntdesc = nt ? oneLine(nt->getDescription()) : string();
                    msg += "- ";
                    msg += ntname;
                    msg += ntdesc.empty() ? string() : (": " + ntdesc);
                    msg += '\n';
                }
            }
        }
        _parent->sendMessage(Message::eMessageMessage, "", msg);
    } else if (!mainConfig()) {
        // the other parameters assume there is a valid config
        return;
    }
#ifdef OFX_OCIO_CHOICE
    else {
        bool isChoice = false;
        Side* side = sideOfParam(paramName, &isChoice);
        if (!side) {
            return;
        }
        if (!isChoice) {
            SettingColorspaces setting(this);
            if (args.reason == eChangeUserEdit) {
                // if the colorspace is not a valid one, reset it to the default one (first, canonicalize it)
                fixColorspaceAtTime(*side, args.time, FixColorspace::canonicalize | FixColorspace::fallback | FixColorspace::warn);
            } else {
                // (a reset by a plug-in or a script: an empty param gets its new colorspace whatever the reason, #720)
                fillEmptyColorspaces(args.time);
            }
            colorspaceCheck(*side, args.time);
        } else if (args.reason == eChangeUserEdit) {
            changedChoice(*side, args.time);
        }
    }
#endif // OFX_OCIO_CHOICE

#endif // ifdef OFX_IO_USING_OCIO
} // GenericOCIO::changedParam

#ifdef OFX_IO_USING_OCIO
void
GenericOCIO::getNewInputColorspace(string& v) const
{
    assert(_inputSpace);
    const Side& side = _sides[0];
    // (getConfig(), not mainConfig(): may be called on a render thread, e.g. by ReadOIIO's persistent warning, while the
    // main thread loads another config: newColorspaceName() then uses this copy only, CP.2, R.37)
    v = side.newColorspace.empty() ? string() : newColorspaceName(getConfig(), side.newColorspace, side.newColorspaceFallback);
}

void
GenericOCIO::getInputColorspace(string& v) const
{
    assert(_inputSpace);
    _inputSpace->getValue(v);
}

void
GenericOCIO::getInputColorspaceAtTime(double time,
                                      string& v) const
{
    assert(_inputSpace);
    _inputSpace->getValueAtTime(time, v);
}

void
GenericOCIO::getOutputColorspace(string& v) const
{
    assert(_outputSpace);
    _outputSpace->getValue(v);
}

void
GenericOCIO::getOutputColorspaceAtTime(double time,
                                       string& v) const
{
    assert(_outputSpace);
    _outputSpace->getValueAtTime(time, v);
}

#endif

bool
GenericOCIO::hasColorspace(const char* name) const
{
#ifdef OFX_IO_USING_OCIO

    const OCIO::ConstConfigRcPtr config = getConfig(); // (may be called on a render thread)

    return config && (bool)config->getColorSpace(name);
#else

    return false;
#endif
}

void
GenericOCIO::setInputColorspace(const char* name)
{
#ifdef OFX_IO_USING_OCIO
    assert(_inputSpace);
    // (a colorspace without keys: one with keys has an expression, see hasExpressionKeys(), or keys that a Natron
    // script added despite kOfxParamPropAnimates 0, NatronGitHub/Natron#2341)
    if (numKeys(_inputSpace) == 0) {
        _inputSpace->setValue(name);
    }
#else
    (void)name;
#endif
}

void
GenericOCIO::setOutputColorspace(const char* name)
{
#ifdef OFX_IO_USING_OCIO
    assert(_outputSpace);
    // (a colorspace without keys: one with keys has an expression, see hasExpressionKeys(), or keys that a Natron
    // script added despite kOfxParamPropAnimates 0, NatronGitHub/Natron#2341)
    if (numKeys(_outputSpace) == 0) {
        _outputSpace->setValue(name);
    }
#else
    (void)name;
#endif
}

#ifdef OFX_IO_USING_OCIO
string
GenericOCIO::aces2065_1Colorspace(const OCIO::ConstConfigRcPtr& config)
{
    if (!config) {
        return string();
    }
    const string aces = colorspaceWithInteropID(config, "lin_ap0_scene");
    if (!aces.empty()) {
        return aces;
    }
    // (getColorSpace() also takes a role)
    const OCIO::ConstColorSpaceRcPtr interchange = config->getColorSpace(OCIO::ROLE_INTERCHANGE_SCENE);

    return interchange ? interchange->getName() : string();
}

string
GenericOCIO::colorspaceWithInteropID(const OCIO::ConstConfigRcPtr& config,
                                     const char* interopID,
                                     OCIO::ColorSpaceVisibility visibility)
{
    if (!config || !interopID) {
        return string();
    }
    const int n = config->getNumColorSpaces(OCIO::SEARCH_REFERENCE_SPACE_ALL, visibility);
    for (int i = 0; i < n; ++i) {
        const char* name = config->getColorSpaceNameByIndex(OCIO::SEARCH_REFERENCE_SPACE_ALL, visibility, i);
        const OCIO::ConstColorSpaceRcPtr cs = name ? config->getColorSpace(name) : OCIO::ConstColorSpaceRcPtr();
        const char* id = cs ? cs->getInteropID() : nullptr;
        if (id && (strcmp(id, interopID) == 0)) {
            return name;
        }
    }

    return string();
}

// equivalentColorspace(), uncached
static string
findEquivalentColorspace(const OCIO::ConstConfigRcPtr& config,
                         const char* interopID)
{
    // (an active colorspace first: the Input Colorspace menu lists those)
    string name = GenericOCIO::colorspaceWithInteropID(config, interopID, OCIO::COLORSPACE_ACTIVE);
    if (name.empty()) {
        name = GenericOCIO::colorspaceWithInteropID(config, interopID, OCIO::COLORSPACE_ALL);
    }
    if (!name.empty()) {
        return name;
    }
    // A config without Color Interop IDs (OCIO 2.5 added them): OCIO compares the processors of its colorspaces with
    // that of the built-in colorspace, through the interchange roles of the config, or else a colorspace that its
    // heuristics recognize (an sRGB texture or a linear colorspace); it throws if it finds none (OpenColorIO v2.5.0
    // src/OpenColorIO/ConfigUtils.cpp:614-729 IdentifyInterchangeSpace(), :743-839 IdentifyBuiltinColorSpace()).
    // It runs on a copy of the config: it turns off the processor cache of the configs while it runs
    // (SuspendCacheGuard, ConfigUtils.cpp:792, ConfigUtils.h:88-97), which would race with the renders that use the
    // config. For the same reason, the built-in config is created by each call, not shared (each call is cached by
    // equivalentColorspace()). The processors are those of the default context of the config, not of the OCIO
    // Context params of the instance.
    try {
        const OCIO::ConstConfigRcPtr builtin = OCIO::Config::CreateFromFile("ocio://default");
        const string builtinName = GenericOCIO::colorspaceWithInteropID(builtin, interopID);
        if (!builtinName.empty()) {
            const OCIO::ConstConfigRcPtr copy = config->createEditableCopy();
            const char* identified = OCIO::Config::IdentifyBuiltinColorSpace(copy, builtin, builtinName.c_str());
            if (identified) {
                name = identified;
            }
        }
    } catch (const OCIO::Exception&) {
        // no equivalent
    }

    return name;
}
#endif

string
GenericOCIO::equivalentColorspace(const char* interopID) const
{
#ifdef OFX_IO_USING_OCIO
    const OCIO::ConstConfigRcPtr config = getConfig(); // (may be called on a render thread)
    if (!config || !interopID || !*interopID) {
        return string();
    }
    {
        // (the replaced config is released after the lock, by oldConfig, as in OCIOProcessorCache::get(): its
        // destructor, when this held its last reference, is unknown code, CP.22)
        OCIO::ConstConfigRcPtr oldConfig;
        std::lock_guard<std::mutex> lock(_equivalentMutex);
        if (_equivalentConfig != config) {
            oldConfig = std::move(_equivalentConfig);
            _equivalentConfig = config;
            _equivalents.clear();
        }
        for (const auto& e : _equivalents) {
            if (e.first == interopID) {
                return e.second;
            }
        }
    }
    const string name = findEquivalentColorspace(config, interopID);
    std::lock_guard<std::mutex> lock(_equivalentMutex);
    // (unless the config was replaced, or another thread added it meanwhile)
    if ((_equivalentConfig == config)
        && std::none_of(_equivalents.begin(), _equivalents.end(), [interopID](const std::pair<string, string>& e) { return e.first == interopID; })) {
        _equivalents.emplace_back(interopID, name);
    }

    return name;
#else
    (void)interopID;

    return string();
#endif
}

#ifdef OFX_IO_USING_OCIO

void
GenericOCIO::processingColorspaces(const OCIO::ConstConfigRcPtr& config,
                                   double time,
                                   string& inputSpace,
                                   string& outputSpace) const
{
    getInputColorspaceAtTime(time, inputSpace);
    if (_outputForcedToACES2065_1 && _outputForcedToACES2065_1(time)) {
        outputSpace = aces2065_1Colorspace(config);
        if (outputSpace.empty()) {
            persistentErrorAndThrow(*_parent, "The output must be ACES2065-1, but the OCIO config has none: no colorspace has the Color Interop ID lin_ap0_scene, and there is no aces_interchange role");
        }
    } else {
        getOutputColorspaceAtTime(time, outputSpace);
    }
    if (_inverse && _inverse->getValueAtTime(time)) {
        std::swap(inputSpace, outputSpace);
    }
}
#endif

#ifdef OFX_IO_USING_OCIO
string
GenericOCIO::colorspaceNameInConfig(const OCIO::ConstConfigRcPtr& config,
                                    const char* name)
{
    if (!name) {
        return string();
    }
    if (!config || !*name) {
        return name;
    }
    // name if the config has it (a colorspace, an alias or a role), else the pick for a usual name (the exact name
    // first, unlike newColorspaceName(), see GenericOCIO.h); then the name that a menu edit and a new node's default
    // save for that colorspace (newColorspaceName()): its own name, not an alias (e.g. sRGB, an alias of sRGB D65 in
    // natron/config.ocio of OpenColorIO-Configs Natron-v2.6_r2), or the role's name for a role's colorspace
    // (canonicalizeColorSpace(), e.g. color_picking for sRGB in nuke-default, whose writers' metadata
    // colorspaceNamesToMatch() gives). A named transform, or a name that resolves to nothing, stays.
    OCIO::ConstColorSpaceRcPtr cs = config->getColorSpace(name);
    if (!cs) {
        cs = config->getColorSpace(colorSpaceName(config, name));
    }

    return cs ? canonicalizeColorSpace(config, cs->getName()) : string(name);
}
#endif

#ifdef OFX_IO_USING_OCIO
std::vector<string>
GenericOCIO::colorspaceNamesToMatch(const OCIO::ConstConfigRcPtr& config,
                                    const string& name)
{
    std::vector<string> names;
    // (getColorSpace() resolves a role and an alias to its colorspace; aliases: OpenColorIO 2.1 and later)
    if (const OCIO::ConstColorSpaceRcPtr cs = (config && !name.empty()) ? config->getColorSpace(name.c_str()) : OCIO::ConstColorSpaceRcPtr()) {
        names.emplace_back(cs->getName());
        for (std::size_t i = 0; i < cs->getNumAliases(); ++i) {
            names.emplace_back(cs->getAlias(i));
        }
    }
    if (std::find(names.begin(), names.end(), name) == names.end()) {
        names.push_back(name);
    }

    return names;
}
#endif

std::vector<string>
GenericOCIO::colorspaceNamesToMatch(const string& name) const
{
#ifdef OFX_IO_USING_OCIO
    return colorspaceNamesToMatch(getConfig(), name); // (getConfig(): may be called on a render thread)
#else
    return { name };
#endif
}

string
GenericOCIO::colorspaceNameInConfig(const char* name) const
{
#ifdef OFX_IO_USING_OCIO
    return colorspaceNameInConfig(getConfig(), name); // (getConfig(): may be called on a render thread)
#else
    return name ? string(name) : string();
#endif
}

void
GenericOCIO::getProcessingColorspacesAtTime(double time,
                                            string& inputSpace,
                                            string& outputSpace) const
{
#ifdef OFX_IO_USING_OCIO
    processingColorspaces(getConfig(), time, inputSpace, outputSpace);
#else
    // without OpenColorIO, there are no colorspaces (getInputColorspaceAtTime() is not defined)
    (void)time;
    inputSpace.clear();
    outputSpace.clear();
#endif
}

// Swap the input and output colorspaces at the given time: the string params, which are rendered and saved, get the
// colorspaces of the other side, in one undoable edit block, and the menus then show them. A side whose string param
// has an expression (see hasExpressionKeys()) is not set (its value is that of the expression): it only gives the
// other side its value at that time.
void
GenericOCIO::swapColorspaces(double time)
{
#ifdef OFX_IO_USING_OCIO
    if (!_inputSpace || !_outputSpace) {
        return;
    }
    // set first, so that it is still set when the edit block ends (a host may report the changes then)
    InstanceChanged instanceChanged(this);
    SettingColorspaces setting(this);
    // read both sides before changing any
    string input;
    string output;
    _inputSpace->getValueAtTime(time, input);
    _outputSpace->getValueAtTime(time, output);
#ifdef OFX_OCIO_CHOICE
    const bool inputExpression = strHasExpression(_sides[0]);
    const bool outputExpression = strHasExpression(_sides[1]);
#else
    const bool inputExpression = hasExpressionKeys(_inputSpace);
    const bool outputExpression = hasExpressionKeys(_outputSpace);
#endif
    if (input != output) {
        // one undoable change (hosts may also skip rendering the intermediate state, where both colorspaces are
        // equal, but OFX edit blocks are only defined for undo). The block is closed even if a setValue() throws,
        // and hosts without edit blocks get no block.
        ParamSet::EditBlock editBlock(*_parent, "Swap Colorspaces", ParamSet::EditBlock::eBeginNow, ParamSet::EditBlock::eHostErrorsIgnore);
        if (!inputExpression) {
            _inputSpace->setValue(output);
        }
        if (!outputExpression) {
            _outputSpace->setValue(input);
        }
    }
    // update the choice menus
    refreshInputAndOutputState(time);
#else
    unused(time);
#endif
}

void
GenericOCIO::describeInContextInverseAndSwap(ImageEffectDescriptor& desc,
                                             ContextEnum /*context*/,
                                             PageParamDescriptor* page)
{
#ifdef OFX_IO_USING_OCIO
    {
        BooleanParamDescriptor* param = desc.defineBooleanParam(kOCIOParamInverse);
        param->setLabel(kOCIOParamInverseLabel);
        param->setHint(kOCIOParamInverseHint);
        param->setDefault(false);
        param->setLayoutHint(eLayoutHintNoNewLine, 1);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        PushButtonParamDescriptor* param = desc.definePushButtonParam(kOCIOParamSwapColorspaces);
        param->setLabel(kOCIOParamSwapColorspacesLabel);
        param->setHint(kOCIOParamSwapColorspacesHint);
        if (page) {
            page->addChild(*param);
        }
    }
#else
    (void)desc;
    (void)page;
#endif
}

// (the purge caches action is called on the main thread: it is not one of the render thread actions, OFX
// ofxThreadSafety.rst)
void
GenericOCIO::purgeCaches()
{
#ifdef OFX_IO_USING_OCIO
    OCIO::ClearAllCaches(); // OCIO's file caches: the LUT files are read again
    // ClearAllCaches() "does not apply to instance-specific caches such as the Processor cache in a Config instance"
    // (OpenColorIO 2.6 OpenColorIO.h:130-136), whose key is the transform, not the contents of its files, and the
    // shared config is const: swap in an editable copy, whose processor cache starts empty (Config.cpp:472,
    // Config::Impl::operator=), as OCIOFileTransform's Reload does (#361). Its address also changes the key of
    // _procCache, and of the processor caches of the plug-ins that use getConfig() (OCIOConfigContextKey). Renders keep
    // the copy of the old config that they took.
    // Limitations: the copy keeps the context of the config, with its cache of resolved file paths (Context.cpp:59-76,
    // Context::Impl::operator=), so a LUT file moved to another directory of the search path is still read from its
    // old path (unless a context variable is set: getLocalContext() then makes a new context); and the .ocio file
    // itself is not read again.
    const OCIO::ConstConfigRcPtr config = getConfig();
    if (!config) {
        return;
    }
    // (not if another config was loaded meanwhile)
    _config.replaceIf(config, config->createEditableCopy());
#endif
}

#ifdef OFX_IO_USING_OCIO
// the hint of a colorspace param (base): with named transforms, how ColorSpaceTransform applies them (OpenColorIO
// 2.5.1 src/OpenColorIO/transforms/ColorSpaceTransform.cpp:203-206)
static string
colorspaceHint(const char* base,
               OCIOColorspaceMenu menu)
{
    string hint = base;
    if (menu == OCIOColorspaceMenu::withNamedTransforms) {
        hint += " A named transform (listed after the colorspaces) is applied forward as the input and inverted as the "
                "output. When only one side is a named transform, the colorspace on the other side is ignored.";
    }

    return hint;
}
#endif

#ifdef OFX_IO_USING_OCIO
// the secret param, not saved, whose declared default records the new colorspace of a reader or a writer
// (OCIONewColorspace)
static void
defineNewColorspaceParam(ImageEffectDescriptor& desc,
                         PageParamDescriptor* page,
                         const char* name,
                         const char* newColorspace)
{
    StringParamDescriptor* param = desc.defineStringParam(name);
    param->setDefault(newColorspace);
    param->setIsSecretAndDisabled(true); // always secret
    param->setIsPersistent(false);
    param->setEvaluateOnChange(false);
    param->setAnimates(false);
    if (page) {
        page->addChild(*param);
    }
}
#endif

#ifdef OFX_IO_USING_OCIO
// The config of $OCIO, which gives the default of the OCIO Config File param (describeInContextConfigFile()) and the
// colorspace menus of describeInContextInput(), describeInContextOutput() and describeInContextWorkingSpace() their
// entries (NULL if $OCIO is not set or doesn't load), and its file name ("" if $OCIO is not set or empty)
struct EnvConfig {
    string file;
    OCIO::ConstConfigRcPtr config;
};

static EnvConfig
envConfig()
{
    EnvConfig env;
    env.file = currentConfigFileName();
    AutoSetAndRestoreThreadLocale locale;
    if ( !env.file.empty() ) {
        try {
            env.config = OCIO::Config::CreateFromFile( env.file.c_str() );
        } catch (OCIO::Exception& e) {
        }
    }

    return env;
}

// The colorspace params of one side: the string param strName, which is rendered and saved, then (OFX_OCIO_CHOICE) its
// menu choiceName, with the entries of config (see Side in GenericOCIO.h); and, for a reader or a writer
// (newColorspace.inParam), the secret param newName, which records its new colorspace
static void
describeColorspaceParams(ImageEffectDescriptor& desc,
                         PageParamDescriptor* page,
                         const OCIO::ConstConfigRcPtr& config,
                         const char* strName,
                         const char* choiceName,
                         const char* newName,
                         OCIONewColorspace newColorspace,
                         const char* label,
                         const string& hint,
                         OCIOColorspaceMenu menu)
{
    assert(!newColorspace.inParam || !newColorspace.fallback); // (the param records only the name)
    AutoSetAndRestoreThreadLocale locale; // (the menu is built from config)
    {
        StringParamDescriptor* param = desc.defineStringParam(strName);
        param->setLabelAndHint(label, hint);
        param->setAnimates(false); // (#544, see removeSavedKeys())
        // (no default: the instance fills it, OCIONewColorspace; without a config, the constructor disables it)
        if (page) {
            page->addChild(*param);
        }
    }
    if (newColorspace.name && newColorspace.inParam) {
        defineNewColorspaceParam(desc, page, newName, newColorspace.name);
    }

#ifdef OFX_OCIO_CHOICE
    {
        ChoiceParamDescriptor* param = desc.defineChoiceParam(choiceName);
        param->setLabelAndHint(label, hint);
        param->setCascading(getImageEffectHostDescription()->supportsCascadingChoices);
        if (config) {
            const string menuDefaultName = newColorspace.name ? menuDefault(config, newColorspace.name, newColorspace.fallback) : string();
            buildChoiceMenu(OCIOMenuEntries { config, menu }, param, getImageEffectHostDescription()->supportsCascadingChoices, menuDefaultName);
        } else {
            // param->setEnabled(false); // done in the plugin constructor
            // param->setIsSecret(true); // done in the plugin constructor
        }
        param->setAnimates(false);
        param->setEvaluateOnChange(false); // evaluate only when the StringParam is changed
        param->setIsPersistent(false); // don't save/serialize
        if (page) {
            page->addChild(*param);
        }
    }
#else
    (void)choiceName;
    (void)config;
    (void)menu;
#endif
}
#endif // OFX_IO_USING_OCIO

#ifdef OFX_IO_USING_OCIO
OCIO::ConstConfigRcPtr
GenericOCIO::describeInContextConfigFile(ImageEffectDescriptor& desc,
                                         PageParamDescriptor* page)
{
    const EnvConfig env = envConfig();
    StringParamDescriptor* param = desc.defineStringParam(kOCIOParamConfigFile);
    param->setLabelAndHint(kOCIOParamConfigFileLabel);
    param->setStringType(eStringTypeFilePath);
    param->setFilePathExists(true);
    param->setAnimates(false);
    desc.addClipPreferencesSlaveParam(*param);
    // the OCIO config can only be set in a portable fashion using the environment variable (OFX has no project
    // config): its default is $OCIO. Nuke, for example, doesn't support changing the entries in a ChoiceParam outside
    // of describeInContext.
    if ( env.file.empty() ) {
        param->setDefault("WARNING: Open an OCIO config file, or set the OCIO environment variable");
    } else if (env.config) {
        param->setDefault(env.file);
    } else {
        param->setDefault(string("ERROR: Invalid OCIO configuration '") + env.file + '\'');
    }
    if (page) {
        page->addChild(*param);
    }

    return env.config;
}
#endif // OFX_IO_USING_OCIO

void
GenericOCIO::describeInContextInput(ImageEffectDescriptor& desc,
                                    ContextEnum /*context*/,
                                    PageParamDescriptor* page,
                                    OCIONewColorspace newColorspace,
                                    const char* inputSpaceLabel,
                                    OCIOColorspaceMenu menu)
{
#ifdef OFX_IO_USING_OCIO
    gHostIsNatron = (getImageEffectHostDescription()->isNatron);

    const OCIO::ConstConfigRcPtr config = describeInContextConfigFile(desc, page);

    ///////////Input Color-space
    describeColorspaceParams(desc, page, config, kOCIOParamInputSpace, kOCIOParamInputSpaceChoice, kOCIOParamInputSpaceNew,
                             newColorspace, inputSpaceLabel, colorspaceHint(kOCIOParamInputSpaceHint, menu), menu);
#else
    (void)menu;
#endif // ifdef OFX_IO_USING_OCIO
} // GenericOCIO::describeInContextInput

void
GenericOCIO::describeInContextOutput(ImageEffectDescriptor& desc,
                                     ContextEnum /*context*/,
                                     PageParamDescriptor* page,
                                     OCIONewColorspace newColorspace,
                                     const char* outputSpaceLabel,
                                     OCIOColorspaceMenu menu)
{
#ifdef OFX_IO_USING_OCIO
    gHostIsNatron = (getImageEffectHostDescription()->isNatron);

    ///////////Output Color-space
    describeColorspaceParams(desc, page, envConfig().config, kOCIOParamOutputSpace, kOCIOParamOutputSpaceChoice, kOCIOParamOutputSpaceNew,
                             newColorspace, outputSpaceLabel, colorspaceHint(kOCIOParamOutputSpaceHint, menu), menu);
#else
    (void)menu;
#endif // ifdef OFX_IO_USING_OCIO
} // GenericOCIO::describeInContextOutput

void
GenericOCIO::describeInContextWorkingSpace(ImageEffectDescriptor& desc,
                                           ContextEnum /*context*/,
                                           PageParamDescriptor* page,
                                           const char* label,
                                           const char* hint)
{
#ifdef OFX_IO_USING_OCIO
    gHostIsNatron = (getImageEffectHostDescription()->isNatron);

    describeColorspaceParams(desc, page, envConfig().config, kOCIOParamInputSpace, kOCIOParamInputSpaceChoice, kOCIOParamInputSpaceNew,
                             ocioWorkingSpaceNew(), label, hint, OCIOColorspaceMenu::colorspaces);
#else
    (void)desc;
    (void)page;
    (void)label;
    (void)hint;
#endif
} // GenericOCIO::describeInContextWorkingSpace

void
GenericOCIO::describeInContextContext(ImageEffectDescriptor& desc,
                                      ContextEnum /*context*/,
                                      PageParamDescriptor* page)
{
#ifdef OFX_IO_USING_OCIO
    // (the context variables don't animate, like the colorspaces, #544)
    GroupParamDescriptor* group = desc.defineGroupParam(kOCIOParamContext);
    group->setLabelAndHint(kOCIOParamContextLabel, kOCIOParamContextHint);
    group->setOpen(false);

    {
        StringParamDescriptor* param = desc.defineStringParam(kOCIOParamContextKey1);
        param->setHint(kOCIOParamContextHint);
        param->setAnimates(false);
        param->setParent(*group);
        param->setLayoutHint(eLayoutHintNoNewLine, 1);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        StringParamDescriptor* param = desc.defineStringParam(kOCIOParamContextValue1);
        param->setHint(kOCIOParamContextHint);
        param->setAnimates(false);
        param->setParent(*group);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        StringParamDescriptor* param = desc.defineStringParam(kOCIOParamContextKey2);
        param->setHint(kOCIOParamContextHint);
        param->setAnimates(false);
        param->setParent(*group);
        param->setLayoutHint(eLayoutHintNoNewLine, 1);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        StringParamDescriptor* param = desc.defineStringParam(kOCIOParamContextValue2);
        param->setHint(kOCIOParamContextHint);
        param->setAnimates(false);
        param->setParent(*group);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        StringParamDescriptor* param = desc.defineStringParam(kOCIOParamContextKey3);
        param->setHint(kOCIOParamContextHint);
        param->setAnimates(false);
        param->setParent(*group);
        param->setLayoutHint(eLayoutHintNoNewLine, 1);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        StringParamDescriptor* param = desc.defineStringParam(kOCIOParamContextValue3);
        param->setHint(kOCIOParamContextHint);
        param->setAnimates(false);
        param->setParent(*group);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        StringParamDescriptor* param = desc.defineStringParam(kOCIOParamContextKey4);
        param->setHint(kOCIOParamContextHint);
        param->setAnimates(false);
        param->setParent(*group);
        param->setLayoutHint(eLayoutHintNoNewLine, 1);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        StringParamDescriptor* param = desc.defineStringParam(kOCIOParamContextValue4);
        param->setHint(kOCIOParamContextHint);
        param->setAnimates(false);
        param->setParent(*group);
        if (page) {
            page->addChild(*param);
        }
    }
    if (page) {
        page->addChild(*group);
    }
#endif // ifdef OFX_IO_USING_OCIO
} // GenericOCIO::describeInContextContext

// Helper class to set the C locale when doing OCIO calls.
// See https://github.com/AcademySoftwareFoundation/OpenColorIO/issues/297#issuecomment-505636123
AutoSetAndRestoreThreadLocale::AutoSetAndRestoreThreadLocale()
{
#if defined(_WIN32) || defined(__WIN32__) || defined(WIN32)
    // set locale will only change locale on the current thread
    previousThreadConfig = _configthreadlocale(_ENABLE_PER_THREAD_LOCALE);

    // get and store current locale
    ssaLocale.assign(setlocale(LC_ALL, NULL));

    // set to "C" locale
    setlocale(LC_ALL, "C");
#else
    // set to C locale, saving the old one (returned from useLocale)
    currentLocale = newlocale(LC_ALL_MASK, "C", NULL);
    oldLocale = uselocale(currentLocale);
#endif
}

AutoSetAndRestoreThreadLocale::~AutoSetAndRestoreThreadLocale()
{
#if defined(_WIN32) || defined(__WIN32__) || defined(WIN32)
    // thread specific
    setlocale(LC_ALL, ssaLocale.c_str());

    // set back to global settings]
    _configthreadlocale(previousThreadConfig);
#else
    // restore the previous locale and freeing the created locale
    uselocale(oldLocale);
    freelocale(currentLocale);
#endif
}

NAMESPACE_OFX_IO_EXIT
NAMESPACE_OFX_EXIT
