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
 * OFX SeGrain plugin.
 */

#include <algorithm>
#include <cfloat> // DBL_MAX
#include <cmath>
#include <memory>
//#include <iostream>
#if defined(_WIN32) || defined(__WIN32__) || defined(WIN32)
#define NOMINMAX 1
// windows - defined for both Win32 and Win64
#include <windows.h>
// the following must be included before SePlatform.h tries to include
// them with _CRT_NONSTDC_NO_DEPRECATE=1 and _CRT_SECURE_NO_DEPRECATE=1
#include <io.h>
#include <malloc.h>
#include <process.h>
#include <tchar.h>
#if defined(_MSC_VER) && _MSC_VER < 1900
#define snprintf _snprintf
#endif
#endif // defined(_WIN32) || defined(__WIN32__) || defined(WIN32)

#include "ofxsMacros.h"

#define SEEXPR2
#ifdef SEEXPR2
GCC_DIAG_OFF(deprecated)
#include <SeExprBuiltins.h>
#include <SeNoise.h>
GCC_DIAG_ON(deprecated)
#define SeExpr2 SeExpr
namespace SeExpr {
typedef SeExprFuncNode ExprFuncNode;
typedef SeVec3d Vec3d;
}
#else
#include <SeExpr2/Noise.h>
#endif

#if defined(_WIN32) || defined(__WIN32__) || defined(WIN32)
// fix SePlatform.h's bad defines, see https://github.com/wdas/SeExpr/issues/33
#undef snprintf
#undef strtok_r
#if defined(_MSC_VER) && _MSC_VER < 1900
#define snprintf _snprintf
#endif
#if defined(_MSC_VER) && _MSC_VER >= 1400
#define strtok_r(s, d, p) strtok_s(s, d, p)
#endif
#endif // defined(_WIN32) || defined(__WIN32__) || defined(WIN32)

#include "IOUtility.h" // validRenderScale()
#include "SeExprNoiseRange.h" // seexprFBMOctavesInRange()
#include "ofxsCoords.h"
#include "ofxsMaskMix.h"
#include "ofxsMatrix2D.h"
#include "ofxsNoise.h" // Noise::noisePlane()
#include "ofxsProcessing.H"
#include "ofxsThreadSuite.h"

using namespace OFX;

using std::string;

OFXS_NAMESPACE_ANONYMOUS_ENTER

#define kPluginName "SeGrain"
#define kPluginGrouping "Draw"
#define kPluginDescriptionCommon \
    "Adds synthetic grain.\n" \
    "Push \"presets\" to get predefined types of grain, these are the correct size for 2K scans.\n" \
    "Note that some presets require applying per-channel Blur to the output (see the Presets documentation).\n" \
    "\n" \
    "You can also adjust the sliders to match a sample piece of grain. Find a sample with a rather constant background, blur it to remove the grain, and use as input to this. View with a wipe in the viewer so you can make a match. It helps to view and match each of the red, green, blue separately.\n"
#define kPluginDescriptionGrain \
    "\n" \
    "The grain of each channel is a fractal sum of two octaves of SeExpr's gradient noise, sampled at the pixel " \
    "(x, y) on a plane of the 3-D noise: x times the pixel aspect ratio and y are divided by the channel's size " \
    "(width, height; a width or height of 0 gives no grain in that channel), the plane is " \
    "turned by 45 degrees times the irregularity about the x and y axes, and its depth is the frame plus the seed " \
    "times the channel number (1 to 3) plus half the irregularity (the frame is left out with Static Seed). The grain " \
    "is added as max(Minimum, v + noise * (v * Intensity + Black)), and, with Apply Only Through Alpha, weighted by " \
    "the Source's alpha (clamped to [0, 1]).\n" \
    "The presets are fitted to SeGrain's noise, which is weaker and finer for the same values: each channel's size and " \
    "intensity are fitted to the grain that the original values give in the Grain node whose presets menu the first " \
    "six come from (the other five, added later, are taken in the same units), from its standard deviation and its " \
    "correlations between neighbouring pixels. The shape of its histogram is not matched: SeGrain's grain is " \
    "symmetric about its mean, where that node's is slightly skewed (its tail is longer above the mean). At even " \
    "irregularities (0, 2...), the plane is parallel to the planes of the noise lattice, which shows the lattice; " \
    "avoid these values.\n"
#define kPluginDescriptionSeeAlso "See also https://web.archive.org/web/20210728000722/opticalenquiry.com/nuke/index.php?title=Integration"
#define kPluginDescription kPluginDescriptionCommon kPluginDescriptionGrain kPluginDescriptionSeeAlso
#define kPluginDescriptionV1 kPluginDescriptionCommon kPluginDescriptionSeeAlso

#define kPluginIdentifier "net.sf.openfx.SeGrain"
// History:
// version 1.0: initial version
// version 2.0: the weight of the mask is clamped to [0, 1] (MaskClampEnum::eMaskClampWeight); version 1 (obsolete)
//              is kept, so that old projects render as before. Changed before any release (#653): the noise is
//              sampled at Rx(-a) Ry(-a) (x / width, y / height, z), as the reference's Grain (the development builds
//              applied a permuted rotation, in the other order, at the pixel centres), the size is 2-D (width and
//              height), the grain is masked by the Source's alpha (Apply Only Through Alpha, on by default), and the
//              presets are fitted to the reference's renders on SeGrain's noise (tools/segrain_presets.py); projects
//              of those development builds render differently. Also changed before any release (#777): the width
//              is in square pixels (it counts the pixel aspect ratio, as openfx-misc's Grain), and a width or height
//              of 0 gives no grain in that channel (it was clamped to 0.001, a grain smaller than a pixel)
// versions 1.0 and 2.0, since Natron 2.5.0 (#781, #779): no grain where a noise coordinate of either octave would
//              overflow SeExpr's integer lattice index (SeExprNoiseRange.h), i.e. a coordinate p, of the plane of a
//              seed or a frame near 1.07e9, below -(2^30 + 616.5) or from 2^30 - 618 on; 2.5.0 called the noise
//              there, undefined behaviour from -(2^30 + 617) and from 2^30 - 617.5 on (the two half units between
//              are the bounds' spare unit, against a fused multiply-add)
#define kPluginVersionMajor 2 // Incrementing this number means that you have broken backwards compatibility of the plug-in.
#define kPluginVersionMinor 0 // Increment this when you have fixed a bug or made it faster.
#define kPluginVersionMinorV1 0 // the minor version of version 1
#define kPluginVersionMajorMaskClamp 2 // the first major version that clamps the weight of the mask (ofxsMaskClampFromMajor)
static_assert(kPluginVersionMajorMaskClamp <= kPluginVersionMajor, "the first major version that clamps the mask weight must exist");

#define kSupportsTiles 1
#define kSupportsMultiResolution 1
#define kSupportsRenderScale 1
#define kSupportsMultipleClipPARs false
#define kSupportsMultipleClipDepths false
#define kRenderThreadSafety eRenderFullySafe

#define kParamSeed "grainSeed"
#define kParamSeedLabel "Seed"
#define kParamSeedHint "Change this value to make different instances of this operator produce different noise."
#define kParamSeedDefault 134.

#define kParamStaticSeed "staticSeed"
#define kParamStaticSeedLabel "Static Seed"
#define kParamStaticSeedHint "When enabled, the seed is not combined with the frame number, and thus the effect is the same for all frames for a given seed number."

#define kParamPresets "grainPresets"
#define kParamPresetsLabel "Presets"
#define kParamPresetsHint "Presets for common types of film."
#define kParamPresetsOptionOther "Other"

#define kSizeMin 0.001 // minimum grain size (a size of 0 gives no grain in version 2)

struct PresetStruct {
    // Size:
    double red_size;
    double green_size;
    double blue_size;
    // Irregularity:
    double red_i;
    double green_i;
    double blue_i;
    // Intensity:
    double red_m;
    double green_m;
    double blue_m;
    const char* label;
    const char* hint;
};

#define NUMPRESETS 11
// The original presets, in the units of the reference's Grain (its noise): the first 6 are the "presets" menu of its
// Grain2.gizmo (shipped in readable form); the last 5 were added to SeGrain in f63c2731, with no recorded source, and
// are taken in the same units. Version 1 uses them as they are. tools/segrain_presets.py's PRESETS is a copy of this
// table: keep the two equal.
static const PresetStruct gReferenceGrainPresets[NUMPRESETS] = {
    { /*red_size*/ 3.30, /*green_size*/ 2.90, /*blue_size*/ 2.50, /*red_i*/ 0.60, /*green_i*/ 0.60, /*blue_i*/ 0.60, /*red_m*/ 0.42, /*green_m*/ 0.46, /*blue_m*/ 0.85, /*label*/ "Kodak 5248", /* hint*/ nullptr },
    { /*red_size*/ 2.70, /*green_size*/ 2.60, /*blue_size*/ 2.40, /*red_i*/ 1.00, /*green_i*/ 0.76, /*blue_i*/ 0.65, /*red_m*/ 0.37, /*green_m*/ 0.60, /*blue_m*/ 1.65, /*label*/ "Kodak 5279", /* hint*/ nullptr },
    { /*red_size*/ 1.87, /*green_size*/ 2.60, /*blue_size*/ 2.44, /*red_i*/ 1.00, /*green_i*/ 0.76, /*blue_i*/ 0.79, /*red_m*/ 0.41, /*green_m*/ 0.60, /*blue_m*/ 1.80, /*label*/ "Kodak FX214", /* hint*/ nullptr },
    { /*red_size*/ 0.04, /*green_size*/ 0.10, /*blue_size*/ 0.90, /*red_i*/ 0.90, /*green_i*/ 0.76, /*blue_i*/ 0.81, /*red_m*/ 0.49, /*green_m*/ 0.50, /*blue_m*/ 1.55, /*label*/ "Kodak GT5274", /* hint*/ nullptr },
    { /*red_size*/ 0.23, /*green_size*/ 1.20, /*blue_size*/ 1.40, /*red_i*/ 0.60, /*green_i*/ 0.86, /*blue_i*/ 0.60, /*red_m*/ 0.48, /*green_m*/ 0.42, /*blue_m*/ 0.87, /*label*/ "Kodak 5217", /* hint*/ nullptr },
    { /*red_size*/ 0.10, /*green_size*/ 1.60, /*blue_size*/ 1.91, /*red_i*/ 0.60, /*green_i*/ 0.86, /*blue_i*/ 0.73, /*red_m*/ 0.38, /*green_m*/ 0.17, /*blue_m*/ 0.87, /*label*/ "Kodak 5218", /* hint*/ nullptr },
    { /*red_size*/ 1.20, /*green_size*/ 1.40, /*blue_size*/ 1.30, /*red_i*/ 1.20, /*green_i*/ 0.60, /*blue_i*/ 0.90, /*red_m*/ 0.37, /*green_m*/ 0.31, /*blue_m*/ 0.85, /*label*/ "Kodak 5219", /* hint*/ nullptr },
    { /*red_size*/ 0.10, /*green_size*/ 1.00, /*blue_size*/ 1.00, /*red_i*/ 0.60, /*green_i*/ 0.86, /*blue_i*/ 0.73, /*red_m*/ 0.20, /*green_m*/ 0.24, /*blue_m*/ 0.47, /*label*/ "Kodak 5201", /* hint*/ nullptr },
    { /*red_size*/ 0.60, /*green_size*/ 0.80, /*blue_size*/ 1.00, /*red_i*/ 0.70, /*green_i*/ 1.00, /*blue_i*/ 0.30, /*red_m*/ 0.34, /*green_m*/ 0.38, /*blue_m*/ 0.85, /*label*/ "Kodak 5213", /* hint*/ "Combine with Blur(R,size=1), Blur(G,size=1), Blur(B,size=1.1)" }, // add blur with size (1, 1, 1.1)
    { /*red_size*/ 1.50, /*green_size*/ 1.00, /*blue_size*/ 1.30, /*red_i*/ 0.60, /*green_i*/ 0.86, /*blue_i*/ 3.43, /*red_m*/ 0.08, /*green_m*/ 0.12, /*blue_m*/ 0.32, /*label*/ "Kodak 5245", /* hint*/ "Combine with Blur(G,size=1.2), Blur(B,size=1.15)" }, // add blur with size (0, 1.2, 1.15)
    { /*red_size*/ 1.70, /*green_size*/ 1.70, /*blue_size*/ 1.70, /*red_i*/ 0.30, /*green_i*/ 0.30, /*blue_i*/ 0.30, /*red_m*/ 0.15, /*green_m*/ 0.15, /*blue_m*/ 0.15, /*label*/ "Digital Noise", /* hint*/ nullptr },
};

// SeGrain's presets (version 2): the sizes and intensities fitted by tools/segrain_presets.py (#653) to the reference's
// Grain rendering each original preset (the last 5 taken in its units too), with SupportExt's grain fit
// (parity/grainfit.py), on SeGrain's noise on its planes: SeGrain's noise is weaker and finer for the same values. The
// intensities are about 1.21 times the original ones above 2 pixels and 1.08 times below (where that node computes one
// octave), and the fitted sizes up to 15 % larger (the geometric mean of the sizes fitted along x and y, which differ by
// about 10 %, the other way at irregularity 2: an anisotropy of the reference's noise lattice, not copied). No preset's
// grain is blurred (the fit identifies no blur). The sizes finer than the fit's limit (about 1.2 pixels: Kodak GT5274's,
// 5217's red and green, 5218's red, 5219's red, 5201's, 5213's, 5245's green and blue) keep their original values, and
// only their intensities are fitted. The irregularities are not fitted. Re-run the script if the noise changes.
static const PresetStruct gPresets[NUMPRESETS] = {
    { /*red_size*/ 3.38, /*green_size*/ 2.97, /*blue_size*/ 2.57, /*red_i*/ 0.60, /*green_i*/ 0.60, /*blue_i*/ 0.60, /*red_m*/ 0.507, /*green_m*/ 0.555, /*blue_m*/ 1.029, /*label*/ "Kodak 5248", /* hint*/ nullptr },
    { /*red_size*/ 2.73, /*green_size*/ 2.65, /*blue_size*/ 2.47, /*red_i*/ 1.00, /*green_i*/ 0.76, /*blue_i*/ 0.65, /*red_m*/ 0.449, /*green_m*/ 0.727, /*blue_m*/ 1.995, /*label*/ "Kodak 5279", /* hint*/ nullptr },
    { /*red_size*/ 2.09, /*green_size*/ 2.65, /*blue_size*/ 2.49, /*red_i*/ 1.00, /*green_i*/ 0.76, /*blue_i*/ 0.79, /*red_m*/ 0.445, /*green_m*/ 0.727, /*blue_m*/ 2.180, /*label*/ "Kodak FX214", /* hint*/ nullptr },
    { /*red_size*/ 0.04, /*green_size*/ 0.10, /*blue_size*/ 0.90, /*red_i*/ 0.90, /*green_i*/ 0.76, /*blue_i*/ 0.81, /*red_m*/ 0.530, /*green_m*/ 0.542, /*blue_m*/ 1.675, /*label*/ "Kodak GT5274", /* hint*/ nullptr },
    { /*red_size*/ 0.23, /*green_size*/ 1.20, /*blue_size*/ 1.49, /*red_i*/ 0.60, /*green_i*/ 0.86, /*blue_i*/ 0.60, /*red_m*/ 0.518, /*green_m*/ 0.452, /*blue_m*/ 0.942, /*label*/ "Kodak 5217", /* hint*/ nullptr },
    { /*red_size*/ 0.10, /*green_size*/ 1.75, /*blue_size*/ 2.19, /*red_i*/ 0.60, /*green_i*/ 0.86, /*blue_i*/ 0.73, /*red_m*/ 0.410, /*green_m*/ 0.183, /*blue_m*/ 0.941, /*label*/ "Kodak 5218", /* hint*/ nullptr },
    { /*red_size*/ 1.20, /*green_size*/ 1.49, /*blue_size*/ 1.33, /*red_i*/ 1.20, /*green_i*/ 0.60, /*blue_i*/ 0.90, /*red_m*/ 0.399, /*green_m*/ 0.334, /*blue_m*/ 0.919, /*label*/ "Kodak 5219", /* hint*/ nullptr },
    { /*red_size*/ 0.10, /*green_size*/ 1.00, /*blue_size*/ 1.00, /*red_i*/ 0.60, /*green_i*/ 0.86, /*blue_i*/ 0.73, /*red_m*/ 0.216, /*green_m*/ 0.259, /*blue_m*/ 0.509, /*label*/ "Kodak 5201", /* hint*/ nullptr },
    { /*red_size*/ 0.60, /*green_size*/ 0.80, /*blue_size*/ 1.00, /*red_i*/ 0.70, /*green_i*/ 1.00, /*blue_i*/ 0.30, /*red_m*/ 0.367, /*green_m*/ 0.413, /*blue_m*/ 0.920, /*label*/ "Kodak 5213", /* hint*/ "Combine with Blur(R,size=1), Blur(G,size=1), Blur(B,size=1.1)" },
    { /*red_size*/ 1.63, /*green_size*/ 1.00, /*blue_size*/ 1.30, /*red_i*/ 0.60, /*green_i*/ 0.86, /*blue_i*/ 3.43, /*red_m*/ 0.086, /*green_m*/ 0.129, /*blue_m*/ 0.347, /*label*/ "Kodak 5245", /* hint*/ "Combine with Blur(G,size=1.2), Blur(B,size=1.15)" },
    { /*red_size*/ 1.92, /*green_size*/ 1.93, /*blue_size*/ 1.94, /*red_i*/ 0.30, /*green_i*/ 0.30, /*blue_i*/ 0.30, /*red_m*/ 0.162, /*green_m*/ 0.162, /*blue_m*/ 0.162, /*label*/ "Digital Noise", /* hint*/ nullptr },
};

#define kParamGroupSize "grainSize"
#define kParamGroupSizeLabel "Size"
#define kParamGroupSizeHint "Grain size."

#define kParamSizeAll "grainSizeAll"
#define kParamSizeAllLabel "All"
#define kParamSizeAllHint "Global factor on grain size. Useful if working with scans which are not 2K (the preset sizes are computed for 2K scans)."
#define kParamSizeAllDefault 1.

#define kParamSizeRed "grainSizeRed"
#define kParamSizeRedLabel "Red"
#define kParamSizeRedHint "Red grain size (in pixels)."
#define kParamSizeRedHint2D "Red grain size, its width and height, in pixels at full resolution (canonical: the width counts the pixel aspect ratio). 0 gives no grain."

#define kParamSizeGreen "grainSizeGreen"
#define kParamSizeGreenLabel "Green"
#define kParamSizeGreenHint "Green grain size (in pixels)."
#define kParamSizeGreenHint2D "Green grain size, its width and height, in pixels at full resolution (canonical: the width counts the pixel aspect ratio). 0 gives no grain."

#define kParamSizeBlue "grainSizeBlue"
#define kParamSizeBlueLabel "Blue"
#define kParamSizeBlueHint "Blue grain size (in pixels)."
#define kParamSizeBlueHint2D "Blue grain size, its width and height, in pixels at full resolution (canonical: the width counts the pixel aspect ratio). 0 gives no grain."

#define kParamGroupIrregularity "grainIrregularity"
#define kParamGroupIrregularityLabel "Irregularity"
#define kParamGroupIrregularityHint "Grain irregularity."
#define kParamGroupIrregularityHint2 "Grain irregularity: the plane of the noise is turned by 45 degrees times the irregularity about its x and y axes. At even values (0, 2...), it is parallel to the planes of the noise lattice, which shows the lattice: avoid these values."

#define kParamIrregularityRed "grainIrregularityRed"
#define kParamIrregularityRedLabel "Red"
#define kParamIrregularityRedHint "Red grain irregularity."

#define kParamIrregularityGreen "grainIrregularityGreen"
#define kParamIrregularityGreenLabel "Green"
#define kParamIrregularityGreenHint "Green grain irregularity."

#define kParamIrregularityBlue "grainIrregularityBlue"
#define kParamIrregularityBlueLabel "Blue"
#define kParamIrregularityBlueHint "Blue grain irregularity."

#define kParamGroupIntensity "grainIntensity"
#define kParamGroupIntensityLabel "Intensity"
#define kParamGroupIntensityHint "Amount of grain to add to a white pixel."

#define kParamIntensityRed "grainIntensityRed"
#define kParamIntensityRedLabel "Red"
#define kParamIntensityRedHint "Amount of red grain to add to a white pixel."

#define kParamIntensityGreen "grainIntensityGreen"
#define kParamIntensityGreenLabel "Green"
#define kParamIntensityGreenHint "Amount of green grain to add to a white pixel."

#define kParamIntensityBlue "grainIntensityBlue"
#define kParamIntensityBlueLabel "Blue"
#define kParamIntensityBlueHint "Amount of blue grain to add to a white pixel."

#define kParamColorCorr "colorCorr"
#define kParamColorCorrLabel "Correlation"
#define kParamColorCorrHint "This parameter specifies the apparent colorfulness of the grain.  The value represents how closely the grain in each channel overlaps. This means that negative color correlation values decrease the amount of overlap, which increases the apparent color of the grain, while positive values decrease its colorfulness."
#define kParamColorCorrDefault 0.

#define kParamIntensityBlack "grainBlack"
#define kParamIntensityBlackLabel "Black"
#define kParamIntensityBlackHint "Amount of grain to add everywhere."
#define kParamIntensityBlackDefault 0., 0., 0.

#define kParamIntensityMinimum "grainMinimum"
#define kParamIntensityMinimumLabel "Minimum"
#define kParamIntensityMinimumHint "Minimum black level."
#define kParamIntensityMinimumDefault 0., 0., 0.

#define kParamMaskGrain "maskGrain"
#define kParamMaskGrainLabel "Apply Only Through Alpha"
#define kParamMaskGrainHint "Weight the grain by the Source's alpha, clamped to [0, 1]: no grain where the alpha is 0. A Source without alpha (RGB) is opaque; where there is no Source pixel (outside the Source, or without a Source), the alpha is 0. The Mask input and Mix apply on top of it."

#define kParamMaskGrainInvert "maskGrainInvert"
#define kParamMaskGrainInvertLabel "Invert Alpha"
#define kParamMaskGrainInvertHint "With Apply Only Through Alpha, weight the grain by one minus the Source's alpha (clamped to [0, 1]) instead."

static bool gHostIsNatron = false;

// The version of the grain: version 1 (obsolete) keeps its transform and its sampling at the pixel centres
enum class GrainVersionEnum {
    eGrainVersion1,
    eGrainVersion2,
};

// The weight of the grain (version 2): 1, the Source's alpha (Apply Only Through Alpha), or one minus it (Invert
// Alpha), the alpha clamped to [0, 1]
enum class AlphaMaskEnum {
    eAlphaMaskNone,
    eAlphaMaskAlpha,
    eAlphaMaskInverted,
};

class SeGrainProcessorBase
    : public ImageProcessor {
protected:
    const Image* _srcImg;
    const Image* _maskImg;
    bool _doMasking;
    double _mix;
    bool _maskInvert;
    MaskClampEnum _maskClamp;
    OfxPointD _renderScale;
    double _time;
    double _seed;
    // double _size[3];
    // double _irregularity[3];
    double _intensity[3];
    double _colorCorr;
    double _black[3];
    double _minimum[3];
    AlphaMaskEnum _alphaMask; // the weight of the grain
    bool _pixelCentres; // sample the noise at the pixel centres (version 1), else at the pixel (x, y)
    bool _noGrain[3]; // a width or height of 0 (version 2): no grain in that channel
    Matrix3x3 _invtransform[3];

public:
    SeGrainProcessorBase(ImageEffect& instance,
                         const RenderArguments& args)
        : ImageProcessor(instance)
        , _srcImg(NULL)
        , _maskImg(NULL)
        , _doMasking(false)
        , _mix(1.)
        , _maskInvert(false)
        , _maskClamp(MaskClampEnum::eMaskClampNone)
        , _renderScale(OFX::IO::validRenderScale(args.renderScale))
        , _time(args.time)
        , _seed(0.)
        , _colorCorr(0.)
        , _alphaMask(AlphaMaskEnum::eAlphaMaskNone)
        , _pixelCentres(false)
        , _noGrain{ false, false, false }
    {
    }

    void setSrcImg(const Image* v) { _srcImg = v; }

    void setMaskImg(const Image* v,
                    bool maskInvert,
                    MaskClampEnum maskClamp)
    {
        _maskImg = v;
        _maskInvert = maskInvert;
        _maskClamp = maskClamp;
    }

    void doMasking(bool v) { _doMasking = v; }

    // size[c] is the width and height of the grain of channel c (in pixels at render scale 1). Version 1 samples
    // its noise at the pixel centres, at rotY * rotX * (x / size, y / size, z) where rotY is a permuted rotation
    // (Pi Ry(-a), Pi the permutation (x, y, z) -> (y, z, x)), and has no alpha mask. Version 2 samples it at the
    // pixel (x, y), at Rx(-a) Ry(-a) (x / width, y / height, z), with the reference's Grain's knob values: its
    // Grain2.gizmo (shipped in readable form) sets size {width height}, xrotate = yrotate = 45 * irregularity and
    // zoffset = frame + (1 + c) * seed + irregularity / 2. The order of the rotations and the sampling at the pixel
    // were measured on its renders (tests/nuke/grain_probe.py): moving zoffset by one lattice period (16) along the
    // z axis of Rx(-a) Ry(-a) shifts its image by whole pixels (correlation 1, about 0 for the other orders), and at
    // irregularity 0, size 4 and an integer zoffset, its grain is 0 at the pixels (4i, 4j), the lattice points.
    // In version 2, the width is in square pixels (par is the output's pixel aspect ratio), as openfx-misc's Grain;
    // the reference's Grain ignores the pixel aspect ratio (its renders at PAR 1 and 768/720 are identical,
    // tests/nuke/grain.py), and so does version 1. In version 2, a width or height of 0 gives no grain in that
    // channel, as the reference's Grain (measured by openfx-misc's Grain parity case "green size 0"); version 1
    // clamps it to kSizeMin, as both versions clamp the other sizes.
    void setValues(double mix,
                   double seed,
                   bool staticSeed,
                   const double size[3][2],
                   const double irregularity[3],
                   const double intensity[3],
                   double colorCorr,
                   const double black[3],
                   const double minimum[3],
                   AlphaMaskEnum alphaMask,
                   double par,
                   GrainVersionEnum version)
    {
        const bool legacy = (version == GrainVersionEnum::eGrainVersion1);
        _mix = mix;
        // set plugin parameter values
        _seed = seed;
        _colorCorr = colorCorr;
        _alphaMask = alphaMask;
        _pixelCentres = legacy;
        for (int c = 0; c < 3; ++c) {
            _intensity[c] = intensity[c];
            _black[c] = black[c];
            _minimum[c] = minimum[c];

            // the y axis is scaled by the y render scale (it was the x render scale)
            const double z = (staticSeed ? 0. : _time) + (1 + c) * seed + irregularity[c] / 2.;
            // version 2: no grain for a width or height of 0 (or NaN, from the host), and the width in square
            // pixels, par / (rs.x width); both versions clamp the other sizes to kSizeMin
            _noGrain[c] = !legacy && ((size[c][0] == 0.) || (size[c][1] == 0.) || OFX::IsNaN(size[c][0]) || OFX::IsNaN(size[c][1]));
            const double parX = legacy ? 1. : Coords::parOrOne(par);
            const double sx = _noGrain[c] ? 0. : parX / _renderScale.x / (std::max)(size[c][0], kSizeMin);
            const double sy = _noGrain[c] ? 0. : 1. / _renderScale.y / (std::max)(size[c][1], kSizeMin);
            Matrix3x3 sizeMat(sx, 0., 0.,
                              0., sy, 0.,
                              0., 0., z); // (noisePlane() ignores the last row, and takes z on its own)
            if (legacy) {
                double rads = irregularity[c] * 45. * OFXS_PI / 180.;
                double ca = std::cos(rads);
                double sa = std::sin(rads);
                // Rx(-a)
                Matrix3x3 rotX(1, 0, 0,
                               0, ca, sa,
                               0, -sa, ca);
                // Pi Ry(-a) (version 1)
                Matrix3x3 rotY(0, 1, 0,
                               sa, 0, ca,
                               ca, 0, -sa);
                _invtransform[c] = rotY * rotX * sizeMat;
            } else {
                // Rx(-a) Ry(-a) (x / width, y / height, z): NoiseOFX's plane (SupportExt's noisePlane()), with both
                // angles 45 times the irregularity
                const OFX::Noise::NoisePlane plane = OFX::Noise::noisePlane(sizeMat, z, irregularity[c] * 45., irregularity[c] * 45.);
                _invtransform[c] = plane.matrix();
            }
        }
    }
};

template <class PIX, int nComponents, int maxValue>
class SeGrainProcessor
    : public SeGrainProcessorBase {
public:
    SeGrainProcessor(ImageEffect& instance,
                     const RenderArguments& args)
        : SeGrainProcessorBase(instance, args)
    {
        // const double time = args.time;

        // TODO: any pre-computation goes here (such as computing a LUT)
    }

    void multiThreadProcessImages(const OfxRectI& procWindow, const OfxPointD& rs)
    {
        // renderScale is handled upstream, see sizeMat
        unused(rs);
        const int octaves = 2;
        const double lacunarity = 2.;
        const double gain = 0.5;
        const double offset = _pixelCentres ? 0.5 : 0.;
        float unpPix[4];

        for (int y = procWindow.y1; y < procWindow.y2; y++) {
            if (_effect.abort()) {
                break;
            }

            PIX* dstPix = (PIX*)_dstImg->getPixelAddress(procWindow.x1, y);
            for (int x = procWindow.x1; x < procWindow.x2; x++) {
                Point3D p(x + offset, y + offset, 1);
                const PIX* srcPix = (const PIX*)(_srcImg ? _srcImg->getPixelAddress(x, y) : 0);
                ofxsToRGBA<PIX, nComponents, maxValue>(srcPix, unpPix);

                double result[3];
                for (int c = 0; c < 3; ++c) {
                    if (_noGrain[c]) {
                        result[c] = 0.;
                        continue;
                    }
                    Point3D pc = _invtransform[c] * p;
                    double args[3] = { pc.x, pc.y, pc.z };
                    // the grain is 0 where an octave's coordinates would overflow SeExpr's lattice index (or are NaN),
                    // in both versions, which only a seed or a frame near 1.07e9 reaches (SeExprNoiseRange.h, and the
                    // History above)
                    if (OFX::IO::seexprFBMOctavesInRange(args, octaves, lacunarity) < octaves) {
                        result[c] = 0.;
                        continue;
                    }
                    // process the pixel (the actual computation goes here)
                    // double fbm(int n, const SeVec3d* args) in SeExprBuiltins.cpp
                    SeExpr2::FBM<3, 1, false>(args, &result[c], octaves, lacunarity, gain);
                }
                if (_colorCorr != 0.) {
                    // apply color correction:
                    // "The value represents how closely the grain in each channel overlaps. This means that negative color correlation values decrease the amount of overlap, which increases the apparent color of the grain, while positive values decrease its colorfulness."
                    double l = 0.2126 * result[0] + 0.7152 * result[1] + 0.0722 * result[2]; // Rec709 color math
                    // double l = (result[0] + result[1] + result[2])/3; // average color math
                    for (int c = 0; c < 3; ++c) {
                        // (a channel without grain stays without grain)
                        result[c] = _noGrain[c] ? 0. : result[c] * (1. - _colorCorr) + l * _colorCorr;
                    }
                }
                // the weight of the grain: the Source's alpha, clamped to [0, 1] (an image without alpha is opaque, a
                // missing Source pixel transparent)
                double weight = 1.;
                if (_alphaMask != AlphaMaskEnum::eAlphaMaskNone) {
                    const double alpha = !srcPix ? 0. : (nComponents == 4) ? (std::max)(0., (std::min)((double)unpPix[3], 1.)) : 1.;
                    weight = (_alphaMask == AlphaMaskEnum::eAlphaMaskInverted) ? 1. - alpha : alpha;
                }
                for (int c = 0; c < 3; ++c) {
                    const double grained = (std::max)(_minimum[c], unpPix[c] + result[c] * (unpPix[c] * _intensity[c] + _black[c]));
                    // at weight 1 (always in version 1), the grained value as it is: v + weight * (grained - v)
                    // would round differently, and change version 1's output
                    unpPix[c] = (weight == 1.) ? (float)grained : (float)(unpPix[c] + weight * (grained - unpPix[c]));
                }
                ofxsMaskMixPix<PIX, nComponents, maxValue, true>(unpPix, x, y, srcPix, _doMasking, _maskImg, (float)_mix, _maskInvert, dstPix, /*maskFringe=*/false, _maskClamp);
                dstPix += nComponents;
            }
        }
    }
};

////////////////////////////////////////////////////////////////////////////////
/** @brief The plugin that does our work */
class SeGrainPlugin
    : public ImageEffect {
public:
    /** @brief ctor */
    SeGrainPlugin(OfxImageEffectHandle handle, unsigned int majorVersion)
        : ImageEffect(handle)
        , _dstClip(NULL)
        , _srcClip(NULL)
        , _maskClip(NULL)
        , _mix(NULL)
        , _maskApply(NULL)
        , _maskInvert(NULL)
        , _maskClamp(ofxsMaskClampFromMajor(majorVersion, kPluginVersionMajorMaskClamp))
        , _legacy(majorVersion < 2)
        , _presetTable(majorVersion < 2 ? gReferenceGrainPresets : gPresets)
    {

        _dstClip = fetchClip(kOfxImageEffectOutputClipName);
        assert(_dstClip && (!_dstClip->isConnected() || _dstClip->getPixelComponents() == ePixelComponentRGB || _dstClip->getPixelComponents() == ePixelComponentRGBA || _dstClip->getPixelComponents() == ePixelComponentAlpha));
        _srcClip = getContext() == eContextGenerator ? NULL : fetchClip(kOfxImageEffectSimpleSourceClipName);
        assert((!_srcClip && getContext() == eContextGenerator) || (_srcClip && (!_srcClip->isConnected() || _srcClip->getPixelComponents() == ePixelComponentRGB || _srcClip->getPixelComponents() == ePixelComponentRGBA || _srcClip->getPixelComponents() == ePixelComponentAlpha)));
        _maskClip = fetchClip(getContext() == eContextPaint ? "Brush" : "Mask");
        assert(!_maskClip || !_maskClip->isConnected() || _maskClip->getPixelComponents() == ePixelComponentAlpha);

        // fetch noise parameters

        _mix = fetchDoubleParam(kParamMix);
        _maskApply = paramExists(kParamMaskApply) ? fetchBooleanParam(kParamMaskApply) : 0;
        _maskInvert = fetchBooleanParam(kParamMaskInvert);
        assert(_mix && _maskInvert);

        _seed = fetchDoubleParam(kParamSeed);
        _staticSeed = fetchBooleanParam(kParamStaticSeed);
        _presets = fetchChoiceParam(kParamPresets);
        _sizeAll = fetchDoubleParam(kParamSizeAll);
        const char* const sizeNames[3] = { kParamSizeRed, kParamSizeGreen, kParamSizeBlue };
        for (int c = 0; c < 3; ++c) {
            // version 1: one size; version 2: the width and height
            _size[c] = _legacy ? fetchDoubleParam(sizeNames[c]) : nullptr;
            _size2D[c] = _legacy ? nullptr : fetchDouble2DParam(sizeNames[c]);
        }
        _maskGrain = _legacy ? nullptr : fetchBooleanParam(kParamMaskGrain);
        _maskGrainInvert = _legacy ? nullptr : fetchBooleanParam(kParamMaskGrainInvert);
        assert(_legacy || (_maskGrain && _maskGrainInvert && _size2D[0] && _size2D[1] && _size2D[2]));
        assert(!_legacy || (_size[0] && _size[1] && _size[2]));
        _irregularity[0] = fetchDoubleParam(kParamIrregularityRed);
        _irregularity[1] = fetchDoubleParam(kParamIrregularityGreen);
        _irregularity[2] = fetchDoubleParam(kParamIrregularityBlue);
        _intensity[0] = fetchDoubleParam(kParamIntensityRed);
        _intensity[1] = fetchDoubleParam(kParamIntensityGreen);
        _intensity[2] = fetchDoubleParam(kParamIntensityBlue);
        _colorCorr = fetchDoubleParam(kParamColorCorr);
        _intensityBlack = fetchRGBParam(kParamIntensityBlack);
        _intensityMinimum = fetchRGBParam(kParamIntensityMinimum);
        assert(_seed && _staticSeed && _presets && _sizeAll && _irregularity[0] && _irregularity[1] && _irregularity[2] && _intensity[0] && _intensity[1] && _intensity[2] && _colorCorr && _intensityBlack && _intensityMinimum);
        _sublabel = fetchStringParam(kNatronOfxParamStringSublabelName);
        assert(_sublabel);

        int preset;
        _presets->getValue(preset);
        if ((preset < 0) || (preset >= NUMPRESETS)) {
            _sublabel->setValue("");
        } else {
            _sublabel->setValue(_presetTable[preset].label);
        }
    }

private:
    /* Override the render */
    virtual void render(const RenderArguments& args) OVERRIDE FINAL;

    template <int nComponents>
    void renderForComponents(const RenderArguments& args);

    template <class PIX, int nComponents, int maxValue>
    void renderForBitDepth(const RenderArguments& args);

    /* set up and run a processor */
    void setupAndProcess(SeGrainProcessorBase&, const RenderArguments& args);

    virtual bool isIdentity(const IsIdentityArguments& args, Clip*& identityClip, double& identityTime, int& view, std::string& plane) OVERRIDE FINAL;
    virtual void changedParam(const InstanceChangedArgs& args, const string& paramName) OVERRIDE FINAL;

    /* Override the clip preferences, we need to say we are setting the frame varying flag */
    virtual void getClipPreferences(ClipPreferencesSetter& clipPreferences) OVERRIDE FINAL
    {
        bool staticSeed = _staticSeed->getValue();

        if (!staticSeed) {
            clipPreferences.setOutputFrameVarying(true);
        }
        clipPreferences.setOutputHasContinuousSamples(true);
    }

private:
    // do not need to delete these, the ImageEffect is managing them for us
    Clip* _dstClip;
    Clip* _srcClip;
    Clip* _maskClip;
    DoubleParam* _mix;
    BooleanParam* _maskApply;
    BooleanParam* _maskInvert;
    const MaskClampEnum _maskClamp; // eMaskClampNone in version 1
    const bool _legacy; // version 1: one size per channel, the version 1 transform, no alpha mask
    const PresetStruct* const _presetTable; // the presets of this version
    DoubleParam* _seed;
    BooleanParam* _staticSeed;
    ChoiceParam* _presets;
    DoubleParam* _sizeAll;
    DoubleParam* _size[3]; // version 1
    Double2DParam* _size2D[3]; // version 2
    BooleanParam* _maskGrain; // version 2
    BooleanParam* _maskGrainInvert; // version 2
    DoubleParam* _irregularity[3];
    DoubleParam* _intensity[3];
    DoubleParam* _colorCorr;
    RGBParam* _intensityBlack;
    RGBParam* _intensityMinimum;
    StringParam* _sublabel;
};

////////////////////////////////////////////////////////////////////////////////
/** @brief render for the filter */

////////////////////////////////////////////////////////////////////////////////
// basic plugin render function, just a skelington to instantiate templates from

/* set up and run a processor */
void
SeGrainPlugin::setupAndProcess(SeGrainProcessorBase& processor,
                               const RenderArguments& args)
{
    const double time = args.time;

    std::unique_ptr<Image> dst(_dstClip->fetchImage(time));
    if (!dst.get()) {
        throwSuiteStatusException(kOfxStatFailed);
    }
    BitDepthEnum dstBitDepth = dst->getPixelDepth();
    PixelComponentEnum dstComponents = dst->getPixelComponents();
    if ((dstBitDepth != _dstClip->getPixelDepth()) || (dstComponents != _dstClip->getPixelComponents())) {
        OFX::IO::persistentErrorAndThrow(*this, "OFX Host gave image with wrong depth or components");
    }
    checkBadRenderScaleOrField(dst, args);
    std::unique_ptr<const Image> src((_srcClip && _srcClip->isConnected()) ? _srcClip->fetchImage(time) : nullptr);
    if (src.get()) {
        checkBadRenderScaleOrField(src, args);
        BitDepthEnum srcBitDepth = src->getPixelDepth();
        PixelComponentEnum srcComponents = src->getPixelComponents();
        // (the render failures post a message and return kOfxStatFailed: the OFX spec lists no other code for them,
        // #494)
        if ((srcBitDepth != dstBitDepth) || (srcComponents != dstComponents)) {
            OFX::IO::persistentErrorAndThrow(*this, "SeGrain: the source and output images have different bit depths or components.");
        }
    }
    bool doMasking = ((!_maskApply || _maskApply->getValueAtTime(time)) && _maskClip && _maskClip->isConnected());
    std::unique_ptr<const Image> mask(doMasking ? _maskClip->fetchImage(time) : nullptr);
    if (mask.get()) {
        checkBadRenderScaleOrField(mask, args);
    }
    if (doMasking) {
        bool maskInvert;
        _maskInvert->getValueAtTime(time, maskInvert);
        processor.doMasking(true);
        processor.setMaskImg(mask.get(), maskInvert, _maskClamp);
    }

    processor.setDstImg(dst.get());
    processor.setSrcImg(src.get());
    processor.setRenderWindow(args.renderWindow, args.renderScale);

    // fetch grain parameter values

    double mix = _mix->getValueAtTime(time);
    double seed = _seed->getValueAtTime(time);
    bool staticSeed = _staticSeed->getValueAtTime(time);
    double sizeAll = _sizeAll->getValueAtTime(time);
    double size[3][2];
    double irregularity[3];
    double intensity[3];
    for (int c = 0; c < 3; ++c) {
        if (_legacy) {
            size[c][0] = size[c][1] = _size[c]->getValueAtTime(time) * sizeAll;
        } else {
            _size2D[c]->getValueAtTime(time, size[c][0], size[c][1]);
            size[c][0] *= sizeAll;
            size[c][1] *= sizeAll;
        }
        irregularity[c] = _irregularity[c]->getValueAtTime(time);
        intensity[c] = _intensity[c]->getValueAtTime(time);
    }
    double colorCorr;
    _colorCorr->getValueAtTime(time, colorCorr);
    double black[3];
    _intensityBlack->getValueAtTime(time, black[0], black[1], black[2]);
    double minimum[3];
    _intensityMinimum->getValueAtTime(time, minimum[0], minimum[1], minimum[2]);

    AlphaMaskEnum alphaMask = AlphaMaskEnum::eAlphaMaskNone;
    if (!_legacy && _maskGrain->getValueAtTime(time)) {
        alphaMask = _maskGrainInvert->getValueAtTime(time) ? AlphaMaskEnum::eAlphaMaskInverted : AlphaMaskEnum::eAlphaMaskAlpha;
    }

    processor.setValues(mix, seed, staticSeed, size, irregularity, intensity, colorCorr, black, minimum, alphaMask,
                        _dstClip->getPixelAspectRatio(), _legacy ? GrainVersionEnum::eGrainVersion1 : GrainVersionEnum::eGrainVersion2);
    processor.process();
} // SeGrainPlugin::setupAndProcess

// the overridden render function
void
SeGrainPlugin::render(const RenderArguments& args)
{
    // std::cout << "render!\n";
    //  instantiate the render code based on the pixel depth of the dst clip
    PixelComponentEnum dstComponents = _dstClip->getPixelComponents();

    assert(kSupportsMultipleClipPARs || !_srcClip || !_srcClip->isConnected() || _srcClip->getPixelAspectRatio() == _dstClip->getPixelAspectRatio());
    assert(kSupportsMultipleClipDepths || !_srcClip || !_srcClip->isConnected() || _srcClip->getPixelDepth() == _dstClip->getPixelDepth());
    assert(dstComponents == ePixelComponentRGBA || dstComponents == ePixelComponentRGB || dstComponents == ePixelComponentXY || dstComponents == ePixelComponentAlpha);
    // do the rendering
    switch (dstComponents) {
    case ePixelComponentRGBA:
        renderForComponents<4>(args);
        break;
    case ePixelComponentRGB:
        renderForComponents<3>(args);
        break;
    case ePixelComponentXY:
        renderForComponents<2>(args);
        break;
    case ePixelComponentAlpha:
        renderForComponents<1>(args);
        break;
    default:
        OFX::IO::persistentErrorAndThrow(*this, std::string("SeGrain: unsupported components of the output image: ") + mapPixelComponentEnumToStr(_dstClip->getPixelComponents()));
    } // switch
      // std::cout << "render! OK\n";
}

template <int nComponents>
void
SeGrainPlugin::renderForComponents(const RenderArguments& args)
{
    BitDepthEnum dstBitDepth = _dstClip->getPixelDepth();

    switch (dstBitDepth) {
    case eBitDepthUByte:
        renderForBitDepth<unsigned char, nComponents, 255>(args);
        break;

    case eBitDepthUShort:
        renderForBitDepth<unsigned short, nComponents, 65535>(args);
        break;

    case eBitDepthFloat:
        renderForBitDepth<float, nComponents, 1>(args);
        break;
    default:
        OFX::IO::persistentErrorAndThrow(*this, std::string("SeGrain: unsupported bit depth of the output image: ") + mapBitDepthEnumToStr(dstBitDepth));
    }
}

template <class PIX, int nComponents, int maxValue>
void
SeGrainPlugin::renderForBitDepth(const RenderArguments& args)
{
    SeGrainProcessor<PIX, nComponents, maxValue> fred(*this, args);
    setupAndProcess(fred, args);
}

bool
SeGrainPlugin::isIdentity(const IsIdentityArguments& args,
                          Clip*& identityClip,
                          double& /*identityTime*/
                          ,
                          int& /*view*/, std::string& /*plane*/)
{
    // std::cout << "isIdentity!\n";
    const double time = args.time;
    double mix;

    _mix->getValueAtTime(time, mix);

    // the render clamps Mix to [0, 1] (eMixClamp): a Mix below 0 is 0, the source
    if (OFX::ofxsMixClamped(mix, OFX::MixClampEnum::eMixClamp) == 0. /*|| (!processR && !processG && !processB && !processA)*/) {
        identityClip = _srcClip;

        return true;
    }

    // TODO: which plugin parameter values give identity?
    // if (...) {
    //    identityClip = _srcClip;
    //    //std::cout << "isIdentity! true\n";
    //    return true;
    //}

    bool doMasking = ((!_maskApply || _maskApply->getValueAtTime(time)) && _maskClip && _maskClip->isConnected());
    if (doMasking) {
        bool maskInvert;
        _maskInvert->getValueAtTime(time, maskInvert);
        if (!maskInvert) {
            OfxRectI maskRoD;
            Coords::toPixelEnclosing(_maskClip->getRegionOfDefinition(time), args.renderScale, _maskClip->getPixelAspectRatio(), &maskRoD);
            // effect is identity if the renderWindow doesn't intersect the mask RoD
            if (!Coords::rectIntersection<OfxRectI>(args.renderWindow, maskRoD, 0)) {
                identityClip = _srcClip;

                return true;
            }
        }
    }

    // std::cout << "isIdentity! false\n";
    return false;
}

void
SeGrainPlugin::changedParam(const InstanceChangedArgs& args,
                            const string& paramName)
{
    const double time = args.time;

    if ((paramName == kParamPresets) && (args.reason == eChangeUserEdit)) {
        int preset;
        _presets->getValueAtTime(time, preset);
        if ((preset < 0) || (preset >= NUMPRESETS)) {
            _sublabel->setValue("");
        } else {
            const PresetStruct& p = _presetTable[preset];
            _sublabel->setValue(p.label);
            _sizeAll->setValue(1.);
            const double sizes[3] = { p.red_size, p.green_size, p.blue_size };
            for (int c = 0; c < 3; ++c) {
                if (_legacy) {
                    _size[c]->setValue(sizes[c]);
                } else {
                    // a preset sets the width and the height to its size
                    _size2D[c]->setValue(sizes[c], sizes[c]);
                }
            }
            _irregularity[0]->setValue(p.red_i);
            _irregularity[1]->setValue(p.green_i);
            _irregularity[2]->setValue(p.blue_i);
            _intensity[0]->setValue(p.red_m);
            _intensity[1]->setValue(p.green_m);
            _intensity[2]->setValue(p.blue_m);
            _colorCorr->setValue(0.);
            _intensityBlack->setValue(0., 0., 0.);
            _intensityMinimum->setValue(0., 0., 0.);
        }
    }
}

mDeclarePluginFactoryVersioned(SeGrainPluginFactory, { ofxsThreadSuiteCheck(); }, {});

template <unsigned int majorVersion>
void
SeGrainPluginFactory<majorVersion>::describe(ImageEffectDescriptor& desc)
{
    desc.setIsObsolete(majorVersion < kPluginVersionMajor);
    // std::cout << "describe!\n";
    //  basic labels
    desc.setLabel(kPluginName);
    desc.setPluginGrouping(kPluginGrouping);
    desc.setPluginDescription(majorVersion < 2 ? kPluginDescriptionV1 : kPluginDescription);

    desc.addSupportedContext(eContextFilter);
    desc.addSupportedContext(eContextGeneral);
    desc.addSupportedContext(eContextPaint);
    desc.addSupportedBitDepth(eBitDepthUByte);
    desc.addSupportedBitDepth(eBitDepthUShort);
    desc.addSupportedBitDepth(eBitDepthFloat);

    // set a few flags
    desc.setSingleInstance(false);
    desc.setHostFrameThreading(false);
    desc.setSupportsMultiResolution(kSupportsMultiResolution);
    desc.setSupportsTiles(kSupportsTiles);
    desc.setTemporalClipAccess(false);
    desc.setRenderTwiceAlways(false);
    desc.setSupportsMultipleClipPARs(kSupportsMultipleClipPARs);
    desc.setSupportsMultipleClipDepths(kSupportsMultipleClipDepths);
    desc.setRenderThreadSafety(kRenderThreadSafety);
    // no overlay: SeGrain has no transform or ramp param (an overlay with the transform and ramp interacts of SeNoise
    // failed to be created, because it fetches their params)

#ifdef OFX_EXTENSIONS_NATRON
    desc.setChannelSelector(ePixelComponentNone); // we have our own channel selector
#endif
    // std::cout << "describe! OK\n";
}

template <unsigned int majorVersion>
void
SeGrainPluginFactory<majorVersion>::describeInContext(ImageEffectDescriptor& desc,
                                                      ContextEnum context)
{
    gHostIsNatron = (getImageEffectHostDescription()->isNatron);

    // std::cout << "describeInContext!\n";
    //  Source clip only in the filter context
    //  create the mandated source clip
    ClipDescriptor* srcClip = desc.defineClip(kOfxImageEffectSimpleSourceClipName);
    srcClip->addSupportedComponent(ePixelComponentRGBA);
    srcClip->addSupportedComponent(ePixelComponentRGB);
    srcClip->addSupportedComponent(ePixelComponentXY);
    // srcClip->addSupportedComponent(ePixelComponentAlpha);
    srcClip->setTemporalClipAccess(false);
    srcClip->setSupportsTiles(kSupportsTiles);
    srcClip->setIsMask(false);
    srcClip->setOptional(false);

    // create the mandated output clip
    ClipDescriptor* dstClip = desc.defineClip(kOfxImageEffectOutputClipName);
    dstClip->addSupportedComponent(ePixelComponentRGBA);
    dstClip->addSupportedComponent(ePixelComponentRGB);
    dstClip->addSupportedComponent(ePixelComponentXY);
    // dstClip->addSupportedComponent(ePixelComponentAlpha);
    dstClip->setSupportsTiles(kSupportsTiles);

    ClipDescriptor* maskClip = (context == eContextPaint) ? desc.defineClip("Brush") : desc.defineClip("Mask");
    maskClip->addSupportedComponent(ePixelComponentAlpha);
    maskClip->setTemporalClipAccess(false);
    if (context != eContextPaint) {
        maskClip->setOptional(true);
    }
    maskClip->setSupportsTiles(kSupportsTiles);
    maskClip->setIsMask(true);

    // make some pages and to things in
    PageParamDescriptor* page = desc.definePageParam("Controls");

    {
        DoubleParamDescriptor* param = desc.defineDoubleParam(kParamSeed);
        param->setLabel(kParamSeedLabel);
        param->setHint(kParamSeedHint);
        param->setDefault(kParamSeedDefault);
        param->setLayoutHint(eLayoutHintNoNewLine, 1);
        if (page) {
            page->addChild(*param);
        }
    }

    {
        BooleanParamDescriptor* param = desc.defineBooleanParam(kParamStaticSeed);
        param->setLabel(kParamStaticSeedLabel);
        param->setHint(kParamStaticSeedHint);
        param->setDefault(false);
        param->setAnimates(false);
        desc.addClipPreferencesSlaveParam(*param);
        if (page) {
            page->addChild(*param);
        }
    }

    // version 1 has the original presets and ranges, version 2 the fitted presets, whose intensities and
    // irregularities may be above 1 (as some of the original presets): the ranges are only display ranges
    const bool legacy = (majorVersion < 2);
    const PresetStruct* const presets = legacy ? gReferenceGrainPresets : gPresets;
    {
        ChoiceParamDescriptor* param = desc.defineChoiceParam(kParamPresets);
        param->setLabel(kParamPresetsLabel);
        param->setHint(kParamPresetsHint);
        for (int i = 0; i < NUMPRESETS; ++i) {
            param->appendOption(presets[i].label, presets[i].hint ? presets[i].hint : "");
        }
        param->appendOption(kParamPresetsOptionOther);
        param->setDefault(0);
        if (page) {
            page->addChild(*param);
        }
    }

    const PresetStruct& defaults = presets[0];
    const double sizeDefaults[3] = { defaults.red_size, defaults.green_size, defaults.blue_size };
    const double irregularityDefaults[3] = { defaults.red_i, defaults.green_i, defaults.blue_i };
    const double intensityDefaults[3] = { defaults.red_m, defaults.green_m, defaults.blue_m };
    {
        GroupParamDescriptor* group = desc.defineGroupParam(kParamGroupSize);
        if (group) {
            group->setLabel(kParamGroupSizeLabel);
            group->setHint(kParamGroupSizeHint);
            group->setOpen(true);
        }

        {
            DoubleParamDescriptor* param = desc.defineDoubleParam(kParamSizeAll);
            param->setLabel(kParamSizeAllLabel);
            param->setHint(kParamSizeAllHint);
            param->setRange(0., DBL_MAX);
            param->setDisplayRange(0., 100.);
            param->setDefault(kParamSizeAllDefault);
            param->setDoubleType(eDoubleTypeScale);
            if (group) {
                param->setParent(*group);
            }
            if (page) {
                page->addChild(*param);
            }
        }
        const char* const names[3] = { kParamSizeRed, kParamSizeGreen, kParamSizeBlue };
        const char* const labels[3] = { kParamSizeRedLabel, kParamSizeGreenLabel, kParamSizeBlueLabel };
        const char* const hints[3] = { kParamSizeRedHint, kParamSizeGreenHint, kParamSizeBlueHint };
        const char* const hints2D[3] = { kParamSizeRedHint2D, kParamSizeGreenHint2D, kParamSizeBlueHint2D };
        for (int c = 0; c < 3; ++c) {
            ParamDescriptor* desc1 = nullptr;
            if (legacy) {
                DoubleParamDescriptor* param = desc.defineDoubleParam(names[c]);
                param->setHint(hints[c]);
                param->setRange(0., DBL_MAX);
                param->setDisplayRange(0., 100.);
                param->setDefault(sizeDefaults[c]);
                desc1 = param;
            } else {
                // the width and the height, as the reference's size knobs
                Double2DParamDescriptor* param = desc.defineDouble2DParam(names[c]);
                param->setHint(hints2D[c]);
                param->setDimensionLabels("w", "h");
                param->setRange(0., 0., DBL_MAX, DBL_MAX);
                param->setDisplayRange(0., 0., 100., 100.);
                param->setDefault(sizeDefaults[c], sizeDefaults[c]);
                desc1 = param;
            }
            desc1->setLabel(labels[c]);
            if (group) {
                desc1->setParent(*group);
            }
            if (page) {
                page->addChild(*desc1);
            }
        }

        if (page) {
            page->addChild(*group);
        }
    }

    {
        GroupParamDescriptor* group = desc.defineGroupParam(kParamGroupIrregularity);
        if (group) {
            group->setLabel(kParamGroupIrregularityLabel);
            group->setHint(legacy ? kParamGroupIrregularityHint : kParamGroupIrregularityHint2);
            group->setOpen(true);
        }
        const char* const names[3] = { kParamIrregularityRed, kParamIrregularityGreen, kParamIrregularityBlue };
        const char* const labels[3] = { kParamIrregularityRedLabel, kParamIrregularityGreenLabel, kParamIrregularityBlueLabel };
        const char* const hints[3] = { kParamIrregularityRedHint, kParamIrregularityGreenHint, kParamIrregularityBlueHint };
        for (int c = 0; c < 3; ++c) {
            DoubleParamDescriptor* param = desc.defineDoubleParam(names[c]);
            param->setLabel(labels[c]);
            param->setHint(hints[c]);
            param->setDefault(irregularityDefaults[c]);
            param->setRange(0., legacy ? 1. : DBL_MAX);
            param->setDisplayRange(0., 1.);
            if (group) {
                param->setParent(*group);
            }
            if (page) {
                page->addChild(*param);
            }
        }

        if (page) {
            page->addChild(*group);
        }
    }

    {
        GroupParamDescriptor* group = desc.defineGroupParam(kParamGroupIntensity);
        if (group) {
            group->setLabel(kParamGroupIntensityLabel);
            group->setHint(kParamGroupIntensityHint);
            group->setOpen(true);
        }
        const char* const names[3] = { kParamIntensityRed, kParamIntensityGreen, kParamIntensityBlue };
        const char* const labels[3] = { kParamIntensityRedLabel, kParamIntensityGreenLabel, kParamIntensityBlueLabel };
        const char* const hints[3] = { kParamIntensityRedHint, kParamIntensityGreenHint, kParamIntensityBlueHint };
        for (int c = 0; c < 3; ++c) {
            DoubleParamDescriptor* param = desc.defineDoubleParam(names[c]);
            param->setLabel(labels[c]);
            param->setHint(hints[c]);
            param->setDefault(intensityDefaults[c]);
            param->setRange(0., legacy ? 1. : DBL_MAX);
            param->setDisplayRange(0., 1.);
            if (group) {
                param->setParent(*group);
            }
            if (page) {
                page->addChild(*param);
            }
        }
        {
            DoubleParamDescriptor* param = desc.defineDoubleParam(kParamColorCorr);
            param->setLabel(kParamColorCorrLabel);
            param->setHint(kParamColorCorrHint);
            param->setDefault(kParamColorCorrDefault);
            param->setRange(-1., 1.);
            param->setDisplayRange(-1., 1.);

            if (group) {
                param->setParent(*group);
            }
            if (page) {
                page->addChild(*param);
            }
        }
        {
            RGBParamDescriptor* param = desc.defineRGBParam(kParamIntensityBlack);
            param->setLabel(kParamIntensityBlackLabel);
            param->setHint(kParamIntensityBlackHint);
            param->setDefault(kParamIntensityBlackDefault);
            if (group) {
                param->setParent(*group);
            }
            if (page) {
                page->addChild(*param);
            }
        }
        {
            RGBParamDescriptor* param = desc.defineRGBParam(kParamIntensityMinimum);
            param->setLabel(kParamIntensityMinimumLabel);
            param->setHint(kParamIntensityMinimumHint);
            param->setDisplayRange(0., 0., 0., 0.01, 0.01, 0.01);
            param->setDefault(kParamIntensityMinimumDefault);
            if (group) {
                param->setParent(*group);
            }
            if (page) {
                page->addChild(*param);
            }
        }

        if (page) {
            page->addChild(*group);
        }
    }

    if (!legacy) {
        {
            BooleanParamDescriptor* param = desc.defineBooleanParam(kParamMaskGrain);
            param->setLabel(kParamMaskGrainLabel);
            param->setHint(kParamMaskGrainHint);
            param->setDefault(true); // as the reference's Grain
            param->setLayoutHint(eLayoutHintNoNewLine, 1);
            if (page) {
                page->addChild(*param);
            }
        }
        {
            BooleanParamDescriptor* param = desc.defineBooleanParam(kParamMaskGrainInvert);
            param->setLabel(kParamMaskGrainInvertLabel);
            param->setHint(kParamMaskGrainInvertHint);
            param->setDefault(false);
            if (page) {
                page->addChild(*param);
            }
        }
    }

    ofxsMaskMixDescribeParams(desc, page);

    // sublabel
    {
        StringParamDescriptor* param = desc.defineStringParam(kNatronOfxParamStringSublabelName);
        param->setIsSecretAndDisabled(true); // always secret
        param->setIsPersistent(false);
        param->setEvaluateOnChange(false);
        param->setDefault(presets[0].label);
        if (page) {
            page->addChild(*param);
        }
    }

    // std::cout << "describeInContext! OK\n";
} // SeGrainPluginFactory::describeInContext

template <unsigned int majorVersion>
ImageEffect*
SeGrainPluginFactory<majorVersion>::createInstance(OfxImageEffectHandle handle,
                                                   ContextEnum /*context*/)
{
    return new SeGrainPlugin(handle, this->getMajorVersion());
}

static SeGrainPluginFactory<kPluginVersionMajor> p(kPluginIdentifier, kPluginVersionMinor);
mRegisterPluginFactoryInstance(p)
static SeGrainPluginFactory<1> p1(kPluginIdentifier, kPluginVersionMinorV1);
mRegisterPluginFactoryInstance(p1)

    OFXS_NAMESPACE_ANONYMOUS_EXIT
