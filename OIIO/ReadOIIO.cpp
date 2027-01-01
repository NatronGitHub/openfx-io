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
 * OFX oiioReader plugin.
 * Reads an image using the OpenImageIO library.
 */

#include <algorithm>
#include <array>
#include <cctype> // std::isdigit
#include <climits>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring> // memset
#include <fstream>
#include <iostream>
#include <map>
#include <memory> // std::unique_ptr
#include <mutex>
#include <new> // std::bad_alloc
#include <optional>
#include <set>
#include <sstream>

#include "ofxsMacros.h"

#include "OIIOGlobal.h"
// clang-format off
GCC_DIAG_OFF(unused-parameter)
#include <OpenImageIO/deepdata.h>
#include <OpenImageIO/filesystem.h> // Filesystem::IOMemReader
#include <OpenImageIO/imageio.h>
GCC_DIAG_ON(unused-parameter)
// clang-format on

#ifdef OFX_IO_USING_LIBRAW
// clang-format off
GCC_DIAG_OFF(deprecated-declarations)
// ReadOIIO uses none of LibRaw's datastreams: libraw_datastream.h is not included (it includes <winsock2.h> on MS
// Windows, and still uses std::auto_ptr if LIBRAW_USE_AUTOPTR is defined)
#define __LIBRAW_DATASTREAM_H
class LibRaw_abstract_datastream;
#include <libraw.h>
#include <libraw_version.h>
GCC_DIAG_ON(deprecated-declarations)
// clang-format on
#else
// default to a recent version
#define LIBRAW_MAJOR_VERSION 0
#define LIBRAW_MINOR_VERSION 20
#define LIBRAW_PATCH_VERSION 2
#define _LIBRAW_VERSION_MAKE(a, b, c, d) #a "." #b "." #c "-" #d
#define LIBRAW_VERSION_MAKE(a, b, c, d) _LIBRAW_VERSION_MAKE(a, b, c, d)
#define LIBRAW_VERSION_STR                                          \
    LIBRAW_VERSION_MAKE(LIBRAW_MAJOR_VERSION, LIBRAW_MINOR_VERSION, \
                        LIBRAW_PATCH_VERSION, LIBRAW_VERSION_TAIL)
#define LIBRAW_MAKE_VERSION(major, minor, patch) \
    (((major) << 16) | ((minor) << 8) | (patch))
#define LIBRAW_VERSION                                              \
    LIBRAW_MAKE_VERSION(LIBRAW_MAJOR_VERSION, LIBRAW_MINOR_VERSION, \
                        LIBRAW_PATCH_VERSION)
#endif // OFX_IO_USING_LIBRAW
// LibRaw >= 0.19 dropped the GPL2/GPL3 demosaic packs; a patched LibRaw (e.g. Natron's MacPorts port with the gpl2/gpl3
// variants) restores them and defines LIBRAW_HAS_DEMOSAIC_GPL_CAPS (in libraw_const.h): their availability is then
// detected at runtime. Without them, the menu hints of these algorithms say that AHD is used instead (WARN_DEMOSAIC).
#ifdef OFX_IO_USING_LIBRAW
#if LIBRAW_VERSION < LIBRAW_MAKE_VERSION(0, 19, 0)
#error "ReadOIIO requires LibRaw 0.19 or later"
#endif
#ifdef LIBRAW_HAS_DEMOSAIC_GPL_CAPS
#define OFX_IO_LIBRAW_RUNTIME_DEMOSAIC_CAPS
#endif
#endif

#include <ofxNatron.h>

#include "GenericOCIO.h"
#include "GenericReader.h"
#include "IOMutex.h"
#include "IOUtility.h"

#include <ofxsCoords.h>
#include <ofxsMultiPlane.h>

#define OFX_READ_OIIO_SUPPORTS_SUBIMAGES

using namespace OFX;
using namespace OFX::IO;
#ifdef OFX_IO_USING_OCIO
namespace OCIO = OCIO_NAMESPACE;
#endif
OIIO_NAMESPACE_USING

using std::make_pair;
using std::pair;
using std::string;
using std::stringstream;
using std::vector;

#ifdef READ_OIIO_COUNT_OPENS
#include <atomic>

// The number of ImageInput::open() calls of ReadOIIO on a file (openImageInput()), which tests/reader_window_test.cpp,
// built with this macro, reads to check the opens of a render (#73). (The JPEG and RAW readers of OpenImageIO may
// reopen the file themselves to seek a level, which this doesn't count.)
extern std::atomic<unsigned> gReadOIIOFileOpens;
std::atomic<unsigned> gReadOIIOFileOpens(0);
#endif

OFXS_NAMESPACE_ANONYMOUS_ENTER

#define kPluginName "ReadOIIO"
#define kPluginGrouping "Image/Readers"
#define kPluginDescription                                                              \
    "Read images using OpenImageIO.\n\n"                                                \
    "Output is always Premultiplied (alpha is associated).\n\n"                         \
    "The \"Image Premult\" parameter controls the file premultiplication state, "       \
    "and can be used to fix wrong file metadata (see the help for that parameter).\n\n" \
    "When reading an OpenEXR file with a dataWindow, it is converted to an OpenFX "     \
    "region of definition by flipping the y axis (y axis goes down in OpenEXR, "        \
    "up in OpenFX), and adding 1 pixel in every direction if the \"Edge Pixels\" "      \
    "parameter says that a black border should be added.\n\n"                           \
    "Multi-resolution files: at render scales below 1 (in proxy mode, or when the "     \
    "viewer is zoomed out), the image is read from the MIP level that the file "        \
    "stores, or that its decoder makes, at that scale, if OpenImageIO reports MIP "     \
    "levels for it (tiled "                                                             \
    "MIP-mapped OpenEXR files, TIFF textures such as those of maketx or of "            \
    "WriteOIIO's \"Texture Format\", DDS files, and, with an OpenImageIO that "         \
    "decodes reduced resolutions as MIP levels, as Natron's does, JPEG 2000, JPEG "     \
    "and RAW files with a Bayer or X-Trans CFA), and if each pixel of the level "       \
    "covers the 2x2 pixels of the level above: the left and top edges of the data "     \
    "window are on that grid (a multiple of 2 at 1/2, of 4 at 1/4...; for an image "    \
    "without an offset, its height must be such a multiple), the width and height "     \
    "halve without rounding, except that for the JPEG and JPEG 2000 levels, which "     \
    "their decoders make, they may be rounded up (the last pixel of a row or column "   \
    "then covers what is left of the image; the levels that a file stores are read "    \
    "only if they halve exactly, since the tools that write them stretch a rounded "    \
    "level over the image), and the image has no black border from \"Edge "             \
    "Pixels\" (so an OpenEXR file whose data window is smaller than its display "       \
    "window never uses its levels with Edge Pixels set to Auto). Otherwise the "        \
    "largest level that does is read (the full-resolution image at worst), and "        \
    "downscaled. The samples of a JPEG 2000 level are on the top-left "                 \
    "full-resolution pixel of each of its pixels, and are interpolated at their "       \
    "middle, as in the downscaled image. The half-size level of a RAW file is not "     \
    "demosaiced (each pixel is a 2x2 block of the sensor), so the \"Demosaic\" "        \
    "choices other than None apply only at full resolution (None is read at full "      \
    "resolution at every scale). Natron's builds carry a LibRaw patch that "            \
    "centres the three colours of each pixel of the half-size image on its 2x2 "        \
    "block; a stock LibRaw leaves them off its middle (half a full-resolution "         \
    "pixel for R and B in Bayer files, more in X-Trans files), which gives colour "     \
    "fringes at edges at scales below 1 only. RAW files without a Bayer or "            \
    "X-Trans CFA (linear DNG, sRAW, Foveon, 4-colour CFAs) are read at full "           \
    "resolution and downscaled. "                                                       \
    "The bounds are the same whichever level is read, and the image at full scale "     \
    "is always the full-resolution one. RIP-mapped OpenEXR files and pyramid TIFF "     \
    "files whose reduced images are plain pages are read at full resolution and "       \
    "downscaled. A later subimage of a file is a layer in \"Output Layer\" only if "    \
    "it has a name or a view of its own (OpenEXR parts, PSD layers, stereo views); "    \
    "the other pages are not read.\n\n"                                                 \
    "Deep images (e.g. deep OpenEXR files) are read flattened: the samples of each "    \
    "pixel are sorted by depth (Z, then Zback) and composited front to back, each "     \
    "channel over the channels behind it, with the alpha of the image (AR, AG and AB "  \
    "for R, G and B if the image has them) for every channel. The depth (Z, Zback) "    \
    "is computed front to back as in OpenImageIO's flatten: at each sample, "           \
    "Z = Z * a + (1 - a) * Zs, where Zs is the depth of the sample and a the alpha of " \
    "the samples in front of it, so it stays within the depths of the samples; it is "  \
    "0 where the pixel has no sample. Volume samples that overlap are not split. A "    \
    "deep image (or deep part) without alpha channel can not be read."
#define kPluginIdentifier "fr.inria.openfx.ReadOIIO"
// 2.2: deep images read flattened (#641)
// 2.3: a sequence read before its files exist is frame varying
#define kPluginVersionMajor 2 // Incrementing this number means that you have broken backwards compatibility of the plug-in.
#define kPluginVersionMinor 3 // Increment this when you have fixed a bug or made it faster.
#define kPluginEvaluation 91

#define kSupportsRGBA true
#define kSupportsRGB true
#define kSupportsXY true
#define kSupportsAlpha true
// (the default of the descriptor: an instance supports tiles only for a tiled file, see setSupportsTiles() below)
#define kSupportsTiles true
#define kIsMultiPlanar true

#define kParamShowMetadata "showMetadata"
#define kParamShowMetadataLabel "Image Info..."
#define kParamShowMetadataHint "Shows information and metadata from the image at current time."

#define kGroupAdvanced "advanced"
#define kGroupAdvancedLabel "Advanced Options", "Advanced format-specific option"

#define kGroupRaw "advancedRaw"
#define kGroupRawLabel "RAW", "Options for a variety of digital camera \"raw\" formats supported by the LibRaw library (http://www.libraw.org/)."

// int no_auto_bright
#define kParamRawAutoBright "rawAutoBright"
#define kParamRawAutoBrightLabel "Auto Bright", "If checked, use libraw's automatic increase of brightness by histogram (exposure correction)." // default: unckecked

// int use_camera_wb;
#define kParamRawUseCameraWB "rawUseCameraWB"
#define kParamRawUseCameraWBLabel "Use Camera WB", "If checked, and if possible, use the white balance from the camera." // default: checked

// float adjust_maximum_thr
#define kParamRawAdjustMaximumThr "rawAdjustMaximumThr"
#define kParamRawAdjustMaximumThrLabel "Adjust Maximum Thr.", "This parameters controls auto-adjusting of maximum value based on channel_maximum[] data, calculated from real frame data. If calculated maximum is greater than adjust_maximum_thr*maximum, than maximum is set to calculated_maximum.\n"                \
                                                              "Default: 0. If you set this value above 0.99999, then default value will be used. If you set this value below 0.00001, then no maximum adjustment will be performed. A value of 0.75 is reasonable for still shots, but sequences should always use 0.\n" \
                                                              "Adjusting maximum should not damage any picture (esp. if you use default value) and is very useful for correcting channel overflow problems (magenta clouds on landscape shots, green-blue highlights for indoor shots)." // default: 0.

#define kParamRawUserSat "rawUserSat"
#define kParamRawUserSatLabel "Max. value", "The camera sensor saturation (maximum) value. Raw values greater or equal to this are considered saturated and are processed using the algorithm specified by the rawHighlightMode parameter. 0 means to use the default value."

// int output_color;
#define kParamRawOutputColor "rawOutputColor"
#define kParamRawOutputColorLabel "Output Colorspace", "Output colorspace." // default: sRGB
#define kParamRawOutputColorRaw "Raw", "Raw data", "raw"
#define kParamRawOutputColorSRGB "sRGB", "sRGB", "srgb"
#define kParamRawOutputColorAdobe "Adobe", "Adobe RGB (1998)", "adobergb"
#define kParamRawOutputColorWide "Wide", "Wide-gamut RGB color space (or Adobe Wide Gamut RGB)", "wide"
#define kParamRawOutputColorProPhoto "ProPhoto", "Kodak ProPhoto RGB (or ROMM RGB)", "prophoto"
#define kParamRawOutputColorXYZ "XYZ", "CIE XYZ", "xyz"
#define kParamRawOutputColorACES "ACES", "AMPAS ACES", "aces"
enum RawOutputColorEnum {
    eRawOutputColorRaw = 0,
    eRawOutputColorSRGB,
    eRawOutputColorAdobe,
    eRawOutputColorWide,
    eRawOutputColorProPhoto,
    eRawOutputColorXYZ,
    eRawOutputColorACES,
    eRawOutputColorLast = eRawOutputColorACES, // (the last option, for ofxsChoiceToEnum())
};

#define kParamRawAber "rawAber"
#define kParamRawAberLabel "Aber.", "Correction of chromatic aberrations, given as a red multiplier and a blue multiplier. The default values of (1.,1.) correspond to no correction."

// int use_camera_matrix;
// 0: do not use embedded color profile
// 1 (default): use embedded color profile (if present) for DNG files (always); for other files only if use_camera_wb is set;
// 3: use embedded color data (if present) regardless of white balance setting.
#define kParamRawUseCameraMatrix "rawUseCameraMatrix"
#define kParamRawUseCameraMatrixLabel "Camera Matrix", "Use/don't use an embedded color matrix."
#define kParamRawUseCameraMatrixNone "None", "Do not use the embedded color matrix.", "none"
#define kParamRawUseCameraMatrixDefault "Default", "Use embedded color profile (if present) for DNG files (always); for other files only if rawUseCameraWb is set.", "default"
#define kParamRawUseCameraMatrixForce "Force", "Use embedded color data (if present) regardless of white balance setting.", "force"
enum RawUseCameraMatrixEnum {
    eRawUseCameraMatrixNone = 0,
    eRawUseCameraMatrixDefault,
    eRawUseCameraMatrixForce,
};

#define kParamRawHighlightMode "rawHighlightMode"
#define kParamRawHighlightModeLabel "Highlight Mode", "Algorithm for restoring highlight clippings. Highlights are part of your images that are burned due to the inability of your camera to capture the highlights. Highlight recovery is applied after white balance and demosaic."
#define kParamRawHighlightModeClip "Clip", "Clip all highlights to white.", "clip"
#define kParamRawHighlightModeUnclip "Unclip", "Leave highlights unclipped in various shades of pink.", "unclip"
#define kParamRawHighlightModeBlend "Blend", "Blend clipped and unclipped values for a gradual fade to white.", "blend"
#define kParamRawHighlightModeRebuild "Rebuild", "Reconstruct highlights with various levels of aggressiveness.", "rebuild"
enum RawHighlightModeEnum {
    eRawHighlightModeClip = 0,
    eRawHighlightModeUnclip,
    eRawHighlightModeBlend,
    eRawHighlightModeRebuild
};
#define kParamRawHighlightRebuildLevel "rawHighlightRebuildLevel"
#define kParamRawHighlightRebuildLevelLabel "Rebuild Level", "Level of aggressiveness used to rebuild highlights. rawHighlightRebuildLevel=2 (which corresponds to -H 5 in LibRaw/dcraw) is a good compromise.  If that's not good enough, use rawHighlightRebuildLevel=6, cut out the non-white highlights, and paste them into an image generated with rawHighlightRebuildLevel=0. "

// int exp_correc; float exp_shift
#define kParamRawExposure "rawExposure"
#define kParamRawExposureLabel "Exposure", "Amount of exposure correction before de-mosaicing, from 0.25 (2-stop darken) to 8 (3-stop brighten). (Default: 1., meaning no correction.)" // default: 1

#define kParamRawDemosaic "rawDemosaic"
#define kParamRawDemosaicLabel "Demosaic", "Force a demosaicing algorithm. Will fall back on AHD if the demosaicing algorithm is not available due to licence restrictions (AHD-Mod, AFD, VCD, Mixed, LMMSE are GPL2, AMaZE is GPL3)."
#define kParamRawDemosaicNone "None", "No demosaicing.", "none"
#define kParamRawDemosaicLinear "Linear", "Linear interpolation.", "linear"
#define kParamRawDemosaicVNG "VNG", "VNG interpolation.", "vng"
#define kParamRawDemosaicPPG "PPG", "PPG interpolation.", "ppg"
#define kParamRawDemosaicAHD "AHD", "AHD interpolation.", "ahd"
#define kParamRawDemosaicDCB "DCB", "DCB interpolation.", "dcb"
#define kParamRawDemosaicAHDMod "AHD-Mod", "Modified AHD interpolation by Paul Lee.", "ahdmod"
#ifndef OFX_IO_LIBRAW_RUNTIME_DEMOSAIC_CAPS
#define WARN_DEMOSAIC " Not available with this version of LibRaw (" LIBRAW_VERSION_STR "), AHD will be used instead."
#else
#define WARN_DEMOSAIC
#endif
#define kParamRawDemosaicAFD "AFD", "AFD interpolation (5-pass)." WARN_DEMOSAIC, "afd"
#define kParamRawDemosaicVCD "VCD", "VCD interpolation." WARN_DEMOSAIC, "vcd"
#define kParamRawDemosaicMixed "Mixed", "Mixed VCD/Modified AHD interpolation." WARN_DEMOSAIC, "mixed"
#define kParamRawDemosaicLMMSE "LMMSE", "LMMSE interpolation." WARN_DEMOSAIC, "lmmse"
#define kParamRawDemosaicAMaZE "AMaZE", "AMaZE interpolation." WARN_DEMOSAIC, "amaze"
#define kParamRawDemosaicDHT "DHT", "DHT interpolation.", "dht"
#define kParamRawDemosaicAAHD "AAHD", "Modified AHD interpolation by Anton Petrusevich.", "aahd"
enum RawDemosaicEnum {
    eRawDemosaicNone = 0,
    eRawDemosaicLinear,
    eRawDemosaicVNG,
    eRawDemosaicPPG,
    eRawDemosaicAHD,
    eRawDemosaicDCB,
    eRawDemosaicAHDMod,
    eRawDemosaicAFD,
    eRawDemosaicVCD,
    eRawDemosaicMixed,
    eRawDemosaicLMMSE,
    eRawDemosaicAMaZE,
    eRawDemosaicDHT,
    eRawDemosaicAAHD,
    eRawDemosaicCount
};

RawDemosaicEnum libraw_demosaic[eRawDemosaicCount];

// Whether the GPL2 (AHD-Mod, AFD, VCD, Mixed, LMMSE) and GPL3 (AMaZE) demosaic
// algorithms are available in the LibRaw build in use.
static void
getLibRawDemosaicCaps(bool* gpl2,
                      bool* gpl3)
{
#if defined(OFX_IO_LIBRAW_RUNTIME_DEMOSAIC_CAPS)
    unsigned caps = libraw_capabilities();
    *gpl2 = (caps & LIBRAW_CAPS_DEMOSAICSGPL2) != 0;
    *gpl3 = (caps & LIBRAW_CAPS_DEMOSAICSGPL3) != 0;
#else
    *gpl2 = false;
    *gpl3 = false;
#endif
}

// number of channels for hosts that don't support modifying choice menus (e.g. Nuke)
#define kDefaultChannelCount 16

// Channels 0 and 1 are reserved for 0 and 1 constants
#define kXChannelFirst 2

#define kParamChannelOutputLayerHint "This is the layer that will be set to the color plane. This is relevant only for image formats that can have multiple layers: " \
                                     "exr, tiff, psd, etc... Note that in Natron you can access other layers with a Shuffle node downstream of this node."

#define kParamChannelOutputLayer "outputLayer"
#define kParamChannelOutputLayerLabel "Output Layer"

// The string param behind the dynamic choice menu
#define kParamChannelOutputLayerChoice kParamChannelOutputLayer "Choice"

#define kParamAvailableViews "availableViews"
#define kParamAvailableViewsLabel "Available Views"
#define kParamAvailableViewsHint "Comma separated list of available views"

#define kParamOffsetNegativeDisplayWindow "offsetNegativeDispWindow"
#define kParamOffsetNegativeDisplayWindowLabel "Offset Negative Display Window"
#define kParamOffsetNegativeDisplayWindowHint "The EXR file format can have its \"display window\" origin at another location than (0,0). "                                               \
                                              "However in OpenFX, formats should have their origin at (0,0). If the left edge of the display window is not 0, either you can offset the " \
                                              "display window so it goes to 0, or you can treat the negative portion as overscan and resize the format."

#define kParamEdgePixels "edgePixels"
#define kParamEdgePixelsLabel "Edge Pixels", "Specifies how pixels in the border of the region of definition are handled"
#define kParamEdgePixelsAuto "Auto", "If the region of definition and format match exactly then repeat the border pixel otherwise use black", "auto"
#define kParamEdgePixelsEdgeDetect "Edge Detect", "For each edge, if the region of definition and format match exactly then repeat border pixel, otherwise use black", "edge"
#define kParamEdgePixelsRepeat "Repeat", "Repeat pixels outside the region of definition", "repeat"
#define kParamEdgePixelsBlack "Black", "Add black pixels outside the region of definition", "black"

enum EdgePixelsEnum {
    eEdgePixelsAuto,
    eEdgePixelsEdgeDetect,
    eEdgePixelsRepeat,
    eEdgePixelsBlack
};

#define kParamLibraryInfo "libraryInfo"
#define kParamLibraryInfoLabel "OpenImageIO Info...", "Display information about the underlying library."

template <typename T>
static inline void
unused(const T&)
{
}

static bool gHostSupportsDynamicChoices = false;
static bool gHostSupportsMultiPlane = false;

// The open hint, and the attribute of level 0's spec, with which an OpenImageIO with Natron's patches reports the
// reduced resolutions that a decoder makes as MIP levels (getConfig(), mipLevelWindow())
static const char* const kOIIOReducedResolutions = "oiio:ReducedResolutions";

// ImageInput::open() of a file on disk, the only place where ReadOIIO opens one (counted with READ_OIIO_COUNT_OPENS;
// the colour-transfer probe opens an image in memory)
static std::unique_ptr<ImageInput>
openImageInput(const string& filename,
               const ImageSpec* config)
{
#ifdef READ_OIIO_COUNT_OPENS
    ++gReadOIIOFileOpens;
#endif

    return ImageInput::open(filename, config);
}

struct ReadOIIOTestAccess; // tests/oiio_layers_test.cpp

class ReadOIIOPlugin
    : public GenericReaderPlugin {
    // counts this instance: the first one starts OpenImageIO's thread pool, the last one stops it (OIIOGlobal.h).
    // (A member of this class, constructed before and destroyed after the bodies of its constructor and
    // destructor: the base class doesn't use the pools.)
    OIIOThreadsUser _oiioThreads;

    friend struct ReadOIIOTestAccess;

public:
    ReadOIIOPlugin(OfxImageEffectHandle handle,
                   const vector<string>& extensions);

    virtual ~ReadOIIOPlugin();

    virtual void changedParam(const InstanceChangedArgs& args, const string& paramName) OVERRIDE FINAL;
    virtual OfxStatus getClipComponents(const ClipComponentsArguments& args, ClipComponentsSetter& clipComponents) OVERRIDE FINAL;
    virtual void getClipPreferences(ClipPreferencesSetter& clipPreferences) OVERRIDE FINAL;

    /**
     * @brief Restore any state from the parameters set
     * Called from createInstance() and changedParam() (via changedFilename()), must restore the
     * state of the Reader, such as Choice param options, data members and non-persistent param values.
     * We don't do this in the ctor of the plug-in since we can't call virtuals yet.
     * Any derived implementation must call GenericReaderPlugin::restoreStateFromParams() first
     **/
    virtual void restoreStateFromParams() OVERRIDE FINAL;
    virtual void checkChoiceParams(double time) OVERRIDE FINAL;

private:
    virtual bool isIdentity(const OFX::IsIdentityArguments& args, OFX::Clip*& identityClip, double& identityTime, int& view, std::string& plane) OVERRIDE FINAL;

    /**
     * @brief Called when the input image/video file changed.
     *
     * returns true if file exists and parameters successfully guessed, false in case of error.
     *
     * This function is only called once: when the filename is first set.
     *
     * Besides returning colorspace, premult, components, and componentcount, if it returns true
     * this function may also set extra format-specific parameters using Param::setValue.
     * The parameters must not be animated, since their value must remain the same for a whole sequence.
     *
     * You shouldn't do any strong processing as this is called on the main thread and
     * the getRegionOfDefinition() and  decode() should open the file in a separate thread.
     *
     * The colorspace may be set if available, else a default colorspace is used.
     *
     * You must also return the premultiplication state and pixel components of the image.
     * When reading an image sequence, this is called only for the first image when the user actually selects the new sequence.
     **/
    virtual bool guessParamsFromFilename(const string& filename, string* colorspace, PreMultiplicationEnum* filePremult, PixelComponentEnum* components, int* componentCount) OVERRIDE FINAL;
    virtual bool isVideoStream(const string& /*filename*/) OVERRIDE FINAL { return false; }

    virtual void decode(const string& filename,
                        OfxTime time,
                        int view,
                        const OfxRectI& renderWindow,
                        const OfxPointD& renderScale,
                        float* pixelData,
                        const OfxRectI& bounds,
                        PixelComponentEnum pixelComponents,
                        int pixelComponentCount,
                        int rowBytes) OVERRIDE FINAL
    {
        string rawComps;

        switch (pixelComponents) {
        case ePixelComponentAlpha:
            rawComps = kOfxImageComponentAlpha;
            break;
        case ePixelComponentRGB:
            rawComps = kOfxImageComponentRGB;
            break;
        case ePixelComponentRGBA:
            rawComps = kOfxImageComponentRGBA;
            break;
        default:
            throwSuiteStatusException(kOfxStatFailed);

            return;
        }
        decodePlane(filename, time, view, renderWindow, renderScale, pixelData, bounds, pixelComponents, pixelComponents, pixelComponentCount, rawComps, rowBytes);
    }

    virtual void decodePlane(const string& filename, OfxTime time, int view, const OfxRectI& renderWindow, const OfxPointD& renderScale, float* pixelData, const OfxRectI& bounds,
                             PixelComponentEnum pixelComponents, PixelComponentEnum remappedComponents,
                             int pixelComponentCount, const string& rawComponents, int rowBytes) OVERRIDE FINAL;

    void getOIIOChannelIndexesFromLayerName(const string& filename, int view, const string& layerName, PixelComponentEnum pixelComponents, const vector<ImageSpec>& subimages, vector<int>& channels, int& numChannels, int& subImageIndex);

    // ImageInput::open() with getConfig(): null if the file cannot be opened (*error, if not null, then says why)
    std::unique_ptr<ImageInput> openWithConfig(const string& filename, string* error) const;

    // throws (with a persistent message) if the file cannot be opened: never returns null
    // (fileSubimages: see getSpecsFromImageInput())
    std::unique_ptr<ImageInput> openFile(const string& filename, vector<ImageSpec>* subimages, vector<int>* fileSubimages = nullptr);

    virtual bool getFrameBounds(const string& filename, OfxTime time, int view, OfxRectI* bounds, OfxRectI* format, double* par, string* error, int* tile_width, int* tile_height) OVERRIDE FINAL;

    virtual bool getFileProxyScale(const string& filename, OfxTime time, OfxPointD* scale) OVERRIDE FINAL;

    virtual bool getFrameBoundsAndMipmapLevel(const string& filename, OfxTime time, int view, unsigned int level, OfxRectI* bounds, OfxRectI* format, double* par, string* error, int* tile_width, int* tile_height, unsigned int* fileLevel, OfxPointD* fileLevelOffset) OVERRIDE FINAL;

    string metadata(const string& filename);

    // The specs of the subimages that ReadOIIO reads (none if the file can't be opened). If
    // openImage is not null, the file stays open in it (null if there are no specs), and fileSubimages, if not null, are the
    // indexes of the subimages in it (see getSpecsFromImageInput()).
    void getSpecs(const string& filename, vector<ImageSpec>* subimages, string* error = 0, std::unique_ptr<ImageInput>* openImage = nullptr, vector<int>* fileSubimages = nullptr) const;

    // the Input Colorspace guessed for a file
    struct ColorspaceGuess {
        string colorspace; // (defaultColorspace if there is no better guess)
        // the oiio:ColorSpace of the file (or its ICC profile, if ReadOIIO knows it) if the config has no equivalent of
        // it (colorspace is then a guess, and the colors of the file are not converted from its colorspace), else empty
        string unconverted;
    };
    ColorspaceGuess guessColorspace(const string& filename, const ImageSpec& imagespec, const string& defaultColorspace) const;
    // the warning that the colors of the file are not converted from its colorspace, while the Input Colorspace is
    // the guess and not one that the user set (GenericReader sets it after a render or a file change)
    virtual string getPersistentWarning(const string& filename, double time) const OVERRIDE FINAL;
    // what guessColorspace() reads (colorspaceSpec()) of the first subimage of the file that
    // getFrameBoundsAndMipmapLevel() read last, for getPersistentWarning(), under _lastSpecMutex: the region of
    // definition, which comes before each render, reads the full-resolution file (also with a proxy file)
    mutable std::mutex _lastSpecMutex;
    mutable string _lastSpecFilename;
    mutable ImageSpec _lastSpec;

    /// This may warn the user if some views do not exist in the project

    static void getLayers(const vector<ImageSpec>& subimages, ViewsLayersMap* layersMap, LayersUnionVect* layersUnion);

    // builds the layers menu and updates _outputLayerMenu, to be called from restoreState; returns whether the saved
    // Output Layer was "Color.Alpha", which is no longer an option because the file's Color layer is one channel that
    // is not alpha (see restoreStateFromParams())
    bool buildOutputLayerMenu(const vector<ImageSpec>& subimages);

    // retrieve the config used to open the file
    void getConfig(ImageSpec* config) const;

    BooleanParam* _rawAutoBright;
    BooleanParam* _rawUseCameraWB;
    DoubleParam* _rawAdjustMaximumThr;
    IntParam* _rawUserSat;
    ChoiceParam* _rawOutputColor;
    ChoiceParam* _rawUseCameraMatrix;
    ChoiceParam* _rawHighlightMode;
    IntParam* _rawHighlightRebuildLevel;
    DoubleParam* _rawExposure;
    ChoiceParam* _rawDemosaic;
    Double2DParam* _rawAber;

    /// V2 params
    ChoiceParam* _outputLayer;
    StringParam* _outputLayerString;
    StringParam* _availableViews;
    BooleanParam* _offsetNegativeDispWindow;
    ChoiceParam* _edgePixels;

    // _outputLayerMenuMutex guards _outputLayerMenu. Only buildOutputLayerMenu() writes it, on the main thread
    // (createInstance, instanceChanged), and holds the lock until _outputLayer's options and value match the new
    // menu. The main thread's other actions read it without the lock; the actions that may run on render threads
    // (render, isIdentity, getClipComponents) copy what they need under the lock. No other mutex of the plug-in is
    // taken, and no file is read, while it is held; host param calls are made under it (resetOptions, getValue,
    // setValue...; lock order: this mutex, then the host's), so the host must not wait for renders in them.
    // The lock removes the data race, not a render that started on one file using the menu of the next one: it then
    // fails with a message, and the host aborts it and renders again (ofxThreadSafety.rst).
    IOMutex _outputLayerMenuMutex;
    LayersUnionVect _outputLayerMenu;
};

ReadOIIOPlugin::ReadOIIOPlugin(OfxImageEffectHandle handle,
                               const vector<string>& extensions)
    : GenericReaderPlugin(handle, extensions, kSupportsRGBA, kSupportsRGB, kSupportsXY, kSupportsAlpha, kSupportsTiles,
#ifdef OFX_EXTENSIONS_NUKE
                          (getImageEffectHostDescription() && getImageEffectHostDescription()->isMultiPlanar) ? kIsMultiPlanar : false
#else
                          false
#endif
                          )
    , _outputLayer(NULL)
    , _outputLayerString(NULL)
    , _availableViews(NULL)
    , _offsetNegativeDispWindow(NULL)
    , _edgePixels(NULL)
    , _outputLayerMenuMutex()
    , _outputLayerMenu()
{
    if (gHostSupportsDynamicChoices && gHostSupportsMultiPlane) {
        _outputLayer = fetchChoiceParam(kParamChannelOutputLayer);
        _outputLayerString = fetchStringParam(kParamChannelOutputLayerChoice);
        _availableViews = fetchStringParam(kParamAvailableViews);
        assert(_outputLayer && _outputLayerString);
    }

    _rawAutoBright = fetchBooleanParam(kParamRawAutoBright);
    _rawUseCameraWB = fetchBooleanParam(kParamRawUseCameraWB);
    _rawAdjustMaximumThr = fetchDoubleParam(kParamRawAdjustMaximumThr);
    _rawUserSat = fetchIntParam(kParamRawUserSat);
    _rawOutputColor = fetchChoiceParam(kParamRawOutputColor);
    _rawUseCameraMatrix = fetchChoiceParam(kParamRawUseCameraMatrix);
    _rawHighlightMode = fetchChoiceParam(kParamRawHighlightMode);
    _rawHighlightRebuildLevel = fetchIntParam(kParamRawHighlightRebuildLevel);
    _rawExposure = fetchDoubleParam(kParamRawExposure);
    _rawDemosaic = fetchChoiceParam(kParamRawDemosaic);
    _rawAber = fetchDouble2DParam(kParamRawAber);
    _offsetNegativeDispWindow = fetchBooleanParam(kParamOffsetNegativeDisplayWindow);
    _edgePixels = fetchChoiceParam(kParamEdgePixels);

    // Don't try to restore any state in here, do so in restoreState instead which is called
    // right away after the constructor.
}

ReadOIIOPlugin::~ReadOIIOPlugin()
{
}

// What the color plane gets from a layer of one channel, by the name of the channel (as getImageLayers() writes it:
// "R", "G", "B", "A", "Z", or the name in the file), as the reference host reads a file of one channel (tests/nuke):
// a channel is never alpha only because it is alone. A channel named A (or alpha), or the file's alpha channel
// (ImageSpec::alpha_channel), is Alpha. R, G or B is that color, the other two 0. Any other channel is grey, its value
// in R, G and B: Y (luminance; OpenImageIO also names Y the only channel of a grey TIFF, PNG, JPEG or PNM file, which
// the reference reads into red only, but a maintainer decision of 2026-12-04 keeps grey for any Y), I, and a channel
// of another layer (Z, a mask), which is data that the user wants to see. (ReadOIIO 2.0, in Natron 2.5.0, made every
// layer of one channel Alpha.)
enum SingleChannelEnum {
    eSingleChannelAlpha,
    eSingleChannelRed,
    eSingleChannelGreen,
    eSingleChannelBlue,
    eSingleChannelGrey,
};

static SingleChannelEnum
singleChannelKind(const string& channelName,
                  bool isFileAlpha)
{
    if (isFileAlpha || (channelName == "A")) {
        return eSingleChannelAlpha;
    } else if (channelName == "R") {
        return eSingleChannelRed;
    } else if (channelName == "G") {
        return eSingleChannelGreen;
    } else if (channelName == "B") {
        return eSingleChannelBlue;
    }

    return eSingleChannelGrey;
}

// R, G and B (decodePlane()'s channel indexes: a channel's index + kXChannelFirst, or 0 for the constant 0) of a
// color plane whose only color channel is `channel` (its index + kXChannelFirst), of the given kind: an Alpha channel
// has no color (0, 0, 0)
static std::array<int, 3>
singleChannelRGB(SingleChannelEnum kind,
                 int channel)
{
    return { ((kind == eSingleChannelGrey) || (kind == eSingleChannelRed)) ? channel : 0,
             ((kind == eSingleChannelGrey) || (kind == eSingleChannelGreen)) ? channel : 0,
             ((kind == eSingleChannelGrey) || (kind == eSingleChannelBlue)) ? channel : 0 };
}

// The kind of channel i of a layer (singleChannelKind()); subimages: the specs of the file (their alpha_channel), or
// null to decide by the name only
static SingleChannelEnum
layerChannelKind(const LayerChannelIndexes& layer,
                 std::size_t i,
                 const vector<ImageSpec>* subimages)
{
    assert(i < layer.channelNames.size() && i < layer.channelIndexes.size());
    const bool isFileAlpha = subimages && (layer.subImageIdx >= 0) && (layer.subImageIdx < (int)subimages->size())
        && ((*subimages)[layer.subImageIdx].alpha_channel == layer.channelIndexes[i]);

    return singleChannelKind(layer.channelNames[i], isFileAlpha);
}

// The index in a layer of two channels of its alpha channel, if the other one is not alpha (grey and alpha, e.g. Y
// and A of a PNG or TIFF file, or a color and alpha: R and A), else -1
static int
colorAndAlphaIndex(const LayerChannelIndexes& layer,
                   const vector<ImageSpec>* subimages)
{
    if (layer.channelNames.size() != 2) {
        return -1;
    }
    const bool alpha0 = (layerChannelKind(layer, 0, subimages) == eSingleChannelAlpha);
    const bool alpha1 = (layerChannelKind(layer, 1, subimages) == eSingleChannelAlpha);

    return (alpha0 == alpha1) ? -1 : (alpha1 ? 1 : 0);
}

// The output components of a layer, from its channels: one alpha channel is Alpha, one other channel RGB
// (singleChannelKind()), a color or grey channel and alpha RGBA, two other channels XY, three channels RGB, and four
// or more RGBA. subimages: as in layerChannelKind().
static PixelComponentEnum
layerComponents(const LayerChannelIndexes& layer,
                const vector<ImageSpec>* subimages)
{
    switch (layer.channelNames.size()) {
    case 0:
        return ePixelComponentNone;
    case 1:
        return (layerChannelKind(layer, 0, subimages) == eSingleChannelAlpha) ? ePixelComponentAlpha : ePixelComponentRGB;
    case 2:
        return (colorAndAlphaIndex(layer, subimages) >= 0) ? ePixelComponentRGBA : ePixelComponentXY;
    case 3:
        return ePixelComponentRGB;
    default:
        return ePixelComponentRGBA;
    }
}

void
ReadOIIOPlugin::changedParam(const InstanceChangedArgs& args,
                             const string& paramName)
{
    if (paramName == kParamLibraryInfo) {
        sendMessage(Message::eMessageMessage, "", oiioLibraryInfo());
    } else if (paramName == kParamShowMetadata) {
        string filename;
        OfxStatus st = getFilenameAtTime(args.time, &filename);
        stringstream ss;
        if (st == kOfxStatOK) {
            ss << metadata(filename);
        } else if (filename.empty()) {
            ss << "Impossible to read image info:\nCould not get filename at frame " << displayFrame(*_outputClip, args.time) << '.';
        } else {
            ss << "Impossible to read image info:\nCould not read file " << filename << " corresponding to frame " << displayFrame(*_outputClip, args.time) << '.';
        }
        sendMessage(Message::eMessageMessage, "", ss.str());
    } else if (_outputLayerString && (paramName == kParamChannelOutputLayer)) {
        int index;
        _outputLayer->getValue(index);
        if ( (index < 0) || ( index >= _outputLayer->getNOptions() ) ) {
            return; // (a value out of range selects no layer: the render fails, "Failure to find requested layer")
        }
        string optionName;
        _outputLayer->getOption(index, optionName);
        if (args.reason == eChangeUserEdit) {
            _outputLayerString->setValue(optionName);

            // only set the output components if this change comes from user interaction
            // (on the main thread, which is the only one that writes _outputLayerMenu: no lock)
            for (LayersUnionVect::iterator it = _outputLayerMenu.begin(); it != _outputLayerMenu.end(); ++it) {
                if (it->second.choiceOption == optionName) {
                    // (by the channel names: the specs are not read here; OpenImageIO names A the alpha channel of a
                    // file of one channel)
                    PixelComponentEnum comps = layerComponents(it->second.layer, nullptr);
                    if ((comps == ePixelComponentNone) || (comps == ePixelComponentXY)) {
                        // (as before: two channels, if not color and alpha, are output as RGBA)
                        comps = ePixelComponentRGBA;
                    }
                    setOutputComponents(comps);
                    break;
                }
            }
            // (e.g. the error of a render that did not find the layer)
            refreshPersistentMessage(args.time);
        }
    } else if ((paramName == kParamRawAutoBright) || (paramName == kParamRawUseCameraWB) || (paramName == kParamRawAdjustMaximumThr) ||
               (paramName == kParamRawUserSat) ||
               (paramName == kParamRawOutputColor) || (paramName == kParamRawUseCameraMatrix) || (paramName == kParamRawExposure) ||
               (paramName == kParamRawHighlightMode) || (paramName == kParamRawHighlightRebuildLevel) ||
               (paramName == kParamRawAber) ||
               (paramName == kParamRawDemosaic)) {
        // advanced (RAW) parameters: nothing to do here, they are read when the file is opened (getConfig())
        if (args.reason == eChangeUserEdit) {
            refreshPersistentMessage(args.time);
        }
    } else {
        GenericReaderPlugin::changedParam(args, paramName);
    }
}

void
ReadOIIOPlugin::getClipPreferences(ClipPreferencesSetter& clipPreferences)
{
    GenericReaderPlugin::getClipPreferences(clipPreferences);
}

OfxStatus
ReadOIIOPlugin::getClipComponents(const ClipComponentsArguments& args,
                                  ClipComponentsSetter& clipComponents)
{
    // (a copy: setClipPlanes() calls the host, without the lock)
    LayersUnionVect layers;
    {
        IOAutoMutex lock(_outputLayerMenuMutex);
        layers = _outputLayerMenu;
    }
    setClipPlanes(args, clipComponents, layers);

    return kOfxStatOK;
}

namespace {
/*static bool startsWith(const string& str,
                       const string& prefix)
   {
    return str.substr(0,prefix.size()) == prefix;
   }*/

static bool
endsWith(const string& str,
         const string& suffix)
{
    return ((str.size() >= suffix.size()) && (str.compare(str.size() - suffix.size(), suffix.size(), suffix) == 0));
}

} // anon namespace

// The layers of the subimages (see getImageLayers())
void
ReadOIIOPlugin::getLayers(const vector<ImageSpec>& subimages,
                          ViewsLayersMap* layersMap,
                          LayersUnionVect* layersUnion)
{
    vector<ImagePartChannels> parts(subimages.size());
    for (std::size_t i = 0; i < subimages.size(); ++i) {
        ImagePartChannels& part = parts[i];
        const ImageSpec& spec = subimages[i];
        for (int j = 0; j < spec.nchannels; ++j) {
            if (j >= (int)spec.channelnames.size()) {
                // give it a generic name since it's not in the channelnames
                stringstream ss;
                ss << "channel " << i;
                part.channelNames.push_back(ss.str());
            } else {
                part.channelNames.push_back(spec.channelnames[j]);
            }
        }
        if (subimages.size() == 1) {
            // Check the "multiView" property
            // We have to pass TypeDesc::UNKNOWN because if we pass TypeDesc::String OIIO will also check the type length which is encoded in the type
            // but we do not know it yet
            // See https://github.com/OpenImageIO/oiio/issues/1247
            // A multiView that is not an array of strings (e.g. a float[5] from another application) is ignored, as
            // if the file had no views: its data are not ustrings (#557).
            const ParamValue* multiviewValue = spec.find_attribute("multiView", TypeDesc::UNKNOWN);
            if (multiviewValue && (multiviewValue->type().basetype == TypeDesc::STRING) && (multiviewValue->type().arraylen > 0)) {
                /// This is the only way to retrieve the array size currently, see issue above
                const int nValues = multiviewValue->type().arraylen;
                for (int v = 0; v < nValues; ++v) {
                    part.multiView.push_back(multiviewValue->get<ustring>(v).string());
                }
            }
        } else {
            // the "view" property of each subimage
            const ParamValue* viewValue = spec.find_attribute("view", TypeDesc::STRING);
            if (viewValue) {
                part.view = string(*(const char**)viewValue->data());
            }
        }
        // the "name" attribute of an OpenEXR 2 file (converted to oiio:subimagename by OIIO), the layer of its
        // channels that have none, but the colour channels of the first colour part of a view (getImageLayers())
        const ParamValue* nameValue = spec.find_attribute("oiio:subimagename", TypeDesc::STRING);
        if (nameValue) {
            part.name = string(*(const char**)nameValue->data());
        }
    }
    getImageLayers(parts, layersMap, layersUnion);
    // The Color layer first: the first option of the Output Layer menu is the default, and it gives the components
    // of the output (guessParamsFromFilename()). The layers are in the order of the file, and the colour channels
    // of a multi-part file may be in any part (OpenEXR v3.4.4 website/MultiViewOpenEXR.rst:80-82: "usually" the
    // first). (A layer chosen in the menu is matched by the name of its option, not by its index.)
    if (layersUnion) {
        std::stable_partition(layersUnion->begin(), layersUnion->end(), [](const LayersUnionVect::value_type& l) { return l.first == kReaderColorLayer; });
    }
}

/// The layer that a project of Natron 2.5.0 saved as `option`, if it is named otherwise now, else an empty string.
/// ReadOIIO 2.0 named a layer after its part, view included ("depth.left.Z"), and rendered it in that view only: it is
/// now the layer without the view, in all the views that have it (LayerChannelIndexes::oldName). (Not found if other
/// channels of the part have the layer in their own names, e.g. depth.Zback in the part depth.left.)
static string
layerOfOldOption(const ViewsLayersMap& layersMap,
                 const string& option)
{
    for (const auto& view : layersMap) {
        const LayersMap& layers = view.second;
        for (std::size_t l = 0; l < layers.size(); ++l) {
            const string& oldName = layers[l].second.oldName;
            if (oldName.empty()) {
                continue;
            }
            // (all the channels of the part, which may be in several layers, e.g. of 4 channels)
            string oldOption = oldName + '.';
            for (std::size_t k = l; (k < layers.size()) && (layers[k].second.oldName == oldName); ++k) {
                for (const string& channel : layers[k].second.channelNames) {
                    oldOption += channel;
                }
            }
            if (oldOption == option) {
                return layers[l].first;
            }
        }
    }

    return string();
}

bool
ReadOIIOPlugin::buildOutputLayerMenu(const vector<ImageSpec>& subimages)
{
    assert(gHostSupportsMultiPlane && gHostSupportsDynamicChoices);

    vector<string> options, optionsLabel;

    // Protect the map until we finished building the menu
    IOAutoMutex lock(_outputLayerMenuMutex);
    _outputLayerMenu.clear();

    ViewsLayersMap layersMap;

    getLayers(subimages, &layersMap, &_outputLayerMenu);

    string viewsEncoded;
    for (std::size_t i = 0; i < layersMap.size(); ++i) {
        viewsEncoded.append(layersMap[i].first);
        if (i < layersMap.size() - 1) {
            viewsEncoded.push_back(',');
        }
    }

    _availableViews->setValue(viewsEncoded);

    /// Now build the choice options
    for (std::size_t i = 0; i < _outputLayerMenu.size(); ++i) {
        const string& layerName = _outputLayerMenu[i].first;
        string choice;
        if (layerName == kReaderColorLayer) {
            if (layerComponents(_outputLayerMenu[i].second.layer, &subimages) == ePixelComponentAlpha) {
                // (the only option name that is not the channels: in the projects of Natron 2.5.0, it was the option of
                // every Color layer of one channel, which now gets the option of its channel, e.g. Color.Y)
                choice = kReaderColorLayer ".Alpha";
            } else {
                choice.append(kReaderColorLayer ".");
                for (std::size_t j = 0; j < _outputLayerMenu[i].second.layer.channelNames.size(); ++j) {
                    choice.append(_outputLayerMenu[i].second.layer.channelNames[j]);
                }
            }
        } else if ((_outputLayerMenu[i].second.layer.channelNames.size() == 1) && (layerName == _outputLayerMenu[i].second.layer.channelNames[0])) {
            // Depth.Depth for instance
            for (std::size_t j = 0; j < _outputLayerMenu[i].second.layer.channelNames.size(); ++j) {
                choice.append(_outputLayerMenu[i].second.layer.channelNames[j]);
            }
        } else {
            choice.append(layerName);
            choice.push_back('.');
            for (std::size_t j = 0; j < _outputLayerMenu[i].second.layer.channelNames.size(); ++j) {
                choice.append(_outputLayerMenu[i].second.layer.channelNames[j]);
            }
        }

        string optionLabel;
        if (layersMap.size() > 1) {
            stringstream ss;
            ss << "Present in views: ";
            for (std::size_t j = 0; j < _outputLayerMenu[i].second.views.size(); ++j) {
                ss << _outputLayerMenu[i].second.views[j];
                if (j < _outputLayerMenu[i].second.views.size() - 1) {
                    ss << ", ";
                }
            }
            optionLabel = ss.str();
        }
        options.push_back(choice);
        optionsLabel.push_back(optionLabel);
        _outputLayerMenu[i].second.choiceOption = choice;
    }

    assert(options.size() == _outputLayerMenu.size());

    /// Actually build the menu
    _outputLayer->resetOptions(options, optionsLabel);

    /// synchronize with the value stored in the string param
    string valueStr;
    _outputLayerString->getValue(valueStr);
    if (valueStr.empty()) {
        int cur_i;
        _outputLayer->getValue(cur_i);
        if ((cur_i >= 0) && (cur_i < (int)options.size())) {
            valueStr = options[cur_i];
        } else if (!options.empty()) {
            // No choice but to change the choice value
            valueStr = options[0];
            _outputLayer->setValue(0);
        }
        _outputLayerString->setValue(valueStr);
    } else {
        int foundOption = -1;
        for (int i = 0; i < (int)options.size(); ++i) {
            if (options[i] == valueStr) {
                foundOption = i;
                break;
            }
        }
        // ReadOIIO 2.0, in Natron 2.5.0, named the option of a layer of more than 4 channels after all its channels
        // ("depth.RGBAZ", OIIO/ReadOIIO.cpp:1280-1285 at tag Natron-2.5.0) and read its first 4: that layer is now
        // split (getImageLayers(): "depth" for R, G, B, A, then "depth.2" for Z), and the old option selects the
        // first part, which has the same 4 channels. (A continuation renamed with '_', when the file has a layer
        // "depth.2" of its own, is not matched: the old option then falls back to the first one.)
        for (int i = 0; (foundOption == -1) && (i < (int)options.size()); ++i) {
            const string& layerName = _outputLayerMenu[i].first;
            if ((layerName == kReaderColorLayer) || (_outputLayerMenu[i].second.layer.channelNames.size() != kReaderMaxPlaneChannels)) {
                continue;
            }
            string oldChoice = layerName + '.';
            std::size_t parts = 0; // the layer and its continuations, layerName.2, layerName.3...
            while (((std::size_t)i + parts < _outputLayerMenu.size())
                   && ((parts == 0) || (_outputLayerMenu[i + parts].first == layerName + '.' + std::to_string(parts + 1)))) {
                for (const string& channel : _outputLayerMenu[i + parts].second.layer.channelNames) {
                    oldChoice += channel;
                }
                ++parts;
            }
            if ((parts > 1) && (oldChoice == valueStr)) {
                foundOption = i;
                _outputLayerString->setValue(options[i]);
            }
        }
        if (foundOption == -1) {
            const string layerName = layerOfOldOption(layersMap, valueStr);
            for (int i = 0; !layerName.empty() && (i < (int)options.size()); ++i) {
                if (_outputLayerMenu[i].first == layerName) {
                    foundOption = i;
                    _outputLayerString->setValue(options[i]);
                    break;
                }
            }
        }
        if (foundOption != -1) {
            _outputLayer->setValue(foundOption);
        } else if (!options.empty()) { // (an empty menu has no first option: the params are kept)
            // (ReadOIIO 2.0, in Natron 2.5.0, named every Color layer of one channel "Color.Alpha": that option is
            // now Color.Y, Color.R...)
            const bool colorAlphaGone = (valueStr == kReaderColorLayer ".Alpha") && (_outputLayerMenu[0].first == kReaderColorLayer)
                && (_outputLayerMenu[0].second.layer.channelNames.size() == 1);
            _outputLayer->setValue(0);
            _outputLayerString->setValue(options[0]);

            return colorAlphaGone;
        }
    }

    return false;
} // buildOutputLayerMenu

// Whether ReadOIIO reads a later subimage `spec` of a file, after the first (#563): only if it has an oiio:subimagename
// or a view of its own (the parts of an OpenEXR file, the layers of a PSD file, the views of a stereo file). A repeated
// name is a layer too, which getImageLayers() names Part1.<name>, as Natron 2.5.0 did. The others are not layers, and
// are not read: the pages of a TIFF file (also the reduced pages of a pyramid TIFF file), the frames of an animated GIF,
// WebP or HEIF file, the other icons of an ICO file. ReadOIIO reads the first page of a multi-resolution file, and at
// render scales below 1 its MIP levels if OpenImageIO reports them (getFrameBoundsAndMipmapLevel(), #73); else
// GenericReader downscales it.
static bool
isLayerSubimage(const ImageSpec& spec)
{
    return !spec.get_string_attribute("oiio:subimagename").empty() || !spec.get_string_attribute("view").empty();
}

// The specs of the subimages of img that ReadOIIO reads: the first, and the later ones that are layers
// (isLayerSubimage(), #563); and, if fileSubimages is not null, the index of each of them in the file
static void
getSpecsFromImageInput(ImageInput& img,
                       vector<ImageSpec>* subimages,
                       vector<int>* fileSubimages = nullptr)
{
    subimages->clear();
    if (fileSubimages) {
        fileSubimages->clear();
    }
    int subImageIndex = 0;
    while (img.seek_subimage(subImageIndex, 0)) {
        const ImageSpec& spec = img.spec();
        if ((subImageIndex == 0) || isLayerSubimage(spec)) {
            subimages->push_back(spec);
            if (fileSubimages) {
                fileSubimages->push_back(subImageIndex);
            }
        }
        ++subImageIndex;
#ifndef OFX_READ_OIIO_SUPPORTS_SUBIMAGES
        break;
#endif
    }
    // clear the error of the failed seek past the last subimage, which is expected: else it would be the message of
    // the next read error (#242)
    (void)img.geterror();
}

void
ReadOIIOPlugin::getSpecs(const string& filename,
                         vector<ImageSpec>* subimages,
                         string* error,
                         std::unique_ptr<ImageInput>* openImage,
                         vector<int>* fileSubimages) const
{
    subimages->clear();
    {
        std::unique_ptr<ImageInput> img = openWithConfig(filename, error);
        if (!img) {
            return;
        }
        getSpecsFromImageInput(*img, subimages, fileSubimages);
        if (openImage && !subimages->empty()) {
            *openImage = std::move(img);
        } else {
            img->close();
        }
    }
    if (subimages->empty()) {
        if (error) {
            *error = "Cannot open file " + filename;
        }

        return;
    }
    // (a deep subimage is read flattened, see readFlattenedDeep())
}

void
ReadOIIOPlugin::checkChoiceParams(double time)
{
    // (the Output Layer fails in decodePlane(); the raw params use their defaults, see getConfig())
    checkChoiceValue(*this, *_edgePixels, _edgePixels->getValue()); // (read as decodePlane() reads it)
    GenericReaderPlugin::checkChoiceParams(time);
}

/**
 * @brief Restore any state from the parameters set
 * Called from createInstance() and changedParam() (via changedFilename()), must restore the
 * state of the Reader, such as Choice param options, data members and non-persistent param values.
 * We don't do this in the ctor of the plug-in since we can't call virtuals yet.
 * Any derived implementation must call GenericReaderPlugin::restoreStateFromParams() first
 **/
void
ReadOIIOPlugin::restoreStateFromParams()
{
    const bool fromCreateInstance = !stateRestored(); // (before GenericReaderPlugin::restoreStateFromParams() sets it)
    GenericReaderPlugin::restoreStateFromParams();

    /// http://openfx.sourceforge.net/Documentation/1.3/ofxProgrammingReference.html#SettingParams
    /// The Create instance action is in the list of actions where you can set param values

    string filename;
    _fileParam->getValueAtTime(_firstFrame->getValue(), filename); // the time in _fileParam is the *file* time
    if (filename.empty()) {
        return;
    }
    vector<ImageSpec> subimages;
    getSpecs(filename, &subimages);

    if (subimages.empty()) {
        return;
    }

    // (the layer params only exist if the host supports dynamic choices and multi-plane effects)
    if (gHostSupportsDynamicChoices && gHostSupportsMultiPlane) {
        const bool colorAlphaGone = buildOutputLayerMenu(subimages);
        if (fromCreateInstance && colorAlphaGone && (getOutputComponents() == ePixelComponentAlpha)) {
            // A Read of a project saved by ReadOIIO 2.0 (Natron 2.5.0), whose file is one channel that is not alpha
            // (a grey file, an OpenEXR Y, R, G or B; not a lone Z or mask, whose option, e.g. depth.Z, is unchanged):
            // it was guessed Alpha, with Output Layer "Color.Alpha". It now outputs RGB, as a new Read of the file
            // does, else a host that maps Alpha to (0, 0, 0, a) in a color input shows it black. Only when the project
            // is restored: after a file change, Output Components are the user's choice. A host that loads the saved
            // values again after createInstance undoes this (Natron's Read node,
            // https://github.com/NatronGitHub/Natron/issues/2407).
            setOutputComponents(ePixelComponentRGB);
        }
    }

    // Only support tiles if tile size is set
    const ImageSpec& spec = subimages[0];
    int width = /*spec.width == 0 ? spec.full_width :*/ spec.width;
    int height = /*spec.height == 0 ? spec.full_height :*/ spec.height;
    setSupportsTiles(spec.tile_width != 0 && spec.tile_width != width && spec.tile_height != 0 && spec.tile_height != height);

    // Show these parameters only for the formats that have a display window. ImageInput has no supports() query for
    // it, ImageOutput has one (#335): EXR, DPX and RLA (OpenImageIO 3.1.17 exroutput.cpp:525, dpxoutput.cpp:37,
    // rlaoutput.cpp:120).
    const std::unique_ptr<ImageOutput> output = createFormatOutput(filename);
    const bool supportsDisplayWindow = output && output->supports("displaywindow");
    _edgePixels->setIsSecretAndDisabled(!supportsDisplayWindow);
    _offsetNegativeDispWindow->setIsSecretAndDisabled(!supportsDisplayWindow);
}

// The color space of a file that has none (or an unknown one), from its bit depth:
// sRGB for 8-bit images, Rec709 for 10-bits, 12-bits or 16-bits integer images (KodakLog for Cineon and DPX),
// Linear for anything else
static const char*
colorSpaceFromBitDepth(const string& filename,
                       const ImageSpec& imagespec)
{
    switch (imagespec.format.basetype) {
    case TypeDesc::UCHAR:
    case TypeDesc::CHAR:
        return "sRGB";
    case TypeDesc::USHORT:
    case TypeDesc::SHORT:
        // (by extension: OpenImageIO has no query for the usual transfer function of a format, #335)
        if (endsWith(filename, ".cin") || endsWith(filename, ".dpx") || endsWith(filename, ".CIN") || endsWith(filename, ".DPX")) {
            // Cineon or DPX file
            return "KodakLog";
        }
        return "Rec709";
    default:
        return "Linear";
    }
}

// What guessColorspace() reads of a spec: its format, number of channels, and colorspace attributes (not the
// other metadata, e.g. an ICC profile or EXIF, which can be large), for the spec that
// getFrameBoundsAndMipmapLevel() keeps
static ImageSpec
colorspaceSpec(const ImageSpec& spec)
{
    ImageSpec slim(spec.format);
    slim.nchannels = spec.nchannels;
    for (const char* name : { "oiio:ColorSpace", "photoshop:ICCProfile", "oiio:Gamma" }) {
        if (const ParamValue* value = spec.find_attribute(name)) {
            slim.extra_attribs.push_back(*value);
        }
    }

    return slim;
}

// The warning for a file whose colorspace fileColorspace is not in the OCIO config (#644): it is read as colorspace
static string
unconvertedColorspaceWarning(const string& fileColorspace,
                             const string& colorspace)
{
    return "The colorspace of the file, " + fileColorspace + ", is not in the OCIO config: its colors are read as "
        + colorspace + ", without conversion (e.g. of their primaries). Use an OCIO config that has it, or set the File "
        + "Colorspace.";
}

#ifdef OFX_IO_USING_OCIO
// The colorspace of the OCIO config for name (sRGB, Linear, Rec709, KodakLog, AdobeRGB: the colorspace names of
// OpenImageIO 2 that guessColorspace() uses; it resolves GammaCorrected before): GenericOCIO::colorspaceNameInConfig(),
// the usual names of the usual configs, or an empty string if the config has none (never a colorspace that the config
// lacks)
static string
configColorspace(const GenericOCIO& ocio,
                 const char* name)
{
    const string colorspace = ocio.colorspaceNameInConfig(name);

    return ocio.hasColorspace(colorspace.c_str()) ? colorspace : string();
}
#endif // OFX_IO_USING_OCIO

string
ReadOIIOPlugin::getPersistentWarning(const string& filename,
                                     double time) const
{
#ifdef OFX_IO_USING_OCIO
    if (_inputSpaceSet->getValue()) {
        // (the user set the Input Colorspace)
        return string();
    }
    ImageSpec spec;
    {
        std::lock_guard<std::mutex> lock(_lastSpecMutex);
        if (_lastSpecFilename == filename) {
            spec = _lastSpec;
        }
    }
    if (spec.nchannels == 0) {
        vector<ImageSpec> subimages;
        getSpecs(filename, &subimages);
        if (subimages.empty()) {
            return string();
        }
        spec = subimages[0];
    }
    string defaultColorspace;
    _ocio->getNewInputColorspace(defaultColorspace);
    const ColorspaceGuess guess = guessColorspace(filename, spec, defaultColorspace);
    if (guess.unconverted.empty()) {
        return string();
    }
    string inputSpace;
    _ocio->getInputColorspaceAtTime(time, inputSpace);
    if (inputSpace != guess.colorspace) {
        // (not the guess: e.g. the colorspace in the file name, see GenericReaderPlugin::changedFilename())
        return string();
    }

    return unconvertedColorspaceWarning(guess.unconverted, guess.colorspace);
#else
    (void)filename;
    (void)time;

    return string();
#endif
}

ReadOIIOPlugin::ColorspaceGuess
ReadOIIOPlugin::guessColorspace(const string& filename,
                                const ImageSpec& imagespec,
                                const string& defaultColorspace) const
{
    ColorspaceGuess guess { defaultColorspace, string() };
    /// find-out the image color-space
    const ParamValue* colorSpaceValue = imagespec.find_attribute("oiio:ColorSpace", TypeDesc::STRING);
    const string fileColorspace = colorSpaceValue ? colorSpaceValue->get_string() : string();
    const ParamValue* photoshopICCProfileValue = imagespec.find_attribute("photoshop:ICCProfile", TypeDesc::STRING);

    // photoshop:ICCProfile: "HDTV (Rec. 709)"

#ifdef OFX_IO_USING_OCIO
    // make sure the OCIO config is const
    GenericOCIO const* ocio = _ocio.get();
#endif

    // we found a color-space hint, use it to do the color-space conversion
    const char* colorSpaceStr = NULL;
    // the ICC profile of the file, if colorSpaceStr comes from it
    string iccColorspace;
    float gamma = imagespec.get_float_attribute("oiio:Gamma");
    if (colorSpaceValue) {
        colorSpaceStr = fileColorspace.c_str();
        // OpenImageIO 3 names the color spaces with the color interop IDs (e.g. srgb_rec709_scene), OpenImageIO 2
        // with sRGB, Linear, GammaCorrected (and oiio:Gamma), AdobeRGB...: map the usual ones to the latter, which
        // are mapped to the color spaces of the usual OCIO configs below, unless the config has them
        bool hasIt = false;
#ifdef OFX_IO_USING_OCIO
        hasIt = colorSpaceStr && ocio->hasColorspace(colorSpaceStr);
        if (colorSpaceStr && !hasIt) {
            // a config without that name, alias or role, but with the same colorspace (#644): e.g. lin_p3d65_scene,
            // the HDR image of an Ultra HDR JPEG file, or srgb_rec709_scene, an 8-bit file of OpenImageIO 3, in a
            // config of OCIO 2 colorspaces ("Linear P3-D65", "sRGB - Texture")
            const string equivalent = ocio->equivalentColorspace(colorSpaceStr);
            if (!equivalent.empty()) {
                guess.colorspace = equivalent;

                return guess;
            }
        }
#endif
        if (colorSpaceStr && !hasIt) {
            const string cs = colorSpaceStr;
            if (cs == "srgb_rec709_scene" || cs == "srgb_rec709_display" || cs == "srgb" || cs == "srgb_texture" || cs == "srgb_tx") {
                colorSpaceStr = "sRGB";
            } else if (cs == "lin_rec709_scene" || cs == "lin_rec709" || cs == "lin_srgb" || cs == "linear") {
                colorSpaceStr = "Linear";
            } else if (cs == "g22_adobergb_scene" || cs == "g22_adobergb_display") {
                colorSpaceStr = "AdobeRGB";
            } else if ((cs.size() >= 10) && (cs[0] == 'g') && std::isdigit((unsigned char)cs[1]) && std::isdigit((unsigned char)cs[2])
                       && (cs.compare(3, 7, "_rec709") == 0) && ((cs.size() == 10) || (cs[10] == '_'))) {
                // g<NN>_rec709[_scene|_display]: gamma NN/10 (g18, g22, g24...)
                colorSpaceStr = "GammaCorrected";
                gamma = ((cs[1] - '0') * 10 + (cs[2] - '0')) / 10.f;
            } else if ((cs != "sRGB") && (cs != "Linear") && (cs != "GammaCorrected") && (cs != "AdobeRGB")
                       && (cs != "Rec709") && (cs != "KodakLog")) {
                // another name that the config has no equivalent of (e.g. lin_p3d65_scene or lin_rec2020_scene in a
                // config of OCIO 1 colorspaces, pq_rec2020_display): guess from the bit depth below, as for a file
                // without a color space, and warn that its colors are not converted (#644)
                guess.unconverted = cs;
                colorSpaceStr = NULL;
            }
        }
    } else if (photoshopICCProfileValue) {
        // (an XMP property, e.g. of a TIFF file written by Photoshop)
        const char* ICCProfileStr = *(const char**)photoshopICCProfileValue->data();
        if (!strcmp(ICCProfileStr, "HDTV (Rec. 709)") || !strcmp(ICCProfileStr, "SDTV NTSC") || !strcmp(ICCProfileStr, "SDTV PAL") || !strcmp(ICCProfileStr, "HDTV (Rec. 709) 16-235") || !strcmp(ICCProfileStr, "SDTV NTSC 16-235") || !strcmp(ICCProfileStr, "SDTV PAL 16-235")) {
            colorSpaceStr = "Rec709";
        } else if (!strcmp(ICCProfileStr, "sRGB IEC61966-2.1")) {
            colorSpaceStr = "sRGB";
        } else if (!strcmp(ICCProfileStr, "Universal Camera Film Printing Density")) {
            colorSpaceStr = "KodakLog";
        }
        if (colorSpaceStr) {
            // (for the warning below, if the config lacks it)
            iccColorspace = ICCProfileStr;
        }
    }
    if (!colorSpaceStr) {
        // no colorspace... we'll probably have to try something else, then.
        // we set the following defaults:
        // sRGB for 8-bit images
        // Rec709 for 10-bits, 12-bits or 16-bits integer images
        // Linear for anything else
        colorSpaceStr = colorSpaceFromBitDepth(filename, imagespec);
    }
    if (colorSpaceStr) {
        if (colorSpaceStr && !strcmp(colorSpaceStr, "GammaCorrected")) {
            if (endsWith(filename, ".cin") || endsWith(filename, ".CIN")) {
                // Cineon files (e.g. Kodak Digital LAD, see link below) get wrongly attributed
                // a GammaCorrected colorspace <https://github.com/OpenImageIO/oiio/issues/1463>
                // The standard Kodak DLAD images get gamma=0 for example:
                // http://motion.kodak.com/motion/support/technical_information/lab_tools_and_techniques/digital_lad/default.htm
                // Digital_LAD_cin/Digital_LAD_2048x1556.cin gets oiio:Gamma: 0
                // Nuke_BasicWorkflows_Media/BasicWorkflows_ColourManagement/COLOR MANAGEMENT/Source Pics/clouds.cin gets oiio:Gamma: 1
                // Nuke_BasicWorkflows_Media/BasicWorkflows_ColourManagement/COLOR MANAGEMENT/Source Pics/greenscreen_boy.cin gets oiio:Gamma: 4.6006e-41
                // all these files are in reality log-encoded.
                colorSpaceStr = "KodakLog";
            } else if (std::fabs(gamma - 1.8) < 0.01) {
#ifdef OFX_IO_USING_OCIO
                if (ocio->hasColorspace("Gamma1.8")) {
                    // nuke-default
                    guess.colorspace = "Gamma1.8";
                    colorSpaceStr = NULL;
                }
#endif
            } else if (std::fabs(gamma - 2.2) < 0.01) {
#ifdef OFX_IO_USING_OCIO
                if (ocio->hasColorspace("Gamma2.2")) {
                    // nuke-default
                    guess.colorspace = "Gamma2.2";
                    colorSpaceStr = NULL;
                } else if (ocio->hasColorspace("VD16")) {
                    // VD16 in blender
                    guess.colorspace = "VD16";
                    colorSpaceStr = NULL;
                } else if (ocio->hasColorspace("vd16")) {
                    // vd16 in spi-anim and spi-vfx
                    guess.colorspace = "vd16";
                    colorSpaceStr = NULL;
                } else
#endif
                {
                    colorSpaceStr = "sRGB";
                }
            }
            if (colorSpaceStr && !strcmp(colorSpaceStr, "GammaCorrected")) {
                // another gamma (e.g. 2.4), or no Gamma1.8 color space in the config: guess from the bit depth
                if (fileColorspace == "GammaCorrected") {
                    // (OpenImageIO 2: the gamma is oiio:Gamma)
                    std::ostringstream oss;
                    oss << fileColorspace << " (gamma " << gamma << ')';
                    guess.unconverted = oss.str();
                } else {
                    guess.unconverted = fileColorspace;
                }
                colorSpaceStr = colorSpaceFromBitDepth(filename, imagespec);
            }
        }
    }
    if (colorSpaceStr) {
        // (not already a colorspace of the config, e.g. Gamma1.8 above)
#ifdef OFX_IO_USING_OCIO
        string colorspace = configColorspace(*ocio, colorSpaceStr);
        if (colorspace.empty()) {
            // a colorspace that the config lacks (e.g. AdobeRGB in nuke-default, or Rec709 in a config without a Rec. 709
            // curve; a colorspace that is not in the config would make rendering fail): guess from the bit depth, as for
            // an unknown gamma above, and warn that its colors are not converted
            if (guess.unconverted.empty()) {
                guess.unconverted = colorSpaceValue ? fileColorspace : iccColorspace;
            }
            const char* const bitDepthGuess = colorSpaceFromBitDepth(filename, imagespec);
            if (strcmp(bitDepthGuess, colorSpaceStr) != 0) {
                // (else the config lacks it too)
                colorspace = configColorspace(*ocio, bitDepthGuess);
            }
        }
        if (!colorspace.empty()) {
            // (else keep the default one)
            guess.colorspace = colorspace;
        }
#else
        guess.colorspace = colorSpaceStr;
#endif // OFX_IO_USING_OCIO
    }

    return guess;
} // ReadOIIOPlugin::guessColorspace

/**
 * @brief Called when the input image/video file changed.
 *
 * returns true if file exists and parameters successfully guessed, false in case of error.
 *
 * This function is only called once: when the filename is first set.
 *
 * Besides returning colorspace, premult, components, and componentcount, if it returns true
 * this function may also set extra format-specific parameters using Param::setValue.
 * The parameters must not be animated, since their value must remain the same for a whole sequence.
 *
 * You shouldn't do any strong processing as this is called on the main thread and
 * the getRegionOfDefinition() and  decode() should open the file in a separate thread.
 *
 * The colorspace may be set if available, else a default colorspace is used.
 *
 * You must also return the premultiplication state and pixel components of the image.
 * When reading an image sequence, this is called only for the first image when the user actually selects the new sequence.
 **/
bool
ReadOIIOPlugin::guessParamsFromFilename(const string& filename,
                                        string* colorspace,
                                        PreMultiplicationEnum* filePremult,
                                        PixelComponentEnum* components,
                                        int* componentCount)
{
    string error;

    vector<ImageSpec> subimages;
    getSpecs(filename, &subimages, &error);

    if (subimages.empty()) {
        // setPersistentMessage(Message::eMessageError, "", error);

        return false;
    }

    // (the warning that the colors are not converted, if any, is set once GenericReader has set the Input Colorspace,
    // see getPersistentWarning())
    *colorspace = guessColorspace(filename, subimages[0], *colorspace).colorspace;

    ViewsLayersMap layersMap;
    LayersUnionVect layersUnion;
    getLayers(subimages, &layersMap, &layersUnion);

    if (layersUnion.empty()) {
        *components = ePixelComponentNone;
    } else {
        *components = layerComponents(layersUnion[0].second.layer, &subimages);
        switch (*components) {
        case ePixelComponentAlpha:
            *componentCount = 1;
            break;
        case ePixelComponentXY:
            *componentCount = 2;
            break;
        case ePixelComponentRGB:
            *componentCount = 3;
            break;
        case ePixelComponentRGBA:
            // (also a grey or color channel and alpha, and a layer of more than four channels)
            *componentCount = 4;
            break;
        default:
            *componentCount = 0;
            break;
        }
        //*componentCount = subimages[0].nchannels;
    }

    if ((*components != ePixelComponentRGBA) && (*components != ePixelComponentAlpha)) {
        *filePremult = eImageOpaque;
    } else {
        bool unassociatedAlpha = subimages[0].get_int_attribute("oiio:UnassociatedAlpha", 0);
        if (unassociatedAlpha) {
            *filePremult = eImageUnPreMultiplied;
        } else {
            *filePremult = eImagePreMultiplied;
        }
    }

    return true;
} // ReadOIIOPlugin::guessParamsFromFilename

void
ReadOIIOPlugin::getConfig(ImageSpec* config) const
{
    // Always keep unassociated alpha.
    // Don't let OIIO premultiply, because if the image is 8bits,
    // it multiplies in 8bits (see TIFFInput::unassalpha_to_assocalpha()),
    // which causes a lot of precision loss.
    // see also https://github.com/OpenImageIO/oiio/issues/960
    config->attribute("oiio:UnassociatedAlpha", 1);

    // Ask for the reduced resolutions that a decoder can make (JPEG 2000, JPEG, RAW) as MIP levels (#73), which
    // getFrameBoundsAndMipmapLevel() may then read at render scales below 1 (RAW's only for a Bayer or X-Trans CFA,
    // rawFileHasBayerOrXTransCfa(), #647, #704). Level 0 is read as without the hint. Only an OpenImageIO with Natron's
    // patches knows it (NatronGitHub/Natron#2622, openfx-io #632); the others ignore it.
    config->attribute(kOIIOReducedResolutions, 1);

    if (_rawAutoBright->getValue()) {
        config->attribute("raw:auto_bright", 1);
    }

    if (!_rawUseCameraWB->getValue()) {
        config->attribute("raw:use_camera_wb", 0);
    }

    config->attribute("raw:adjust_maximum_thr", (float)_rawAdjustMaximumThr->getValue());

    // Add "raw:user_sat" configuration attribute to the reader. (OpenImageIO #1666)
    // Set camera maximum value if "raw:user_sat" is not 0
    // user_sat is used to set sensor saturation (max possible) value.
    int rawUserSat = _rawUserSat->getValue();
    if (rawUserSat > 0) {
        config->attribute("raw:user_sat", rawUserSat);
    }

    // Check to see if the user has explicitly set the output colorspace primaries
    const char* cs = NULL;
    // (these fixed menus use their defaults for a value out of range, rather than fail the render: they apply only to
    // raw files, and are visible for every file)
    const RawOutputColorEnum rawOutputColor = ofxsChoiceToEnum(_rawOutputColor->getValue(), eRawOutputColorLast).value_or(eRawOutputColorSRGB);
    switch (rawOutputColor) {
    case eRawOutputColorRaw:
        cs = "raw";
        break;
    case eRawOutputColorSRGB:
    default:
        cs = "sRGB";
        break;
    case eRawOutputColorAdobe:
        cs = "Adobe";
        break;
    case eRawOutputColorWide:
        cs = "Wide";
        break;
    case eRawOutputColorProPhoto:
        cs = "ProPhoto";
        break;
    case eRawOutputColorXYZ:
        cs = "XYZ";
        break;
    case eRawOutputColorACES:
        cs = "ACES";
        break;
    }
    if (cs != NULL) {
        config->attribute("raw:ColorSpace", cs);
    }

    // Use embedded color profile. Values mean:
    // 0: do not use embedded color profile
    // 1 (default): use embedded color profile (if present) for DNG files
    //    (always), for other files only if use_camera_wb is set.
    // 3: use embedded color data (if present) regardless of white
    //    balance setting.
    const RawUseCameraMatrixEnum rawUseCameraMatrix = ofxsChoiceToEnum(_rawUseCameraMatrix->getValue(), eRawUseCameraMatrixForce).value_or(eRawUseCameraMatrixDefault);
    switch (rawUseCameraMatrix) {
    case eRawUseCameraMatrixNone:
        config->attribute("raw:use_camera_matrix", 0);
        break;
    case eRawUseCameraMatrixDefault:
        config->attribute("raw:use_camera_matrix", 1);
        break;
    case eRawUseCameraMatrixForce:
        config->attribute("raw:use_camera_matrix", 3);
        break;
    }

    // Exposure adjustment
    double rawExposure = _rawExposure->getValue();
    if (rawExposure != 1.) {
        config->attribute("raw:Exposure", (float)rawExposure);
    }

    // Chromatic Aberration
    // see:
    // https://github.com/NatronGitHub/Natron/issues/309
    // https://github.com/OpenImageIO/oiio/issues/2029
    // https://github.com/OpenImageIO/oiio/pull/2030
    // Correction of chromatic aberrations; the only specified values are
    // - the red multiplier
    // - the blue multiplier.
    OfxPointD rawAber = _rawAber->getValue();
    if (rawAber.x != 1. || rawAber.y != 1.) {
        float floats[2] = { (float)rawAber.x, (float)rawAber.y };
        config->attribute("raw:aber", TypeDesc(TypeDesc::FLOAT, 2), &floats[0]);
    }

    // Highlight adjustment
    // (0=clip, 1=unclip, 2=blend, 3+=rebuild)
    // LibRaw offers several algorithms for restoring highlight clippings — Solid White, Unclip, Blend, and Rebuild
    // Default is here to consider highlights (read: part of your images that are burned due to the inability of your camera to capture the highlights) as plain / solid white (solid white option). You can get some fancy results with the unclip option which will paint the highlights in various pinks. At last you can try to consider recovering some parts of the missing information from the highlights (reconstruct option).

    // This is possible because the blue pixels tends to saturate less quickly than the greens and the reds. digiKam/dcraw will try to reconstruct the missing green and red colors from the remaining none saturated blue pixels. Of course here everything is a question of tradeoff between how much color or white you want.

    // If you select Reconstruct as the option, you will be given the choice to set a level. A value of 3 is a compromise and can/should be adapted on a per image basis.
    const RawHighlightModeEnum rawHighlightMode = ofxsChoiceToEnum(_rawHighlightMode->getValue(), eRawHighlightModeRebuild).value_or(eRawHighlightModeClip);
    if (rawHighlightMode != eRawHighlightModeClip) {
        if (rawHighlightMode != eRawHighlightModeRebuild) {
            config->attribute("raw:HighlightMode", (int)rawHighlightMode);
        } else {
            // rebuild level, from 0 to 7
            int rawHighlightRebuildLevel = (std::max)(0, (std::min)(_rawHighlightRebuildLevel->getValue(), 7));
            config->attribute("raw:HighlightMode", (int)rawHighlightMode + rawHighlightRebuildLevel);
        }
    }

    // Interpolation quality
    // note: LibRaw must be compiled with demosaic pack GPL2 to use demosaic
    // algorithms 5-9. It must be compiled with demosaic pack GPL3 for
    // algorithm 10 (AMAzE). These packs exist only for a LibRaw
    // patched to restore them (LIBRAW_HAS_DEMOSAIC_GPL_CAPS).
    // The menu only lists algorithms reported as available by
    // getLibRawDemosaicCaps(); if LibRaw is asked for one it lacks anyway, it
    // will silently use option 3 - AHD.
    int rawDemosaic = _rawDemosaic->getValue();
    const char* d = NULL;
    // out-of-range values (e.g. from a project saved with another LibRaw build) use AHD: libraw_demosaic[] holds the
    // options of the menu, which may be fewer than eRawDemosaicCount (the entries after them are 0, None)
    RawDemosaicEnum demosaic = ((rawDemosaic >= 0) && (rawDemosaic < _rawDemosaic->getNOptions()) && (rawDemosaic < eRawDemosaicCount)) ? libraw_demosaic[rawDemosaic] : eRawDemosaicAHD;
    switch (demosaic) {
    case eRawDemosaicNone:
        d = "none";
        break;
    case eRawDemosaicLinear:
        d = "linear";
        break;
    case eRawDemosaicVNG:
        d = "VNG";
        break;
    case eRawDemosaicPPG:
        d = "PPG";
        break;
    case eRawDemosaicAHD:
    default:
        d = "AHD";
        break;
    case eRawDemosaicDCB:
        d = "DCB";
        break;
    case eRawDemosaicAHDMod:
        d = "AHD-Mod";
        break;
    case eRawDemosaicAFD:
        d = "AFD";
        break;
    case eRawDemosaicVCD:
        d = "VCD";
        break;
    case eRawDemosaicMixed:
        d = "Mixed";
        break;
    case eRawDemosaicLMMSE:
        d = "LMMSE";
        break;
    case eRawDemosaicAMaZE:
        d = "AMaZE";
        break;
    case eRawDemosaicDHT:
        d = "DHT";
        break;
    case eRawDemosaicAAHD:
        d = "AAHD";
        break;
    }
    if (d != NULL) {
        config->attribute("raw:Demosaic", d);
    }
}

std::unique_ptr<ImageInput>
ReadOIIOPlugin::openFile(const string& filename,
                         vector<ImageSpec>* subimages,
                         vector<int>* fileSubimages)
{
    string error;
    std::unique_ptr<ImageInput> img = openWithConfig(filename, &error);
    if (!img) {
        setPersistentMessage(Message::eMessageError, "", error);
        throwSuiteStatusException(kOfxStatFailed);
    }
    getSpecsFromImageInput(*img, subimages, fileSubimages);

    return img;
}

std::unique_ptr<ImageInput>
ReadOIIOPlugin::openWithConfig(const string& filename,
                               string* error) const
{
    // use the right config
    ImageSpec config;
    getConfig(&config);

    std::unique_ptr<ImageInput> img = openImageInput(filename, &config);
    if (!img) {
        // (OIIO::geterror() also clears OpenImageIO's pending error, else it would be the message of a later error)
        const string oiioError = OIIO::geterror();
        if (error) {
            *error = "Cannot open file " + filename + (oiioError.empty() ? "" : ": " + oiioError);
        }
    }

    return img;
}

void
ReadOIIOPlugin::getOIIOChannelIndexesFromLayerName(const string& filename,
                                                   int view,
                                                   const string& layerName,
                                                   PixelComponentEnum pixelComponents,
                                                   const vector<ImageSpec>& subimages,
                                                   vector<int>& channels,
                                                   int& numChannels,
                                                   int& subImageIndex)
{
    ViewsLayersMap layersMap;

    getLayers(subimages, &layersMap, 0);

    /// Find the view
    string viewName = getViewName(view);
    ViewsLayersMap::const_iterator foundView = findImageView(layersMap, viewName, view);

    int foundLayer = -1;
    for (std::size_t i = 0; i < foundView->second.size(); ++i) {
        if (foundView->second[i].first == layerName) {
            foundLayer = (int)i;
            break;
        }
    }
    if (foundLayer == -1) {
        stringstream ss;
        ss << "Could not find layer " << layerName << " in view " << viewName << " in " << filename;
        setPersistentMessage(Message::eMessageError, "", ss.str());
        throwSuiteStatusException(kOfxStatFailed);

        return;
    }

    const vector<int>& layerChannels = foundView->second[foundLayer].second.channelIndexes;
    subImageIndex = foundView->second[foundLayer].second.subImageIdx;

    const LayerChannelIndexes& layer = foundView->second[foundLayer].second;
    // A layer of one channel, or of a grey or color channel and alpha (e.g. Y and A of a PNG or TIFF file): its color
    // channels by the name of the channel (singleChannelKind()), and its alpha
    const int alphaIndex = colorAndAlphaIndex(layer, &subimages);
    const int colorIndex = (alphaIndex >= 0) ? 1 - alphaIndex : ((layerChannels.size() == 1) ? 0 : -1);
    std::array<int, 3> singleRGB = { 0, 0, 0 };
    int singleAlpha = (alphaIndex >= 0) ? layerChannels[alphaIndex] + kXChannelFirst : 1;
    if (colorIndex >= 0) {
        const SingleChannelEnum kind = layerChannelKind(layer, colorIndex, &subimages);
        singleRGB = singleChannelRGB(kind, layerChannels[colorIndex] + kXChannelFirst);
        if (kind == eSingleChannelAlpha) {
            // (one channel, alpha: no color)
            singleAlpha = layerChannels[colorIndex] + kXChannelFirst;
        }
    }

    switch (pixelComponents) {
    case ePixelComponentRGBA:
        numChannels = 4;
        channels.resize(numChannels);
        if (colorIndex >= 0) {
            channels[0] = singleRGB[0];
            channels[1] = singleRGB[1];
            channels[2] = singleRGB[2];
            channels[3] = singleAlpha;
        } else if (layerChannels.size() == 2) {
            channels[0] = layerChannels[0] + kXChannelFirst;
            channels[1] = layerChannels[1] + kXChannelFirst;
            channels[2] = 0;
            channels[3] = 1;
        } else if (layerChannels.size() == 3) {
            channels[0] = layerChannels[0] + kXChannelFirst;
            channels[1] = layerChannels[1] + kXChannelFirst;
            channels[2] = layerChannels[2] + kXChannelFirst;
            channels[3] = 1;
        } else {
            channels[0] = layerChannels[0] + kXChannelFirst;
            channels[1] = layerChannels[1] + kXChannelFirst;
            channels[2] = layerChannels[2] + kXChannelFirst;
            channels[3] = layerChannels[3] + kXChannelFirst;
        }
        break;
    case ePixelComponentRGB:
        numChannels = 3;
        channels.resize(numChannels);
        if (colorIndex >= 0) {
            channels[0] = singleRGB[0];
            channels[1] = singleRGB[1];
            channels[2] = singleRGB[2];
        } else if (layerChannels.size() == 2) {
            channels[0] = layerChannels[0] + kXChannelFirst;
            channels[1] = layerChannels[1] + kXChannelFirst;
            channels[2] = 0;
        } else if (layerChannels.size() >= 3) {
            channels[0] = layerChannels[0] + kXChannelFirst;
            channels[1] = layerChannels[1] + kXChannelFirst;
            channels[2] = layerChannels[2] + kXChannelFirst;
        }
        break;
    case ePixelComponentXY: {
        numChannels = 2;
        channels.resize(numChannels);
        channels[0] = layerChannels[0] + kXChannelFirst;
        if (layerChannels.size() == 1) {
            channels[1] = layerChannels[0] + kXChannelFirst;
        } else if ((layerChannels.size() == 2) || (layerChannels.size() == 3)) {
            channels[1] = layerChannels[1] + kXChannelFirst;
        } else {
            channels[1] = layerChannels[3] + kXChannelFirst;
        }
        break;
    }
    case ePixelComponentAlpha:
        numChannels = 1;
        channels.resize(numChannels);
        if (layerChannels.size() == 1) {
            channels[0] = layerChannels[0] + kXChannelFirst;
        } else if (layerChannels.size() == 2) {
            // its alpha if exactly one of its channels is alpha, else 1 (e.g. uv), as for 3 channels and in RGBA: a
            // layer without alpha is opaque (#741: it was its first channel)
            channels[0] = singleAlpha;
        } else if (layerChannels.size() == 3) {
            channels[0] = 1;
        } else if (layerChannels.size() == 4) {
            channels[0] = layerChannels[3] + kXChannelFirst;
        }
        break;
    case ePixelComponentCustom:
        // numChannels has been already set
        assert(numChannels != 0);
        channels.resize(numChannels);
        for (int i = 0; i < numChannels; ++i) {
            int defIndex = i == 3 ? 1 : 0;
            channels[i] = i < (int)layerChannels.size() ? layerChannels[i] + kXChannelFirst : defIndex;
        }
        break;
    default:
        assert(false);
        break;
    } // switch
} // ReadOIIOPlugin::getOIIOChannelIndexesFromLayerName

// Whether a and b have the same windows, tiles and channels: decodePlane() computes the windows to read, the sizes of
// its buffers and the channel indexes from one spec of a subimage, and OpenImageIO's read_scanlines() and read_tiles()
// write whole lines and tiles of the other, the ImageInput's current spec (#242). The pixel formats (format,
// channelformats) are not compared: decodePlane() reads all channels as FLOAT, which OpenImageIO converts to.
static bool
sameLayout(const ImageSpec& a,
           const ImageSpec& b)
{
    return a.x == b.x && a.y == b.y && a.z == b.z && a.width == b.width && a.height == b.height && a.depth == b.depth
        && a.full_x == b.full_x && a.full_y == b.full_y && a.full_z == b.full_z && a.full_width == b.full_width
        && a.full_height == b.full_height && a.full_depth == b.full_depth && a.tile_width == b.tile_width
        && a.tile_height == b.tile_height && a.tile_depth == b.tile_depth && a.nchannels == b.nchannels
        && a.alpha_channel == b.alpha_channel && a.channelnames == b.channelnames && a.deep == b.deep;
}

constexpr int kPhotometricMinIsWhite = 0; // PHOTOMETRIC_MINISWHITE in libtiff's tiff.h

// What OpenImageIO's TIFF reader does to the samples of a MinIsWhite file of one integer format (#595): whether it
// inverts the grey sample, and whether it inverts the extra samples (alpha). OpenImageIO has no option to read them as
// stored and doesn't say whether it inverted them, so oiioMinIsWhiteReadings() reads small files to find out.
struct OiioMinIsWhiteReading
{
    bool greyInverted;
    bool extraSamplesInverted;
};

// for each integer format, as OpenImageIO 2.5 to 3.2 read them (every UINT8 sample inverted, no UINT16 or UINT32 one)
struct OiioMinIsWhiteReadings
{
    OiioMinIsWhiteReading uint8 = { true, true };
    OiioMinIsWhiteReading uint16 = { false, false };
    OiioMinIsWhiteReading uint32 = { false, false };
};

// Three uncompressed MinIsWhite TIFF files of one pixel, a grey sample stored 0.7 and an associated alpha (ExtraSamples)
// stored 0.4, in UINT8, UINT16 and UINT32, written by OpenImageIO 3.1.17 and libtiff 4.7.2's tools (T is uint8, uint16
// or uint32):
//   oiiotool --nosoftwareattrib --pattern constant:color=0.7,0.4 1x1 2 --chnames Y,A -d T --eraseattrib ".*" \
//       --compression none -o a.tif
//   tiffset -s 262 0 a.tif; tiffset -u 306 a.tif; tiffcp a.tif probe.tif; xxd -i probe.tif
static const unsigned char kMinIsWhiteGreyAlpha8Tif[] = {
    0x49, 0x49, 0x2a, 0x00, 0x0a, 0x00, 0x00, 0x00, 0xb3, 0x66, 0x0d, 0x00, 0x00, 0x01, 0x03, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x01, 0x01, 0x03, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x02, 0x01, 0x03, 0x00,
    0x02, 0x00, 0x00, 0x00, 0x08, 0x00, 0x08, 0x00, 0x03, 0x01, 0x03, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x06, 0x01, 0x03, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x11, 0x01, 0x04, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x08, 0x00, 0x00, 0x00, 0x12, 0x01, 0x03, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x15, 0x01, 0x03, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x16, 0x01, 0x03, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x17, 0x01, 0x04, 0x00, 0x01, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x1c, 0x01, 0x03, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x52, 0x01, 0x03, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x53, 0x01, 0x03, 0x00,
    0x02, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00
};
static const unsigned char kMinIsWhiteGreyAlpha16Tif[] = {
    0x49, 0x49, 0x2a, 0x00, 0x0c, 0x00, 0x00, 0x00, 0x33, 0xb3, 0x66, 0x66, 0x0d, 0x00, 0x00, 0x01, 0x03, 0x00, 0x01, 0x00,
    0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x01, 0x03, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x02, 0x01,
    0x03, 0x00, 0x02, 0x00, 0x00, 0x00, 0x10, 0x00, 0x10, 0x00, 0x03, 0x01, 0x03, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00,
    0x00, 0x00, 0x06, 0x01, 0x03, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x11, 0x01, 0x04, 0x00, 0x01, 0x00,
    0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x12, 0x01, 0x03, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x15, 0x01,
    0x03, 0x00, 0x01, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x16, 0x01, 0x03, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00,
    0x00, 0x00, 0x17, 0x01, 0x04, 0x00, 0x01, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x1c, 0x01, 0x03, 0x00, 0x01, 0x00,
    0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x52, 0x01, 0x03, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x53, 0x01,
    0x03, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00
};
static const unsigned char kMinIsWhiteGreyAlpha32Tif[] = {
    0x49, 0x49, 0x2a, 0x00, 0x10, 0x00, 0x00, 0x00, 0xff, 0x32, 0x33, 0xb3, 0x80, 0x66, 0x66, 0x66, 0x0d, 0x00, 0x00, 0x01,
    0x03, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x01, 0x03, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00,
    0x00, 0x00, 0x02, 0x01, 0x03, 0x00, 0x02, 0x00, 0x00, 0x00, 0x20, 0x00, 0x20, 0x00, 0x03, 0x01, 0x03, 0x00, 0x01, 0x00,
    0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x06, 0x01, 0x03, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x11, 0x01,
    0x04, 0x00, 0x01, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x12, 0x01, 0x03, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00,
    0x00, 0x00, 0x15, 0x01, 0x03, 0x00, 0x01, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x16, 0x01, 0x03, 0x00, 0x01, 0x00,
    0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x17, 0x01, 0x04, 0x00, 0x01, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x1c, 0x01,
    0x03, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x52, 0x01, 0x03, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00,
    0x00, 0x00, 0x53, 0x01, 0x03, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00
};

constexpr float kMinIsWhiteProbeGrey = 0.7f;
constexpr float kMinIsWhiteProbeAlpha = 0.4f;

// The pixel of the one-pixel MinIsWhite TIFF file data, a grey and an extra sample of format, read through
// OpenImageIO from memory, as floats (0 to 1); none if it can't be read. The TIFF reader reads from an IOProxy from
// OpenImageIO 2.5.3 (supports("ioproxy"), v2.5.3.2-rc1 src/tiff.imageio/tiffinput.cpp:106), and the ".tif" name only
// picks it.
static std::optional<std::array<float, 2>>
oiioReadMinIsWhiteProbe(const unsigned char* data,
                        std::size_t size,
                        TypeDesc format)
{
    Filesystem::IOMemReader memReader(data, size);
    std::unique_ptr<ImageInput> img = ImageInput::open("probe.tif", nullptr, &memReader);
    if (!img) {
        (void)OIIO::geterror(); // clears OpenImageIO's pending error, else it would be the message of a later error

        return std::nullopt;
    }
    const ImageSpec& spec = img->spec();
    std::array<float, 2> pixel = {};
    const bool read = !std::strcmp(img->format_name(), "tiff") && (spec.width == 1) && (spec.height == 1)
        && (spec.nchannels == 2) && (spec.format == format)
        && (spec.get_int_attribute("tiff:PhotometricInterpretation", -1) == kPhotometricMinIsWhite)
        && img->read_image(0, 0, 0, 2, TypeDesc::FLOAT, pixel.data());
    (void)img->geterror();
    img->close();
    if (!read) {
        return std::nullopt;
    }

    return pixel;
}

// Sets *inverted to whether OpenImageIO inverted a sample stored as stored, which it read as value: if value is near
// stored or near 1 - stored (they are 0.2 or more apart, so a reader that rounds differently is still classified);
// else leaves *inverted as it is
static void
classifyMinIsWhiteSample(float value,
                         float stored,
                         bool* inverted)
{
    const float kTolerance = 0.05f;
    if (std::fabs(value - stored) <= kTolerance) {
        *inverted = false;
    } else if (std::fabs(value - (1.f - stored)) <= kTolerance) {
        *inverted = true;
    }
}

// What the running OpenImageIO does to MinIsWhite samples, for each integer format, probed once (the initialization of
// a function-local static is thread-safe). Each of the grey and the alpha of a probe is classified on its own; if a
// probe can't be read, or a sample reads as neither the stored value nor its inverse, that sample keeps what OpenImageIO
// 2.5 to 3.2 do (every UINT8 sample inverted, no UINT16 or UINT32 sample). The probes are uncompressed contiguous
// strips, one of the five read paths that call TIFFInput::invert_photometric() (3.1.17 tiffinput.cpp:2330): this
// assumes that an upstream fix changes them all together.
static const OiioMinIsWhiteReadings&
oiioMinIsWhiteReadings()
{
    static const OiioMinIsWhiteReadings readings = [] {
        OiioMinIsWhiteReadings r;
        auto probe = [](const unsigned char* data, std::size_t size, TypeDesc format, OiioMinIsWhiteReading* reading) {
            if (const std::optional<std::array<float, 2>> pixel = oiioReadMinIsWhiteProbe(data, size, format)) {
                classifyMinIsWhiteSample((*pixel)[0], kMinIsWhiteProbeGrey, &reading->greyInverted);
                classifyMinIsWhiteSample((*pixel)[1], kMinIsWhiteProbeAlpha, &reading->extraSamplesInverted);
            }
        };
        probe(kMinIsWhiteGreyAlpha8Tif, sizeof(kMinIsWhiteGreyAlpha8Tif), TypeDesc::UINT8, &r.uint8);
        probe(kMinIsWhiteGreyAlpha16Tif, sizeof(kMinIsWhiteGreyAlpha16Tif), TypeDesc::UINT16, &r.uint16);
        probe(kMinIsWhiteGreyAlpha32Tif, sizeof(kMinIsWhiteGreyAlpha32Tif), TypeDesc::UINT32, &r.uint32);

        return r;
    }();

    return readings;
}

// Whether decodePlane() must invert (1 - v) the channel fileChannel of a subimage of spec, read by the reader
// formatName, after OpenImageIO read it (#595): a sample that OpenImageIO did not invert, or inverted but must not
// have. In a TIFF file whose PhotometricInterpretation is MinIsWhite (0), 0 is white and the largest value black, and
// that applies to the grey sample only, not to the extra samples (alpha) that follow it (TIFF 6.0,
// PhotometricInterpretation and ExtraSamples; libtiff's TIFFReadRGBAImage() inverts only the grey). OpenImageIO's
// TIFF reader inverts every sample of a UINT8 image (also of fewer than 8 bits, expanded to 8), alpha included, and no
// sample of the other formats (9 to 32 bits): TIFFInput::invert_photometric(), OpenImageIO 3.1.17
// src/tiff.imageio/tiffinput.cpp:1874-1885, called after each read (:2135, :2291, :2330, :2488, :2660), the same in
// OpenImageIO 2.5 to 3.2 and main. oiioMinIsWhiteReadings() finds what the running OpenImageIO does, so that ReadOIIO
// inverts the grey if OpenImageIO did not, and inverts back the extra samples if OpenImageIO inverted them, and a fixed
// OpenImageIO is not inverted twice. A JPEG or old-JPEG file of other than 3 channels is read through libtiff's
// TIFFReadRGBAImage(), which applies MinIsWhite itself, and OpenImageIO does not invert it (3.1.17
// tiffinput.cpp:1717-1734; the "tiff:PhotometricInterpretation" attribute stays 0, :1296): nothing is inverted then.
// TIFF and libtiff define no MinIsWhite inversion for signed or floating-point samples, which are left as OpenImageIO
// reads them. A test of the reader's name and of "tiff:" attributes (#335): no generic attribute says that a reader
// did not apply the photometric interpretation, and the fix is for one reader's behaviour.
static bool
oiioMinIsWhiteNeedsInvert(const char* formatName,
                          const ImageSpec& spec,
                          int fileChannel)
{
    if (std::strcmp(formatName, "tiff") || (spec.get_int_attribute("tiff:PhotometricInterpretation", -1) != kPhotometricMinIsWhite)) {
        return false;
    }
    constexpr int kCompressionOJPEG = 6; // COMPRESSION_OJPEG in libtiff's tiff.h
    constexpr int kCompressionJPEG = 7; // COMPRESSION_JPEG
    const int compression = spec.get_int_attribute("tiff:Compression", 0);
    if (((compression == kCompressionJPEG) || (compression == kCompressionOJPEG)) && (spec.nchannels != 3)) {
        return false;
    }
    const OiioMinIsWhiteReadings& readings = oiioMinIsWhiteReadings();
    const OiioMinIsWhiteReading* reading = nullptr;
    if (spec.format == TypeDesc::UINT8) {
        reading = &readings.uint8;
    } else if (spec.format == TypeDesc::UINT16) {
        reading = &readings.uint16;
    } else if (spec.format == TypeDesc::UINT32) {
        reading = &readings.uint32;
    } else {
        return false;
    }

    return (fileChannel == 0) ? !reading->greyInverted : reading->extraSamplesInverted;
}

// Whether OpenImageIO's ImageInput::read_scanlines() steps from chunk to chunk without overflowing near INT_MAX: from
// 3.1.19 and 3.2.2 (AcademySoftwareFoundation/OpenImageIO#5494, imageinput.cpp:456-459 in v3.1.19.0)
static bool
oiioReadsScanlinesNearIntMax()
{
    const int v = openimageio_version();

    return (v >= 30202) || ((v >= 30119) && (v < 30200));
}

// The rows of the chunks in which OpenImageIO before 3.1.19 and 3.2.2 reads the scanlines of spec that it converts, as
// its ImageInput::read_scanlines() computes them (3.1.17 imageinput.cpp:36-40 and :425-427; v2.5.19.1 :315 and
// :357-359): about 64 MB of scanlines, at least the "read_chunk" attribute (default
// 256), rounded up to the "tiff:RowsPerStrip" attribute (64 if it is not positive). Every reader may set that
// attribute, which the ImageInput base class reads for every format (it is not a format-name test), and the TIFF
// reader sets it unclamped, so it may exceed the height. In 64 bits; past INT_MAX if OpenImageIO's own rounding
// overflows.
static std::int64_t
oiioScanlineReadChunk(const ImageSpec& spec)
{
    int readChunk = 256;
    (void)OIIO::getattribute("read_chunk", readChunk);
    std::int64_t rowsPerStrip = spec.get_int_attribute("tiff:RowsPerStrip", 64);
    if (rowsPerStrip <= 0) {
        rowsPerStrip = 64;
    }
    // (OpenImageIO converts scanline_bytes() to int: a larger line gives 0 rows, then 1)
    const std::int64_t scanlineBytes = (std::min)((std::int64_t)spec.scanline_bytes(true), (std::int64_t)INT_MAX);
    std::int64_t chunk = (scanlineBytes > 0) ? (std::max)((std::int64_t)1, ((std::int64_t)1 << 26) / scanlineBytes) : 1;
    chunk = (std::max)(chunk, (std::int64_t)readChunk);
    // OpenImageIO's round_to_multiple() adds rowsPerStrip - 1 in int: past INT_MAX, that overflows in OpenImageIO, and
    // the sum (past INT_MAX) is returned
    const std::int64_t roundingSum = chunk + rowsPerStrip - 1;

    return (roundingSum > INT_MAX) ? roundingSum : roundingSum / rowsPerStrip * rowsPerStrip;
}

// The end of the tiles of size tile, in a grid that starts at origin, that cover [origin, origin + length) (length
// >= 0): in 64 bits, because it may be past INT_MAX for a data window that ends near it (#466).
static std::int64_t
tileGridEnd(int origin,
            int length,
            int tile)
{
    return (tile > 0) ? origin + ((std::int64_t)length + tile - 1) / tile * tile : (std::int64_t)origin + length;
}

// The windows of a subimage in OFX pixel coordinates (y up), in 64 bits (#485): a file's windows may end past
// INT_MAX, and -full_x may be 2^31. The data window has no black border of the edge pixels mode yet; dataOffset is the
// X offset of the data (also used to read it): with offsetNegativeDisplayWindow, or a positive display window origin,
// the data and the display window are shifted so that the display window starts at x = 0. The format starts at
// (0, 0). specWindows() is the only place that computes them, and specWindowsInt() the only place that converts them
// to int, after specWindowsFitInt() checked them.
struct SpecWindows64 {
    std::int64_t dataOffset;
    std::int64_t x1, y1, x2, y2; // the data window
    std::int64_t formatX2, formatY2;
};

static SpecWindows64
specWindows(const ImageSpec& spec,
            bool offsetNegativeDisplayWindow)
{
    SpecWindows64 w;
    w.dataOffset = ((spec.full_x != 0) && (offsetNegativeDisplayWindow || (spec.full_x >= 0))) ? -(std::int64_t)spec.full_x : 0;
    // Remember that exr boxes start at top left, and OpenFX at bottom left
    // so we need to flip the bbox relative to the frame.
    const std::int64_t fullY2 = (std::int64_t)spec.full_y + spec.full_height;
    w.x1 = spec.x + w.dataOffset;
    w.y1 = fullY2 - ((std::int64_t)spec.y + spec.height);
    w.x2 = (std::int64_t)spec.x + spec.width + w.dataOffset;
    w.y2 = fullY2 - spec.y;
    // OpenFX requires format to start at 0,0 but EXR does not. User has choice to offset both
    // data window + display window over by the negative amount or to consider the negative display window
    // area as overscan and remove it from the format on all sides.
    if ((spec.full_x < 0) && !offsetNegativeDisplayWindow) {
        // Leave data where it is and shrink the format by the negative
        // amount on both sides so that it starts at (0,0)
        w.formatX2 = (std::int64_t)spec.full_width + 2 * (std::int64_t)spec.full_x;
    } else {
        // the display window shifted to x = 0 (by the data offset, if full_x is not 0)
        w.formatX2 = spec.full_width;
    }
    // EXR origin is top left, but OpenFX expects lower left
    // keep data where it is and set spec.full_height at y = 0
    w.formatY2 = spec.full_height;

    return w;
}

// Whether ReadOIIO can read a subimage in int coordinates (#485):
// - its sizes are not negative, and its data and display windows end at INT_MAX at most (OpenImageIO's
//   ImageInput::check_open() rejects the others from 3.1.19 and 3.2.2, OpenImageIO#5494, but not before, and not for
//   every format reader): decodePlane() computes in int with the file's coordinates;
// - the data offset and the windows of specWindows() fit in an int, the data window strictly inside (INT_MIN,
//   INT_MAX), for the one-pixel black border of the edge pixels mode.
static bool
specWindowsFitInt(const ImageSpec& spec,
                  bool offsetNegativeDisplayWindow)
{
    if ((spec.width < 0) || (spec.height < 0) || (spec.full_width < 0) || (spec.full_height < 0)) {
        return false;
    }
    // (the starts are ints, and the sizes are not negative: only the ends may be out of the range of int)
    const std::int64_t fileEnds[] = {
        (std::int64_t)spec.x + spec.width,
        (std::int64_t)spec.y + spec.height,
        (std::int64_t)spec.full_x + spec.full_width,
        (std::int64_t)spec.full_y + spec.full_height,
    };
    for (std::int64_t v : fileEnds) {
        if (v > INT_MAX) {
            return false;
        }
    }
    const SpecWindows64 w = specWindows(spec, offsetNegativeDisplayWindow);
    // (formatY2 is full_height, not negative: it fits)
    for (std::int64_t v : { w.dataOffset, w.formatX2 }) {
        if ((v < INT_MIN) || (v > INT_MAX)) {
            return false;
        }
    }
    for (std::int64_t v : { w.x1, w.y1, w.x2, w.y2 }) {
        if ((v <= INT_MIN) || (v >= INT_MAX)) { // (room for the black border)
            return false;
        }
    }

    return true;
}

// The error message if ReadOIIO can't read every subimage of specs in int coordinates (see specWindowsFitInt()),
// else an empty string
static string
subimagesWindowsError(const vector<ImageSpec>& specs,
                      bool offsetNegativeDisplayWindow,
                      const string& filename)
{
    for (const ImageSpec& spec : specs) {
        if (!specWindowsFitInt(spec, offsetNegativeDisplayWindow)) {
            return "ReadOIIO: cannot read this file, its data or display window is out of the range of int: " + filename;
        }
    }

    return string();
}

// The windows of specWindows(), converted to int: the data window, without the black border of the edge pixels
// mode, the format and the data offset. The conversions are exact: every caller checked specWindowsFitInt() first.
static void
specWindowsInt(const ImageSpec& spec,
               bool offsetNegativeDisplayWindow,
               OfxRectI* dataWindow,
               OfxRectI* format,
               int* dataOffset)
{
    assert(specWindowsFitInt(spec, offsetNegativeDisplayWindow));
    const SpecWindows64 w = specWindows(spec, offsetNegativeDisplayWindow);
    *dataOffset = static_cast<int>(w.dataOffset);
    dataWindow->x1 = static_cast<int>(w.x1);
    dataWindow->y1 = static_cast<int>(w.y1);
    dataWindow->x2 = static_cast<int>(w.x2);
    dataWindow->y2 = static_cast<int>(w.y2);
    format->x1 = format->y1 = 0;
    format->x2 = static_cast<int>(w.formatX2);
    format->y2 = static_cast<int>(w.formatY2);
}

// The largest MIP level that mipLevelWindow() takes: 2^level must fit in the int arithmetic of GenericReader's
// fileScale (1u << level) and of the windows (#73)
static constexpr unsigned int kMaxMipLevel = 30;

// The windows of a MIP level of a subimage (mipLevelWindow()): its data window in the OFX pixel coordinates of that
// level, and dataOffset and fileY2, which map them to the coordinates of the file's level: x - dataOffset and
// fileY2 - y, as specWindows() does for level 0
struct MipLevelWindow {
    OfxRectI bounds;
    int dataOffset;
    int fileY2;
};

// The windows of the MIP level `level` (> 0) of a subimage whose level 0 has the spec spec0 and the data window level0
// (in OFX pixel coordinates, specWindowsInt()), and whose level has the spec levelSpec (#73, see
// GenericReaderPlugin::getFrameBoundsAndMipmapLevel()). The level is used only if its pixels are the boxes of 2^level
// pixels of level 0 that GenericReader halves into one, from the left and top edges of level0 (y up), which must be on
// multiples of 2^level. Else nothing. Where the boxes of a level are depends on whether it is stored or decoded:
// - Stored levels (OpenEXR, TIFF textures, DDS): where the tool that wrote them put them. The level's top-left pixel is
//   that of level 0's data window, whatever origin the file gives the level (level 0's in OpenEXR, which has no windows
//   per level, OpenImageIO 3.2.3 exrinput.cpp:1085-1089; 0 in the TIFF levels that maketx writes,
//   maketexture.cpp:849-875): only levelSpec's size is used for the windows, and its origin to read the file. The size
//   must not be rounded (the level's size times 2^level is level 0's): the tools stretch a rounded level over the whole
//   image (maketx resizes each level over the data window of the level above; OpenEXR's exrmaketiled, also with
//   ROUND_UP, centres its first and last pixels between the first two and the last two pixels of the level above,
//   OpenEXR 3.4.4 makeTiled.cpp:246-255), so that its pixels would be up to half a level pixel off the boxes (0.48
//   measured at level 1 of a 61-pixel-wide exrmaketiled -u file, 0.70 at level 2). This also rejects OpenEXR's RIPMAP
//   levels: OpenImageIO reads their diagonal levels, but reports them at the size of level 0 (the RIPMAP_LEVELS case of
//   compute_mipres() leaves it, exrinput.cpp:1077-1078), so their size is not known.
// - Decoded levels (spec0 has oiio:ReducedResolutions, see getConfig(): JPEG 2000, JPEG, RAW; a file whose header has
//   an attribute of that name is taken for one, its levels misplaced at worst): the decoder's grid of boxes starts at
//   the origin of the file's coordinates (JPEG 2000's reference grid; JPEG and RAW images start at 0), and its size is
//   rounded up (OpenImageIO 3.2.3 with Natron's patches: jpeg2000input.cpp:1040-1084, as OpenJPEG and OpenJPH compute
//   it; libjpeg's scale_denom, jpeginput.cpp:311-326): the last box in x and y may be cut by the edge of the image, as
//   in GenericReader's halving. So the level's origin times 2^level must be level 0's (the data window's origin on the
//   level grid, which a JPEG 2000 image offset may not be), and its size must be level 0's divided by 2^level, rounded
//   up. The origin can be checked only where the decoder reports the image offset: OpenImageIO 3.2.3 does for OpenJPEG
//   (jpeg2000input.cpp:859-862 and :1075-1080), not for OpenJPH, whose specs start at 0 at every level (:550 and
//   :1046-1056), so an HTJ2K file whose offset is off the grid is not detected. RAW levels must also halve exactly
//   (mipmapLevelOfSpecs()).
// Only the boxes are checked, not where the decoder sites a level's samples in them (mipLevelSampleOffset()).
static std::optional<MipLevelWindow>
mipLevelWindow(const ImageSpec& spec0,
               const OfxRectI& level0,
               const ImageSpec& levelSpec,
               unsigned int level)
{
    if ((level == 0) || (level > kMaxMipLevel) || (levelSpec.format == TypeDesc::UNKNOWN) || levelSpec.deep || (levelSpec.nchannels <= 0)) {
        return std::nullopt;
    }
    const std::int64_t pot = (std::int64_t)1 << level;
    if ((level0.x1 % pot != 0) || (level0.y2 % pot != 0)) {
        return std::nullopt;
    }
    const std::int64_t width0 = (std::int64_t)level0.x2 - level0.x1;
    const std::int64_t height0 = (std::int64_t)level0.y2 - level0.y1;
    if (spec0.get_int_attribute(kOIIOReducedResolutions, 0) != 0) {
        // (decoded: rounded up, on the grid of the file's coordinates)
        if (((std::int64_t)levelSpec.x * pot != spec0.x) || ((std::int64_t)levelSpec.y * pot != spec0.y)
            || (levelSpec.width != (width0 + pot - 1) / pot) || (levelSpec.height != (height0 + pot - 1) / pot)) {
            return std::nullopt;
        }
    } else if (((std::int64_t)levelSpec.width * pot != width0) || ((std::int64_t)levelSpec.height * pot != height0)) {
        // (stored: exact)
        return std::nullopt;
    }
    // (the level's size: downscalePowerOfTwoSmallestEnclosing() rounds the right and bottom edges up, the left and top
    // edges are on the grid)
    const OfxRectI lb = Coords::downscalePowerOfTwoSmallestEnclosing(level0, level);
    const std::int64_t offset = (std::int64_t)lb.x1 - levelSpec.x;
    const std::int64_t y2 = (std::int64_t)levelSpec.y + lb.y2;
    if ((offset < INT_MIN) || (offset > INT_MAX) || (y2 < INT_MIN) || (y2 > INT_MAX)
        || ((std::int64_t)levelSpec.x + levelSpec.width > INT_MAX) || ((std::int64_t)levelSpec.y + levelSpec.height > INT_MAX)) {
        return std::nullopt;
    }

    return MipLevelWindow { lb, (int)offset, (int)y2 };
}

// The frame bounds and the format of an image whose subimages are specs (see ReadOIIOPlugin::getFrameBounds()): the
// union of the data windows (with the black border of edgePixelsMode), and the intersection of the display windows.
static void
getFrameBoundsOfSpecs(const vector<ImageSpec>& specs,
                      bool offsetNegativeDisplayWindow,
                      EdgePixelsEnum edgePixelsMode,
                      OfxRectI* bounds,
                      OfxRectI* format)
{
    // Union bounds across all specs to get the RoD
    // Intersect formats across all specs to get the format
    OfxRectI mergeBounds = { 0, 0, 0, 0 }; // start with empty bounds - rectBoundingBox grows them
    OfxRectI formatIntersection = { 0, 0, 0, 0 };
    for (std::size_t i = 0; i < specs.size(); ++i) {
        const ImageSpec& spec = specs[i];
        OfxRectI specBounds, specFormat;
        int dataOffset;
        specWindowsInt(spec, offsetNegativeDisplayWindow, &specBounds, &specFormat, &dataOffset);

        switch (edgePixelsMode) {
        case eEdgePixelsAuto:
            if ((spec.x != spec.full_x) || (spec.y != spec.full_y) || (spec.width != spec.full_width) || (spec.height != spec.full_height)) {
                specBounds.x1 -= 1;
                specBounds.y1 -= 1;
                specBounds.x2 += 1;
                specBounds.y2 += 1;
            }
            break;
        case eEdgePixelsEdgeDetect:
            if ((spec.x != spec.full_x) && (spec.y != spec.full_y) && (spec.width != spec.full_width) && (spec.height != spec.full_height)) {
                specBounds.x1 -= 1;
                specBounds.y1 -= 1;
                specBounds.x2 += 1;
                specBounds.y2 += 1;
            } else {
                if (spec.x != spec.full_x) {
                    specBounds.x1 -= 1;
                }
                if (spec.width != spec.full_width) {
                    specBounds.x2 += 1;
                }
                if (spec.y != spec.full_y) {
                    specBounds.y2 += 1;
                }
                if (spec.height != spec.full_height) {
                    specBounds.y1 -= 1;
                }
            }
            break;
        case eEdgePixelsRepeat:
            // Don't add any black pixels
            break;
        case eEdgePixelsBlack:
            // Always add black pixels around the edges of the box.
            specBounds.x1 -= 1;
            specBounds.y1 -= 1;
            specBounds.x2 += 1;
            specBounds.y2 += 1;
            break;
        }

        if (i == 0) {
            mergeBounds = specBounds;
            formatIntersection = specFormat;
        } else {
            Coords::rectBoundingBox(specBounds, mergeBounds, &mergeBounds);
            Coords::rectIntersection(specFormat, formatIntersection, &formatIntersection);
        }
    }
    *bounds = mergeBounds;
    *format = formatIntersection;
}

// The channels of a deep subimage that its flattening uses (readFlattenedDeep()), found as OpenImageIO's DeepData
// finds them (DeepData::init(), OpenImageIO 3.2.3.0 deepdata.cpp:373-400: Z, Zback, A or Alpha, AR, AG, AB, by name,
// case-insensitive, alone or after a dot), and R, G and B by their exact names, as ImageBufAlgo::flatten() does
// (imagebufalgo_deep.cpp:41-43). Indexes in the subimage's channels, -1 if none.
struct DeepChannels {
    int z;
    int zback;
    int ar, ag, ab; // the alpha of R, G and B: A if the subimage has no AR, AG or AB
    int r, g, b;
};

// The channels of a deep subimage (deepChannels() above), none if it has no alpha (its samples can't be composited)
static std::optional<DeepChannels>
deepChannels(const ImageSpec& spec)
{
    vector<TypeDesc> types(spec.nchannels);
    for (int c = 0; c < spec.nchannels; ++c) {
        types[c] = spec.channelformat(c);
    }
    DeepData probe; // (one pixel, no samples: only its channels)
    probe.init(1, spec.nchannels, types, spec.channelnames);
    if ((probe.AR_channel() < 0) || (probe.AG_channel() < 0) || (probe.AB_channel() < 0)) {
        return std::nullopt;
    }

    return DeepChannels { probe.Z_channel(), (probe.Zback_channel() == probe.Z_channel()) ? -1 : probe.Zback_channel(),
                          probe.AR_channel(), probe.AG_channel(), probe.AB_channel(),
                          spec.channelindex("R"), spec.channelindex("G"), spec.channelindex("B") };
}

// The number of lines of a deep scanline file that readFlattenedDeep() reads at once: a few lines per read call, with
// a memory bound. (A deep OpenEXR part has one line per chunk: its compression is NONE, RLE, ZIPS or ZSTD, OpenEXR
// 3.5.5 OpenEXRCore compression.c:501-509, all of one line, :328-331, and OpenImageIO's reader requires it,
// exrinput_c.cpp:1982-1985.) A tiled file is read a row of tiles at a time: its memory is bounded only by the
// height of its tiles (a single tile may cover the whole image).
constexpr int kDeepBlockLines = 16;

// Where readFlattenedDeep() writes: the pixels xbegin..xend, ybegin..yend of the subimage (in its data window), and
// the OFX pixels where they go, numChannels floats each, from topLine (the pixel xbegin of the line ybegin), with
// rowBytes bytes between lines (ybegin + 1 is at topLine - rowBytes): channels are the output components
// (constants below kXChannelFirst, else kXChannelFirst + a channel of the subimage)
struct DeepWindow {
    int xbegin, xend, ybegin, yend;
    const vector<int>& channels;
    float* topLine;
    std::ptrdiff_t rowBytes;
    int numChannels;
};

// A deep subimage (ImageSpec::deep, in any format whose reader has deep data) read flattened (#641): the samples of
// each pixel, sorted front to back by Z, then Zback, then their order in the file (a NaN Z is the farthest), are
// composited front to back with the formulas of OpenImageIO's ImageBufAlgo::flatten() (OpenImageIO 3.2.3.0
// imagebufalgo_deep.cpp:30-86):
// - each channel is the over of its samples, with AR, AG and AB as the alpha of R, G and B, and their mean as the
//   alpha of the other channels (alpha too), which stops at the first sample where that mean reaches 1;
// - Z (and Zback) is the blend of the depths of the samples that show: Z = Z * alpha + (1 - alpha) * Zs, with the alpha
//   of the samples in front, which stays in the range of the depths of the samples (the over of the depths, as in
//   OpenEXR's DeepCompositing and in the reference host's Read, does not);
// - a pixel without samples is 0, also its Z, as in the reference host's Read (flatten() sets Z to 1e30).
// Unlike flatten(), the samples are sorted, as OpenEXR says a reader must for a file that does not say they are
// (deepImageState), and OpenImageIO's DeepData::sort() is not used: it sorts on the stack, alloca(), whatever the
// number of samples (deepdata.cpp:1079-1086), and its comparison does not order NaN (:1038-1051). As in flatten() (its
// FIXME, imagebufalgo_deep.cpp:26), overlapping volume samples (Zback > Z) are not split, and one alpha is used for
// every channel, not each layer's own. (flatten() refuses an image without AR, AG and AB,
// imagebufalgo_deep.cpp:112-116, and so does deepChannels().)
// Only the channels that the output, the alpha and the depths need are read, in blocks of lines (kDeepBlockLines, or
// a row of tiles in a tiled file), and the image is written into the OFX pixels as it is read. Returns the error if a
// read fails, else an empty string (throws std::bad_alloc if it runs out of memory). It stops between blocks when
// the render is aborted (the image is then discarded by the host).
static string
readFlattenedDeep(ImageEffect& effect,
                  ImageInput& img,
                  int subimage,
                  const ImageSpec& spec,
                  const DeepChannels& dc,
                  const DeepWindow& w)
{
    // the channels read: lo..hi - 1
    int lo = spec.nchannels;
    int hi = 0;
    auto use = [&lo, &hi](int c) {
        if (c >= 0) {
            lo = (std::min)(lo, c);
            hi = (std::max)(hi, c + 1);
        }
    };
    for (int c : w.channels) {
        if (c >= kXChannelFirst) {
            use(c - kXChannelFirst);
        }
    }
    for (int c : { dc.z, dc.zback, dc.ar, dc.ag, dc.ab }) {
        use(c);
    }
    assert(lo < hi);
    const int nc = hi - lo;
    // the indexes in the channels read (-1 if none)
    auto local = [lo, hi](int c) { return ((c >= lo) && (c < hi)) ? c - lo : -1; };
    const int z = local(dc.z), zback = local(dc.zback), ar = local(dc.ar), ag = local(dc.ag), ab = local(dc.ab);
    const int r = local(dc.r), g = local(dc.g), b = local(dc.b);

    const bool tiled = (spec.tile_width != 0);
    // the columns read: the whole width of a scanline file, the tiles of the columns of a tiled file (the tile grid
    // ends at INT_MAX at most, checked in decodePlane())
    const int xb = tiled ? spec.x + ((w.xbegin - spec.x) / spec.tile_width) * spec.tile_width : spec.x;
    const int xe = tiled ? (int)(std::min)(tileGridEnd(spec.x, w.xend - spec.x, spec.tile_width), (std::int64_t)spec.x + spec.width) : spec.x + spec.width;
    const int blockLines = tiled ? spec.tile_height : kDeepBlockLines;

    // The samples are decoded in this thread: OpenImageIO's OpenEXR reader decodes the tiles of one read in parallel
    // into one DeepData (read_native_deep_tiles(), OpenImageIO 2.5.19.1 exrinput_c.cpp:1943-1969), whose data the
    // first thread to reach it allocates behind a plain bool that the others test without the lock
    // (DeepData::Impl::alloc(), deepdata.cpp:88-103; unchanged in 3.2.3 and on main). That is a data race, undefined
    // behaviour, which may give a thread the sample offsets before they are set. Decoding a tiled deep file is slower
    // in one thread (about 2.5x): remove this when OpenImageIO fixes alloc() (openfx-io #788).
    img.threads(1);
    DeepData dd;
    vector<float> val(nc);
    struct Sample {
        float z, zback;
        int index;
    };
    vector<Sample> order;
    // (the blocks are aligned on the top of the data window; ye is computed without going past spec.y + spec.height)
    for (int yb = spec.y + ((w.ybegin - spec.y) / blockLines) * blockLines; yb < w.yend;) {
        if (effect.abort()) {
            return string();
        }
        const int ye = (int)(std::min)((std::int64_t)yb + blockLines, (std::int64_t)spec.y + spec.height);
        const bool ok = tiled ? img.read_native_deep_tiles(subimage, 0, xb, xe, yb, ye, spec.z, spec.z + spec.depth, lo, hi, dd)
                              : img.read_native_deep_scanlines(subimage, 0, yb, ye, spec.z, lo, hi, dd);
        if (!ok) {
            const string error = img.geterror();

            return error.empty() ? string("OpenImageIO could not read the deep samples") : error;
        }
        for (int y = (std::max)(yb, w.ybegin); y < (std::min)(ye, w.yend); ++y) {
            float* dst = (float*)((char*)w.topLine - (std::ptrdiff_t)(y - w.ybegin) * w.rowBytes);
            for (int x = w.xbegin; x < w.xend; ++x, dst += w.numChannels) {
                const std::int64_t p = (std::int64_t)(y - yb) * (xe - xb) + (x - xb);
                const int n = dd.samples(p);
                order.resize(n);
                for (int s = 0; s < n; ++s) {
                    order[s] = { (z >= 0) ? dd.deep_value(p, z, s) : 0.f, (zback >= 0) ? dd.deep_value(p, zback, s) : 0.f, s };
                }
                if (z >= 0) {
                    // (a total order of the depths, NaN last, so that the order of the samples is a strict weak one)
                    auto compare = [](float d1, float d2) {
                        const bool nan1 = std::isnan(d1), nan2 = std::isnan(d2);
                        if (nan1 || nan2) {
                            return (nan1 == nan2) ? 0 : (nan1 ? 1 : -1);
                        }

                        return (d1 < d2) ? -1 : ((d2 < d1) ? 1 : 0);
                    };
                    std::sort(order.begin(), order.end(), [&compare](const Sample& s1, const Sample& s2) {
                        int c = compare(s1.z, s2.z);
                        if (c == 0) {
                            c = compare(s1.zback, s2.zback);
                        }

                        return (c != 0) ? (c < 0) : (s1.index < s2.index);
                    });
                }
                std::fill(val.begin(), val.end(), 0.f);
                for (const Sample& sample : order) {
                    const float AR = val[ar], AG = val[ag], AB = val[ab];
                    const float alpha = (AR + AG + AB) / 3.f;
                    if (alpha >= 1.f) {
                        break;
                    }
                    for (int c = 0; c < nc; ++c) {
                        const float v = dd.deep_value(p, c, sample.index);
                        if ((c == z) || (c == zback)) {
                            val[c] *= alpha; // (the depths are not premultiplied)
                        }
                        float a = alpha;
                        if (c == r) {
                            a = AR;
                        } else if (c == g) {
                            a = AG;
                        } else if (c == b) {
                            a = AB;
                        }
                        val[c] += (1.f - a) * v;
                    }
                }
                for (int i = 0; i < w.numChannels; ++i) {
                    dst[i] = (w.channels[i] < kXChannelFirst) ? float(w.channels[i]) : val[w.channels[i] - kXChannelFirst - lo];
                }
            }
        }
        yb = ye;
    }

    return string();
}

void
ReadOIIOPlugin::decodePlane(const string& filename,
                            OfxTime /*time*/,
                            int view,
                            const OfxRectI& renderWindow,
                            const OfxPointD& renderScale,
                            float* pixelData,
                            const OfxRectI& bounds,
                            PixelComponentEnum pixelComponents,
                            PixelComponentEnum /*remappedComponents*/,
                            int pixelComponentCount,
                            const string& rawComponents,
                            int rowBytes)
{
    // the MIP level to read: 0, or the one that getFrameBoundsAndMipmapLevel() returned, at the render scale 1/2^mipLevel (#73)
    const unsigned int mipLevel = getLevelFromScale(renderScale.x);
    assert(renderScale.x == renderScale.y && renderScale.x == Coords::scaleFromMipmapLevel(mipLevel));
    unused(pixelComponentCount);
    // assert(kSupportsTiles || (renderWindow.x1 == 0 && renderWindow.x2 == spec.full_width && renderWindow.y1 == 0 && renderWindow.y2 == spec.full_height));
    // assert((renderWindow.x2 - renderWindow.x1) <= spec.width && (renderWindow.y2 - renderWindow.y1) <= spec.height);
    assert(bounds.x1 <= renderWindow.x1 && renderWindow.x1 <= renderWindow.x2 && renderWindow.x2 <= bounds.x2);
    assert(bounds.y1 <= renderWindow.y1 && renderWindow.y1 <= renderWindow.y2 && renderWindow.y2 <= bounds.y2);

    // we only support RGBA, RGB or Alpha output clip on the color plane
    if ((pixelComponents != ePixelComponentRGBA) && (pixelComponents != ePixelComponentRGB) && (pixelComponents != ePixelComponentXY) && (pixelComponents != ePixelComponentAlpha)
        && (pixelComponents != ePixelComponentCustom)) {
        persistentErrorAndThrow(*this, "OIIO: can only read RGBA, RGB, RG, Alpha or custom components images");
    }

    // After a RAW file was read (with LibRaw, which uses OpenMP), on every exit of this function, including the error
    // paths: pin the OpenMP runtime. An OpenImageIO built with non-embedded plug-ins loads its raw reader, LibRaw and
    // OpenMP only on the first RAW read, after ReadOIIO's load action pinned what was loaded then (#239).
    struct PinOpenMPAfterRawRead {
        bool raw = false;
        ~PinOpenMPAfterRawRead()
        {
            if (raw) {
                // (a destructor is noexcept: nothing may escape, e.g. std::bad_alloc)
                try {
                    pinOpenMPRuntime();
                } catch (...) {
                }
            }
        }
    } pinOpenMPAfterRawRead;

    vector<int> channels;
    int numChannels = 0;
    vector<ImageSpec> subimages;
    vector<int> fileSubimages; // (the index of each of subimages in the file)
    std::unique_ptr<ImageInput> img = openFile(filename, &subimages, &fileSubimages);
    if (!std::strcmp(img->format_name(), "raw")) {
        pinOpenMPAfterRawRead.raw = true;
    }

    if (subimages.empty()) {
        setPersistentMessage(Message::eMessageError, "", string("Cannot open file ") + filename);
        throwSuiteStatusException(kOfxStatFailed);

        return;
    }

    int subImageIndex = 0;
    if (pixelComponents != ePixelComponentCustom) {
        // A host without the Output Layer menu reads the first layer of the menu (getLayers()), whose components
        // guessParamsFromFilename() guessed. It is decoded by that layer's mapping, as in a host with the menu, if it
        // is the Color layer, which may be in any part of a multi-part file, or if its color is one channel (one
        // channel, or one channel and alpha): the other channels of the subimage are other layers (Y and Z, R and Z).
        string firstLayerByName;
        if (!_outputLayer) {
            ViewsLayersMap layersMap;
            LayersUnionVect layersUnion;
            getLayers(subimages, &layersMap, &layersUnion);
            if (!layersUnion.empty()) {
                const LayerChannelIndexes& first = layersUnion[0].second.layer;
                if ((layersUnion[0].first == kReaderColorLayer) || (first.channelNames.size() == 1) || (colorAndAlphaIndex(first, &subimages) >= 0)) {
                    firstLayerByName = layersUnion[0].first;
                }
            }
        }
        if (!firstLayerByName.empty()) {
            getOIIOChannelIndexesFromLayerName(filename, view, firstLayerByName, pixelComponents, subimages, channels, numChannels, subImageIndex);
        } else if (!_outputLayer) { // host is not multilayer nor anything, just use basic indexes
            // The indexes in channels are those of the file's channels + kXChannelFirst, or 0 and 1 for the
            // constants 0 and 1: the first channels of the first subimage are R, G, B, and alpha is the file's alpha
            // channel, if any.
            const ImageSpec& spec = subimages[0];
            const int nc = spec.nchannels;
            const int alpha = (spec.alpha_channel >= 0 && spec.alpha_channel < nc) ? spec.alpha_channel : -1;
            const int nColor = (alpha >= 0 && alpha < 3) ? alpha : (std::min)(nc, 3); // the color channels before alpha
            int rgb[3];
            for (int c = 0; c < 3; ++c) {
                // (one color channel, which is not in the first layer: grey, R = G = B)
                rgb[c] = (nColor == 1) ? kXChannelFirst : ((c < nColor) ? c + kXChannelFirst : 0);
            }
            const int a = (alpha >= 0) ? alpha + kXChannelFirst : 1;
            switch (pixelComponents) {
            case ePixelComponentRGBA:
                numChannels = 4;
                channels.resize(numChannels);
                channels[0] = rgb[0];
                channels[1] = rgb[1];
                channels[2] = rgb[2];
                channels[3] = a;
                break;
            case ePixelComponentRGB:
                numChannels = 3;
                channels.resize(numChannels);
                channels[0] = rgb[0];
                channels[1] = rgb[1];
                channels[2] = rgb[2];
                break;
            case ePixelComponentXY:
                numChannels = 2;
                channels.resize(numChannels);
                channels[0] = (nc > 0) ? kXChannelFirst : 0;
                channels[1] = (nc > 1) ? kXChannelFirst + 1 : 0;
                break;

            case ePixelComponentAlpha:
                numChannels = 1;
                channels.resize(numChannels);
                // the alpha of a file without alpha is 1 (a file of one channel is read above, by its layer)
                channels[0] = (alpha >= 0) ? a : ((nc == 1) ? kXChannelFirst : 1);
                break;
            default:
                assert(false);
                break;
            }
        } else {
            // the main thread may rebuild the menu meanwhile: copy the layer name under the lock
            string layerName;
            bool found = false;
            {
                IOAutoMutex lock(_outputLayerMenuMutex);
                // buildOutputLayerMenu keeps these in sync (under the lock)
                assert(_outputLayer->getNOptions() == (int)_outputLayerMenu.size());
                const int layer_i = _outputLayer->getValue();
                if ((layer_i < (int)_outputLayerMenu.size()) && (layer_i >= 0)) {
                    layerName = _outputLayerMenu[layer_i].first;
                    found = true;
                }
            }
            if (!found) {
                setPersistentMessage(Message::eMessageError, "", "Failure to find requested layer in file");
                throwSuiteStatusException(kOfxStatFailed);

                return;
            }
            getOIIOChannelIndexesFromLayerName(filename, view, layerName, pixelComponents, subimages, channels, numChannels, subImageIndex);
        }
    } // if (pixelComponents != ePixelComponentCustom) {
#ifdef OFX_EXTENSIONS_NATRON
    else {
        MultiPlane::ImagePlaneDesc plane, pairedPlane;
        MultiPlane::ImagePlaneDesc::mapOFXComponentsTypeStringToPlanes(rawComponents, &plane, &pairedPlane);
        numChannels = (int)plane.getNumComponents();
        if (plane.getNumComponents() > 0) {
            channels.resize(numChannels);
            string layer = plane.getPlaneID();

            if (_outputLayer) {
                getOIIOChannelIndexesFromLayerName(filename, view, layer, pixelComponents, subimages, channels, numChannels, subImageIndex);
            } else {
                const std::vector<std::string>& layerChannels = plane.getChannels();
                if ((numChannels == 1) && (layerChannels[0] == layer)) {
                    layer.clear();
                }

                for (int i = 0; i < numChannels; ++i) {
                    bool found = false;
                    for (std::size_t j = 0; j < subimages[0].channelnames.size(); ++j) {
                        string realChan;
                        if (!layer.empty()) {
                            realChan.append(layer);
                            realChan.push_back('.');
                        }
                        realChan.append(layerChannels[i]);
                        if (subimages[0].channelnames[j] == realChan) {
                            channels[i] = j + kXChannelFirst;
                            found = true;
                            break;
                        }
                    }
                    if (!found) {
                        setPersistentMessage(Message::eMessageError, "", "Could not find channel named " + layerChannels[i + 1]);
                        throwSuiteStatusException(kOfxStatFailed);

                        return;
                    }
                }
            }
        }
    }
#endif

    // the subimage of the file that is read (its header, as the seek read it, is img->spec(); subimages stays the specs
    // of all the subimages, see getFrameBoundsOfSpecs() below)
    const int fileSubimage = fileSubimages[subImageIndex];
    if (!img->seek_subimage(fileSubimage, 0)) {
        stringstream ss;
        ss << "Cannot seek subimage " << fileSubimage << " in " << filename;
        setPersistentMessage(Message::eMessageError, "", ss.str());
        throwSuiteStatusException(kOfxStatFailed);

        return;
    }
    // seek_subimage() may have read the subimage's header again (e.g. the TIFF reader does, after the failed seek past
    // the last subimage in getSpecsFromImageInput()): if the file was rewritten in place since openFile(), the header
    // is not the one that subimages, and thus the windows, buffers and channels below, come from, and reading would
    // write out of them (#242).
    if (!sameLayout(img->spec(), subimages[subImageIndex])) {
        setPersistentMessage(Message::eMessageError, "", string("File changed while it was read: ") + filename);
        throwSuiteStatusException(kOfxStatFailed);

        return;
    }

    bool offsetNegativeDisplayWindow;
    _offsetNegativeDispWindow->getValue(offsetNegativeDisplayWindow);
    {
        // the windows of all the subimages: getFrameBoundsOfSpecs() below uses them all
        const string error = subimagesWindowsError(subimages, offsetNegativeDisplayWindow, filename);
        if (!error.empty()) {
            persistentErrorAndThrow(*this, error);
        }
    }

    // The spec of the level that is read: level 0's, or that of the MIP level (#73).
    // Non const because ImageSpec::valid_tile_range is not const...
    ImageSpec levelSpec;
    ImageSpec& spec = (mipLevel > 0) ? levelSpec : subimages[subImageIndex];

    // The data window and the X offset, as in getFrameBounds(), and the file's y of the top of the data window
    // (ybegin and yend below)
    int dataOffset;
    OfxRectI specBounds, specFormat;
    specWindowsInt(subimages[subImageIndex], offsetNegativeDisplayWindow, &specBounds, &specFormat, &dataOffset);
    int fileY2 = subimages[subImageIndex].full_y + subimages[subImageIndex].full_height; // (specWindowsFitInt())
    if (mipLevel > 0) {
        levelSpec = img->spec(fileSubimage, (int)mipLevel); // (an unknown format if there is no such level)
        const std::optional<MipLevelWindow> lw = mipLevelWindow(subimages[subImageIndex], specBounds, levelSpec, mipLevel);
        if (!lw || (levelSpec.nchannels != subimages[subImageIndex].nchannels)) {
            // (getFrameBoundsAndMipmapLevel() found it)
            persistentErrorAndThrow(*this, string("File changed while it was read: ") + filename);
        }
        specBounds = lw->bounds;
        dataOffset = lw->dataOffset;
        fileY2 = lw->fileY2;
    }

    // Where to write the data in the buffer, everything outside of that is black (including the extra padding we
    // added in getFrameBounds). The render window may be any part of bounds (e.g. a few columns or rows), and may not
    // be in the data window if the file changed since getFrameBounds().
    OfxRectI renderWindowUnPadded;
    const bool inData = clipToFile(renderWindow, specBounds, pixelData, bounds, numChannels, eBitDepthFloat, rowBytes, &renderWindowUnPadded);
    {
        // The image of this file is its frame bounds, as getFrameBounds() computes them, which include the black
        // padding (that black is in the RoD: for an Opaque file, its alpha is 1, as elsewhere in the RoD). Out of
        // them, e.g. if the file was rewritten smaller since getFrameBounds(), the black is transparent.
        // (checkChoiceParams() checked it, read the same way: the default is for an edit since, on another thread)
        const EdgePixelsEnum edgePixelsMode = ofxsChoiceToEnum(_edgePixels->getValue(), eEdgePixelsBlack).value_or(eEdgePixelsAuto);
        OfxRectI fileBounds, fileFormat;
        getFrameBoundsOfSpecs(subimages, offsetNegativeDisplayWindow, edgePixelsMode, &fileBounds, &fileFormat);
        if (mipLevel > 0) {
            fileBounds = specBounds; // (getFrameBoundsAndMipmapLevel(): the frame bounds are the data window, without black border)
        }
        OfxRectI fileWindow;
        intersectWindow(renderWindow, fileBounds, &fileWindow);
        setDecodedWindow(fileWindow);
    }
    if (!inData) {
        // nothing to read

        return;
    }
    // A tiled file whose last tile ends past INT_MAX (a crafted or broken file, #466): OpenImageIO before 3.1.19 and
    // 3.2.2 (OpenImageIO#5494) steps from tile to tile in int in read_tiles() (y += tile_height, x += tile_width),
    // and format readers' own tile loops still do (TIFF, 3.2.2), which overflows on the last tile row or column. Refuse
    // the whole file, not only the windows that reach its last tiles: one consistent error, and it keeps the rounding
    // of the decode window to the tiles below in the range of int.
    if ((spec.tile_width != 0)
        && ((tileGridEnd(spec.x, spec.width, spec.tile_width) > INT_MAX) || (tileGridEnd(spec.y, spec.height, spec.tile_height) > INT_MAX))) {
        persistentErrorAndThrow(*this, string("ReadOIIO: cannot read the tiles of this file, its data window ends too close to the largest int for its tile size: ") + filename);
    }
    // A scanline file whose data window ends near INT_MAX (#485): OpenImageIO before 3.1.19 and 3.2.2 reads scanlines
    // that it converts in chunks, and steps from chunk to chunk in int (ImageInput::read_scanlines(): `ybegin + chunk`,
    // `ybegin += chunk`, OpenImageIO 3.1.17 imageinput.cpp:434-435), which overflows, and then writes out of the buffer,
    // on the last chunk. Refuse the file if a chunk that starts on its last row ends past INT_MAX, or if the chunk itself
    // is past INT_MAX (its rounding to the rows per strip overflows in OpenImageIO, whatever the window).
    const std::int64_t scanlineReadChunk = (spec.tile_width == 0) ? oiioScanlineReadChunk(spec) : 0;
    if ((spec.tile_width == 0) && !oiioReadsScanlinesNearIntMax()
        && ((scanlineReadChunk > INT_MAX) || ((std::int64_t)spec.y + spec.height - 1 + scanlineReadChunk > INT_MAX))) {
        persistentErrorAndThrow(*this, string("ReadOIIO: cannot read the scanlines of this file with OpenImageIO older than 3.1.19 or 3.2.2, its data window ends too close to the largest int: ") + filename);
    }

    const int pixelBytes = numChannels * getComponentBytes(eBitDepthFloat);
    const int xStride = pixelBytes;
    const int yStride = -rowBytes;

    // The renderWindowUnPadded must be contained in the original render Window
    assert(renderWindowUnPadded.x1 >= renderWindow.x1 && renderWindowUnPadded.x2 <= renderWindow.x2 && renderWindowUnPadded.y1 >= renderWindow.y1 && renderWindowUnPadded.y2 <= renderWindow.y2);

    int zbegin = 0;
    int zend = 1;

    // Invert what was done in getframesbounds
    int xbegin, xend, ybegin, yend;
    xbegin = renderWindowUnPadded.x1 - dataOffset;
    xend = renderWindowUnPadded.x2 - dataOffset;

    // Invert what was done in getframebound
    yend = fileY2 - renderWindowUnPadded.y1;
    ybegin = fileY2 - renderWindowUnPadded.y2;
    // (in the data window)
    assert(spec.x <= xbegin && xbegin < xend && xend <= spec.x + spec.width);
    assert(spec.y <= ybegin && ybegin < yend && yend <= spec.y + spec.height);

    // Pixel offset to the start of the render window first line (signed: rowBytes may be negative)
    const std::ptrdiff_t bottomScanLineDataStartOffset = (std::ptrdiff_t)(renderWindowUnPadded.y1 - bounds.y1) * rowBytes + (std::ptrdiff_t)(renderWindowUnPadded.x1 - bounds.x1) * pixelBytes;
    // Pixel offset to the start of the last line of the render window
    const std::ptrdiff_t topScanLineDataStartOffset = (std::ptrdiff_t)(renderWindowUnPadded.y2 - 1 - bounds.y1) * rowBytes + (std::ptrdiff_t)(renderWindowUnPadded.x1 - bounds.x1) * pixelBytes; // offset for line y2-1

    // a deep subimage: the render window, flattened (OpenImageIO reads deep data only as samples)
    if (spec.deep) {
        const std::optional<DeepChannels> dc = deepChannels(spec);
        if (!dc) {
            // (only when this subimage is read: the other parts of the file can be read)
            persistentErrorAndThrow(*this, "ReadOIIO: cannot read this deep image without alpha channel (A, Alpha, or AR, AG and AB): " + filename);
        }
        const DeepWindow window = { xbegin, xend, ybegin, yend, channels, (float*)((char*)pixelData + topScanLineDataStartOffset), rowBytes, numChannels };
        string error;
        try {
            error = readFlattenedDeep(*this, *img, fileSubimage, spec, *dc, window);
        } catch (const std::bad_alloc&) {
            setPersistentMessage(Message::eMessageError, "", filename + ": out of memory while reading the deep image");
            throwSuiteStatusException(kOfxStatErrMemory);
        }
        if (!error.empty()) {
            persistentErrorAndThrow(*this, filename + ": cannot read the deep image: " + error);
        }
        img->close();

        return;
    }

    std::size_t incr; // number of channels processed
    for (std::size_t i = 0; i < channels.size(); i += incr) {
        incr = 1;
        // if the channel was already read, just duplicate it (rather than reading the same channel again)
        bool duplicate = false;
        for (std::size_t j = 0; !duplicate && j < i; ++j) {
            if (channels[i] == channels[j]) {
                // (the channel j was read in renderWindowUnPadded, and is black elsewhere)
                char* yptr = (char*)pixelData + bottomScanLineDataStartOffset;
                for (int y = renderWindowUnPadded.y1; y < renderWindowUnPadded.y2; ++y, yptr += rowBytes) {
                    float* xptr = (float*)yptr;
                    for (int x = renderWindowUnPadded.x1; x < renderWindowUnPadded.x2; ++x, xptr += numChannels) {
                        xptr[i] = xptr[j];
                    }
                }
                duplicate = true;
            }
        }
        if (duplicate) {
            // this channels was a duplicate
            continue;
        }

        if (channels[i] < kXChannelFirst) {
            // fill channel with constant value, in the data window (everything outside of it is black)
            char* lineStart = (char*)pixelData + bottomScanLineDataStartOffset;
            for (int y = renderWindowUnPadded.y1; y < renderWindowUnPadded.y2; ++y, lineStart += rowBytes) {
                float* cur = (float*)lineStart;
                for (int x = renderWindowUnPadded.x1; x < renderWindowUnPadded.x2; ++x, cur += numChannels) {
                    cur[i] = float(channels[i]);
                }
            }
        } else {
            // read as many contiguous channels as we can
            while ((i + incr) < channels.size() && channels[i + incr] == channels[i + incr - 1] + 1) {
                ++incr;
            }

            const int outputChannelBegin = i;
            const int chbegin = channels[i] - kXChannelFirst; // start channel for reading
            const int chend = chbegin + incr; // last channel + 1

            // Start on the last line to invert Y with a negative stride
            // Pass to OIIO the pointer to the first pixel of the last scan-line of the render window.
            float* topScanLineDataStartPtr = (float*)((char*)pixelData + topScanLineDataStartOffset) + outputChannelBegin;
            // We clamp to the valid scanlines portion.
            int ybeginClamped = (std::min)((std::max)(spec.y, ybegin), spec.y + spec.height);
            int yendClamped = (std::min)((std::max)(spec.y, yend), spec.y + spec.height);
            int xbeginClamped = (std::min)((std::max)(spec.x, xbegin), spec.x + spec.width);
            int xendClamped = (std::min)((std::max)(spec.x, xend), spec.x + spec.width);

            // Do not call valid_tile_range because a tiled file can only be read with read_tiles with OpenImageIO.
            // Otherwise it will give the following error: called OpenEXRInput::read_native_scanlines without an open file
            if ((spec.tile_width == 0) && (xbeginClamped == spec.x) && (xendClamped == spec.x + spec.width)) {
                // Read by scanlines: read_scanlines() reads whole lines of the data window, here as wide as the
                // render window

                if (!img->read_scanlines(fileSubimage, (int)mipLevel, ybeginClamped, // y begin
                                         yendClamped, // y end
                                         zbegin, // z
                                         chbegin, // chan begin
                                         chend, // chan end
                                         TypeDesc::FLOAT, // data type
                                         topScanLineDataStartPtr,
                                         xStride, // x stride
                                         yStride)) { // y stride < make it invert Y;
                    setPersistentMessage(Message::eMessageError, "", img->geterror());
                    throwSuiteStatusException(kOfxStatFailed);

                    return;
                }
            } else if (spec.tile_width == 0) {
                // Read by scanlines, the render window is narrower than the data window: read_scanlines() reads
                // whole lines, so read blocks of lines into a buffer, and copy the render window part of them.
                const int nch = chend - chbegin;
                const std::size_t lineFloats = (std::size_t)spec.width * nch;
                // at most 256 lines, and at most 16 MB (but at least one line)
                const int kBlockLines = 256;
                const std::size_t kBlockBytes = 16 << 20;
                const int blockLines = (std::max)(1, (int)(std::min)((std::size_t)(std::min)(kBlockLines, yendClamped - ybeginClamped), kBlockBytes / (lineFloats * sizeof(float))));
                vector<float> lines(lineFloats * blockLines);
                char* dstLine = (char*)topScanLineDataStartPtr; // the line ybeginClamped (the top line)
                // (ye is computed without going past yendClamped, which may be INT_MAX, #485)
                for (int yb = ybeginClamped, ye = yb; yb < yendClamped; yb = ye) {
                    ye = yb + (std::min)(blockLines, yendClamped - yb);
                    if (!img->read_scanlines(fileSubimage, (int)mipLevel, yb, ye, zbegin, chbegin, chend, TypeDesc::FLOAT, &lines.front(), AutoStride, AutoStride)) {
                        setPersistentMessage(Message::eMessageError, "", img->geterror());
                        throwSuiteStatusException(kOfxStatFailed);

                        return;
                    }
                    for (int y = yb; y < ye; ++y, dstLine -= rowBytes) {
                        const float* srcPtr = &lines.front() + (std::size_t)(y - yb) * lineFloats + (std::size_t)(xbeginClamped - spec.x) * nch;
                        float* dstPtr = (float*)dstLine;
                        for (int x = xbeginClamped; x < xendClamped; ++x, srcPtr += nch, dstPtr += numChannels) {
                            for (int c = 0; c < nch; ++c) {
                                dstPtr[c] = srcPtr[c];
                            }
                        }
                    }
                }
            } else {
                // If the region to read is not a multiple of tile size we must provide a buffer
                // with the appropriate size.
                float* tiledBuffer = topScanLineDataStartPtr;
                vector<float> tiledBufferStorage; // (freed on all paths, also if read_tiles() fails)
                int tiledXBegin = xbeginClamped;
                int tiledYBegin = ybeginClamped;
                int tiledXEnd = xendClamped;
                int tiledYEnd = yendClamped;
                bool validRange = spec.valid_tile_range(xbegin, xend, ybegin, yend, zbegin, zend);

                // This is the number of extra pixels we decoded on the left
                int xBeginPadToTileSize = 0;
                // This is the numner of extra pixels we decoded on the bottom
                int yBeginPadToTileSize = 0;
                // (signed: rowBytes may be negative)
                std::ptrdiff_t tiledBufferRowSize = rowBytes;
                std::ptrdiff_t tiledBufferPixelSize = xStride;
                if (!validRange) {
                    // If the tile range is invalid, expand to the closest enclosing valid tile range.

                    // tiledXBegin must be at a valid multiple of tile_width from spec.x
                    tiledXBegin = spec.x + (int)std::floor((double)(xbeginClamped - spec.x) / spec.tile_width) * spec.tile_width;

                    // tiledYBegin must be at a valid multiple of tile_height from spec.y
                    tiledYBegin = spec.y + (int)std::floor((double)(ybeginClamped - spec.y) / spec.tile_height) * spec.tile_height;

                    // tiledXEnd must be at a valid multiple of tile_width from spec.x, or the end of the data window.
                    // (The int conversions are safe: the tile grid ends at INT_MAX at most, checked above.)
                    tiledXEnd = (int)(std::min)(tileGridEnd(spec.x, xendClamped - spec.x, spec.tile_width), (std::int64_t)spec.x + spec.width);

                    // tiledYEnd must be at a valid multiple of tile_height from spec.y, or the end of the data window
                    tiledYEnd = (int)(std::min)(tileGridEnd(spec.y, yendClamped - spec.y, spec.tile_height), (std::int64_t)spec.y + spec.height);

                    tiledXBegin = (std::max)(spec.x, tiledXBegin);
                    tiledYBegin = (std::max)(spec.y, tiledYBegin);

                    // Check that we made up a correct tile range
                    assert(spec.valid_tile_range(tiledXBegin, tiledXEnd, tiledYBegin, tiledYEnd, zbegin, zend));

                    xBeginPadToTileSize = xbeginClamped - tiledXBegin;
                    yBeginPadToTileSize = ybeginClamped - tiledYBegin;

                    tiledBufferPixelSize = getComponentBytes(eBitDepthFloat) * (chend - chbegin);
                    tiledBufferRowSize = (tiledXEnd - tiledXBegin) * tiledBufferPixelSize;
                    const std::size_t nBytes = (std::size_t)tiledBufferRowSize * (std::size_t)(tiledYEnd - tiledYBegin);
                    try {
                        tiledBufferStorage.resize((nBytes + sizeof(float) - 1) / sizeof(float));
                    } catch (const std::bad_alloc&) {
                        throwSuiteStatusException(kOfxStatErrMemory);

                        return;
                    }
                    char* tiledBufferStart = (char*)&tiledBufferStorage.front();

                    // Make tile buffer point to the first pixel of the last scan-line of our temporary tile-adjusted buffer.
                    tiledBuffer = (float*)(tiledBufferStart + (tiledYEnd - tiledYBegin - 1) * tiledBufferRowSize);
                }

                // Pass the valid tile range and buffer to OIIO and decode with a negative Y stride from
                // top to bottom
                if (!img->read_tiles(fileSubimage, (int)mipLevel, tiledXBegin, // x begin
                                     tiledXEnd, // x end
                                     tiledYBegin, // y begin
                                     tiledYEnd, // y end
                                     zbegin, // z begin
                                     zend, // z end
                                     chbegin, // chan begin
                                     chend, // chan end
                                     TypeDesc::FLOAT, // data type
                                     tiledBuffer,
                                     tiledBufferPixelSize, // x stride
                                     -tiledBufferRowSize, // y stride < make it invert Y
                                     AutoStride)) { // z stride
                    setPersistentMessage(Message::eMessageError, "", img->geterror());
                    throwSuiteStatusException(kOfxStatFailed);

                    return;
                }

                if (!validRange) {
                    // If we allocated a temporary tile-adjusted buffer, we must copy it back into the pixelData buffer.

                    // This points to the start of the first pixel of the last scan-line of the render window
                    char* dst_pix = (char*)topScanLineDataStartPtr;

                    // Copy each scan-line from our temporary buffer to the final buffer. Since each buffer is pointing to the last
                    // scan-line at the begining, we pass negative pixel offsets in the iteration loop.

                    // Position the tiled buffer to the start of the content that should have been read in the original range.
                    // To retrieve the position of the original range, we substract the number of extra lines that were decoded
                    // from the tiledBuffer: tiledBuffer points to tiledYend - tiledYBegin - 1, so we make it point to tiledYend - tiledYbegin - 1 - yEndPadToTileSize

                    assert((tiledYBegin + yBeginPadToTileSize) == ybeginClamped);
                    assert((tiledXBegin + xBeginPadToTileSize) == xbeginClamped);
                    const char* src_pix = (const char*)((char*)tiledBuffer - yBeginPadToTileSize * tiledBufferRowSize + xBeginPadToTileSize * tiledBufferPixelSize);

                    for (int y = ybeginClamped; y < yendClamped;
                         ++y,
                             src_pix -= tiledBufferRowSize,
                             dst_pix -= rowBytes) {

                        const float* srcPtr = (const float*)src_pix;
                        float* dstPtr = (float*)dst_pix;
                        for (int x = xbeginClamped; x < xendClamped;
                             ++x,
                                 srcPtr += (chend - chbegin),
                                 dstPtr += numChannels) {
                            for (int c = 0; c < (chend - chbegin); ++c) {
                                dstPtr[c] = srcPtr[c];
                            }
                        }
                    }
                }
            }

            // the TIFF MinIsWhite samples that OpenImageIO did not invert, or inverted but must not have (#595)
            for (int ch = chbegin; ch < chend; ++ch) {
                if (oiioMinIsWhiteNeedsInvert(img->format_name(), spec, ch)) {
                    char* yptr = (char*)pixelData + bottomScanLineDataStartOffset;
                    for (int y = renderWindowUnPadded.y1; y < renderWindowUnPadded.y2; ++y, yptr += rowBytes) {
                        float* xptr = (float*)yptr + outputChannelBegin + (ch - chbegin);
                        for (int x = renderWindowUnPadded.x1; x < renderWindowUnPadded.x2; ++x, xptr += numChannels) {
                            *xptr = 1.f - *xptr;
                        }
                    }
                }
            }
        } // if (channels[i] < kXChannelFirst) {
    } // for (std::size_t i = 0; i < channels.size(); i+=incr) {

    img->close();
} // ReadOIIOPlugin::decodePlane

bool
ReadOIIOPlugin::getFrameBounds(const string& filename,
                               OfxTime time,
                               int view,
                               OfxRectI* bounds,
                               OfxRectI* format,
                               double* par,
                               string* error,
                               int* tile_width,
                               int* tile_height)
{
    unsigned int fileLevel;
    OfxPointD fileLevelOffset;

    return getFrameBoundsAndMipmapLevel(filename, time, view, 0, bounds, format, par, error, tile_width, tile_height, &fileLevel, &fileLevelOffset);
}

// The proxy scale of the file (kIOProxyScaleAttribute, a float, as WriteOIIO writes it) in its first subimage, the same
// in x and y (proxyScaleFromFloat())
bool
ReadOIIOPlugin::getFileProxyScale(const string& filename,
                                  OfxTime /*time*/,
                                  OfxPointD* scale)
{
    vector<ImageSpec> subimages;
    getSpecs(filename, &subimages);
    if (subimages.empty()) {
        return false;
    }
    const ParamValue* p = subimages.front().find_attribute(kIOProxyScaleAttribute, TypeFloat);
    if (!p) {
        return false;
    }
    const std::optional<double> d = proxyScaleFromFloat(*static_cast<const float*>(p->data()));
    if (!d) {
        return false;
    }
    scale->x = scale->y = *d;

    return true;
}

// Whether the RAW file filename has a 2x2 Bayer CFA or a 6x6 Fuji X-Trans one, so that its half-size image is
// LibRaw's, with its three colours at the middle of each 2x2 block with the half-size centring patch of Natron's
// LibRaw (#647, #704). LibRaw halves only CFA images (raw2image.cpp:49-56): for a LinearRaw DNG, a Foveon or an sRAW
// file, it returns the image at full size, which OpenImageIO 3.2.3 reads with the half-size spec
// (rawinput.cpp:537-541), garbled (#703). Leaf and 4-colour CFAs are halved, but the patch doesn't centre them.
// OpenImageIO reports the CFA only when it opens the file with "raw:Demosaic" set to "none", in "raw:FilterPattern"
// (rawinput.cpp:796-813): for a Bayer CFA, the colours of its 2x2 cells from the top left ("RGGB", "RRRR" without a
// CFA); for X-Trans (LibRaw's filters 9, and a Make of "Fujifilm"), the 6 rows of its 6x6 cells, separated by spaces
// (rawinput.cpp:272-292), 8 R, 20 G and 8 B. Nothing if the file can't be opened.
static std::optional<bool>
rawFileOpenHasBayerOrXTransCfa(const string& filename)
{
    ImageSpec config;
    config.attribute("raw:Demosaic", "none");
    std::unique_ptr<ImageInput> img = openImageInput(filename, &config);
    if (!img) {
        (void)OIIO::geterror();

        return std::nullopt;
    }
    string pattern = img->spec().get_string_attribute("raw:FilterPattern");
    img->close();
    pattern.erase(std::remove(pattern.begin(), pattern.end(), ' '), pattern.end());
    const auto count = [&pattern](char c) { return std::count(pattern.begin(), pattern.end(), c); };
    const size_t cells = (size_t)(count('R') + count('G') + count('B'));
    if (cells != pattern.size()) {
        return false;
    }

    return ((cells == 4) && (count('R') == 1) && (count('B') == 1)) || ((cells == 36) && (count('R') == 8) && (count('B') == 8));
}

// rawFileOpenHasBayerOrXTransCfa(), which opens the file for its metadata only (0.8 ms for an 18 MP CR2), once per
// file (#73): the answer is kept with the file's FileStamp (IOUtility.h), so that the later renders of a file that
// didn't change open it at a scale below 1 as many times as at scale 1 (the first render of each file at a level, e.g.
// each frame of a sequence, still opens it once more). A failed open is not kept, and gives false (level 0).
static bool
rawFileHasBayerOrXTransCfa(const string& filename)
{
    // the answers for the last files, by path, with the stamp of the file when it was opened (the stamp is taken
    // before: a file rewritten during the open is opened again)
    static std::mutex cacheMutex;
    static std::map<string, std::pair<FileStamp, bool>> cache;
    static constexpr std::size_t kCacheSize = 256; // (a few image sequences)
    const FileStamp stamp = fileStamp(filename);
    {
        std::lock_guard<std::mutex> lock(cacheMutex);
        const auto it = cache.find(filename);
        if (stamp.exists && (it != cache.end()) && (it->second.first == stamp)) {
            return it->second.second;
        }
    }
    const std::optional<bool> opened = rawFileOpenHasBayerOrXTransCfa(filename);
    if (!opened) {
        return false;
    }
    const bool cfa = *opened;
    if (stamp.exists) {
        std::lock_guard<std::mutex> lock(cacheMutex);
        if (cache.size() >= kCacheSize) {
            cache.clear();
        }
        cache[filename] = { stamp, cfa };
    }

    return cfa;
}

// Where the decoder of img sites the samples of its MIP levels (#647, see
// GenericReaderPlugin::getFrameBoundsAndMipmapLevel()). OpenImageIO says nothing about it (ImageSpec has no attribute
// for it, and ImageInput::supports() no query), so this tests the reader's name: a format-specific case (#335), until
// Natron's OpenImageIO patches report it on the level's spec.
// - "jpeg2000" (OpenJPEG and OpenJPH, OpenImageIO 3.2.3 jpeg2000input.cpp:130; levels decoded with the
//   oiio:ReducedResolutions hint of Natron's patch, which discards the codestream's highest resolutions): the sample
//   k of level m is the wavelet low-pass at the reference grid's 2^m k (ISO/IEC 15444-1 Annex F, the low-pass band
//   takes the even samples at each decomposition level), the first full-resolution pixel of the box, in x and in y
//   (top-down): (2^m - 1) / 2 full-resolution pixels, (1 - 2^-m) / 2 pixels of the level, off the middle of the box,
//   left and up (+y in OFX's coordinates).
// - "raw" (LibRaw's half size, OpenImageIO 3.2.3 rawinput.cpp:534-537): each pixel of the half-size image is a 2x2
//   block of the sensor (LibRaw 0.22.3 raw2image.cpp:49-56, shrink). A stock LibRaw puts the block's own R and B sensor
//   pixels there, half a full-resolution pixel off the middle on either side, and the mean of its two G pixels
//   (dcraw_process.cpp:204-208, mix_green). The camera-to-RGB matrix then mixes them into every channel
//   (convert_to_rgb(), dcraw_process.cpp:254), so no offset puts the samples in the middle of the boxes: colour fringes
//   at edges at scales below 1 only, which is accepted (#647). A stock LibRaw's X-Trans half size is further off: each
//   colour of a block is the last of its sensor pixels of that colour in row order (with OpenMP, either row's: a data
//   race; raw2image.cpp copy_bayer()), or the mean of the blocks left and right of it for the R and B of an all-green
//   block (misc_demosaic.cpp pre_interpolate()). Natron's SDKs carry LibRaw's half-size centring patch (#702), which
//   interpolates R and B at the middle of the block for a Bayer CFA, and R, G and B for X-Trans (linearly, in the
//   triangle of same-colour sensor pixels around the middle). Either way the offset is 0, and the level is used only
//   for a Bayer or X-Trans CFA (rawFileHasBayerOrXTransCfa()).
// - The others (JPEG's DCT scaling, stored levels): in the middle of the box.
static OfxPointD
mipLevelSampleOffset(const ImageInput& img,
                     unsigned int level)
{
    if (std::strcmp(img.format_name(), "jpeg2000") != 0) {
        return { 0., 0. };
    }
    const double offset = (1. - std::ldexp(1., -(int)level)) / 2.;

    return { -offset, offset };
}

// #73: the MIP level of a multi-resolution file to read at the render scale 1/2^level: the largest m <= level that
// every subimage that ReadOIIO reads (specs, at fileSubimages in img, see getSpecsFromImageInput()) has, exactly at
// that scale (mipLevelWindow()); frameBounds are those of the specs. The levels are those that OpenImageIO reports as
// MIP levels, ImageInput::spec_dimensions(subimage, miplevel): MIP-mapped OpenEXR files, TIFF files with a texture
// format tag (maketx's and WriteOIIO's textures, whose pages OpenImageIO's TIFF reader reports as the MIP levels of one
// subimage, tiffinput.cpp:80-93 and :1432-1435 in 3.1.17), DDS files, and the reduced resolutions that the JPEG 2000,
// JPEG and RAW readers decode with the oiio:ReducedResolutions hint of getConfig() (OpenImageIO with Natron's patches;
// RAW's only for a Bayer or X-Trans CFA, rawFileHasBayerOrXTransCfa()).
// No size or format is guessed: the reduced pages of a pyramid TIFF without that tag are subimages, not levels (they
// are not read, and level 0 is downscaled), so the files whose pages only happen to halve are not taken for pyramids.
// Only for a file whose subimages all have the frame bounds as their data window (no black border of the Edge Pixels
// param, which a level doesn't have): else 0, and GenericReader halves level 0.
static unsigned int
mipmapLevelOfSpecs(const string& filename,
                   ImageInput& img,
                   const vector<ImageSpec>& specs,
                   const vector<int>& fileSubimages,
                   bool offsetNegativeDisplayWindow,
                   const OfxRectI& frameBounds,
                   unsigned int level)
{
    for (const ImageSpec& spec : specs) {
        OfxRectI specBounds, specFormat;
        int dataOffset;
        specWindowsInt(spec, offsetNegativeDisplayWindow, &specBounds, &specFormat, &dataOffset);
        if (spec.deep || (specBounds.x1 != frameBounds.x1) || (specBounds.y1 != frameBounds.y1) || (specBounds.x2 != frameBounds.x2) || (specBounds.y2 != frameBounds.y2)) {
            return 0;
        }
    }
    unsigned int m = (std::min)(level, kMaxMipLevel); // (mipLevelWindow() takes no higher level)
    for (; m > 0; --m) {
        bool found = true;
        for (std::size_t s = 0; found && (s < specs.size()); ++s) {
            const ImageSpec levelSpec = img.spec_dimensions(fileSubimages[s], (int)m); // (an unknown format if there is no such level)
            found = (levelSpec.nchannels == specs[s].nchannels) && mipLevelWindow(specs[s], frameBounds, levelSpec, m).has_value();
        }
        if (found) {
            break;
        }
    }
    (void)img.geterror(); // (the levels that don't exist)
    if ((m > 0) && !std::strcmp(img.format_name(), "raw")) {
        // RAW (a format-specific case, #335, as rawFileHasBayerOrXTransCfa()): the half-size level only if it halves
        // exactly. For an odd size, LibRaw 0.22.3 drops the last column or row of a Bayer image when half_size is set
        // before open_file() (src/utils/open.cpp:1369-1373), as an OpenImageIO with Natron's patch opens level 1;
        // otherwise (half_size set after open_file(), and always for X-Trans) it rounds the half size up
        // (src/preprocessing/raw2image.cpp:55-56), with the cut 2x2 block missing colours (copy_bayer(),
        // raw2image.cpp:141-145, fills only those it has), and a flip moves that block to the left or top edge, where
        // the grid of the level no longer starts on GenericReader's. Either way the level doesn't halve. Then only a
        // Bayer or X-Trans CFA: else (no CFA, or another one) level 0, downscaled.
        const ImageSpec levelSpec = img.spec_dimensions(fileSubimages[0], (int)m);
        (void)img.geterror();
        if ((((std::int64_t)levelSpec.width << m) != (std::int64_t)frameBounds.x2 - frameBounds.x1)
            || (((std::int64_t)levelSpec.height << m) != (std::int64_t)frameBounds.y2 - frameBounds.y1)
            || !rawFileHasBayerOrXTransCfa(filename)) {
            return 0;
        }
    }

    return m;
}

bool
ReadOIIOPlugin::getFrameBoundsAndMipmapLevel(const string& filename,
                                             OfxTime /*time*/,
                                             int /*view*/,
                                             unsigned int level,
                                             OfxRectI* bounds,
                                             OfxRectI* format,
                                             double* par,
                                             string* error,
                                             int* tile_width,
                                             int* tile_height,
                                             unsigned int* fileLevel,
                                             OfxPointD* fileLevelOffset)
{
    assert(bounds && par && fileLevel && fileLevelOffset);
    *fileLevel = 0;
    vector<ImageSpec> specs;
    // (the file stays open to find the level: one opening of the file per render, #73)
    std::unique_ptr<ImageInput> img;
    vector<int> fileSubimages;
    getSpecs(filename, &specs, error, (level > 0) ? &img : nullptr, &fileSubimages);
    if (specs.empty()) {
        // (OpenImageIO can't open the file: the error says why, not an empty region of definition)
        return false;
    }
    {
        const ImageSpec spec = colorspaceSpec(specs[0]);
        std::lock_guard<std::mutex> lock(_lastSpecMutex);
        _lastSpecFilename = filename;
        _lastSpec = spec;
    }

    bool offsetNegativeDisplayWindow;
    _offsetNegativeDispWindow->getValue(offsetNegativeDisplayWindow);

    const EdgePixelsEnum edgePixelsMode = ofxsChoiceToEnum(_edgePixels->getValue(), eEdgePixelsBlack).value_or(eEdgePixelsAuto); // (a value out of range: the default)

    const string windowsError = subimagesWindowsError(specs, offsetNegativeDisplayWindow, filename);
    if (!windowsError.empty()) {
        *error = windowsError;

        return false;
    }
    getFrameBoundsOfSpecs(specs, offsetNegativeDisplayWindow, edgePixelsMode, bounds, format);
    *tile_width = specs[0].tile_width;
    *tile_height = specs[0].tile_height;
    const float pixelAspectRatio = specs[0].get_float_attribute("PixelAspectRatio", 1);
    // a PAR of 0 or less in the file is invalid (the host divides by it)
    *par = (pixelAspectRatio > 0.f) ? pixelAspectRatio : 1.;
    *fileLevelOffset = { 0., 0. };
    if (img) {
        *fileLevel = mipmapLevelOfSpecs(filename, *img, specs, fileSubimages, offsetNegativeDisplayWindow, *bounds, level);
        if (*fileLevel > 0) {
            *fileLevelOffset = mipLevelSampleOffset(*img, *fileLevel);
        }
        img->close();
    }

    return true;
} // ReadOIIOPlugin::getFrameBoundsAndMipmapLevel

string
ReadOIIOPlugin::metadata(const string& filename)
{
    stringstream ss;

    std::unique_ptr<ImageInput> img;

    {
        // use the right config
        ImageSpec config;
        getConfig(&config);

        img = openImageInput(filename, &config);
        if (!img.get()) {
            // (OIIO::geterror() also clears OpenImageIO's pending error)
            const string error = OIIO::geterror();
            setPersistentMessage(Message::eMessageError, "", string("ReadOIIO: cannot open file ") + filename + (error.empty() ? "" : ": " + error));
            throwSuiteStatusException(kOfxStatFailed);

            return string();
        }
    }
    vector<ImageSpec> subImages;
    getSpecs(filename, &subImages);
    if (subImages.empty()) {
        setPersistentMessage(Message::eMessageError, "", string("No information found in ") + filename);
        throwSuiteStatusException(kOfxStatFailed);

        return string();
    }

    ss << filename << " : ";
    if (subImages.size() > 1) {
        ss << "    " << subImages.size() << " subimages:" << std::endl;
    }
    int movie = 0;
    for (std::size_t sIt = 0; sIt < subImages.size() && !movie; ++sIt) {
        if (sIt == 0) {
            // only print the info about the first subimage in movies
            movie = subImages[sIt].get_int_attribute("oiio:Movie");
        }
        if (!movie && subImages.size() > 1) {
            ss << "subimage " << sIt << ":" << std::endl;
        }
        ss << subImages[sIt].width << " x " << subImages[sIt].height;
        if (subImages[sIt].depth > 1) {
            ss << " x " << subImages[sIt].depth;
        }
        int bits = subImages[sIt].get_int_attribute("oiio:BitsPerSample", 0);
        ss << ", " << subImages[sIt].nchannels << " channel, ";
        if (subImages[sIt].deep) {
            ss << "deep ";
        }
        if (subImages[sIt].depth > 1) {
            ss << "volume ";
        }
        TypeDesc type = subImages[sIt].format;
        if (bits && bits < (int)type.size() * 8) {
            // The "oiio:BitsPerSample" betrays a different bit depth in the
            // file than the data type we are passing.
            if (type == TypeDesc::UINT8 || type == TypeDesc::UINT16 || type == TypeDesc::UINT32 || type == TypeDesc::UINT64) {
                ss << "uint" << bits;
            } else if (type == TypeDesc::INT8 || type == TypeDesc::INT16 || type == TypeDesc::INT32 || type == TypeDesc::INT64) {
                ss << "int" << bits;
            } else {
                ss << type.c_str(); // use the name implied by type
            }
        } else {
            ss << type.c_str(); // use the name implied by type
        }
        ss << " " << img->format_name() << std::endl;

        ss << "    channel list: ";
        for (int i = 0; i < subImages[sIt].nchannels; ++i) {
            if (i < (int)subImages[sIt].channelnames.size()) {
                ss << subImages[sIt].channelnames[i];
                if (i == subImages[sIt].alpha_channel) {
                    ss << " - alpha channel";
                }
            } else {
                ss << "unknown";
            }
            if (i < (int)subImages[sIt].channelformats.size()) {
                ss << " (" << subImages[sIt].channelformats[i].c_str() << ")";
            }
            if (i < subImages[sIt].nchannels - 1) {
                if (subImages[sIt].nchannels <= 4) {
                    ss << ", ";
                } else {
                    ss << std::endl
                       << "                  ";
                }
            }
        }
        ss << std::endl;

        if (subImages[sIt].x || subImages[sIt].y || subImages[sIt].z) {
            ss << "    pixel data origin: x=" << subImages[sIt].x << ", y=" << subImages[sIt].y;
            if (subImages[sIt].depth > 1) {
                ss << ", z=" << subImages[sIt].z;
            }
            ss << std::endl;
        }
        if (subImages[sIt].full_x || subImages[sIt].full_y || subImages[sIt].full_z || ((subImages[sIt].full_width != subImages[sIt].width) && (subImages[sIt].full_width != 0)) || ((subImages[sIt].full_height != subImages[sIt].height) && (subImages[sIt].full_height != 0)) || ((subImages[sIt].full_depth != subImages[sIt].depth) && (subImages[sIt].full_depth != 0))) {
            ss << "    full/display size: " << subImages[sIt].full_width << " x " << subImages[sIt].full_height;
            if (subImages[sIt].depth > 1) {
                ss << " x " << subImages[sIt].full_depth;
            }
            ss << std::endl;
            ss << "    full/display origin: " << subImages[sIt].full_x << ", " << subImages[sIt].full_y;
            if (subImages[sIt].depth > 1) {
                ss << ", " << subImages[sIt].full_z;
            }
            ss << std::endl;
        }
        if (subImages[sIt].tile_width) {
            ss << "    tile size: " << subImages[sIt].tile_width << " x " << subImages[sIt].tile_height;
            if (subImages[sIt].depth > 1) {
                ss << " x " << subImages[sIt].tile_depth;
            }
            ss << std::endl;
        }

        for (ParamValueList::const_iterator p = subImages[sIt].extra_attribs.begin(); p != subImages[sIt].extra_attribs.end(); ++p) {
            string s = subImages[sIt].metadata_val(*p, true);
            ss << "    " << p->name() << ": ";
            if (s == "1.#INF") {
                ss << "inf";
            } else {
                ss << s;
            }
            ss << std::endl;
        }

        if ((subImages.size() > 1) && (sIt < subImages.size() - 1)) {
            ss << std::endl;
        }
    }
    assert(img.get());
    img->close();

    return ss.str();
} // ReadOIIOPlugin::metadata

inline bool
startsWith(const std::string& str,
           const std::string& prefix)
{
    return str.substr(0, prefix.size()) == prefix;
    // case insensitive version:
    // return ci_string(str.substr(0,prefix.size()).c_str()) == prefix.c_str();
}

bool
ReadOIIOPlugin::isIdentity(const OFX::IsIdentityArguments& args, OFX::Clip*& identityClip, double& identityTime, int& view, std::string& plane)
{
    if (GenericReaderPlugin::isIdentity(args, identityClip, identityTime, view, plane)) {
        return true;
    }
    // If the plane in argument is the color-plane and the user selected another plane in the output plane selector, be identity on that plane.
    // is the one selected in output of the plug-in as color plane
    if (_outputLayer && (args.plane == kOfxMultiplaneColorPlaneID)) {
        // (isIdentity may run on a render thread while the main thread rebuilds the menu: copy the layer under the lock)
        const int layer_i = _outputLayer->getValue(); // (may be stale: checked under the lock)
        string layerName;
        vector<string> channelNames;
        {
            IOAutoMutex lock(_outputLayerMenuMutex);
            if (layer_i < 0 || layer_i >= (int)_outputLayerMenu.size()) {
                return false;
            }
            layerName = _outputLayerMenu[layer_i].first;
            channelNames = _outputLayerMenu[layer_i].second.layer.channelNames;
        }
        if (startsWith(layerName, kReaderColorLayer)) {
            return false;
        }
        identityClip = _outputClip;
        identityTime = args.time;
        view = args.view;
        MultiPlane::ImagePlaneDesc planeDesc(layerName, "", "", channelNames);
        plane = MultiPlane::ImagePlaneDesc::mapPlaneToOFXPlaneString(planeDesc);
        return true;
    }
    return false;
} // isIdentity

class ReadOIIOPluginFactory
    : public PluginFactoryHelper<ReadOIIOPluginFactory> {
public:
    ReadOIIOPluginFactory(const string& id,
                          unsigned int verMaj,
                          unsigned int verMin)
        : PluginFactoryHelper<ReadOIIOPluginFactory>(id, verMaj, verMin)
    {
    }

    virtual void describe(ImageEffectDescriptor& desc) OVERRIDE FINAL;
    virtual void describeInContext(ImageEffectDescriptor& desc, ContextEnum context) OVERRIDE FINAL;
    virtual ImageEffect* createInstance(OfxImageEffectHandle handle, ContextEnum context) OVERRIDE FINAL;
    virtual void load() OVERRIDE FINAL;
    virtual void unload() OVERRIDE FINAL;
    bool isVideoStreamPlugin() const { return false; }

    vector<string> _extensions;
};

void
ReadOIIOPluginFactory::load()
{
    {
        int i = 0;
        bool libraw_gpl2, libraw_gpl3;
        getLibRawDemosaicCaps(&libraw_gpl2, &libraw_gpl3);
        // AHD-Mod, AFD, VCD, Mixed, LMMSE are GPL2, AMaZE is GPL3
        libraw_demosaic[i++] = eRawDemosaicNone;
        libraw_demosaic[i++] = eRawDemosaicLinear;
        libraw_demosaic[i++] = eRawDemosaicVNG;
        libraw_demosaic[i++] = eRawDemosaicPPG;
        libraw_demosaic[i++] = eRawDemosaicAHD;
        libraw_demosaic[i++] = eRawDemosaicDCB;
        if (libraw_gpl2) {
            libraw_demosaic[i++] = eRawDemosaicAHDMod;
            libraw_demosaic[i++] = eRawDemosaicAFD;
            libraw_demosaic[i++] = eRawDemosaicVCD;
            libraw_demosaic[i++] = eRawDemosaicMixed;
            libraw_demosaic[i++] = eRawDemosaicLMMSE;
        }
        if (libraw_gpl3) {
            libraw_demosaic[i++] = eRawDemosaicAMaZE;
        }
        libraw_demosaic[i++] = eRawDemosaicDHT;
        libraw_demosaic[i++] = eRawDemosaicAAHD;
        // Indices past the end of the menu can come from a project saved with a
        // LibRaw build that had more options (e.g. with the GPL demosaic packs):
        // fall back on AHD rather than eRawDemosaicNone (zero-initialized).
        for (; i < eRawDemosaicCount; ++i) {
            libraw_demosaic[i] = eRawDemosaicAHD;
        }
    }

    _extensions.clear();
    // get extensions from OIIO (but there is no distinctions between readers and writers)
    string extensions_list;
    getattribute("extension_list", extensions_list);
    stringstream formatss(extensions_list);
    string format;
    std::list<string> extensionsl;
    while (std::getline(formatss, format, ';')) {
        stringstream extensionss(format);
        string extension;
        std::getline(extensionss, extension, ':'); // extract the format
        while (std::getline(extensionss, extension, ',')) {
            extensionsl.push_back(extension);
        }
    }
    const char* extensions_denylist[] = {
        "avi",
        "mov",
        "qt",
        "mp4",
        "m4a",
        "3gp",
        "3g2",
        "mj2",
        "m4v",
        "mpg", // FFmpeg extensions - better supported by ReadFFmpeg
        "gif", // animated GIFs are only supported by FFmpeg
        "bmp", // OpenImageIO does not read correctly https://raw.githubusercontent.com/NatronGitHub/Natron-Tests/3332d1f43407558e1033a504244a9fe36e15cfd2/TestImageBMP/input.bmp, which is better handled by ImageMagick/ReadMisc from Arena.ofx
        NULL
    };
    for (const char* const* e = extensions_denylist; *e != NULL; ++e) {
        extensionsl.remove(*e);
    }
    _extensions.assign(extensionsl.begin(), extensionsl.end());
    // LibRaw's OpenMP runtime must outlive IO.ofx, as its worker threads do (#239)
    pinOpenMPRuntime();
    // last: only count a successful load (if load throws, the host does not call unload)
    OIIOPluginLoaded(getUID());
}

void
ReadOIIOPluginFactory::unload()
{
    _extensions.clear();

    // stop OpenImageIO's thread pool if this was the last OIIO plug-in loaded
    OIIOPluginUnloaded(getUID());
}

/** @brief The basic describe function, passed a plugin descriptor */
void
ReadOIIOPluginFactory::describe(ImageEffectDescriptor& desc)
{
    GenericReaderDescribe(desc, _extensions, kPluginEvaluation, kSupportsTiles, kIsMultiPlanar);

    // basic labels
    desc.setLabel(kPluginName);
    desc.setPluginDescription(kPluginDescription
                              "\n\n"
                              "This plug-in reads the following file formats, if the OpenImageIO library supports them. BMP files are left to ReadMisc (from openfx-arena), GIF files to ReadFFmpeg.\n"
                              "Cineon (*.cin)\n"
                              "Direct Draw Surface (*.dds)\n"
                              "DPX (*.dpx)\n"
                              "Field3D (*.f3d)\n"
                              "FITS (*.fits)\n"
                              "HDR/RGBE (*.hdr)\n"
                              "HEIC/HEIF (*.heic *.heif)\n"
                              "ICO (*.ico)\n"
                              "IFF (*.iff)\n"
                              "JPEG (*.jpg *.jpe *.jpeg *.jif *.jfif *.jfi)\n"
                              "JPEG-2000 (*.jp2 *.j2k)\n"
                              "JPEG XL (*.jxl)\n"
                              "OpenEXR (*.exr)\n"
                              "PNG / Portable Network Graphics (*.png)\n"
                              "PNM / Netpbm (*.pbm *.pgm *.ppm *.pfm)\n"
                              "PSD (*.psd *.pdd *.psb)\n"
                              "Ptex (*.ptex)\n"
                              "RAW digital camera files (*.crw *.cr2 *.nef *.raf *.dng and others)\n"
                              "RLA (*.rla)\n"
                              "SGI (*.sgi *.rgb *.rgba *.bw *.int *.inta)\n"
                              "Softimage PIC (*.pic)\n"
                              "Targa (*.tga *.tpic)\n"
                              "TIFF (*.tif *.tiff *.tx *.env *.sm *.vsm)\n"
                              "Webp (*.webp)\n"
                              "Zfile (*.zfile)");
} // ReadOIIOPluginFactory::describe

/** @brief The describe in context function, passed a plugin descriptor and a context */
void
ReadOIIOPluginFactory::describeInContext(ImageEffectDescriptor& desc,
                                         ContextEnum context)
{
    gHostSupportsDynamicChoices = (getImageEffectHostDescription()->supportsDynamicChoices);
    gHostSupportsMultiPlane = (fetchSuite(kFnOfxImageEffectPlaneSuite, 2, true)) != 0;

    // make some pages and to things in
    PageParamDescriptor* page = GenericReaderDescribeInContextBegin(desc, context, isVideoStreamPlugin(), kSupportsRGBA, kSupportsRGB, kSupportsXY, kSupportsAlpha, kSupportsTiles, false);

    {
        PushButtonParamDescriptor* param = desc.definePushButtonParam(kParamShowMetadata);
        param->setLabel(kParamShowMetadataLabel);
        param->setHint(kParamShowMetadataHint);
        if (page) {
            page->addChild(*param);
        }
    }

    {
        GroupParamDescriptor* group = desc.defineGroupParam(kGroupAdvanced);
        group->setLabelAndHint(kGroupAdvancedLabel);
        group->setOpen(false);
        if (page) {
            page->addChild(*group);
        }

        GroupParamDescriptor* topgroup = group;
        {
            GroupParamDescriptor* group = desc.defineGroupParam(kGroupRaw);
            if (group) {
                group->setLabelAndHint(kGroupRawLabel);
                group->setOpen(false);
                if (topgroup) {
                    group->setParent(*topgroup);
                }
                if (page) {
                    page->addChild(*group);
                }
            }

            {
                BooleanParamDescriptor* param = desc.defineBooleanParam(kParamRawAutoBright);
                param->setLabelAndHint(kParamRawAutoBrightLabel);
                param->setDefault(false);
                param->setAnimates(false);
                if (group) {
                    param->setParent(*group);
                }
                if (page) {
                    page->addChild(*param);
                }
            }
            {
                BooleanParamDescriptor* param = desc.defineBooleanParam(kParamRawUseCameraWB);
                param->setLabelAndHint(kParamRawUseCameraWBLabel);
                param->setDefault(true);
                param->setAnimates(false);
                if (group) {
                    param->setParent(*group);
                }
                if (page) {
                    page->addChild(*param);
                }
            }
            {
                DoubleParamDescriptor* param = desc.defineDoubleParam(kParamRawAdjustMaximumThr);
                param->setLabelAndHint(kParamRawAdjustMaximumThrLabel);
                param->setRange(0., 1.);
                param->setDisplayRange(0., 1.);
                param->setDefault(0.);
                param->setAnimates(false);
                if (group) {
                    param->setParent(*group);
                }
                if (page) {
                    page->addChild(*param);
                }
            }
            {
                IntParamDescriptor* param = desc.defineIntParam(kParamRawUserSat);
                param->setLabelAndHint(kParamRawUserSatLabel);
                param->setRange(0, INT_MAX);
                param->setDisplayRange(0, 0xffff);
                param->setDefault(0);
                param->setAnimates(false);
                if (group) {
                    param->setParent(*group);
                }
                if (page) {
                    page->addChild(*param);
                }
            }
            {
                ChoiceParamDescriptor* param = desc.defineChoiceParam(kParamRawOutputColor);
                param->setLabelAndHint(kParamRawOutputColorLabel);
                assert(param->getNOptions() == eRawOutputColorRaw);
                param->appendOption(kParamRawOutputColorRaw);
                assert(param->getNOptions() == eRawOutputColorSRGB);
                param->appendOption(kParamRawOutputColorSRGB);
                assert(param->getNOptions() == eRawOutputColorAdobe);
                param->appendOption(kParamRawOutputColorAdobe);
                assert(param->getNOptions() == eRawOutputColorWide);
                param->appendOption(kParamRawOutputColorWide);
                assert(param->getNOptions() == eRawOutputColorProPhoto);
                param->appendOption(kParamRawOutputColorProPhoto);
                assert(param->getNOptions() == eRawOutputColorXYZ);
                param->appendOption(kParamRawOutputColorXYZ);
                assert(param->getNOptions() == eRawOutputColorACES);
                param->appendOption(kParamRawOutputColorACES);
                param->setDefault(eRawOutputColorSRGB);
                param->setAnimates(false);
                if (group) {
                    param->setParent(*group);
                }
                if (page) {
                    page->addChild(*param);
                }
            }
            {
                ChoiceParamDescriptor* param = desc.defineChoiceParam(kParamRawUseCameraMatrix);
                param->setLabelAndHint(kParamRawUseCameraMatrixLabel);
                assert(param->getNOptions() == eRawUseCameraMatrixNone);
                param->appendOption(kParamRawUseCameraMatrixNone);
                assert(param->getNOptions() == eRawUseCameraMatrixDefault);
                param->appendOption(kParamRawUseCameraMatrixDefault);
                assert(param->getNOptions() == eRawUseCameraMatrixForce);
                param->appendOption(kParamRawUseCameraMatrixForce);
                param->setDefault(eRawUseCameraMatrixDefault);
                param->setAnimates(false);
                if (group) {
                    param->setParent(*group);
                }
                if (page) {
                    page->addChild(*param);
                }
            }
            {
                ChoiceParamDescriptor* param = desc.defineChoiceParam(kParamRawHighlightMode);
                param->setLabelAndHint(kParamRawHighlightModeLabel);
                assert(param->getNOptions() == eRawHighlightModeClip);
                param->appendOption(kParamRawHighlightModeClip);
                assert(param->getNOptions() == eRawHighlightModeUnclip);
                param->appendOption(kParamRawHighlightModeUnclip);
                assert(param->getNOptions() == eRawHighlightModeBlend);
                param->appendOption(kParamRawHighlightModeBlend);
                assert(param->getNOptions() == eRawHighlightModeRebuild);
                param->appendOption(kParamRawHighlightModeRebuild);
                param->setAnimates(false);
                param->setLayoutHint(eLayoutHintNoNewLine);
                if (group) {
                    param->setParent(*group);
                }
                if (page) {
                    page->addChild(*param);
                }
            }
            {
                IntParamDescriptor* param = desc.defineIntParam(kParamRawHighlightRebuildLevel);
                param->setLabelAndHint(kParamRawHighlightRebuildLevelLabel);
                param->setRange(0, 9 - (int)eRawHighlightModeRebuild);
                param->setDisplayRange(0, 9 - (int)eRawHighlightModeRebuild);
                param->setDefault(5 - (int)eRawHighlightModeRebuild);
                param->setAnimates(false);
                if (group) {
                    param->setParent(*group);
                }
                if (page) {
                    page->addChild(*param);
                }
            }
            {
                DoubleParamDescriptor* param = desc.defineDoubleParam(kParamRawExposure);
                param->setLabelAndHint(kParamRawExposureLabel);
                param->setRange(0.25, 8.);
                param->setDisplayRange(0.25, 8.);
                param->setDefault(1.);
                param->setAnimates(false);
                if (group) {
                    param->setParent(*group);
                }
                if (page) {
                    page->addChild(*param);
                }
            }
            {
                ChoiceParamDescriptor* param = desc.defineChoiceParam(kParamRawDemosaic);
                param->setLabelAndHint(kParamRawDemosaicLabel);
                bool libraw_gpl2, libraw_gpl3;
                getLibRawDemosaicCaps(&libraw_gpl2, &libraw_gpl3);
                // AHD-Mod, AFD, VCD, Mixed, LMMSE are GPL2, AMaZE is GPL3
                assert(libraw_demosaic[param->getNOptions()] == eRawDemosaicNone);
                param->appendOption(kParamRawDemosaicNone);
                assert(libraw_demosaic[param->getNOptions()] == eRawDemosaicLinear);
                param->appendOption(kParamRawDemosaicLinear);
                assert(libraw_demosaic[param->getNOptions()] == eRawDemosaicVNG);
                param->appendOption(kParamRawDemosaicVNG);
                assert(libraw_demosaic[param->getNOptions()] == eRawDemosaicPPG);
                param->appendOption(kParamRawDemosaicPPG);
                assert(libraw_demosaic[param->getNOptions()] == eRawDemosaicAHD);
                param->appendOption(kParamRawDemosaicAHD);
                assert(libraw_demosaic[param->getNOptions()] == eRawDemosaicDCB);
                param->appendOption(kParamRawDemosaicDCB);
                if (libraw_gpl2) {
                    assert(libraw_demosaic[param->getNOptions()] == eRawDemosaicAHDMod);
                    param->appendOption(kParamRawDemosaicAHDMod);
                    assert(libraw_demosaic[param->getNOptions()] == eRawDemosaicAFD);
                    param->appendOption(kParamRawDemosaicAFD);
                    assert(libraw_demosaic[param->getNOptions()] == eRawDemosaicVCD);
                    param->appendOption(kParamRawDemosaicVCD);
                    assert(libraw_demosaic[param->getNOptions()] == eRawDemosaicMixed);
                    param->appendOption(kParamRawDemosaicMixed);
                    assert(libraw_demosaic[param->getNOptions()] == eRawDemosaicLMMSE);
                    param->appendOption(kParamRawDemosaicLMMSE);
                }
                if (libraw_gpl3) {
                    assert(libraw_demosaic[param->getNOptions()] == eRawDemosaicAMaZE);
                    param->appendOption(kParamRawDemosaicAMaZE);
                }
                assert(libraw_demosaic[param->getNOptions()] == eRawDemosaicDHT);
                param->appendOption(kParamRawDemosaicDHT);
                assert(libraw_demosaic[param->getNOptions()] == eRawDemosaicAAHD);
                param->appendOption(kParamRawDemosaicAAHD);
                param->setDefault(eRawDemosaicAHD);
                param->setAnimates(false);
                if (group) {
                    param->setParent(*group);
                }
                if (page) {
                    page->addChild(*param);
                }
            }
            {
                Double2DParamDescriptor* param = desc.defineDouble2DParam(kParamRawAber);
                param->setLabelAndHint(kParamRawAberLabel);
                param->setRange(0.5, 0.5, 1.5, 1.5);
                param->setDisplayRange(0.99, 0.99, 1.01, 1.01);
                param->setDefault(1., 1.);
                param->setAnimates(false);
                if (group) {
                    param->setParent(*group);
                }
                if (page) {
                    page->addChild(*param);
                }
            }
        }
    }

    if (gHostSupportsMultiPlane && gHostSupportsDynamicChoices) {
        {
            ChoiceParamDescriptor* param = desc.defineChoiceParam(kParamChannelOutputLayer);
            param->setLabel(kParamChannelOutputLayerLabel);
            param->setHint(kParamChannelOutputLayerHint);
            param->setEvaluateOnChange(false);
            param->setIsPersistent(false);
            param->setAnimates(false);
            if (page) {
                page->addChild(*param);
            }
        }
        {
            StringParamDescriptor* param = desc.defineStringParam(kParamChannelOutputLayerChoice);
            param->setLabel(kParamChannelOutputLayerChoice);
            param->setIsSecretAndDisabled(true);
            param->setAnimates(false);
            desc.addClipPreferencesSlaveParam(*param);
            if (page) {
                page->addChild(*param);
            }
        }
        {
            StringParamDescriptor* param = desc.defineStringParam(kParamAvailableViews);
            param->setLabel(kParamAvailableViewsLabel);
            param->setHint(kParamAvailableViewsHint);
            param->setAnimates(false);
            param->setIsSecretAndDisabled(true);
            param->setEvaluateOnChange(false);
            param->setIsPersistent(false);
            if (page) {
                page->addChild(*param);
            }
        }
    }

    {
        ChoiceParamDescriptor* param = desc.defineChoiceParam(kParamEdgePixels);
        param->setLabelAndHint(kParamEdgePixelsLabel);
        param->setAnimates(false);
        assert(param->getNOptions() == eEdgePixelsAuto);
        param->appendOption(kParamEdgePixelsAuto);
        assert(param->getNOptions() == eEdgePixelsEdgeDetect);
        param->appendOption(kParamEdgePixelsEdgeDetect);
        assert(param->getNOptions() == eEdgePixelsRepeat);
        param->appendOption(kParamEdgePixelsRepeat);
        assert(param->getNOptions() == eEdgePixelsBlack);
        param->appendOption(kParamEdgePixelsBlack);
        param->setDefault((int)eEdgePixelsAuto);
        param->setLayoutHint(eLayoutHintNoNewLine);
        if (page) {
            page->addChild(*param);
        }
    }

    {
        BooleanParamDescriptor* param = desc.defineBooleanParam(kParamOffsetNegativeDisplayWindow);
        param->setLabel(kParamOffsetNegativeDisplayWindowLabel);
        param->setHint(kParamOffsetNegativeDisplayWindowHint);
        param->setDefault(true);
        param->setAnimates(false);
        param->setLayoutHint(eLayoutHintDivider);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        PushButtonParamDescriptor* param = desc.definePushButtonParam(kParamLibraryInfo);
        param->setLabelAndHint(kParamLibraryInfoLabel);
        if (page) {
            page->addChild(*param);
        }
    }

    GenericReaderDescribeInContextEnd(desc, context, page, "scene_linear", "scene_linear");
} // ReadOIIOPluginFactory::describeInContext

/** @brief The create instance function, the plugin must return an object derived from the \ref ImageEffect class */
ImageEffect*
ReadOIIOPluginFactory::createInstance(OfxImageEffectHandle handle,
                                      ContextEnum /*context*/)
{
    ReadOIIOPlugin* ret = new ReadOIIOPlugin(handle, _extensions);

    ret->restoreStateFromParams();

    return ret;
}

static ReadOIIOPluginFactory p(kPluginIdentifier, kPluginVersionMajor, kPluginVersionMinor);
mRegisterPluginFactoryInstance(p)

    OFXS_NAMESPACE_ANONYMOUS_EXIT
