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

#ifndef IO_GenericOCIO_h
#define IO_GenericOCIO_h

#if defined(_WIN32) || defined(__WIN32__) || defined(WIN32)
#include <windows.h>
#endif // defined(_WIN32) || defined(__WIN32__) || defined(WIN32)
#include <locale.h>
#ifdef __APPLE__
#include <xlocale.h>
#endif

#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <tuple>
#include <type_traits>
#include <vector>

#include "ofxsImageEffect.h"
#include "ofxsMultiThread.h"
#include "ofxsPixelProcessor.h"

// define OFX_OCIO_CHOICE to enable the colorspace choice popup menu
#define OFX_OCIO_CHOICE

#ifdef OFX_IO_USING_OCIO
#include <OpenColorIO/OpenColorIO.h>

#if OCIO_VERSION_HEX < 0x02050000
#error "The OpenColorIO plug-ins and readers/writers require OpenColorIO 2.5 or later"
#endif

namespace OCIO_NAMESPACE {
class OpenGLBuilder;
typedef OCIO_SHARED_PTR<OpenGLBuilder> OpenGLBuilderRcPtr;
}
#endif

#include "IOMutex.h"
#include "IOUtility.h"
#ifdef OFX_IO_USING_OCIO
#include "OCIOProcessorCache.h"
#endif

NAMESPACE_OFX_ENTER
NAMESPACE_OFX_IO_ENTER

// The scoped enums used as bitmasks (GenericOCIO's FixColorspace) opt in to operator| and has() with
// template <> struct IsFlagEnum<E> : std::true_type {};
template <class E>
struct IsFlagEnum : std::false_type {};

template <class E, class = std::enable_if_t<IsFlagEnum<E>::value>>
constexpr E
operator|(E a,
          E b)
{
    using U = std::underlying_type_t<E>;

    return E(U(a) | U(b));
}

// true if set contains the flag f
template <class E, class = std::enable_if_t<IsFlagEnum<E>::value>>
constexpr bool
has(E set,
    E f)
{
    using U = std::underlying_type_t<E>;

    return (U(set) & U(f)) != 0;
}

#ifdef OFX_IO_USING_OCIO
#define kOCIOParamConfigFile "ocioConfigFile"
#define kOCIOParamConfigFileLabel "OCIO Config File", "OpenColorIO configuration file"
#define kOCIOParamInputSpace "ocioInputSpace"
#define kOCIOParamInputSpaceLabel "Input Colorspace"
#define kOCIOParamInputSpaceHint "Input data is taken to be in this colorspace."
#define kOCIOParamOutputSpace "ocioOutputSpace"
#define kOCIOParamOutputSpaceLabel "Output Colorspace"
#define kOCIOParamOutputSpaceHint "Output data is taken to be in this colorspace."
// The colorspace that a new instance of a reader or a writer gives the colorspace param (the declared default of
// these secret params, which are not saved, see OCIONewColorspace)
#define kOCIOParamInputSpaceNew "ocioInputSpaceNew"
#define kOCIOParamOutputSpaceNew "ocioOutputSpaceNew"
#ifdef OFX_OCIO_CHOICE
#define kOCIOParamInputSpaceChoice "ocioInputSpaceIndex"
#define kOCIOParamOutputSpaceChoice "ocioOutputSpaceIndex"
#endif
#define kOCIOHelpButton "ocioHelp"
#define kOCIOHelpLooksButton "ocioHelpLooks"
#define kOCIOHelpDisplaysButton "ocioHelpDisplays"
#define kOCIOHelpButtonLabel "OCIO config help..."
#define kOCIOHelpButtonHint "Help about the OpenColorIO configuration."
#else
#define kOCIOParamInputSpaceLabel ""
#define kOCIOParamOutputSpaceLabel ""
#endif

#define kOCIOParamInverse "ocioInverse"
#define kOCIOParamInverseLabel "Inverse"
#define kOCIOParamInverseHint "Invert the transform: convert from the output colorspace to the input colorspace."
#define kOCIOParamSwapColorspaces "ocioSwapColorspaces"
#define kOCIOParamSwapColorspacesLabel "Swap Colorspaces"
#define kOCIOParamSwapColorspacesHint "Swap the input and output colorspaces."

#define kOCIOParamContext "Context"
#define kOCIOParamContextLabel "OCIO Context"
#define kOCIOParamContextHint                                                                                             \
    "OCIO Contexts allow you to apply specific LUTs or grades to different shots.\n"                                      \
    "Here you can specify the context name (key) and its corresponding value.\n"                                          \
    "Full details of how to set up contexts and add them to your config can be found in the OpenColorIO documentation:\n" \
    "http://opencolorio.org/userguide/contexts.html"

#define kOCIOParamContextKey1 "key1"
#define kOCIOParamContextValue1 "value1"
#define kOCIOParamContextKey2 "key2"
#define kOCIOParamContextValue2 "value2"
#define kOCIOParamContextKey3 "key3"
#define kOCIOParamContextValue3 "value3"
#define kOCIOParamContextKey4 "key4"
#define kOCIOParamContextValue4 "value4"

// What the render of an OCIO plug-in does after the processor (OCIOPluginBase::overlayAtTime()): nothing, or OCIODisplay's
// Matte overlay channel view, which tints the processed image red where its alpha is (half the alpha's weight):
//   h = a / 2,  r' = r * (1 - h) + h,  g' = g * (1 - h),  b' = b * (1 - h),  a' = a
// the same values, for finite inputs, as the "Channel overlay mode" of the OCIODisplay node of OpenColorIO 1.1.1's Nuke
// plug-ins (BSD-3-Clause, the origin of the reference host's node), r' = r + (1 - r) * h, g' = g - g * h, b' = b - b * h,
// src/nuke/OCIODisplay/OCIODisplay.cpp:442-451
// (https://github.com/AcademySoftwareFoundation/OpenColorIO/blob/v1.1.1/src/nuke/OCIODisplay/OCIODisplay.cpp#L442-L451),
// whose form turns an infinite colour into NaN; this lerp form keeps it infinite. In float, on the CPU (OCIOPluginBase)
// and in the OpenGL render's shader (GenericOCIO::applyGL()). With (Un)premult checked (CPU only: the OpenGL render
// refuses it), the overlay is applied to the unpremultiplied colours, which are then premultiplied: the tint is
// composited on the colour of the pixel, and the output is a * (r_u * (1 - h) + h) for the unpremultiplied red r_u.
enum class OCIOOverlayEnum {
    eOverlayNone,
    eOverlayMatte,
};

#if defined(OFX_IO_USING_OCIO)
class OCIOOpenGLContextData {
public:
    std::string processorCacheID;
    OCIOOverlayEnum overlay = OCIOOverlayEnum::eOverlayNone; //< the overlay of the shader of glBuilder
    OCIO_NAMESPACE::OpenGLBuilderRcPtr glBuilder;

public:
    OCIOOpenGLContextData();

    ~OCIOOpenGLContextData();
};
#endif

// The entries of the colorspace menus of a GenericOCIO (its constructor and its describeInContextInput() and
// describeInContextOutput() must get the same one): the active colorspaces of the config, and with
// withNamedTransforms, then its active named transforms (#354). Only for an effect that processes the input and output
// colorspaces with a ColorSpaceTransform (getOrCreateProcessor()), which applies a named transform forward as the
// source and inverted as the destination: OCIO's DisplayViewTransform and LookTransform need colorspaces.
enum class OCIOColorspaceMenu {
    colorspaces,
    withNamedTransforms,
};

// The colorspace that a GenericOCIO gives an empty colorspace param (#720, #783). The colorspace params have no
// declared default, so that their name, which depends on the config, is always saved (a host saves a param only if it
// differs from its default): a new instance, a param reset to its (empty) default, and a param still empty when a
// config loads get this colorspace, resolved in the instance's config (as a reader's or writer's declared default was
// in the config of $OCIO, so that a project that didn't save it loads as before). The OCIO plug-ins give it to the
// GenericOCIO constructor and to describeInContextInput() and describeInContextOutput(); the readers and writers give
// it only to these, with inParam, since their GenericOCIO is built by GenericReaderPlugin and GenericWriterPlugin.
struct OCIONewColorspace {
    // a role, a colorspace or a usual name (e.g. rec709); NULL: none. The usual names are mapped first, then the exact
    // name (newColorspaceName() in GenericOCIO.cpp): "Linear" or "linear" always gives the role scene_linear, and
    // "KodakLog" the config's Cineon curve (else the role compositing_log), as the declared defaults of the released
    // versions resolved them, so that their projects load as before (a project doesn't save a param at its default).
    // colorspaceNameInConfig(), for a file's metadata, tries the exact name first.
    const char* name = nullptr;
    bool fallback = false; //< if the config has no name: its default role, else its first colorspace; else name, kept
    // describeInContextInput() and describeInContextOutput() record name (without fallback) in a secret param that is
    // not saved (kOCIOParamInputSpaceNew, kOCIOParamOutputSpaceNew), which the GenericOCIO constructor reads
    bool inParam = false;
};

#ifdef OFX_IO_USING_OCIO
// The colorspace of a new instance's working space, the role scene_linear: describeInContextWorkingSpace() gives it to
// the menu's default, and OCIOCDLTransform and OCIOFileTransform to their GenericOCIO, which must agree. (A function,
// not a constexpr constant: OCIO::ROLE_SCENE_LINEAR is an extern const char*, not a constant expression.)
inline OCIONewColorspace
ocioWorkingSpaceNew()
{
    return OCIONewColorspace { OCIO_NAMESPACE::ROLE_SCENE_LINEAR };
}
#endif

#if defined(OFX_IO_USING_OCIO) && defined(OFX_OCIO_CHOICE)
struct OCIOMenuEntries; // (GenericOCIO.cpp)
#endif

// The OCIO params of an effect (its colorspaces, its context variables) and their config: that of its OCIO Config File
// param (describeInContextInput()), or, for an effect without it (describeInContextWorkingSpace()), the current config
// (OCIO::GetCurrentConfig(), from $OCIO), loaded once.
class GenericOCIO {
    friend class OCIOProcessor;

public:
    explicit GenericOCIO(OFX::ImageEffect* parent, OCIOColorspaceMenu menu = OCIOColorspaceMenu::colorspaces,
                         OCIONewColorspace newColorspace = {});
    bool isIdentity(double time) const;

#if defined(OFX_IO_USING_OCIO) && defined(OFX_SUPPORTS_OPENGLRENDER)
    // Draws srcImg through processor, then overlay. keepAlpha: the shader gives OCIO an alpha of 1, and the output alpha
    // is the source's (as OCIOProcessor::setKeepAlpha() on the CPU); else OCIO processes the RGBA pixels.
    static void applyGL(const OFX::Texture* srcImg,
                        const OCIO_NAMESPACE::ConstProcessorRcPtr& processor,
                        OCIOOpenGLContextData* contextData,
                        bool keepAlpha,
                        OCIOOverlayEnum overlay = OCIOOverlayEnum::eOverlayNone);
#endif

    void apply(double time, const OfxRectI& renderWindow, const OfxPointD& renderScale, float* pixelData, const OfxRectI& bounds, OFX::PixelComponentEnum pixelComponents, int pixelComponentCount, int rowBytes);
#ifdef OFX_IO_USING_OCIO
    // Applies processor to the render window of the float RGBA or RGB image pixelData, in place, on the threads of
    // effect (OCIOProcessor; keepAlpha: see OCIOProcessor::setKeepAlpha()): the processing of apply() and of the OCIO
    // plug-ins (OCIOPluginBase).
    static void applyProcessor(OFX::ImageEffect& effect, const OCIO_NAMESPACE::ConstProcessorRcPtr& processor, bool keepAlpha,
                               const OfxRectI& renderWindow, const OfxPointD& renderScale, float* pixelData, const OfxRectI& bounds,
                               OFX::PixelComponentEnum pixelComponents, int pixelComponentCount, int rowBytes);
#endif
    void changedParam(const OFX::InstanceChangedArgs& args, const std::string& paramName);
    void purgeCaches();
    // the colorspace that an empty input colorspace param gets in the instance's config (OCIONewColorspace), or ""
    // (any thread)
    void getNewInputColorspace(std::string& v) const;
    void getInputColorspace(std::string& v) const;
    void getInputColorspaceAtTime(double time, std::string& v) const;
    // the effect has the input colorspace param (getInputColorspace*() assert it); false without OpenColorIO, which has
    // no colorspace params
#ifdef OFX_IO_USING_OCIO
    bool hasInputColorspace() const { return _inputSpace != NULL; }
#else
    bool hasInputColorspace() const { return false; }
#endif
    void getOutputColorspace(std::string& v) const;
    void getOutputColorspaceAtTime(double time, std::string& v) const;
    bool hasColorspace(const char* name) const;
    void setInputColorspace(const char* name);
    void setOutputColorspace(const char* name);
    // the colorspaces actually used for processing (input and output are swapped if the optional Inverse param is checked)
    void getProcessingColorspacesAtTime(double time, std::string& inputSpace, std::string& outputSpace) const;
    // While isForced(time) is true, the processing converts to ACES2065-1 (aces2065_1Colorspace()) instead of the
    // Output Colorspace param, which is then disabled, and fails if the config has no ACES2065-1 (WriteOIIO's ACES
    // Compliant, #619). isForced is called on the main thread and on render threads. After a change of its result,
    // call refreshInputAndOutputState() on the main thread.
    void setOutputForcedToACES2065_1(std::function<bool(double time)> isForced) { _outputForcedToACES2065_1 = std::move(isForced); }
#ifdef OFX_IO_USING_OCIO
    // The colorspace of config that is ACES2065-1 (SMPTE ST 2065-1): the one whose Color Interop ID is lin_ap0_scene,
    // else that of the aces_interchange role (OCIO::ROLE_INTERCHANGE_SCENE, which OCIO defines as ACES2065-1); an
    // empty string if there is none.
    static std::string aces2065_1Colorspace(const OCIO_NAMESPACE::ConstConfigRcPtr& config);
    // The colorspace of config whose Color Interop ID is interopID, among the colorspaces of visibility (by default
    // all, active or not: an inactive colorspace is still in the config); an empty string if there is none.
    static std::string colorspaceWithInteropID(const OCIO_NAMESPACE::ConstConfigRcPtr& config, const char* interopID,
                                               OCIO_NAMESPACE::ColorSpaceVisibility visibility = OCIO_NAMESPACE::COLORSPACE_ALL);
    // colorspaceNameInConfig(name), in config
    static std::string colorspaceNameInConfig(const OCIO_NAMESPACE::ConstConfigRcPtr& config, const char* name);
    // colorspaceNamesToMatch(name), in config
    static std::vector<std::string> colorspaceNamesToMatch(const OCIO_NAMESPACE::ConstConfigRcPtr& config, const std::string& name);
#endif
    // The colorspace of the config that is the colorspace interopID (a Color Interop ID, e.g. lin_p3d65_scene, as
    // OpenImageIO 3 names the colorspace of a file), for a config that has no colorspace, alias or role of that name:
    // the colorspace with that Color Interop ID (an active one first), else the one that OCIO identifies with the
    // colorspace of its default built-in config that has it (OCIO::Config::IdentifyBuiltinColorSpace(), which needs
    // the interchange roles or known colorspaces in the config, and compares the processors of the default context of
    // the config, not of the OCIO Context params); an empty string if there is none. The built-in config is created by
    // each lookup (IdentifyBuiltinColorSpace() changes the processor cache flags of the configs it gets, so it can't be
    // shared), and the result is cached for the current config. Thread-safe.
    std::string equivalentColorspace(const char* interopID) const;
    // The colorspace of the config (getConfig()) for a usual name, to pick a default colorspace or to map a
    // colorspace from a file's metadata: the colorspace of name if the config has it (a colorspace, an alias or a
    // role); else the config's colorspace for the usual names sRGB, Rec709, KodakLog, Linear and AdobeRGB (or in lower
    // case), from the names of the usual configs (e.g. "sRGB D65" and "Rec 709 Curve" in Natron's natron config), if
    // the config has it; else name unchanged (check it with hasColorspace()). A colorspace is returned under the name
    // that a menu edit saves: its own name (not an alias), or its role's name (scene_linear, ...). A pick is a
    // reasonable default, not always the same transform (in an ACES config, "sRGB" gives an output transform). Without
    // OpenColorIO or a config: name (a null name: an empty string). Thread-safe.
    // The exact name comes first, so that a file's metadata gets the config's own colorspace of that name. The
    // colorspace of a new instance (OCIONewColorspace::name) is looked up in the other order, the usual names first,
    // which differs for Linear and KodakLog only: in a config whose colorspace "Linear" is not scene_linear's, a file's
    // "Linear" gives that colorspace, and a new instance's "linear" the role scene_linear.
    std::string colorspaceNameInConfig(const char* name) const;
    // The names under which the writers look up a saved colorspace param value (a role, as a menu edit saves it, an
    // alias or a colorspace) in their tables of file metadata, which list colorspace names, in that order: the own
    // name of its colorspace in the config (getConfig()), e.g. compositing_log gives "Cineon Log Curve" in Natron's
    // natron config and color_picking gives "sRGB" in nuke-default; then that colorspace's aliases, e.g. Gamma2.2 for
    // "Gamma 2.2 Encoded Rec.709" in Natron's natron config, whose own name no table lists; then the value itself, if
    // it is none of these (a role's name). The value alone if the config has no such colorspace (a named transform,
    // an unknown name), without a config, or without OpenColorIO. WriteFFmpeg takes the first name that its tests
    // match; WritePNG and WriteOIIO take the first row of their table that any of the names matches. Thread-safe.
    std::vector<std::string> colorspaceNamesToMatch(const std::string& name) const;
    // swap the input and output colorspace params
    void swapColorspaces(double time);
    static void describeInContextInverseAndSwap(OFX::ImageEffectDescriptor& desc, OFX::ContextEnum context, OFX::PageParamDescriptor* page);
#ifdef OFX_IO_USING_OCIO
    // the context of config (the one returned by getConfig()) with the OCIO Context params at time
    OCIO_NAMESPACE::ConstContextRcPtr getLocalContext(const OCIO_NAMESPACE::ConstConfigRcPtr& config, double time) const;
    // The OCIO Context params of describeInContextContext(), for an effect that doesn't use a GenericOCIO
    // (OCIONamedTransform): fetchContextParams() fetches them (all NULL if the effect doesn't have them), and
    // localContext() is getLocalContext() with them: the current context of config, where each pair whose key is not
    // empty sets that variable, also to an empty value.
    static constexpr int kContextVariables = 4;
    static void fetchContextParams(OFX::ImageEffect& effect,
                                   OFX::StringParam* (&keys)[kContextVariables],
                                   OFX::StringParam* (&values)[kContextVariables]);
    static OCIO_NAMESPACE::ConstContextRcPtr localContext(const OCIO_NAMESPACE::ConstConfigRcPtr& config,
                                                          OFX::StringParam* const (&keys)[kContextVariables],
                                                          OFX::StringParam* const (&values)[kContextVariables],
                                                          double time);
    // text (e.g. a description of the config) on one line, for a menu hint or a help message: trimmed, with its tabs
    // and line breaks as spaces
    static std::string oneLine(const std::string& text);
    // The first lines of the Help button's message of the OCIO plug-ins: where the config comes from, the OpenColorIO
    // versions, and the description of config (if it has one; on one line)
    static std::string helpHeader(const OCIO_NAMESPACE::ConstConfigRcPtr& config);
    // The menu label of a colorspace or named transform name: with cascading menus, "family/name" (the top level if
    // the family is empty), where familySeparator, the config's Config::getFamilySeparator() ('/' by default, '\0' for
    // none), splits the family into submenus (#754), and any other '/', which OCIO allows in a family or a name, shows
    // as U+2215 DIVISION SLASH, so that it doesn't (#724); else the name. Only the label: the params keep the name.
    static std::string menuLabel(const std::string& family, char familySeparator, const std::string& name, bool cascading);
    // the string param has an expression or a link (Natron's two keys, see hasExpressionKeys() in GenericOCIO.cpp): its
    // value is that of the expression, and the plug-in must not set it
    static bool stringHasExpression(OFX::StringParam* str);
    // a copy of the config, taken under its lock: a render uses its copy, which the main thread can't replace (#275)
    OCIO_NAMESPACE::ConstConfigRcPtr getConfig() const
    {
        return _config.get();
    }
    // the same, and in *error, if it is null, the error of the file that didn't load (configFileError() when it was
    // loaded; it reads the current param, which may have changed since)
    OCIO_NAMESPACE::ConstConfigRcPtr getConfig(std::string* error) const;
    OCIO_NAMESPACE::ConstProcessorRcPtr getOrCreateProcessor(double time) const;

#endif
    bool configIsDefault() const;
    // the error of a config file that doesn't load ("" if it loaded); main thread
    std::string configError() const;
    // the text of that error for the current param; the renders give that of their config (getConfig(error))
    std::string configFileError() const;

    // Each of the following functions re-reads the OCIO config: Not optimal but more clear.
    // The colorspace param has no declared default: newColorspace is the colorspace of a new instance
    // (OCIONewColorspace), and in the config of $OCIO the default entry of the menu (a reset of the menu then sets it).
    static void describeInContextInput(OFX::ImageEffectDescriptor& desc, OFX::ContextEnum context, OFX::PageParamDescriptor* page, OCIONewColorspace newColorspace, const char* inputSpaceLabel = kOCIOParamInputSpaceLabel, OCIOColorspaceMenu menu = OCIOColorspaceMenu::colorspaces);
    static void describeInContextOutput(OFX::ImageEffectDescriptor& desc, OFX::ContextEnum context, OFX::PageParamDescriptor* page, OCIONewColorspace newColorspace, const char* outputSpaceLabel = kOCIOParamOutputSpaceLabel, OCIOColorspaceMenu menu = OCIOColorspaceMenu::colorspaces);
#ifdef OFX_IO_USING_OCIO
    // The OCIO Config File param (kOCIOParamConfigFile), whose default is $OCIO (a warning if $OCIO is not set, an
    // error if it doesn't load), for describeInContextInput() and the OCIO plug-ins without an input colorspace
    // (OCIOLogConvert, OCIONamedTransform); returns the config of $OCIO, which gives their menus their entries (NULL if
    // $OCIO is not set or doesn't load). The Help button (kOCIOHelpButton) is the plug-in's, where its page wants it.
    static OCIO_NAMESPACE::ConstConfigRcPtr describeInContextConfigFile(OFX::ImageEffectDescriptor& desc, OFX::PageParamDescriptor* page);
#endif
    // The working space of OCIOCDLTransform and OCIOFileTransform: the input colorspace params (kOCIOParamInputSpace and
    // its menu), with label and hint, for an effect without the OCIO Config File param of describeInContextInput(),
    // whose GenericOCIO then uses the current config (OCIO::GetCurrentConfig(), from $OCIO), and whose new instances
    // get the role scene_linear (ocioWorkingSpaceNew(), which their GenericOCIO must get too).
    static void describeInContextWorkingSpace(OFX::ImageEffectDescriptor& desc, OFX::ContextEnum context, OFX::PageParamDescriptor* page, const char* label, const char* hint);
    static void describeInContextContext(OFX::ImageEffectDescriptor& desc, OFX::ContextEnum context, OFX::PageParamDescriptor* page);

    // update the choice menus (and their state) from the string params, at time
    void refreshInputAndOutputState(double time);

#ifdef OFX_IO_USING_OCIO
    // The colorspace params, the context variables, OCIODisplay's Display and View and OCIOLookTransform's Look and
    // Look Combination don't animate (#544: e.g. OCIODisplay's View menu, built for the input colorspace at the time
    // of the last edit, would not follow an animated input colorspace). A project saved when they animated may still
    // give them keys (see GenericOCIO.cpp): from the constructor of the effect (kOfxActionCreateInstance, where a
    // plug-in may set params), give such a param (if not NULL) the value of its first key, and delete its keys (best
    // effort: a host that refuses keeps them; a param with an expression is not changed).
    static void removeSavedKeys(OFX::StringParam* p);
    static void removeSavedKeys(OFX::ChoiceParam* p);
#endif

    // While an object of this class exists, the effect is in an instance changed action: hasExpressionKeys() is then
    // cached (see Side). changedParam() and swapColorspaces() create one; an effect that calls
    // refreshInputAndOutputState(), setInputColorspace() or setOutputColorspace() from its own changedParam() should
    // create one there too.
    class InstanceChanged {
    public:
        explicit InstanceChanged(GenericOCIO* ocio)
            : _ocio(ocio)
        {
            if (_ocio->_instanceChangedDepth++ == 0) {
                // a new action: the params may have other expressions
                _ocio->resetExpressionCache();
            }
        }
        ~InstanceChanged() { --_ocio->_instanceChangedDepth; }
        InstanceChanged(const InstanceChanged&) = delete;
        InstanceChanged& operator=(const InstanceChanged&) = delete;

    private:
        GenericOCIO* _ocio;
    };

    // true while GenericOCIO sets the colorspace params: an instance changed action of one of them (Natron reports a
    // change of a param by a plug-in before the plug-in's call returns) is then not a user edit
    bool isSettingColorspaces() const
    {
#ifdef OFX_IO_USING_OCIO
        return _settingColorspaces;
#else
        return false;
#endif
    }

#ifdef OFX_IO_USING_OCIO
    // true if args is a user edit of the input (or output) colorspace param or of its menu, not a change that
    // GenericOCIO makes (see isSettingColorspaces())
    bool isUserInputColorspaceEdit(const OFX::InstanceChangedArgs& args, const std::string& paramName) const;
    bool isUserOutputColorspaceEdit(const OFX::InstanceChangedArgs& args, const std::string& paramName) const;
#endif

public:
    typedef IOMutex Mutex;
    typedef IOAutoMutex AutoMutex;

private:
    void loadConfig();
    void resetExpressionCache();
#if defined(OFX_IO_USING_OCIO) && defined(OFX_OCIO_CHOICE)
    struct Side;
    // what fixColorspaceAtTime() does (a bitmask)
    enum class FixColorspace : unsigned {
        canonicalize = 1, //< give the string param the canonical name of its colorspace
        fallback = 2, //< give it a valid colorspace if its colorspace is not in the config
        warn = 4, //< with fallback: warn about the unknown colorspace
    };
    // canonicalize the colorspace string param of a side that changed at time, or reset it to a valid colorspace
    void fixColorspaceAtTime(Side& side, double time, FixColorspace what);
    // give the empty colorspace string params the new colorspace of their side (if it has one)
    void fillEmptyColorspaces(double time);
    // the side of a colorspace param (its string param or its menu), or NULL
    Side* sideOfParam(const std::string& paramName, bool* isChoice);
    // update the state and value of the menu of a side from its string param
    void colorspaceCheck(Side& side, double time);
    // hasExpressionKeys() of the string param or the menu of a side, cached in an instance changed action
    bool strHasExpression(Side& side);
    bool choiceHasExpression(Side& side);
    // set the string param of a side from its menu, after a user edit of the menu at time
    void changedChoice(Side& side, double time);
    // the entries of the colorspace menus, from the config on the main thread (mainConfig())
    OCIOMenuEntries menuEntries() const;
#endif

#ifdef OFX_IO_USING_OCIO
    // While an object of this class exists, GenericOCIO sets the colorspace params, and changedParam() ignores the
    // instance changed actions of these params: in Natron, setting a param re-enters changedParam() before it
    // returns.
    class SettingColorspaces {
    public:
        explicit SettingColorspaces(GenericOCIO* ocio)
            : _ocio(ocio)
            , _wasSetting(ocio->_settingColorspaces)
        {
            _ocio->_settingColorspaces = true;
        }
        ~SettingColorspaces() { _ocio->_settingColorspaces = _wasSetting; }
        SettingColorspaces(const SettingColorspaces&) = delete;
        SettingColorspaces& operator=(const SettingColorspaces&) = delete;

    private:
        GenericOCIO* _ocio;
        bool _wasSetting;
    };
#endif

    OFX::ImageEffect* _parent;
    bool _created;
    int _instanceChangedDepth; //< see InstanceChanged
    std::function<bool(double time)> _outputForcedToACES2065_1; //< see setOutputForcedToACES2065_1()
#ifdef OFX_IO_USING_OCIO
    const OCIOColorspaceMenu _menu; //< the entries of the colorspace menus
    bool _settingColorspaces; //< see SettingColorspaces
    std::string _ocioConfigFileName;
    OFX::StringParam* _ocioConfigFile; //< filepath of the OCIO config file (NULL: the current config)
    OFX::StringParam* _inputSpace;
    OFX::StringParam* _outputSpace;
    OFX::BooleanParam* _inverse; //< optional: swap input and output colorspaces when processing
#ifdef OFX_OCIO_CHOICE
    bool _choiceIsOk; //< true if the choice menu contains the right entries
    std::string _choiceFileName; //< the name of the OCIO config file that was used for the choice menu
    // The colorspace params of a side (input or output): its string param, which is rendered and saved, and its menu,
    // which is not saved, shows the string param and edits it.
    struct Side {
        OFX::StringParam* str; //< NULL if the effect doesn't have this side
        OFX::ChoiceParam* choice; //< its menu
        std::optional<bool> strExpression; //< hasExpressionKeys(str), if known in this instance changed action
        std::optional<bool> choiceExpression; //< hasExpressionKeys(choice), likewise
        // the colorspace of an empty string param (OCIONewColorspace): its name ("": none) and fallback
        std::string newColorspace;
        bool newColorspaceFallback = false;
    };
    Side _sides[2]; //< input, output
#endif
    // the OCIO Context params (kOCIOParamContextKey1... and kOCIOParamContextValue1...), NULL if the effect doesn't
    // have them
    OFX::StringParam* _contextKeys[kContextVariables];
    OFX::StringParam* _contextValues[kContextVariables];

    // Thread safety: the render actions (and isIdentity) run on render threads, concurrently with each other and with
    // the main thread (OFX ofxThreadSafety.rst: "An instance must be able to handle simultaneous actions called on the
    // main and render threads"), whose instance changed action loads a new config (loadConfig()).
    // - _config has its own mutex (see OCIOSharedConfig). Only loadConfig() and purgeCaches(), on the main thread,
    //   replace it; the main thread may thus read it without the lock (mainConfig()), and never passes mainConfig() to
    //   code that may run on another thread. Other threads take a copy with getConfig(), and use only that copy in a
    //   computation (getOrCreateProcessor(), processingColorspaces()...): the config it points to is const and stays
    //   alive while they hold it, which is memory-safe. A render action may take several copies, one per call (e.g.
    //   isIdentity() and getOrCreateProcessor() in apply(), or ReadOIIO's persistent warning): while the main thread
    //   loads another config, a warning, file metadata or error of one render may then come from two configs, and the
    //   next render corrects it.
    // - _procCache has its own mutex (see OCIOProcessorCache).
    // - Neither lock is held while taking the other one, or while calling out (lock order: none).
    OCIOSharedConfig _config;
    // the config, on the main thread (see above)
    const OCIO_NAMESPACE::ConstConfigRcPtr& mainConfig() const { return _config.getOnMainThread(); }

    // everything that the processor of getOrCreateProcessor() depends on
    struct ProcKey {
        OCIOConfigContextKey configContext;
        std::string inputSpace;
        std::string outputSpace;

        friend bool operator==(const ProcKey& a, const ProcKey& b)
        {
            return std::tie(a.configContext, a.inputSpace, a.outputSpace) == std::tie(b.configContext, b.inputSpace, b.outputSpace);
        }
    };
    mutable OCIOProcessorCache<ProcKey> _procCache; // (isIdentity() and getOrCreateProcessor() are const)
    // the results of equivalentColorspace() for _equivalentConfig, under _equivalentMutex (not held while calling OCIO)
    mutable std::mutex _equivalentMutex;
    mutable OCIO_NAMESPACE::ConstConfigRcPtr _equivalentConfig;
    mutable std::vector<std::pair<std::string, std::string>> _equivalents;
    // getProcessingColorspacesAtTime(), with the copy of the config that the caller holds
    void processingColorspaces(const OCIO_NAMESPACE::ConstConfigRcPtr& config, double time, std::string& inputSpace, std::string& outputSpace) const;
    // the processor from inputSpace to outputSpace, with the context of config at time (from _procCache)
    OCIO_NAMESPACE::ConstProcessorRcPtr processorFor(const OCIO_NAMESPACE::ConstConfigRcPtr& config,
                                                     double time,
                                                     const std::string& inputSpace,
                                                     const std::string& outputSpace) const;
#endif
};

#ifdef OFX_IO_USING_OCIO
// Hold one around each call of OCIO's Processor::getOptimizedCPUProcessor(), getOptimizedGPUProcessor() and
// getOptimizedLegacyGPUProcessor(). Before OpenColorIO 2.6, they read OCIO_OPTIMIZATION_FLAGS with GetEnvVariable(),
// which returns a static std::string that every call writes (OpenColorIO 2.5.1 src/OpenColorIO/Platform.cpp:23-28,
// Processor.cpp:352): concurrent renders race on it (ThreadSanitizer, test-ocio-processor-cache-tsan). The lock
// guards only that string. OCIO takes its own locks under it and calls no plug-in code, so it can't be part of a
// lock-order cycle. It orders only the calls of this bundle (one mutex per binary): the host (e.g. Natron),
// OpenImageIO's own OCIO calls and other bundles may still race on the same string with OpenColorIO < 2.6.
// OpenColorIO 2.6 makes the string thread_local (2.6.0 Platform.cpp:25): no lock there.
class OCIOOptimizedProcessorLock {
public:
    OCIOOptimizedProcessorLock();
    OCIOOptimizedProcessorLock(const OCIOOptimizedProcessorLock&) = delete;
    OCIOOptimizedProcessorLock& operator=(const OCIOOptimizedProcessorLock&) = delete;

private:
#if OCIO_VERSION_HEX < 0x02060000
    std::lock_guard<std::mutex> _lock;
#endif
};

class OCIOProcessor
    : public OFX::PixelProcessor {
public:
    // ctor
    OCIOProcessor(OFX::ImageEffect& instance)
        : OFX::PixelProcessor(instance)
        , _proc()
        , _instance(&instance)
    {
    }

    // checks the image before the processing threads start: RGBA or RGB (#494)
    void preProcess() OVERRIDE;

    // and do some processing
    void multiThreadProcessImages(const OfxRectI& procWindow, const OfxPointD& rs) OVERRIDE;

    void setProcessor(const OCIO_NAMESPACE::ConstProcessorRcPtr& proc)
    {
        _proc = proc;
    }

    // keepAlpha: OCIO sees an alpha of 1 (an RGBA image's alpha is then restored, bit for bit; an RGB image is
    // processed as RGBA pixels whose alpha is 1), whatever the version of OpenColorIO (OCIOAlphaEnum::eAlphaKept,
    // OCIOPluginBase.h), in blocks of rows through a bounded buffer (#735). Not a 3-channel view of the pixels: OCIO's
    // CPU packing (src/OpenColorIO/ImagePacking.cpp, Generic<>::PackRGBAFromImageDesc) gives the missing alpha 0 in
    // OpenColorIO 2.5.1 (v2.5.1, line 73) and the bit depth's maximum, 1 in float, in 2.6.0 (v2.6.0, line 80).
    void setKeepAlpha(bool keepAlpha)
    {
        _keepAlpha = keepAlpha;
    }

private:
    OCIO_NAMESPACE::ConstProcessorRcPtr _proc;
    OFX::ImageEffect* _instance;
    bool _keepAlpha = false;
};
#endif

// Helper class to set the C locale when doing OCIO calls.
// See https://github.com/AcademySoftwareFoundation/OpenColorIO/issues/297#issuecomment-505636123
class AutoSetAndRestoreThreadLocale {
public:
    AutoSetAndRestoreThreadLocale();
    ~AutoSetAndRestoreThreadLocale();

private:
#if defined(_WIN32) || defined(__WIN32__) || defined(WIN32)
    std::string ssaLocale;
    int previousThreadConfig;
#else
    locale_t oldLocale;
    locale_t currentLocale;
#endif
};

#if defined(OFX_IO_USING_OCIO) && defined(OFX_OCIO_CHOICE)
template <>
struct IsFlagEnum<GenericOCIO::FixColorspace> : std::true_type {};
#endif

NAMESPACE_OFX_IO_EXIT
NAMESPACE_OFX_EXIT

#endif // ifndef IO_GenericOCIO_h
