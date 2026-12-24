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
#include <array>
#include <cfloat> // DBL_MAX
#include <cmath>
#include <cstdio> // std::snprintf
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>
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
#include "ofxsGrainAnalyze.h" // GrainFit::analyzeSample() (Analyze Sample)
#include "ofxsGrainFit.h" // GrainFit::Model, GrainFit::planeStats()
#include "ofxsMaskMix.h"
#include "ofxsMatrix2D.h"
#include "ofxsNoise.h" // Noise::noisePlane()
#include "ofxsProcessing.H"
#include "ofxsRectangleInteract.h" // the sample rectangle
#include "ofxsThreadSuite.h"

using namespace OFX;

using std::string;

OFXS_NAMESPACE_ANONYMOUS_ENTER

#define kPluginName "SeGrain"
#define kPluginGrouping "Draw"
#define kPluginDescriptionCommon \
    "Adds synthetic grain.\n" \
    "Push \"Presets\" to get predefined types of grain. Their sizes are for 35 mm film scanned at 2K, 2048 pixels " \
    "across the film's width. For an image of another width, set Size > All to its width divided by 2048: 2 for a 4K " \
    "scan (4096), 0.94 for HD (1920), after choosing the preset, which resets it to 1. Size > All doesn't change the " \
    "grain's strength, but a scan of the same film at another resolution may have stronger or weaker grain per pixel: " \
    "match the intensities to the plate. Proxy and render scales are handled automatically.\n" \
    "Two presets, Kodak 5213 and 5245, are meant to be followed by a per-channel Blur of the output, given in their " \
    "entry of the Presets menu; SeGrain doesn't apply it.\n"
// (version 2: the width is in square pixels)
#define kPluginDescriptionAnamorphic \
    "The presets' grain is round in square pixels: on an anamorphic image, multiply the width of each size by the " \
    "image's pixel aspect ratio after choosing the preset.\n"
// (version 2: version 1's presets all set Correlation to 0)
#define kPluginDescriptionPresetCorrelation \
    "Digital Noise sets Correlation to 1, the same grain in the three channels; the other presets set it to 0.\n"
#define kPluginDescriptionByHand \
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
    "six come from (the other five come from the presets menu of Chad Buehler's Grain_CB gizmo, which extends that " \
    "one, and are taken in the same units), from its standard deviation and its " \
    "correlations between neighbouring pixels. The shape of its histogram is not matched: SeGrain's grain is " \
    "symmetric about its mean, where that node's is slightly skewed (its tail is longer above the mean). At even " \
    "irregularities (0, 2...), the plane is parallel to the planes of the noise lattice, which shows the lattice; " \
    "avoid these values.\n"
#define kPluginDescriptionAnalyze \
    "\n" \
    "Analyze Sample sets the sizes, intensities, Black and Correlation from a sample of grain: connect the plate to " \
    "the Sample input (and, if there is one, its clean, degrained version to Sample Clean), place the sample " \
    "rectangle on a part of it without detail or clipping, choose the frames, and press Analyze Sample. The " \
    "irregularities, the seed and Minimum are kept: the fit uses the current irregularities.\n"
#define kPluginDescriptionSeeAlso "See also https://web.archive.org/web/20210728000722/opticalenquiry.com/nuke/index.php?title=Integration"
// version 2: Analyze Sample in place of matching the sliders by hand
#define kPluginDescription kPluginDescriptionCommon kPluginDescriptionAnamorphic kPluginDescriptionPresetCorrelation kPluginDescriptionAnalyze kPluginDescriptionGrain kPluginDescriptionSeeAlso
#define kPluginDescriptionV1 kPluginDescriptionCommon kPluginDescriptionByHand kPluginDescriptionSeeAlso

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
//              of 0 gives no grain in that channel (it was clamped to 0.001, a grain smaller than a pixel).
//              Also before any release: the Sample and Sample Clean inputs, the sample rectangle and Analyze Sample,
//              which set the sizes, intensities, Black and Correlation from a sample of grain (SupportExt's grain fit).
//              They don't change the render's output: old projects render the same. Also before any release: version
//              2 supports multiple clip depths and pixel aspect ratios, so that the Output keeps the Source's format
//              whatever the Sample inputs are (getClipPreferences()).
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
// version 2: the Output follows the Source, whatever Sample and Sample Clean are, and these keep their own depth and
// PAR (getClipPreferences()); version 1, which has no Sample, keeps the host's single depth and PAR
#define kSupportsMultipleClipPARsFromMajor 2
#define kSupportsMultipleClipDepthsFromMajor 2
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
    double colorCorr; // Correlation
};

#define NUMPRESETS 11
// The original presets, in the units of the reference's Grain (its noise): the first 6 are the "presets" menu of its
// Grain2.gizmo (shipped in readable form). All 11, the last 5 included, are the "Presets" menu of Chad Buehler's
// Grain_CB gizmo (version 2.5; the gizmo points to nukepedia.com for its releases), with the same values. A third
// party's copy of its presets file, Grain_CB_presets.txt, and of the gizmo, with no licence, is in
// https://github.com/throb/vfxpipe/tree/e5462dc3e56d9c21905b46939245946345f4ace3/nuke/gizmos/Draw: only the numeric
// preset values are taken from it, and the gizmo was read as published, in readable form. Grain_CB is not Grain2: it
// computes its noise with an Expression node's 2-octave fBm, clamped to [-1, 1], moves it in x and y every frame, and
// has a Soften knob (the fBm's gain, 0.5 in every preset) and an STMap displacement. But it uses Grain2's size (the
// pixel divided by the size), intensity (v + F v m, Black 0) and depth along z (frame + k seed + irregularity / 2),
// without Grain2's rotation: its irregularity only moves the noise along z. So the last 5 are taken in Grain2's units
// for their sizes and intensities, and their irregularities have the effect that Grain2 gives them. Grain_CB also sets,
// per preset, a Blur|Sharpen of each channel's output, negative for a Blur of that size: Kodak 5213's (-1, -1, -1.1)
// and Kodak 5245's (0, -1.2, -1.15) are the Blur hints below, which SeGrain doesn't apply. Its Digital Noise gangs the
// seeds of the three channels (the same grain in red, green and blue), which version 1's presets don't set (their
// Correlation is 0). Version 1 uses them as they are. tools/segrain_presets.py's PRESETS is a copy of this table
// (without colorCorr, 0 in every row): keep the two equal.
static const PresetStruct gReferenceGrainPresets[NUMPRESETS] = {
    { /*red_size*/ 3.30, /*green_size*/ 2.90, /*blue_size*/ 2.50, /*red_i*/ 0.60, /*green_i*/ 0.60, /*blue_i*/ 0.60, /*red_m*/ 0.42, /*green_m*/ 0.46, /*blue_m*/ 0.85, /*label*/ "Kodak 5248", /* hint*/ nullptr, /*colorCorr*/ 0. },
    { /*red_size*/ 2.70, /*green_size*/ 2.60, /*blue_size*/ 2.40, /*red_i*/ 1.00, /*green_i*/ 0.76, /*blue_i*/ 0.65, /*red_m*/ 0.37, /*green_m*/ 0.60, /*blue_m*/ 1.65, /*label*/ "Kodak 5279", /* hint*/ nullptr, /*colorCorr*/ 0. },
    { /*red_size*/ 1.87, /*green_size*/ 2.60, /*blue_size*/ 2.44, /*red_i*/ 1.00, /*green_i*/ 0.76, /*blue_i*/ 0.79, /*red_m*/ 0.41, /*green_m*/ 0.60, /*blue_m*/ 1.80, /*label*/ "Kodak FX214", /* hint*/ nullptr, /*colorCorr*/ 0. },
    { /*red_size*/ 0.04, /*green_size*/ 0.10, /*blue_size*/ 0.90, /*red_i*/ 0.90, /*green_i*/ 0.76, /*blue_i*/ 0.81, /*red_m*/ 0.49, /*green_m*/ 0.50, /*blue_m*/ 1.55, /*label*/ "Kodak GT5274", /* hint*/ nullptr, /*colorCorr*/ 0. },
    { /*red_size*/ 0.23, /*green_size*/ 1.20, /*blue_size*/ 1.40, /*red_i*/ 0.60, /*green_i*/ 0.86, /*blue_i*/ 0.60, /*red_m*/ 0.48, /*green_m*/ 0.42, /*blue_m*/ 0.87, /*label*/ "Kodak 5217", /* hint*/ nullptr, /*colorCorr*/ 0. },
    { /*red_size*/ 0.10, /*green_size*/ 1.60, /*blue_size*/ 1.91, /*red_i*/ 0.60, /*green_i*/ 0.86, /*blue_i*/ 0.73, /*red_m*/ 0.38, /*green_m*/ 0.17, /*blue_m*/ 0.87, /*label*/ "Kodak 5218", /* hint*/ nullptr, /*colorCorr*/ 0. },
    { /*red_size*/ 1.20, /*green_size*/ 1.40, /*blue_size*/ 1.30, /*red_i*/ 1.20, /*green_i*/ 0.60, /*blue_i*/ 0.90, /*red_m*/ 0.37, /*green_m*/ 0.31, /*blue_m*/ 0.85, /*label*/ "Kodak 5219", /* hint*/ nullptr, /*colorCorr*/ 0. },
    { /*red_size*/ 0.10, /*green_size*/ 1.00, /*blue_size*/ 1.00, /*red_i*/ 0.60, /*green_i*/ 0.86, /*blue_i*/ 0.73, /*red_m*/ 0.20, /*green_m*/ 0.24, /*blue_m*/ 0.47, /*label*/ "Kodak 5201", /* hint*/ nullptr, /*colorCorr*/ 0. },
    { /*red_size*/ 0.60, /*green_size*/ 0.80, /*blue_size*/ 1.00, /*red_i*/ 0.70, /*green_i*/ 1.00, /*blue_i*/ 0.30, /*red_m*/ 0.34, /*green_m*/ 0.38, /*blue_m*/ 0.85, /*label*/ "Kodak 5213", /* hint*/ "Combine with Blur(R,size=1), Blur(G,size=1), Blur(B,size=1.1)", /*colorCorr*/ 0. }, // add blur with size (1, 1, 1.1)
    { /*red_size*/ 1.50, /*green_size*/ 1.00, /*blue_size*/ 1.30, /*red_i*/ 0.60, /*green_i*/ 0.86, /*blue_i*/ 3.43, /*red_m*/ 0.08, /*green_m*/ 0.12, /*blue_m*/ 0.32, /*label*/ "Kodak 5245", /* hint*/ "Combine with Blur(G,size=1.2), Blur(B,size=1.15)", /*colorCorr*/ 0. }, // add blur with size (0, 1.2, 1.15)
    { /*red_size*/ 1.70, /*green_size*/ 1.70, /*blue_size*/ 1.70, /*red_i*/ 0.30, /*green_i*/ 0.30, /*blue_i*/ 0.30, /*red_m*/ 0.15, /*green_m*/ 0.15, /*blue_m*/ 0.15, /*label*/ "Digital Noise", /* hint*/ nullptr, /*colorCorr*/ 0. },
};

// SeGrain's presets (version 2): the sizes and intensities fitted by tools/segrain_presets.py (#653) to the reference's
// Grain rendering each original preset (the last 5, from Grain_CB, in its units too; 1920x1080 renders at 8 seeds),
// with SupportExt's grain fit (parity/grainfit.py), on SeGrain's noise on its planes: SeGrain's noise is weaker and
// finer for the same values. The intensities are about 1.21 times the original ones above 2 pixels and 1.08 times below
// (where that node computes one octave), and the fitted sizes up to 15 % larger (the geometric mean of the sizes fitted
// along x and y, which differ by about 10 %, the other way at irregularity 2: an anisotropy of the reference's noise
// lattice, not copied). No preset's grain is blurred (the fit identifies no blur). The sizes finer than the fit's limit
// (about 1.2 pixels: Kodak GT5274's, 5217's red and green, 5218's red, 5219's red, 5201's, 5213's, 5245's green and
// blue) keep their original values, and only their intensities are fitted. The irregularities are not fitted. Re-run
// the script if the noise changes.
// Digital Noise sets Correlation to 1, the same grain in the three channels, as Grain_CB's ganged seeds (the others 0).
// That grain is the Rec. 709 luminance of the three channels' noises, independent and of the same strength, so its
// standard deviation is sqrt(0.2126^2 + 0.7152^2 + 0.0722^2) = 0.7496 times one channel's: the script divides the
// intensities that it fits without Correlation (0.162) by it, and gives the three channels their mean, 0.216 (the same
// grain in the three channels needs the same intensity).
static const PresetStruct gPresets[NUMPRESETS] = {
    { /*red_size*/ 3.39, /*green_size*/ 2.97, /*blue_size*/ 2.57, /*red_i*/ 0.60, /*green_i*/ 0.60, /*blue_i*/ 0.60, /*red_m*/ 0.507, /*green_m*/ 0.555, /*blue_m*/ 1.029, /*label*/ "Kodak 5248", /* hint*/ nullptr, /*colorCorr*/ 0. },
    { /*red_size*/ 2.73, /*green_size*/ 2.65, /*blue_size*/ 2.47, /*red_i*/ 1.00, /*green_i*/ 0.76, /*blue_i*/ 0.65, /*red_m*/ 0.449, /*green_m*/ 0.727, /*blue_m*/ 1.995, /*label*/ "Kodak 5279", /* hint*/ nullptr, /*colorCorr*/ 0. },
    { /*red_size*/ 2.09, /*green_size*/ 2.65, /*blue_size*/ 2.50, /*red_i*/ 1.00, /*green_i*/ 0.76, /*blue_i*/ 0.79, /*red_m*/ 0.445, /*green_m*/ 0.727, /*blue_m*/ 2.182, /*label*/ "Kodak FX214", /* hint*/ nullptr, /*colorCorr*/ 0. },
    { /*red_size*/ 0.04, /*green_size*/ 0.10, /*blue_size*/ 0.90, /*red_i*/ 0.90, /*green_i*/ 0.76, /*blue_i*/ 0.81, /*red_m*/ 0.531, /*green_m*/ 0.542, /*blue_m*/ 1.676, /*label*/ "Kodak GT5274", /* hint*/ nullptr, /*colorCorr*/ 0. },
    { /*red_size*/ 0.23, /*green_size*/ 1.20, /*blue_size*/ 1.49, /*red_i*/ 0.60, /*green_i*/ 0.86, /*blue_i*/ 0.60, /*red_m*/ 0.518, /*green_m*/ 0.453, /*blue_m*/ 0.942, /*label*/ "Kodak 5217", /* hint*/ nullptr, /*colorCorr*/ 0. },
    { /*red_size*/ 0.10, /*green_size*/ 1.75, /*blue_size*/ 2.19, /*red_i*/ 0.60, /*green_i*/ 0.86, /*blue_i*/ 0.73, /*red_m*/ 0.410, /*green_m*/ 0.183, /*blue_m*/ 0.942, /*label*/ "Kodak 5218", /* hint*/ nullptr, /*colorCorr*/ 0. },
    { /*red_size*/ 1.20, /*green_size*/ 1.49, /*blue_size*/ 1.33, /*red_i*/ 1.20, /*green_i*/ 0.60, /*blue_i*/ 0.90, /*red_m*/ 0.399, /*green_m*/ 0.335, /*blue_m*/ 0.919, /*label*/ "Kodak 5219", /* hint*/ nullptr, /*colorCorr*/ 0. },
    { /*red_size*/ 0.10, /*green_size*/ 1.00, /*blue_size*/ 1.00, /*red_i*/ 0.60, /*green_i*/ 0.86, /*blue_i*/ 0.73, /*red_m*/ 0.216, /*green_m*/ 0.259, /*blue_m*/ 0.509, /*label*/ "Kodak 5201", /* hint*/ nullptr, /*colorCorr*/ 0. },
    { /*red_size*/ 0.60, /*green_size*/ 0.80, /*blue_size*/ 1.00, /*red_i*/ 0.70, /*green_i*/ 1.00, /*blue_i*/ 0.30, /*red_m*/ 0.366, /*green_m*/ 0.413, /*blue_m*/ 0.920, /*label*/ "Kodak 5213", /* hint*/ "Combine with Blur(R,size=1), Blur(G,size=1), Blur(B,size=1.1)", /*colorCorr*/ 0. },
    { /*red_size*/ 1.63, /*green_size*/ 1.00, /*blue_size*/ 1.30, /*red_i*/ 0.60, /*green_i*/ 0.86, /*blue_i*/ 3.43, /*red_m*/ 0.086, /*green_m*/ 0.129, /*blue_m*/ 0.347, /*label*/ "Kodak 5245", /* hint*/ "Combine with Blur(G,size=1.2), Blur(B,size=1.15)", /*colorCorr*/ 0. },
    { /*red_size*/ 1.92, /*green_size*/ 1.93, /*blue_size*/ 1.94, /*red_i*/ 0.30, /*green_i*/ 0.30, /*blue_i*/ 0.30, /*red_m*/ 0.216, /*green_m*/ 0.216, /*blue_m*/ 0.216, /*label*/ "Digital Noise", /* hint*/ nullptr, /*colorCorr*/ 1. },
};

#define kParamGroupSize "grainSize"
#define kParamGroupSizeLabel "Size"
#define kParamGroupSizeHint "Grain size."

#define kParamSizeAll "grainSizeAll"
#define kParamSizeAllLabel "All"
#define kParamSizeAllHint "Global factor on the grain sizes. The presets' sizes are for 35 mm film scanned at 2K (2048 pixels across the film's width): for an image of another width, set this to its width divided by 2048 (2 for a 4K scan, 0.94 for HD), after choosing the preset, which resets this to 1. It doesn't change the grain's strength, but a scan at another resolution may need other intensities. Proxy and render scales are handled automatically."
#define kParamSizeAllDefault 1.

#define kParamSizeRed "grainSizeRed"
#define kParamSizeRedLabel "Red"
#define kParamSizeRedHint "Red grain size, in pixels at full resolution. The presets' sizes are for a 2K scan (see All)."
#define kParamSizeRedHint2D "Red grain size, its width and height, in pixels at full resolution (canonical: the width counts the pixel aspect ratio). 0 gives no grain. The presets' sizes are for a 2K scan with square pixels (see All): on an anamorphic image, multiply the width by the pixel aspect ratio."

#define kParamSizeGreen "grainSizeGreen"
#define kParamSizeGreenLabel "Green"
#define kParamSizeGreenHint "Green grain size, in pixels at full resolution. The presets' sizes are for a 2K scan (see All)."
#define kParamSizeGreenHint2D "Green grain size, its width and height, in pixels at full resolution (canonical: the width counts the pixel aspect ratio). 0 gives no grain. The presets' sizes are for a 2K scan with square pixels (see All): on an anamorphic image, multiply the width by the pixel aspect ratio."

#define kParamSizeBlue "grainSizeBlue"
#define kParamSizeBlueLabel "Blue"
#define kParamSizeBlueHint "Blue grain size, in pixels at full resolution. The presets' sizes are for a 2K scan (see All)."
#define kParamSizeBlueHint2D "Blue grain size, its width and height, in pixels at full resolution (canonical: the width counts the pixel aspect ratio). 0 gives no grain. The presets' sizes are for a 2K scan with square pixels (see All): on an anamorphic image, multiply the width by the pixel aspect ratio."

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

// Analyze Sample (version 2): the grain fit of SupportExt's ofxsGrainFit.h, with SeGrain's model (segrainModel())
#define kClipSample "Sample"
#define kClipSampleHint "The plate whose grain Analyze Sample measures (RGB or RGBA). Its pixels with an alpha below 1, and those with a channel at 0 or at the largest value of an 8-bit or 16-bit image (clipped), are left out. It isn't rendered: only Analyze Sample reads it."
#define kClipSampleClean "SampleClean"
#define kClipSampleCleanLabel "Sample Clean"
#define kClipSampleCleanHint "Optional: the Sample without its grain (degrained, or the clean plate that the grain was added to), read at each frame analyzed. Without it, the level of each pixel is estimated by a local mean, which makes the fitted sizes and intensities approximate (the sizes come out smaller), and the rectangle must then cover flat areas only: a local mean across an edge takes the edge for grain."

#define kParamGroupAnalyze "analyzeGroup"
#define kParamGroupAnalyzeLabel "Analyze"
#define kParamGroupAnalyzeHint "Fit the grain's parameters to a sample of grain."

#define kParamSampleBtmLeftHint "The bottom left corner of the sample rectangle, in the Sample's coordinates. Its overlay is shown when the Sample input is connected."
#define kParamSampleSizeHint "The width and height of the sample rectangle: at least 16 pixels each, the larger the better (256 x 256 or more). It should hold no detail, no edge and no clipped pixel; several flat areas of different brightness let the fit tell Intensity from Black."
#define kParamSampleSizeDefault 256.

#define kParamSampleFrameRange "sampleFrameRange"
#define kParamSampleFrameRangeLabel "Frame Range"
#define kParamSampleFrameRangeHint "The first and last frames analyzed (both included, within the Sample's frame range). When the Sample input is connected while this is 1-1 (its default), it is set to the Sample's frame range. A host that can't fetch other frames than the current one gives only the current frame."

#define kParamAnalyzeSample "analyzeSample"
#define kParamAnalyzeSampleLabel "Analyze Sample"
#define kParamAnalyzeSampleHint "Measure the grain of the Sample in the sample rectangle over the frame range, and set the sizes (width and height), the intensities, Black and Correlation to the values that give the same grain with the current irregularities; Size > All is set to 1 and Presets to Other. Run it at full resolution (render scale 1) for the best fit. A message tells what was measured and what the sample could not tell (grain finer than the sample can resolve; Black with a single brightness level; a black sample, without signal; a grain that doesn't get stronger with the brightness, whose Intensity is then 0; a channel without grain, which keeps its Size). A grain that comes out coarser than any real grain (image detail in the rectangle, or a Sample Clean that doesn't match the Sample) sets nothing."

static bool gHostIsNatron = false;

// The version of the grain: version 1 (obsolete) keeps its transform and its sampling at the pixel centres
enum class GrainVersionEnum {
    eGrainVersion1,
    eGrainVersion2,
};

// SeGrain's noise, shared by the render (both versions) and the model of Analyze Sample, which is only right if it is
// exactly the render's: SeExpr's fBm of 2 octaves (lacunarity 2, gain 0.5), its octaves mixed with the Rec. 709
// luminance of the three channels by Correlation.
constexpr int kNoiseOctaves = 2;
constexpr double kNoiseLacunarity = 2.;
constexpr double kNoiseGain = 0.5;
constexpr double kRec709[3] = { 0.2126, 0.7152, 0.0722 }; // the weights of Correlation's luminance

// The depth of the plane of channel c: the frame (left out with Static Seed) plus the seed times the channel number
// (1 to 3) plus half the irregularity
inline double
segrainPlaneZ(int c,
              double irregularity,
              double seed,
              bool staticSeed,
              double time)
{
    return (staticSeed ? 0. : time) + (1 + c) * seed + irregularity / 2.;
}

// The noise at the point p of the 3-D noise: 0 where an octave's coordinates would overflow SeExpr's lattice index (or
// are NaN), which only a seed or a frame near 1.07e9 reaches (SeExprNoiseRange.h, and the History above)
inline double
segrainNoise(const double (&p)[3])
{
    if (OFX::IO::seexprFBMOctavesInRange(p, kNoiseOctaves, kNoiseLacunarity) < kNoiseOctaves) {
        return 0.;
    }
    // double fbm(int n, const SeVec3d* args) in SeExprBuiltins.cpp
    double result = 0.;
    SeExpr2::FBM<3, 1, false>(p, &result, kNoiseOctaves, kNoiseLacunarity, kNoiseGain);

    return result;
}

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
            const double z = segrainPlaneZ(c, irregularity[c], seed, staticSeed, _time);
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
                    const double args[3] = { pc.x, pc.y, pc.z };
                    result[c] = segrainNoise(args);
                }
                if (_colorCorr != 0.) {
                    // apply color correction:
                    // "The value represents how closely the grain in each channel overlaps. This means that negative color correlation values decrease the amount of overlap, which increases the apparent color of the grain, while positive values decrease its colorfulness."
                    double l = kRec709[0] * result[0] + kRec709[1] * result[1] + kRec709[2] * result[2]; // Rec709 color math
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
// Analyze Sample (version 2): SeGrain's model for SupportExt's grain fit (ofxsGrainFit.h), and the function that
// fetches the sample and runs the fit

// SeGrain's model (the noise of #653's option (c), SeExpr's): in channel c, the render adds
// noise_c * (v * Intensity_c + Black_c), the noise being SeExpr's 2-octave fBm (lacunarity 2, gain 0.5) on the plane
// of setValues(), mixed with the Rec. 709 luminance of the three by Correlation (multiThreadProcessImages()). The
// plane of a channel is noisePlane() of the pixel (x par / width, y / height) at render scale 1, at the depth
// z = (Static Seed ? 0 : frame) + (1 + c) * seed + irregularity / 2, turned by 45 irregularity degrees about x and y,
// and sampled at the integer pixel. So the model's plane is that one with a size of 1 (the identity: one noise unit
// per pixel, pixelsPerSize 1), and the fit's sizes are the widths and heights; the width is in square pixels, so the
// fit's render scale along x is the sample's over its pixel aspect ratio (GrainFit::analyzeSample()).
//
// The depth matters to the statistics of the noise on a plane only through its fractional part. At an even
// irregularity (0, 2...), the turned plane is parallel to planes of SeExpr's lattice, and the depth's integer part
// moves it by whole lattice cells, whose gradients have the same distribution; at the others, the plane cuts the
// lattice at every phase, and any depth gives the same statistics, up to their estimation noise. So the model's plane
// of channel c is at the fractional part of the render's depth, and the model is cached on the irregularities and those
// fractional parts: a change of frame (an integer) doesn't rebuild it, and the model's depth, in [0, 1), is inside
// SeExpr's lattice whatever the seed and frame (segrainNoiseInRange() checks the render's own depths).
struct SeGrainModelKey
{
    std::array<double, 3> irregularity{};
    std::array<double, 3> zFraction{};

    bool operator==(const SeGrainModelKey& o) const { return irregularity == o.irregularity && zFraction == o.zFraction; }
};

// The plane of channel c at depth z, with a size of 1 (the identity: noise units)
OFX::Noise::NoisePlane
segrainUnitPlane(double irregularity,
                 double z)
{
    const Matrix3x3 unitSize(1., 0., 0.,
                             0., 1., 0.,
                             0., 0., z);

    return OFX::Noise::noisePlane(unitSize, z, irregularity * 45., irregularity * 45.);
}

// The statistics of SeGrain's noise on the plane of an irregularity at depth z, in noise units (about 0.5 s; throws
// std::invalid_argument if the noise is constant there)
GrainFit::PlaneStats
segrainPlaneStats(double irregularity,
                  double z)
{
    const OFX::Noise::NoisePlane plane = segrainUnitPlane(irregularity, z);

    return GrainFit::planeStats([&](double X, double Y) {
        double p[3];
        plane.point(X, Y, p);

        return segrainNoise(p);
    });
}

// Whether the render's noise of channel c at depth z is in SeExpr's lattice (else the grain is 0 there: a seed or a
// frame near 1.07e9), at the plane's origin; the sample's pixels add coordinates of the order of the image's size
// over the grain's, far from the bounds
bool
segrainNoiseInRange(double irregularity,
                    double z)
{
    double p[3];
    segrainUnitPlane(irregularity, z).point(0., 0., p);

    return OFX::IO::seexprFBMOctavesInRange(p, kNoiseOctaves, kNoiseLacunarity) == kNoiseOctaves;
}

// The model of key: the planes, Rec. 709 weights with a mix (Correlation), one noise unit per size pixel. progress is
// called before each plane; false stops it (std::nullopt)
std::optional<GrainFit::Model>
segrainModel(const SeGrainModelKey& key,
             const std::function<bool()>& progress)
{
    GrainFit::Model model;
    for (int c = 0; c < 3; ++c) {
        if (!progress()) {
            return std::nullopt;
        }
        model.planes[c] = segrainPlaneStats(key.irregularity[c], key.zFraction[c]);
    }
    model.mixWeights = { kRec709[0], kRec709[1], kRec709[2] }; // as the render's Correlation
    model.hasMix = true;
    model.pixelsPerSize = 1.;

    return model;
}

// v with %g
std::string
formatG(double v)
{
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%g", v);

    return buf;
}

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
        , _sampleClip(nullptr)
        , _sampleCleanClip(nullptr)
        , _sampleBtmLeft(nullptr)
        , _sampleSize(nullptr)
        , _sampleFrameRange(nullptr)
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
        if (!_legacy) {
            // Analyze Sample
            _sampleClip = fetchClip(kClipSample);
            _sampleCleanClip = fetchClip(kClipSampleClean);
            _sampleBtmLeft = fetchDouble2DParam(kParamRectangleInteractBtmLeft);
            _sampleSize = fetchDouble2DParam(kParamRectangleInteractSize);
            _sampleFrameRange = fetchInt2DParam(kParamSampleFrameRange);
            assert(_sampleClip && _sampleCleanClip && _sampleBtmLeft && _sampleSize && _sampleFrameRange);
        }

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
    virtual void changedClip(const InstanceChangedArgs& args, const string& clipName) OVERRIDE FINAL;
    // the Sample inputs are only read by Analyze Sample: a render needs none of their pixels
    virtual void getRegionsOfInterest(const RegionsOfInterestArguments& args, RegionOfInterestSetter& rois) OVERRIDE FINAL;

    // Analyze Sample (version 2): fits the grain's params to the Sample, and sets them
    void analyzeSample(const InstanceChangedArgs& args);
    // the model of the grain fit at time (see SeGrainModelKey), used for every frame analyzed; null if progress
    // returned false; throws std::invalid_argument if the noise is constant on a plane
    const GrainFit::Model* model(double time,
                                 const std::function<bool()>& progress);

    // the frame varying flag, and in version 2 the format of the Output (see the definition)
    virtual void getClipPreferences(ClipPreferencesSetter& clipPreferences) OVERRIDE FINAL;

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
    // Analyze Sample (version 2)
    Clip* _sampleClip;
    Clip* _sampleCleanClip;
    Double2DParam* _sampleBtmLeft;
    Double2DParam* _sampleSize;
    Int2DParam* _sampleFrameRange;
    std::optional<GrainFit::Model> _model; // the model of _modelKey
    SeGrainModelKey _modelKey;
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
        // the mask is read with the Output's pixel type (ofxsMaskMixPix()): getClipPreferences() maps it to the
        // Output's depth, but a host may keep another
        if (mask->getPixelDepth() != dstBitDepth) {
            OFX::IO::persistentErrorAndThrow(*this, "SeGrain: the mask and output images have different bit depths.");
        }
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

    // (the Source's depth and components are checked against the Output's in setupAndProcess(): a host may keep others
    // than getClipPreferences() asks for)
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

    // (images may be fetched in kOfxActionInstanceChanged on a user edit only, ofxImageClip.rst)
    if ((paramName == kParamAnalyzeSample) && (args.reason == eChangeUserEdit) && !_legacy) {
        analyzeSample(args);

        return;
    }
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
            _colorCorr->setValue(p.colorCorr);
            _intensityBlack->setValue(0., 0., 0.);
            _intensityMinimum->setValue(0., 0., 0.);
        }
    }
}

void
SeGrainPlugin::changedClip(const InstanceChangedArgs& args,
                           const string& clipName)
{
    // the Sample connected by the user: the frame range and the rectangle, if they still have their defaults
    if (_legacy || (clipName != kClipSample) || (args.reason != eChangeUserEdit) || !_sampleClip->isConnected()) {
        return;
    }
    ParamSet::EditBlock eb(*this, "Sample connected"); // (one undo step with the connection)
    int first, last;
    _sampleFrameRange->getValue(first, last);
    if ((first == 1) && (last == 1) && (_sampleFrameRange->getNumKeys() == 0)) {
        const OfxRangeD range = _sampleClip->getFrameRange();
        // (a range of ints: not an infinite or huge one, e.g. a generator's)
        if ((range.min <= range.max) && (std::fabs(range.min) < 1e9) && (std::fabs(range.max) < 1e9)) {
            _sampleFrameRange->setValue((int)std::ceil(range.min), (int)std::floor(range.max));
        }
    }
    double x, y, w, h;
    _sampleBtmLeft->getValue(x, y);
    _sampleSize->getValue(w, h);
    if ((x == 0.) && (y == 0.) && (w == kParamSampleSizeDefault) && (h == kParamSampleSizeDefault) && (_sampleBtmLeft->getNumKeys() == 0) &&
        (_sampleSize->getNumKeys() == 0)) {
        // a square of the default size (at most the RoD's) at the centre of the Sample's RoD
        const OfxRectD rod = _sampleClip->getRegionOfDefinition(args.time);
        if (!Coords::rectIsEmpty(rod) && !Coords::rectIsInfinite(rod)) {
            const double side = (std::min)(kParamSampleSizeDefault, (std::min)(rod.x2 - rod.x1, rod.y2 - rod.y1));
            _sampleBtmLeft->setValue(std::floor((rod.x1 + rod.x2 - side) / 2.), std::floor((rod.y1 + rod.y2 - side) / 2.));
            _sampleSize->setValue(side, side);
        }
    }
}

// The depth of a clip as SeGrain reads it: its own, or float for one that it doesn't read (half)
static BitDepthEnum
segrainReadDepth(const Clip& clip)
{
    const BitDepthEnum depth = clip.getUnmappedPixelDepth();

    return ((depth == eBitDepthUByte) || (depth == eBitDepthUShort)) ? depth : eBitDepthFloat;
}

// The grain moves along z with the frame (unless Static Seed), continuously.
// Version 2, on a host that supports multiple clip depths and pixel aspect ratios: the Output has the Source's
// components, depth, pixel aspect ratio and premultiplication, so that connecting Sample or Sample Clean, which only
// Analyze Sample reads, never changes the render; these two keep their own depth (float for half, which the analysis
// doesn't read) and pixel aspect ratio, so that the host doesn't resample or requantize what the analysis measures
// (GrainFit::analyzeSample() reads 8-bit, 16-bit and float, RGB and RGBA, at the Sample's own pixel aspect ratio), and
// the Mask, which the render reads with the Output's pixel type on the Output's pixels, gets the Output's depth and
// pixel aspect ratio. On another host (an OFX 1.4 host that doesn't support them), the spec's single depth and pixel
// aspect ratio mapping applies, and a Sample may change them, but the components and the premultiplication are still
// set. Version 1, which has no Sample, declares a single depth and pixel aspect ratio (describe()) and sets neither.
// https://openfx.readthedocs.io/en/main/Reference/ofxClipPreferences.html: with
// kOfxImageEffectPropSupportsMultipleClipDepths 0, "the host will transparently map all of an effect's input and
// output clips to a single depth", "the deepest depth of any input clip", and likewise for the pixel aspect ratios
// ("the smallest on all the inputs"); "If *both* the plugin and host set this to 1, then the plugin can [...] specify
// how the host is to map each clip, including the output clip". In the general context, "The output clip has its
// default components set to be: RGBA if any of the inputs is RGBA", but "all input clips may be remapped, as can the
// output clip"; in the filter context, "a plugin cannot change the component type of the *Output* clip, it will always
// be the same as the *Source* clip". The plug-in sets the premultiplication of the Output, since the host's default
// comes from all the inputs. In the paint context
// (https://openfx.readthedocs.io/en/main/Reference/ofxImageEffectContexts.html), "a plugin cannot change any of the
// pixel preferences of any of the clips": nothing is set there.
void
SeGrainPlugin::getClipPreferences(ClipPreferencesSetter& clipPreferences)
{
    if (!_staticSeed->getValue()) {
        clipPreferences.setOutputFrameVarying(true);
    }
    clipPreferences.setOutputHasContinuousSamples(true);
    if (_legacy || (getContext() == eContextPaint)) {
        return;
    }
    const ImageEffectHostDescription& host = *getImageEffectHostDescription();
    if (host.supportsMultipleClipDepths) {
        for (Clip* clip : { _sampleClip, _sampleCleanClip }) {
            if (clip->isConnected()) {
                clipPreferences.setClipBitDepth(*clip, segrainReadDepth(*clip));
            }
        }
    }
    if (!_srcClip->isConnected()) {
        return;
    }
    // the Source's own components, or RGBA, to which the host maps the others (the Source takes RGB, RGBA and XY):
    // the Output's, set in the general context (in the filter context, the Output has the Source's components already)
    PixelComponentEnum comps = _srcClip->getUnmappedPixelComponents();
    if ((comps != ePixelComponentRGB) && (comps != ePixelComponentXY)) {
        comps = ePixelComponentRGBA;
    }
    if (getContext() == eContextGeneral) {
        clipPreferences.setClipComponents(*_srcClip, comps);
        clipPreferences.setClipComponents(*_dstClip, comps);
    }
    // the Source's premultiplication: an output without alpha is opaque
    clipPreferences.setOutputPremultiplication((comps == ePixelComponentRGBA) ? _srcClip->getPreMultiplication() : eImageOpaque);
    const bool masked = _maskClip && _maskClip->isConnected();
    if (host.supportsMultipleClipDepths) {
        const BitDepthEnum depth = segrainReadDepth(*_srcClip);
        clipPreferences.setClipBitDepth(*_srcClip, depth);
        clipPreferences.setClipBitDepth(*_dstClip, depth);
        if (masked) {
            clipPreferences.setClipBitDepth(*_maskClip, depth);
        }
    }
    if (host.supportsMultipleClipPARs) {
        const double par = _srcClip->getPixelAspectRatio();
        clipPreferences.setPixelAspectRatio(*_dstClip, par);
        if (masked) {
            clipPreferences.setPixelAspectRatio(*_maskClip, par);
        }
    }
}

void
SeGrainPlugin::getRegionsOfInterest(const RegionsOfInterestArguments& /*args*/,
                                    RegionOfInterestSetter& rois)
{
    // the other inputs keep the host's default, the render window
    if (!_legacy) {
        const OfxRectD none = { 0., 0., 0., 0. };
        rois.setRegionOfInterest(*_sampleClip, none);
        rois.setRegionOfInterest(*_sampleCleanClip, none);
    }
}

const GrainFit::Model*
SeGrainPlugin::model(double time,
                     const std::function<bool()>& progress)
{
    SeGrainModelKey key;
    const double seed = _seed->getValueAtTime(time);
    const bool staticSeed = _staticSeed->getValueAtTime(time);
    for (int c = 0; c < 3; ++c) {
        key.irregularity[c] = _irregularity[c]->getValueAtTime(time);
        const double z = segrainPlaneZ(c, key.irregularity[c], seed, staticSeed, time);
        key.zFraction[c] = z - std::floor(z);
    }
    if (!_model || !(key == _modelKey)) {
        _model.reset();
        std::optional<GrainFit::Model> m = segrainModel(key, progress);
        if (!m) {
            return nullptr;
        }
        _model = std::move(m);
        _modelKey = key;
    }

    return &*_model;
}

// Sets param to value, at time if it is animated
template <class Param, class... Values>
void
setAnalyzedValue(Param* param,
                 double time,
                 Values... values)
{
    if (param->getNumKeys() > 0) {
        param->setValueAtTime(time, values...);
    } else {
        param->setValue(values...);
    }
}

void
SeGrainPlugin::analyzeSample(const InstanceChangedArgs& args)
{
    const double time = args.time;
    if (!_sampleClip->isConnected()) {
        sendMessage(Message::eMessageError, "", "Analyze Sample: connect the Sample input to the plate whose grain is to be matched.");

        return;
    }
    GrainFit::SampleRequest request;
    double x, y, w, h;
    _sampleBtmLeft->getValueAtTime(time, x, y);
    _sampleSize->getValueAtTime(time, w, h);
    request.rect = { x, y, x + w, y + h };
    request.time = time;
    request.renderScale = args.renderScale;
    _sampleFrameRange->getValueAtTime(time, request.firstFrame, request.lastFrame);

    GrainFit::MeasureOptions measureOptions;
    measureOptions.frameLags = { 1 }; // (SeExpr's noise has no period along z)
    double minimum[3];
    _intensityMinimum->getValueAtTime(time, minimum[0], minimum[1], minimum[2]);
    measureOptions.minimum = { minimum[0], minimum[1], minimum[2] }; // the pixels at the clamp are left out
    GrainFit::FitOptions fitOptions;
    fitOptions.identifyBlur = false; // SeGrain renders no blur
    fitOptions.nonNegativeIntensity = true; // Intensity's range
    const double sizeAll = _sizeAll->getValueAtTime(time);
    {
        // a channel without grain keeps its Size (below), which its field has under the mix: Size times Size > All,
        // as the render takes it (setValues()): 0 or NaN is no field, and a size below kSizeMin (a negative one
        // included, out of the param's range: it is no mirror, and -infinity too) is kSizeMin; +infinity, which the
        // fit can't model, is taken as 0
        for (int c = 0; c < 3; ++c) {
            double size[2];
            _size2D[c]->getValueAtTime(time, size[0], size[1]);
            for (double& v : size) {
                v *= sizeAll;
                v = ((v == 0.) || OFX::IsNaN(v) || (v == std::numeric_limits<double>::infinity())) ? 0. : (std::max)(v, kSizeMin);
            }
            fitOptions.noGrainSize[c] = std::array<double, 2>{ size[0], size[1] };
        }
    }

    const auto fail = [this](const std::string& message) { sendMessage(Message::eMessageError, "", "Analyze Sample: " + message + "."); };

    // the checks that fetch no image, before the model (about 1.5 s when the irregularities change)
    try {
        GrainFit::checkSampleRequest(*_sampleClip, request);
    } catch (const GrainFit::SampleError& e) {
        fail(e.what());

        return;
    }
    {
        const double seed = _seed->getValueAtTime(time);
        const bool staticSeed = _staticSeed->getValueAtTime(time);
        for (int c = 0; c < 3; ++c) {
            const double irregularity = _irregularity[c]->getValueAtTime(time);
            if (!segrainNoiseInRange(irregularity, segrainPlaneZ(c, irregularity, seed, staticSeed, time))) {
                fail("SeGrain renders no grain at this Seed and frame (they are too large for its noise): choose a smaller Seed");

                return;
            }
        }
    }

    GrainFit::SampleResult result;
    std::string modelError; // posted after the progress ends
    progressStart("Analyzing the grain sample...", "segrain-analyze");
    {
        // (progressEnd() however this scope is left)
        struct EndProgress
        {
            ImageEffect& effect;
            ~EndProgress() { effect.progressEnd(); }
        } endProgress { *this };
        // the user's cancel: before each plane of the model (which can't be cancelled within a plane, about 0.5 s),
        // then after each frame fetched
        const auto proceed = [this](double fraction) { return progressUpdate(fraction) && !abort(); };
        const GrainFit::Model* fitModel = nullptr;
        try {
            fitModel = model(time, [&] { return proceed(0.); });
        } catch (const std::invalid_argument&) {
            modelError = "SeGrain's noise can't be modelled at these irregularities: choose other irregularities";
        }
        if (fitModel) {
            request.progress = proceed;
            result = GrainFit::analyzeSample(*_sampleClip, _sampleCleanClip->isConnected() ? _sampleCleanClip : nullptr, request, *fitModel,
                                             measureOptions, fitOptions);
        } else if (modelError.empty()) {
            result.cancelled = true; // in the model
        }
    }
    if (!modelError.empty()) {
        fail(modelError);

        return;
    }
    if (result.cancelled) {
        return; // a cancel is not an error
    }
    if (!result.ok) {
        fail(result.error); // a SampleError: for the user, as it is (ofxsGrainAnalyze.h)

        return;
    }

    const GrainFit::Fit& fit = result.fit;
    const char* const channels[3] = { "red", "green", "blue" };
    // the channels of flags, as "red and blue"
    const auto channelList = [&](const std::array<bool, 3>& flags) {
        std::string list;
        const int n = int(flags[0]) + int(flags[1]) + int(flags[2]);
        int listed = 0;
        for (int c = 0; c < 3; ++c) {
            if (flags[c]) {
                list += (listed == 0) ? "" : (listed == n - 1) ? " and " : ", ";
                list += channels[c];
                ++listed;
            }
        }

        return list;
    };
    if (fit.aboveLimit[0] || fit.aboveLimit[1] || fit.aboveLimit[2]) {
        // a size at the coarse end of the lookup comes from image detail or a Sample Clean that doesn't match the
        // Sample, which corrupts the fit of the other channels too (ofxsGrainFit.h): nothing is set
        sendMessage(Message::eMessageWarning, "", "Analyze Sample: the " + channelList(fit.aboveLimit) +
                    " grain comes out coarser than any real grain, so nothing was set. The sample has image detail, or Sample Clean doesn't match it: draw the rectangle over a flat, grainy area of the plate, or connect its degrained version to Sample Clean.");

        return;
    }
    // a channel without grain has no size to fit: it keeps its Size, as an absolute size since Size > All becomes 1
    {
        ParamSet::EditBlock eb(*this, "Analyze Sample");
        // the fitted sizes are absolute: Size > All is 1, and Presets is Other
        setAnalyzedValue(_presets, time, NUMPRESETS);
        _sublabel->setValue("");
        setAnalyzedValue(_sizeAll, time, 1.);
        for (int c = 0; c < 3; ++c) {
            if (fit.noGrain[c]) {
                if (sizeAll != 1.) {
                    double sx, sy;
                    _size2D[c]->getValueAtTime(time, sx, sy);
                    setAnalyzedValue(_size2D[c], time, sx * sizeAll, sy * sizeAll);
                }
            } else {
                setAnalyzedValue(_size2D[c], time, fit.sizeX[c], fit.sizeY[c]);
            }
            setAnalyzedValue(_intensity[c], time, fit.intensity[c]);
        }
        setAnalyzedValue(_intensityBlack, time, fit.black[0], fit.black[1], fit.black[2]);
        setAnalyzedValue(_colorCorr, time, fit.mix);
    }

    // what was measured, and what the sample could not tell (nothing more about a channel without grain)
    const std::size_t nFrames = result.frames.size();
    const std::string frames = (nFrames == 1) ? "1 frame (frame " + formatG(result.frames.front()) + ")"
                                              : std::to_string(nFrames) + " frames (frames " + formatG(result.frames.front()) + " to " +
                                                    formatG(result.frames.back()) + ")";
    std::string msg = "Analyze Sample measured " + std::to_string(result.pixelCount) + " pixels in " + frames + ", at " +
                      std::to_string(result.stats.levels.size()) +
                      (result.stats.levels.size() == 1 ? " brightness level" : " brightness levels") +
                      ", and set the sizes, the intensities, Black and Correlation. The RMS misfit of the grain's autocorrelations is " +
                      formatG(fit.residual) + ".";
    // (a single level below 0 has no brightness range: the bound, not the sample, set its Intensity to 0)
    std::array<bool, 3> belowLimit{}, intensityAtZero{}, singleLevel{}, singleNegativeLevel{}, noSignal{};
    for (int c = 0; c < 3; ++c) {
        double lowest = std::numeric_limits<double>::infinity(), highest = -lowest;
        for (const GrainFit::LevelStats& l : result.stats.levels) {
            lowest = (std::min)(lowest, l.level[c]);
            highest = (std::max)(highest, l.level[c]);
        }
        // the fit's single-level rule (fitLine() in ofxsGrainFit.cpp: the pooled spread of the levels against the
        // squared mean level), measured more strictly here, by the range of the levels: where the two disagree (levels
        // that spread by a few 1e-6), the channel just gets the sloping sample's sentence below, which is still true
        const bool oneLevel = (highest - lowest) <= 1e-6 * (std::max)(1., std::fabs(highest));
        belowLimit[c] = fit.belowLimit[c] && !fit.noGrain[c];
        intensityAtZero[c] = fit.intensityAtZero[c] && !oneLevel && !fit.noGrain[c];
        singleNegativeLevel[c] = fit.intensityAtZero[c] && oneLevel && !fit.noGrain[c];
        singleLevel[c] = fit.blackFixed[c] && !fit.noGrain[c];
        noSignal[c] = fit.noSignal[c] && !fit.noGrain[c];
    }
    if (belowLimit[0] || belowLimit[1] || belowLimit[2]) {
        msg += "\nThe " + channelList(belowLimit) + " grain is finer than the sample can resolve: its size is set to the finest that the sample can tell, and it may be smaller.";
    }
    if (intensityAtZero[0] || intensityAtZero[1] || intensityAtZero[2]) {
        msg += "\nThe " + channelList(intensityAtZero) + " grain doesn't get stronger with the brightness in the sample: its Intensity is set to 0, and Black to its mean amplitude.";
    }
    if (singleLevel[0] || singleLevel[1] || singleLevel[2]) {
        msg += "\nThe sample has a single brightness level in " + channelList(singleLevel) + ", which can't tell Intensity from Black: Black is set to 0 there. A sample with darker and brighter areas fits both.";
    }
    if (singleNegativeLevel[0] || singleNegativeLevel[1] || singleNegativeLevel[2]) {
        msg += "\nThe sample has a single brightness level, below 0, in " + channelList(singleNegativeLevel) + ": its Intensity is set to 0, and Black to the grain's amplitude. A sample with darker and brighter areas fits both.";
    }
    if (noSignal[0] || noSignal[1] || noSignal[2]) {
        msg += "\nThe sample is black (no signal) in " + channelList(noSignal) + ", which can't tell Intensity from Black: Intensity is set to 0 there, and Black to the grain's amplitude.";
    }
    if (fit.noGrain[0] || fit.noGrain[1] || fit.noGrain[2]) {
        msg += "\nThe sample has no grain in " + channelList(fit.noGrain) + ": Intensity and Black are set to 0 there, and Size is kept.";
    }
    if (fit.mixFixed) {
        msg += "\nThe sample can't tell Correlation: it is set to " + formatG(fit.mix) + ".";
    }
    if (!_sampleCleanClip->isConnected()) {
        msg += "\nWithout Sample Clean, the levels are estimated by a local mean, which takes away part of the grain: the sizes and intensities are approximate (the sizes come out smaller), and edges in the rectangle are taken for grain.";
    }
    if ((args.renderScale.x != 1.) || (args.renderScale.y != 1.)) {
        msg += "\nThe sample was measured at render scale " + formatG(args.renderScale.x) + " x " + formatG(args.renderScale.y) +
               " (proxy or a reduced resolution), which filters the grain: analyze at full resolution for the best fit.";
    }
    if (result.onlyCurrentFrame) {
        msg += "\nThe host can only give the current frame: only that frame was measured.";
    }
    sendMessage(Message::eMessageMessage, "", msg);
} // SeGrainPlugin::analyzeSample

// The sample rectangle's overlay (version 2): shown, and active, when the Sample input is connected
class SeGrainInteract
    : public RectangleInteract {
public:
    SeGrainInteract(OfxInteractHandle handle,
                    ImageEffect* effect)
        : RectangleInteract(handle, effect)
        , _sampleClip(effect->fetchClip(kClipSample))
    {
        assert(_sampleClip);
    }

    virtual bool draw(const DrawArgs& args) OVERRIDE FINAL { return active() && RectangleInteract::draw(args); }
    virtual bool penMotion(const PenArgs& args) OVERRIDE FINAL
    {
        if (!active()) {
            abandonDrag(); // (and the cursor, as RectangleInteract::releaseCursor() asks)

            return false;
        }

        return RectangleInteract::penMotion(args);
    }
    virtual bool penDown(const PenArgs& args) OVERRIDE FINAL { return active() && RectangleInteract::penDown(args); }
    virtual bool penUp(const PenArgs& args) OVERRIDE FINAL
    {
        if (!active()) {
            abandonDrag(); // the Sample was disconnected during the drag

            return false;
        }

        return RectangleInteract::penUp(args);
    }
    virtual bool keyDown(const KeyArgs& args) OVERRIDE FINAL { return active() && RectangleInteract::keyDown(args); }
    virtual bool keyUp(const KeyArgs& args) OVERRIDE FINAL { return active() && RectangleInteract::keyUp(args); }

private:
    bool active() const { return _sampleClip->isConnected(); }

    Clip* _sampleClip;
};

// Draws with the DrawSuite when the host provides it, as RectangleOverlayDescriptorV2
class SeGrainOverlayDescriptorV2
    : public DefaultEffectOverlayDescriptorV2<SeGrainOverlayDescriptorV2, SeGrainInteract> {
};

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
    // version 2: Analyze Sample reads the Sample at the frames of its frame range, which needs the host's temporal clip
    // access ("it is an error for a plugin to attempt random temporal image access if the host does not support it",
    // ofxImageClip.rst); the render reads the current frame only
    desc.setTemporalClipAccess((majorVersion >= 2) && getImageEffectHostDescription()->temporalClipAccess);
    desc.setRenderTwiceAlways(false);
    desc.setSupportsMultipleClipPARs(majorVersion >= kSupportsMultipleClipPARsFromMajor);
    desc.setSupportsMultipleClipDepths(majorVersion >= kSupportsMultipleClipDepthsFromMajor);
    desc.setRenderThreadSafety(kRenderThreadSafety);
    // version 2: the overlay of the sample rectangle (version 1 has no overlay: it has no rectangle, and SeNoise's
    // transform and ramp interacts would fail to fetch their params)
    if (majorVersion >= 2) {
        ofxsSetOverlayInteractDescriptorV2(desc, new SeGrainOverlayDescriptorV2);
    }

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

    const bool legacy = (majorVersion < 2);
    if (!legacy) {
        // the inputs of Analyze Sample, never rendered (getRegionsOfInterest())
        const bool temporal = getImageEffectHostDescription()->temporalClipAccess; // (see describe())
        ClipDescriptor* sampleClip = desc.defineClip(kClipSample);
        sampleClip->setHint(kClipSampleHint);
        ClipDescriptor* sampleCleanClip = desc.defineClip(kClipSampleClean);
        sampleCleanClip->setLabel(kClipSampleCleanLabel);
        sampleCleanClip->setHint(kClipSampleCleanHint);
        for (ClipDescriptor* clip : { sampleClip, sampleCleanClip }) {
            clip->addSupportedComponent(ePixelComponentRGBA);
            clip->addSupportedComponent(ePixelComponentRGB);
            clip->setTemporalClipAccess(temporal);
            clip->setSupportsTiles(kSupportsTiles);
            clip->setIsMask(false);
            clip->setOptional(true);
        }
    }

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

    if (!legacy) {
        // Analyze Sample: the rectangle (with the overlay of SeGrainInteract), the frame range and the button
        GroupParamDescriptor* group = desc.defineGroupParam(kParamGroupAnalyze);
        if (group) {
            group->setLabel(kParamGroupAnalyzeLabel);
            group->setHint(kParamGroupAnalyzeHint);
            group->setOpen(false);
        }
        {
            Double2DParamDescriptor* param = desc.defineDouble2DParam(kParamRectangleInteractBtmLeft);
            param->setLabel(kParamRectangleInteractBtmLeftLabel);
            param->setHint(kParamSampleBtmLeftHint);
            param->setDoubleType(eDoubleTypeXYAbsolute);
            param->setDefault(0., 0.);
            param->setRange(-DBL_MAX, -DBL_MAX, DBL_MAX, DBL_MAX);
            param->setDisplayRange(-10000., -10000., 10000., 10000.);
            param->setIncrement(1.);
            param->setDigits(0);
            param->setEvaluateOnChange(false); // (the render doesn't use it)
            param->setAnimates(false);
            if (group) {
                param->setParent(*group);
            }
            if (page) {
                page->addChild(*param);
            }
        }
        {
            Double2DParamDescriptor* param = desc.defineDouble2DParam(kParamRectangleInteractSize);
            param->setLabel(kParamRectangleInteractSizeLabel);
            param->setHint(kParamSampleSizeHint);
            param->setDoubleType(eDoubleTypeXY);
            param->setDimensionLabels(kParamRectangleInteractSizeDim1, kParamRectangleInteractSizeDim2);
            param->setDefault(kParamSampleSizeDefault, kParamSampleSizeDefault);
            param->setRange(0., 0., DBL_MAX, DBL_MAX);
            param->setDisplayRange(0., 0., 10000., 10000.);
            param->setIncrement(1.);
            param->setDigits(0);
            param->setEvaluateOnChange(false);
            param->setAnimates(false);
            if (group) {
                param->setParent(*group);
            }
            if (page) {
                page->addChild(*param);
            }
        }
        {
            Int2DParamDescriptor* param = desc.defineInt2DParam(kParamSampleFrameRange);
            param->setLabel(kParamSampleFrameRangeLabel);
            param->setHint(kParamSampleFrameRangeHint);
            param->setDimensionLabels("first", "last");
            param->setDefault(1, 1);
            param->setEvaluateOnChange(false);
            param->setAnimates(false);
            if (group) {
                param->setParent(*group);
            }
            if (page) {
                page->addChild(*param);
            }
        }
        {
            PushButtonParamDescriptor* param = desc.definePushButtonParam(kParamAnalyzeSample);
            param->setLabel(kParamAnalyzeSampleLabel);
            param->setHint(kParamAnalyzeSampleHint);
            if (group) {
                param->setParent(*group);
            }
            if (page) {
                page->addChild(*param);
            }
        }
        if (page && group) {
            page->addChild(*group);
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
