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
 * OFX SeNoise plugin.
 */

//#define SENOISE_PERLIN // perlin() is not in the open source version of SeExpr, although it is mentionned in the SeExpr doc
#define SENOISE_VORONOI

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
#ifdef DEBUG
#include <cstdio>
#define DBG(x) x
#else
#define DBG(x) (void)0
#endif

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

#ifdef SENOISE_VORONOI
// SeExpr2/ExprBuiltins.cpp (SeExprBuiltins.cpp in SeExpr 2.11) doesn't export
// Voronoi functions and data structures, see https://github.com/wdas/SeExpr/issues/32
#ifdef SEEXPR2
#include <SeExprNode.h>
#else
#include <SeExpr2/ExprNode.h>
#endif
namespace SeExpr2 {
struct VoronoiPointData
    : public ExprFuncNode::Data {
    Vec3d points[27];
    Vec3d cell;
    double jitter;
    VoronoiPointData()
        : jitter(-1)
    {
    }
};

Vec3d voronoiFn(VoronoiPointData& data, int n, const Vec3d* args);
Vec3d cvoronoiFn(VoronoiPointData& data, int n, const Vec3d* args);
Vec3d pvoronoiFn(VoronoiPointData& data, int n, const Vec3d* args);
}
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
#include "SeExprNoiseRange.h" // seexprNoiseInRange(), seexprFBMOctavesInRange()
#include "ofxsCoords.h"
#include "ofxsMaskMix.h"
#include "ofxsMatrix2D.h"
#include "ofxsNoise.h" // Noise::noisePlane()
#include "ofxsProcessing.H"
#include "ofxsRamp.h"
#include "ofxsThreadSuite.h"
#include "ofxsTime.h" // ofxsTimeDomainUnionOfConnectedClips()
#include "ofxsTransformInteract.h"

using namespace OFX;

using std::string;

OFXS_NAMESPACE_ANONYMOUS_ENTER

#define kPluginName "SeNoise"
#define kPluginGrouping "Draw"
#define kPluginDescription "Generate noise."
#define kPluginIdentifier "net.sf.openfx.SeNoise"
// History:
// version 1.0: initial version
// version 1.1: the default of Size is in canonical coordinates in every host (Nuke defaults XY params to normalised);
//              the default Center is the project centre in hosts that ignore normalised defaults (OFX 1.1, Resolve)
// version 2.0: the weight of the mask is clamped to [0, 1] (MaskClampEnum::eMaskClampWeight); version 1 (obsolete)
//              is kept, so that old projects render as before
//              (#731): X Rotate and Y Rotate turn the noise as NoiseOFX's do, Rx(-xRotate) Ry(-yRotate) (SupportExt's
//              noisePlane()), where version 1 applies rotY * rotX, rotY a rotation about Y with permuted axes; and the
//              noise is sampled at the pixel (x, y), as NoiseOFX's, where version 1 samples it at (x + 1, y + 1) (the
//              pixel centre, plus the half pixel of its toCanonical matrix)
// versions 1.1 and 2.0: in the general context, the time domain is the frame range of Source, which is optional,
//              when it is connected (Mask doesn't count); a host that follows the OFX spec made it infinite; with
//              Source not connected, the host decides (Natron#3010)
// versions 1.1 and 2.0 (#779): where a coordinate of the noise would overflow SeExpr's integer lattice index
//              (undefined behaviour), e.g. with a huge Z0, a tiny Scale or Noise Size, or many FBM octaves, the noise
//              is 0, and FBM and Turbulence sum the octaves before the first one that would, as SeGrain
//              (SeExprNoiseRange.h); unchanged wherever it was defined, except within the bounds' spare unit and,
//              for Voronoi, within its cell margin below 2^32 (Cell Noise at a negative coordinate is still undefined
//              in libSeExpr)
#define kPluginVersionMajor 2 // Incrementing this number means that you have broken backwards compatibility of the plug-in.
#define kPluginVersionMinor 0 // Increment this when you have fixed a bug or made it faster.
#define kPluginVersionMinorV1 1 // the minor version of version 1
#define kPluginVersionMajorMaskClamp 2 // the first major version that clamps the weight of the mask (ofxsMaskClampFromMajor)
static_assert(kPluginVersionMajorMaskClamp <= kPluginVersionMajor, "the first major version that clamps the mask weight must exist");
#define kPluginVersionMajorNoisePlane 2 // the first major version that samples the noise on NoiseOFX's plane (NoisePlaneEnum)
static_assert(kPluginVersionMajorNoisePlane <= kPluginVersionMajor, "the first major version on NoiseOFX's plane must exist");

#define kSupportsTiles 1
#define kSupportsMultiResolution 1
#define kSupportsRenderScale 1
#define kSupportsMultipleClipPARs false
#define kSupportsMultipleClipDepths false
#define kRenderThreadSafety eRenderFullySafe

#define kParamReplace "replace"
#define kParamReplaceLabel "Replace"
#define kParamReplaceHint "Clear the selected channel(s) before drawing into them."

#define kParamNoiseType "noiseType"
#define kParamNoiseTypeLabel "Noise Type"
#define kParamNoiseTypeHint "Kind of noise."
#define kParamNoiseTypeCellNoise "Cell Noise", "Cell noise generates a field of constant colored cubes based on the integer location.  This is the same as the prman cellnoise function. You may want to set xRotate and yRotate to 0 in the Transform tab to get square cells.", "cell"
#define kParamNoiseTypeNoise "Noise", "Noise is a random function that smoothly blends between samples at integer locations.  This is Ken Perlin's original noise function.", "noise"
#ifdef SENOISE_PERLIN
#define kParamNoiseTypePerlin "Perlin", "\"Improved Perlin Noise\", based on Ken Perlin's 2002 Java reference code.", "perlin"
#endif
#define kParamNoiseTypeFBM "FBM", "FBM (Fractal Brownian Motion) is a multi-frequency noise function.  The base frequency is the same as the \"Noise\" function.  The total number of frequencies is controlled by octaves.  The lacunarity is the spacing between the frequencies - a value of 2 means each octave is twice the previous frequency.  The gain controls how much each frequency is scaled relative to the previous frequency.", "fbm"
#define kParamNoiseTypeTurbulence "Turbulence", "turbulence is a variant of fbm where the absolute value of each noise term is taken.  This gives a more billowy appearance.", "turbulence"
#ifdef SENOISE_VORONOI
#define kParamNoiseTypeVoronoi "Voronoi", "Voronoi is a cellular noise pattern. It is a jittered variant of cellnoise. The type parameter describes different variants of the noise function.  The jitter param controls how irregular the pattern is (jitter = 0 is like ordinary cellnoise).  The fbm* params can be used to distort the noise field.  When fbmScale is zero (the default), there is no distortion.  The remaining params are the same as for the fbm function. NOTE: This does not necessarily return [0,1] value, because it can return arbitrary distance.", "voronoi"
#endif
enum NoiseTypeEnum {
    eNoiseTypeCellNoise,
    eNoiseTypeNoise,
#ifdef SENOISE_PERLIN
    eNoiseTypePerlin,
#endif
    eNoiseTypeFBM,
    eNoiseTypeTurbulence,
#ifdef SENOISE_VORONOI
    eNoiseTypeVoronoi,
#endif
};

#define kParamNoiseTypeDefault eNoiseTypeFBM

#define kParamNoiseColored "noiseColored"
#define kParamNoiseColoredLabel "Colored Noise"
#define kParamNoiseColoredHint "If checked, generate independent noise patterns for the red, green and blue channels, and set alpha to 1."

#define kParamNoiseSize "noiseSize"
#define kParamNoiseSizeLabel "Noise Size"
#define kParamNoiseSizeHint "Size of noise in pixels, corresponding to its lowest frequency."
#define kParamNoiseSizeDefault 350., 350.
#define kNoiseSizeMin 0.001 // the noise size used for a size of 0 or less (the param range starts at 0)

// The noise size, or kNoiseSizeMin if it is below 1e-300 or NaN (1 / size must be finite)
static double
validNoiseSize(double size)
{
    return (!OFX::IsNaN(size) && (size >= 1e-300)) ? size : kNoiseSizeMin;
}

#define kParamNoiseZ "noiseZ"
#define kParamNoiseZLabel "Z0"
#define kParamNoiseZHint "Z coordinate on the noise at frame=0. The noise pattern is different for every integer value of Z, so this can be used as a random seed."
#define kParamNoiseZDefault 0.

#define kParamNoiseZSlope "noiseZSlope"
#define kParamNoiseZSlopeLabel "Z Slope"
#define kParamNoiseZSlopeHint "Z is computed as Z = Z0 + frame * Z_slope. 0 means a constant noise, 1 means a different noise pattern at every frame, values close to 0 mean a noise that varies slowly with time."
#define kParamNoiseZSlopeDefault 0.

#ifdef SENOISE_VORONOI
#define kParamVoronoiType "voronoiType"
#define kParamVoronoiTypeLabel "Voronoi Type"
#define kParamVoronoiTypeHint "Different variants of the Voronoi noise function."
#define kParamVoronoiTypeCell "Cell", "", "cell"
#define kParamVoronoiType2 "Type 2", "", "type2"
#define kParamVoronoiType3 "Type 3", "", "type3"
#define kParamVoronoiType4 "Type 4", "", "type4"
#define kParamVoronoiType5 "Type 5", "", "type5"
enum VoronoiTypeEnum {
    eVoronoiTypeCell,
    eVoronoiType2,
    eVoronoiType3,
    eVoronoiType4,
    eVoronoiType5,
};

#define kParamVoronoiTypeDefault eVoronoiTypeCell

#define kParamJitter "jitter"
#define kParamJitterLabel "Jitter"
#define kParamJitterHint "The jitter param controls how irregular the pattern is (jitter = 0 is like ordinary cellnoise)."
#define kParamJitterDefault 0.5

#define kParamFBMScale "fbmScale"
#define kParamFBMScaleLabel "FBM Scale"
#define kParamFBMScaleHint "The fbm* params can be used to distort the noise field.  When fbmScale is zero (the default), there is no distortion."
#define kParamFBMScaleDefault 0.

#endif

#define kParamOctaves "fbmOctaves"
#define kParamOctavesLabel "Octaves"
#define kParamOctavesHint "The total number of frequencies is controlled by octaves."
#define kParamOctavesDefault 6

#define kParamLacunarity "fbmLacunarity"
#define kParamLacunarityLabel "Lacunarity"
#define kParamLacunarityHint "The lacunarity is the spacing between the frequencies - a value of 2 means each octave is twice the previous frequency."
#define kParamLacunarityDefault 2.

#define kParamGain "fbmGain"
#define kParamGainLabel "Gain"
#define kParamGainHint "The gain controls how much each frequency is scaled relative to the previous frequency."
#define kParamGainDefault 0.5

#define kParamGamma "gamma"
#define kParamGammaLabel "Gamma"
#define kParamGammaHint "The gamma output for noise."
#define kParamGammaDefault 1.

#define kParamXRotate "XRotate"
#define kParamXRotateLabel "X Rotate"
#define kParamXRotateHint "Rotation about the X axis in the 3D noise space (X,Y,Z), applied after Y Rotate. Noise artifacts may appear if it is 0 or a multiple of 90."
#define kParamXRotateDefault 27.

#define kParamYRotate "YRotate"
#define kParamYRotateLabel "Y Rotate"
#define kParamYRotateHint "Rotation about the Y axis in the 3D noise space (X,Y,Z). Noise artifacts may appear if it is 0 or a multiple of 90."
#define kParamYRotateDefault 27.

#define kPageTransform "transformPage"
#define kPageTransformLabel "Transform"
#define kPageTransformHint "Transform applied to the noise"

#define kGroupTransform "transformGroup"

#define kPageColor "colorPage"
#define kPageColorLabel "Color"
#define kPageColorHint "Color properties of the noise"

#define kGroupColor "colorGroup"

static bool gHostIsNatron = false;

// The plane of the noise: where the pixel (x, y) samples the 3D noise
enum class NoisePlaneEnum {
    eNoisePlaneVersion1, // version 1 (kept): rotY * rotX (u, v, z) at (u, v) = (x + 1, y + 1) / size (setupAndProcess())
    eNoisePlaneNoiseOFX, // NoiseOFX's: Rx(-xRotate) Ry(-yRotate) (u, v, z) at (u, v) = (x, y) / size
};

class SeNoiseProcessorBase
    : public ImageProcessor {
protected:
    const Image* _srcImg;
    const Image* _maskImg;
    bool _doMasking;
    double _mix;
    bool _maskInvert;
    MaskClampEnum _maskClamp;
    bool _processR, _processG, _processB, _processA;
    // plugin parameter values
    bool _replace;
    NoiseTypeEnum _noiseType;
    bool _noiseColored;
#ifdef SENOISE_VORONOI
    VoronoiTypeEnum _voronoiType;
    double _jitter;
    double _fbmScale;
#endif
    int _octaves;
    double _lacunarity;
    double _gain;
    Matrix3x3 _invtransform;
    bool _pixelCentres; // the processor samples the pixel centre (x + 0.5, y + 0.5) (version 1), else the pixel (x, y)
    RampTypeEnum _type;
    OfxPointD _point0;
    OfxRGBAColourD _color0;
    OfxPointD _point1;
    OfxRGBAColourD _color1;
    OfxPointD _renderScale;

public:
    SeNoiseProcessorBase(ImageEffect& instance,
                         const RenderArguments& args)
        : ImageProcessor(instance)
        , _srcImg(NULL)
        , _maskImg(NULL)
        , _doMasking(false)
        , _mix(1.)
        , _maskInvert(false)
        , _maskClamp(MaskClampEnum::eMaskClampNone)
        , _processR(false)
        , _processG(false)
        , _processB(false)
        , _processA(false)
        // initialize plugin parameter values
        , _replace(false)
        , _noiseType(eNoiseTypeCellNoise)
        , _noiseColored(false)
#ifdef SENOISE_VORONOI
        , _voronoiType(eVoronoiTypeCell)
        , _jitter(0.5)
        , _fbmScale(0.)
#endif
        , _octaves(6)
        , _lacunarity(2.)
        , _gain(0.5)
        , _invtransform()
        , _pixelCentres(false)
        , _type(eRampTypeNone)
        , _point0()
        , _color0()
        , _point1()
        , _color1()
        , _renderScale(args.renderScale)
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

    void setValues(double mix,
                   bool processR,
                   bool processG,
                   bool processB,
                   bool processA,
                   bool replace,
                   NoiseTypeEnum noiseType,
                   bool noiseColored,
#ifdef SENOISE_VORONOI
                   VoronoiTypeEnum voronoiType,
                   double jitter,
                   double fbmScale,
#endif
                   int octaves,
                   double lacunarity,
                   double gain,
                   const Matrix3x3& invtransform,
                   bool pixelCentres,
                   RampTypeEnum type,
                   const OfxPointD& point0,
                   const OfxRGBAColourD& color0,
                   const OfxPointD& point1,
                   const OfxRGBAColourD& color1)
    {
        _mix = mix;
        _processR = processR;
        _processG = processG;
        _processB = processB;
        _processA = processA;
        // set plugin parameter values
        _replace = replace;
        _noiseType = noiseType;
        _noiseColored = noiseColored;
#ifdef SENOISE_VORONOI
        _voronoiType = voronoiType;
        _jitter = jitter;
        _fbmScale = fbmScale;
#endif
        _octaves = octaves;
        _lacunarity = lacunarity;
        _gain = gain;
        _invtransform = invtransform;
        _pixelCentres = pixelCentres;
        _type = type;
        _point0 = point0;
        _color0 = color0;
        _point1 = point1;
        _color1 = color1;
    }
};

template <class PIX, int nComponents, int maxValue>
class SeNoiseProcessor
    : public SeNoiseProcessorBase {
public:
    SeNoiseProcessor(ImageEffect& instance,
                     const RenderArguments& args)
        : SeNoiseProcessorBase(instance, args)
    {
        // const double time = args.time;

        // TODO: any pre-computation goes here (such as computing a LUT)
    }

    void multiThreadProcessImages(const OfxRectI& procWindow, const OfxPointD& rs)
    {
        // renderScale is handled upstream, see toCanonicalMat
        unused(rs);
        const bool processR = _processR && (nComponents != 1);
        const bool processG = _processG && (nComponents >= 2);
        const bool processB = _processB && (nComponents >= 3);
        const bool processA = _processA && (nComponents == 1 || nComponents == 4);

        // (every component count that describeInContext() lists: 1 Alpha, processed as A, 2 XY, whose X and Y are
        // processed as R and G, 3 RGB and 4 RGBA)
        assert(nComponents >= 1 && nComponents <= 4);
        float unpPix[4];
        float tmpPix[4];
#ifdef SENOISE_VORONOI
        SeExpr2::VoronoiPointData voronoiPointData;
#endif
        const double norm2 = (_point1.x - _point0.x) * (_point1.x - _point0.x) + (_point1.y - _point0.y) * (_point1.y - _point0.y);
        const double nx = norm2 == 0. ? 0. : (_point1.x - _point0.x) / norm2;
        const double ny = norm2 == 0. ? 0. : (_point1.y - _point0.y) / norm2;
        int noiseComponents = _noiseColored ? 3 : 1;
        const double offset = _pixelCentres ? 0.5 : 0.;

        for (int y = procWindow.y1; y < procWindow.y2; y++) {
            if (_effect.abort()) {
                break;
            }

            PIX* dstPix = (PIX*)_dstImg->getPixelAddress(procWindow.x1, y);
            for (int x = procWindow.x1; x < procWindow.x2; x++) {
                const PIX* srcPix = (const PIX*)(_srcImg ? _srcImg->getPixelAddress(x, y) : 0);
                ofxsToRGBA<PIX, nComponents, maxValue>(srcPix, unpPix);
                double t_r = _replace ? 0. : unpPix[0];
                double t_g = _replace ? 0. : unpPix[1];
                double t_b = _replace ? 0. : unpPix[2];
                double t_a = _replace ? 0. : unpPix[3];
                Point3D p(x + offset, y + offset, 1);
                p = _invtransform * p;
                double args[3] = { p.x, p.y, p.z };
                // process the pixel (the actual computation goes here)
                double resultComps[3];
                for (int i = 0; i < noiseComponents; ++i) {
                    // where a coordinate would overflow SeExpr's integer lattice index (or is NaN), e.g. a huge Z0, a
                    // tiny Scale or Noise Size, the noise is 0, and FBM and Turbulence sum only the octaves before the
                    // first one that would (SeExprNoiseRange.h; cell noise at a negative coordinate stays undefined in
                    // libSeExpr)
                    switch (_noiseType) {
                    case eNoiseTypeCellNoise: {
                        // double cellnoise(const Vec3d& p)
                        resultComps[i] = 0.;
                        if (OFX::IO::seexprNoiseInRange(args, 0., OFX::IO::kSeExprCellBounds)) {
                            SeExpr2::CellNoise<3, 1>(args, &resultComps[i]);
                        }
                        break;
                    }
                    case eNoiseTypeNoise: {
                        // double noise(int n, const Vec3d* args)
                        resultComps[i] = 0.;
                        if (OFX::IO::seexprNoiseInRange(args)) {
                            SeExpr2::Noise<3, 1>(args, &resultComps[i]);
                        }
                        resultComps[i] = .5 * resultComps[i] + .5;
                        break;
                    }
#ifdef SENOISE_PERLIN
                    case eNoiseTypePerlin: {
                        n = SeExpr::perlin(1, &p);
                        break;
                    }
#endif
                    case eNoiseTypeFBM: {
                        // double fbm(int n, const Vec3d* args) in SeExprBuiltins.cpp
                        resultComps[i] = 0.;
                        // (SeExpr's FBM computes at least one octave, also for a host that doesn't clamp Octaves)
                        const int octaves = OFX::IO::seexprFBMOctavesInRange(args, (std::max)(1, _octaves), _lacunarity);
                        if (octaves > 0) {
                            SeExpr2::FBM<3, 1, false>(args, &resultComps[i], octaves, _lacunarity, _gain);
                        }
                        resultComps[i] = .5 * resultComps[i] + .5;
                        break;
                    }
                    case eNoiseTypeTurbulence: {
                        // double turbulence(int n, const Vec3d* args)
                        resultComps[i] = 0.;
                        // (SeExpr's FBM computes at least one octave, also for a host that doesn't clamp Octaves)
                        const int octaves = OFX::IO::seexprFBMOctavesInRange(args, (std::max)(1, _octaves), _lacunarity);
                        if (octaves > 0) {
                            SeExpr2::FBM<3, 1, true>(args, &resultComps[i], octaves, _lacunarity, _gain);
                        }
                        break;
                        // resultComps = .5*resultComps+.5;
                    }
#ifdef SENOISE_VORONOI
                    case eNoiseTypeVoronoi: {
                        // voronoiFn() (SeExpr 2.11, src/SeExpr/SeExprBuiltins.cpp:882-933), with fbmScale > 0, moves p by
                        // fbmScale times its 3-output FBM at 2 p, of 1 to 8 octaves (vfbm(), :680-699), each below 2 in
                        // magnitude (unit gradients; gain is in [0, 1]), whose noise also adds 1000 and 2000 (margin
                        // 2000); then it reads the cell noise of the cells around p, one cell away, jittered by at most
                        // 0.5, and of the nearest point moved by 10 (margin 16, plus 16 fbmScale for the move: a bound,
                        // so near 2^32 a few defined values with fbmScale > 0 may give 0)
                        resultComps[i] = 0.;
                        const int fbmOctaves = (_fbmScale > 0.) ? (std::max)(1, (std::min)(_octaves, 8)) : 0;
                        const double p2[3] = { 2. * args[0], 2. * args[1], 2. * args[2] };
                        const double cellMargin = 16. + ((fbmOctaves > 0) ? 16. * _fbmScale : 0.);
                        const bool cellsInRange = OFX::IO::seexprNoiseInRange(args, cellMargin, OFX::IO::kSeExprCellBounds);
                        const bool fbmInRange = (fbmOctaves == 0) || (OFX::IO::seexprFBMOctavesInRange(p2, fbmOctaves, _lacunarity, 2000.) == fbmOctaves);
                        if (cellsInRange && fbmInRange) {
                            SeExpr2::Vec3d vargs[7];
                            vargs[0] = SeExpr2::Vec3d(args[0], args[1], args[2]);
                            vargs[1][0] = (int)_voronoiType + 1;
                            vargs[2][0] = _jitter;
                            vargs[3][0] = _fbmScale;
                            vargs[4][0] = _octaves;
                            vargs[5][0] = _lacunarity;
                            vargs[6][0] = _gain;
                            resultComps[i] = SeExpr2::voronoiFn(voronoiPointData, 7, vargs)[0];
                        }
                        break;
                    }
#endif
                    }
                    // resultComps = resultComps*resultComps; // gamma = 0.5 (TODO: gamma param)
                    //  shift xyz for next component by some large enough pseudo-random integer number
                    //  (so that cell noise still works).
                    args[0] -= 17853;
                    args[1] += 15707;
                    args[2] -= 31415;
                }
                OfxRGBAColourD result;
                if (_noiseColored) {
                    result.r = resultComps[0];
                    result.g = resultComps[1];
                    result.b = resultComps[2];
                    result.a = 1.;
                } else {
                    result.r = result.g = result.b = result.a = resultComps[0];
                }
                // combine with ramp color
                OfxRGBAColourD rampColor;
                if (_type == eRampTypeNone) {
                    rampColor = _color1;
                } else {
                    OfxPointI p_pixel;
                    OfxPointD p;
                    p_pixel.x = x;
                    p_pixel.y = y;
                    Coords::toCanonical(p_pixel, rs, _dstImg->getPixelAspectRatio(), &p);

                    double t = ofxsRampFunc(_point0, nx, ny, _type, p);

                    rampColor.r = _color0.r * (1 - t) + _color1.r * t;
                    rampColor.g = _color0.g * (1 - t) + _color1.g * t;
                    rampColor.b = _color0.b * (1 - t) + _color1.b * t;
                    rampColor.a = _color0.a * (1 - t) + _color1.a * t;
                }
                // the processed pixel, normalized, as RGBA
                float resPix[4];
                // coverity[dead_error_line]
                resPix[0] = processR ? t_r * (1. - result.r) + rampColor.r * result.r : unpPix[0];
                // coverity[dead_error_line]
                resPix[1] = processG ? t_g * (1. - result.g) + rampColor.g * result.g : unpPix[1];
                // coverity[dead_error_line]
                resPix[2] = processB ? t_b * (1. - result.b) + rampColor.b * result.b : unpPix[2];
                // coverity[dead_error_line]
                resPix[3] = processA ? t_a * (1. - result.a) + rampColor.a * result.a : unpPix[3];
                // in the Output's layout and range, which ofxsMaskMixPix() takes: the alpha first for an Alpha Output,
                // and [0, maxValue] (exact in float, where maxValue is 1)
                ofxsPremult<PIX, nComponents, maxValue>(resPix, tmpPix, /*premult=*/false, /*premultChannel=*/3);

                ofxsMaskMixPix<PIX, nComponents, maxValue, true>(tmpPix, x, y, srcPix, _doMasking, _maskImg, (float)_mix, _maskInvert, dstPix, /*maskFringe=*/false, _maskClamp);
                dstPix += nComponents;
            }
        }
    } // multiThreadProcessImages
};

////////////////////////////////////////////////////////////////////////////////
/** @brief The plugin that does our work */
class SeNoisePlugin
    : public ImageEffect {
public:
    /** @brief ctor */
    SeNoisePlugin(OfxImageEffectHandle handle,
                  MaskClampEnum maskClamp,
                  NoisePlaneEnum noisePlane)
        : ImageEffect(handle)
        , _dstClip(NULL)
        , _srcClip(NULL)
        , _maskClip(NULL)
        , _processR(NULL)
        , _processG(NULL)
        , _processB(NULL)
        , _processA(NULL)
        , _replace(NULL)
        , _mix(NULL)
        , _maskApply(NULL)
        , _maskInvert(NULL)
        , _maskClamp(maskClamp)
        , _noisePlane(noisePlane)
        , _noiseType(NULL)
        , _noiseColored(NULL)
        , _noiseSize(NULL)
        , _noiseZ(NULL)
        , _noiseZSlope(NULL)
#ifdef SENOISE_VORONOI
        , _voronoiType(NULL)
        , _jitter(NULL)
        , _fbmScale(NULL)
#endif
        , _octaves(NULL)
        , _lacunarity(NULL)
        , _gain(NULL)
        , _pageTransform(NULL)
        , _groupTransform(NULL)
        , _translate(NULL)
        , _rotate(NULL)
        , _scale(NULL)
        , _scaleUniform(NULL)
        , _skewX(NULL)
        , _skewY(NULL)
        , _skewOrder(NULL)
        , _center(NULL)
        , _transformInteractOpen(NULL)
        , _transformInteractive(NULL)
        , _xRotate(NULL)
        , _yRotate(NULL)
        , _pageColor(NULL)
        , _groupColor(NULL)
        , _groupColorIsOpen(false)
        , _point0(NULL)
        , _color0(NULL)
        , _point1(NULL)
        , _color1(NULL)
        , _type(NULL)
        , _rampInteractOpen(NULL)
        , _rampInteractive(NULL)
    {

        // (the components that describeInContext() lists, XY included)
        _dstClip = fetchClip(kOfxImageEffectOutputClipName);
        assert(_dstClip && (!_dstClip->isConnected() || _dstClip->getPixelComponents() == ePixelComponentRGB || _dstClip->getPixelComponents() == ePixelComponentRGBA || _dstClip->getPixelComponents() == ePixelComponentXY || _dstClip->getPixelComponents() == ePixelComponentAlpha));
        _srcClip = getContext() == eContextGenerator ? NULL : fetchClip(kOfxImageEffectSimpleSourceClipName);
        assert((!_srcClip && getContext() == eContextGenerator) || (_srcClip && (!_srcClip->isConnected() || _srcClip->getPixelComponents() == ePixelComponentRGB || _srcClip->getPixelComponents() == ePixelComponentRGBA || _srcClip->getPixelComponents() == ePixelComponentXY || _srcClip->getPixelComponents() == ePixelComponentAlpha)));
        _maskClip = fetchClip(getContext() == eContextPaint ? "Brush" : "Mask");
        assert(!_maskClip || !_maskClip->isConnected() || _maskClip->getPixelComponents() == ePixelComponentAlpha);

        // fetch noise parameters

        _mix = fetchDoubleParam(kParamMix);
        _maskApply = paramExists(kParamMaskApply) ? fetchBooleanParam(kParamMaskApply) : 0;
        _maskInvert = fetchBooleanParam(kParamMaskInvert);
        assert(_mix && _maskInvert);

        _processR = fetchBooleanParam(kNatronOfxParamProcessR);
        _processG = fetchBooleanParam(kNatronOfxParamProcessG);
        _processB = fetchBooleanParam(kNatronOfxParamProcessB);
        _processA = fetchBooleanParam(kNatronOfxParamProcessA);
        assert(_processR && _processG && _processB && _processA);
        _replace = fetchBooleanParam(kParamReplace);
        assert(_replace);

        _noiseType = fetchChoiceParam(kParamNoiseType);
        _noiseColored = fetchBooleanParam(kParamNoiseColored);
        _noiseSize = fetchDouble2DParam(kParamNoiseSize);
        _noiseZ = fetchDoubleParam(kParamNoiseZ);
        _noiseZSlope = fetchDoubleParam(kParamNoiseZSlope);
#ifdef SENOISE_VORONOI
        _voronoiType = fetchChoiceParam(kParamVoronoiType);
        _jitter = fetchDoubleParam(kParamJitter);
        _fbmScale = fetchDoubleParam(kParamFBMScale);
#endif
        _octaves = fetchIntParam(kParamOctaves);
        _lacunarity = fetchDoubleParam(kParamLacunarity);
        _gain = fetchDoubleParam(kParamGain);
#ifdef SENOISE_VORONOI
        assert(_noiseType && _noiseSize && _noiseZ && _noiseZSlope && _voronoiType && _jitter && _fbmScale && _octaves && _lacunarity && _gain);
#else
        assert(_noiseType && _noiseColored && _noiseSize && _noiseZ && _noiseZSlope && _octaves && _lacunarity && _gain);
#endif

        if (paramExists(kPageTransform)) {
            _pageTransform = fetchPageParam(kPageTransform);
            assert(_pageTransform);
        }
        if (paramExists(kGroupTransform)) {
            _groupTransform = fetchGroupParam(kGroupTransform);
            assert(_groupTransform);
        }
        _translate = fetchDouble2DParam(kParamTransformTranslate);
        _rotate = fetchDoubleParam(kParamTransformRotate);
        _scale = fetchDouble2DParam(kParamTransformScale);
        _scaleUniform = fetchBooleanParam(kParamTransformScaleUniform);
        _skewX = fetchDoubleParam(kParamTransformSkewX);
        _skewY = fetchDoubleParam(kParamTransformSkewY);
        _skewOrder = fetchChoiceParam(kParamTransformSkewOrder);
        _center = fetchDouble2DParam(kParamTransformCenter);
        _centerChanged = fetchBooleanParam(kParamTransformCenterChanged);
        _transformInteractOpen = fetchBooleanParam(kParamTransformInteractOpen);
        _transformInteractive = fetchBooleanParam(kParamTransformInteractive);
        assert(_translate && _rotate && _scale && _scaleUniform && _skewX && _skewY && _skewOrder && _center && _transformInteractive);
        _xRotate = fetchDoubleParam(kParamXRotate);
        _yRotate = fetchDoubleParam(kParamYRotate);

        if (paramExists(kPageColor)) {
            _pageColor = fetchPageParam(kPageColor);
            assert(_pageColor);
        }
        if (paramExists(kGroupColor)) {
            _groupColor = fetchGroupParam(kGroupColor);
            assert(_groupColor);
            // get the initial state
            //_groupColor->setOpen(_groupColor->getIsOpen());
            _groupColorIsOpen = _groupColor->getIsOpen();
        }
        _point0 = fetchDouble2DParam(kParamRampPoint0);
        _point1 = fetchDouble2DParam(kParamRampPoint1);
        _color0 = fetchRGBAParam(kParamRampColor0);
        _color1 = fetchRGBAParam(kParamRampColor1);
        _type = fetchChoiceParam(kParamRampType);
        _rampInteractOpen = fetchBooleanParam(kParamRampInteractOpen);
        _rampInteractive = fetchBooleanParam(kParamRampInteractive);
        assert(_point0 && _point1 && _color0 && _color1 && _type && _rampInteractive);

        // update visibility
        InstanceChangedArgs args = {}; // value-initialize: the struct may gain members (e.g. isThumbnailRender)
        args.reason = eChangeUserEdit;
        args.time = 0.;
        args.renderScale.x = args.renderScale.y = 0.;
        changedParam(args, kParamNoiseType);
        changedParam(args, kParamRampType);

        // last: on a host that ignores normalised defaults (OFX 1.1 hosts, Resolve), the untouched default center
        // (0.5, 0.5) becomes the project centre. Its setValue may come back as an instanceChanged, which is not a user
        // edit: keep the "center changed" flag as it was. This only covers a host that sends instanceChanged
        // synchronously from setValue; a host that queues the notice until after the instance is created still sets
        // the flag.
        ofxsTransformDenormaliseDefaults(*this, /*oldParams=*/false, _centerChanged);
    }

private:
    /* Override the render */
    virtual void render(const RenderArguments& args) OVERRIDE FINAL;

    template <int nComponents>
    void renderForComponents(const RenderArguments& args);

    template <class PIX, int nComponents, int maxValue>
    void renderForBitDepth(const RenderArguments& args);

    /* set up and run a processor */
    void setupAndProcess(SeNoiseProcessorBase&, const RenderArguments& args);

    bool getInverseTransformCanonical(double time, Matrix3x3* invtransform) const;

    virtual bool isIdentity(const IsIdentityArguments& args, Clip*& identityClip, double& identityTime, int& view, std::string& plane) OVERRIDE FINAL;
    virtual void changedParam(const InstanceChangedArgs& args, const string& paramName) OVERRIDE FINAL;

    /* Override the clip preferences, we need to say we are setting the frame varying flag */
    virtual void getClipPreferences(ClipPreferencesSetter& clipPreferences) OVERRIDE FINAL
    {
        double noiseZSlope;

        _noiseZSlope->getValue(noiseZSlope);
        if (noiseZSlope != 0.) {
            clipPreferences.setOutputFrameVarying(true);
            clipPreferences.setOutputHasContinuousSamples(true);
        }
    }
    virtual void changedClip(const InstanceChangedArgs& args, const std::string& clipName) OVERRIDE FINAL;

    // the time domain, in the general context, where Source is optional: the spec's default (the union of the
    // non-optional inputs) would be infinite, so it is Source's frame range when Source is connected (Mask doesn't
    // count); the host decides with Source not connected, and in the other contexts (Natron#3010)
    virtual bool getTimeDomain(OfxRangeD& range) OVERRIDE FINAL
    {
        if (getContext() != eContextGeneral) {
            return false;
        }

        return ofxsTimeDomainUnionOfConnectedClips({ _srcClip }, range);
    }

    void resetCenter(double time);

private:
    // do not need to delete these, the ImageEffect is managing them for us
    Clip* _dstClip;
    Clip* _srcClip;
    Clip* _maskClip;
    BooleanParam* _processR;
    BooleanParam* _processG;
    BooleanParam* _processB;
    BooleanParam* _processA;
    BooleanParam* _replace;
    DoubleParam* _mix;
    BooleanParam* _maskApply;
    BooleanParam* _maskInvert;
    const MaskClampEnum _maskClamp; // eMaskClampNone in version 1
    const NoisePlaneEnum _noisePlane; // eNoisePlaneVersion1 in version 1
    ChoiceParam* _noiseType;
    BooleanParam* _noiseColored;
    Double2DParam* _noiseSize;
    DoubleParam* _noiseZ;
    DoubleParam* _noiseZSlope;
#ifdef SENOISE_VORONOI
    ChoiceParam* _voronoiType;
    DoubleParam* _jitter;
    DoubleParam* _fbmScale;
#endif
    IntParam* _octaves;
    DoubleParam* _lacunarity;
    DoubleParam* _gain;
    PageParam* _pageTransform;
    GroupParam* _groupTransform;
    Double2DParam* _translate;
    DoubleParam* _rotate;
    Double2DParam* _scale;
    BooleanParam* _scaleUniform;
    DoubleParam* _skewX;
    DoubleParam* _skewY;
    ChoiceParam* _skewOrder;
    Double2DParam* _center;
    BooleanParam* _centerChanged;
    BooleanParam* _transformInteractOpen;
    BooleanParam* _transformInteractive;
    DoubleParam* _xRotate;
    DoubleParam* _yRotate;
    PageParam* _pageColor;
    GroupParam* _groupColor;
    bool _groupColorIsOpen;
    Double2DParam* _point0;
    RGBAParam* _color0;
    Double2DParam* _point1;
    RGBAParam* _color1;
    ChoiceParam* _type;
    BooleanParam* _rampInteractOpen;
    BooleanParam* _rampInteractive;
};

////////////////////////////////////////////////////////////////////////////////
/** @brief render for the filter */

////////////////////////////////////////////////////////////////////////////////
// basic plugin render function, just a skelington to instantiate templates from

/* set up and run a processor */
void
SeNoisePlugin::setupAndProcess(SeNoiseProcessorBase& processor,
                               const RenderArguments& args)
{
    const double time = args.time;

    // the Choice params that select what is rendered are checked where they are read below: a value out of range
    // fails rather than render another option; the Skew Order here, getInverseTransformCanonical() reads it
    OFX::IO::checkChoiceValue(*this, *_skewOrder, _skewOrder->getValueAtTime(time));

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
            OFX::IO::persistentErrorAndThrow(*this, "SeNoise: the source and output images have different bit depths or components.");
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

    // fetch noise parameter values
    int noiseType_i;
    _noiseType->getValueAtTime(time, noiseType_i);
    OFX::IO::checkChoiceValue(*this, *_noiseType, noiseType_i);
    NoiseTypeEnum noiseType = (NoiseTypeEnum)noiseType_i; // (in range: the enum depends on SENOISE_PERLIN)
    bool noiseColored;
    _noiseColored->getValueAtTime(time, noiseColored);
    OfxPointD noiseSize;
    _noiseSize->getValueAtTime(time, noiseSize.x, noiseSize.y);

    double noiseZ;
    _noiseZ->getValueAtTime(time, noiseZ);
    double noiseZSlope;
    _noiseZSlope->getValueAtTime(time, noiseZSlope);
#ifdef SENOISE_VORONOI
    VoronoiTypeEnum voronoiType = eVoronoiTypeCell;
    double jitter = 0.5;
    double fbmScale = 0.;
    if (noiseType == eNoiseTypeVoronoi) {
        // (used whenever the Noise Type is Voronoi, which may animate: checked here, not by its visibility)
        int voronoiType_i;
        _voronoiType->getValueAtTime(time, voronoiType_i);
        OFX::IO::checkChoiceValue(*this, *_voronoiType, voronoiType_i);
        voronoiType = ofxsChoiceToEnum(voronoiType_i, eVoronoiType5).value_or(eVoronoiTypeCell);
        _jitter->getValueAtTime(time, jitter);
        _fbmScale->getValueAtTime(time, fbmScale);
    }
#endif
    int octaves = 6;
    double lacunarity = 2.;
    double gain = 0.5;
    if ((noiseType == eNoiseTypeFBM) || noiseType == eNoiseTypeTurbulence
#ifdef SENOISE_VORONOI
        || noiseType == eNoiseTypeVoronoi
#endif
    ) {
        _octaves->getValueAtTime(time, octaves);
        _lacunarity->getValueAtTime(time, lacunarity);
        _gain->getValueAtTime(time, gain);
    }

    // TODO: transform parameters

    // Ramp parameters
    int type_i;
    _type->getValueAtTime(time, type_i);
    OFX::IO::checkChoiceValue(*this, *_type, type_i);
    const RampTypeEnum type = ofxsChoiceToEnum(type_i, eRampTypeNone).value_or(eRampTypeLinear);
    OfxPointD point0;
    _point0->getValueAtTime(time, point0.x, point0.y);
    OfxRGBAColourD color0;
    _color0->getValueAtTime(time, color0.r, color0.g, color0.b, color0.a);
    OfxPointD point1;
    _point1->getValueAtTime(time, point1.x, point1.y);
    OfxRGBAColourD color1;
    _color1->getValueAtTime(time, color1.r, color1.g, color1.b, color1.a);

    double mix;
    _mix->getValueAtTime(time, mix);

    bool processR, processG, processB, processA, replace;
    _processR->getValueAtTime(time, processR);
    _processG->getValueAtTime(time, processG);
    _processB->getValueAtTime(time, processB);
    _processA->getValueAtTime(time, processA);
    _replace->getValueAtTime(time, replace);

    double par = _dstClip->getPixelAspectRatio();
    // a render scale of 0 or less, NaN or infinite is invalid (it is divided by)
    const OfxPointD rs = OFX::IO::validRenderScale(args.renderScale);
    const double rsx = rs.x;
    const double rsy = rs.y;
    const bool version1 = (_noisePlane == NoisePlaneEnum::eNoisePlaneVersion1);
    // the pixel (x, y) to canonical coordinates; version 1 adds half a pixel here, on top of the processor's pixel
    // centre, so that it samples (x + 1, y + 1) (kept, so that old projects render as before)
    const double pixelOffset = version1 ? 0.5 : 0.;
    Matrix3x3 toCanonicalMat(par / rsx, 0., pixelOffset * par / rsx,
                             0., 1. / rsy, pixelOffset / rsy,
                             0., 0., 1);
    // the noise size param may be 0 (its range starts at 0), or a denormal, which would give an infinite scale (and
    // inf * 0 = NaN in the matrix product): a size below 1e-300 (or NaN, from the host) is replaced by kNoiseSizeMin,
    // any other positive size is used as is
    const double z = noiseZ + time * noiseZSlope;
    Matrix3x3 sizeMat(1. / validNoiseSize(noiseSize.x), 0., 0.,
                      0., 1. / validNoiseSize(noiseSize.y), 0.,
                      0., 0., z); // (noisePlane() ignores the last row, and takes z on its own)
    Matrix3x3 invtransform;
    getInverseTransformCanonical(time, &invtransform);

    double xRotate, yRotate;
    _xRotate->getValueAtTime(time, xRotate);
    _yRotate->getValueAtTime(time, yRotate);
    Matrix3x3 noiseTransform;
    if (version1) {
        // version 1: rotY * rotX, with rotX = Rx(-xRotate) and rotY = Pi Ry(-yRotate), where Pi permutes the axes
        // (x, y, z) -> (y, z, x): kept, so that old projects render as before
        const double radsX = xRotate * OFXS_PI / 180.;
        const double cX = std::cos(radsX);
        const double sX = std::sin(radsX);
        Matrix3x3 rotX(1, 0, 0,
                       0, cX, sX,
                       0, -sX, cX);
        const double radsY = yRotate * OFXS_PI / 180.;
        const double cY = std::cos(radsY);
        const double sY = std::sin(radsY);
        Matrix3x3 rotY(0, 1, 0,
                       sY, 0, cY,
                       cY, 0, -sY);
        noiseTransform = rotY * rotX * sizeMat * invtransform * toCanonicalMat;
    } else {
        // Rx(-xRotate) Ry(-yRotate) (x / size, y / size, z): NoiseOFX's plane, rotated about Y then about X
        // (SupportExt's noisePlane()), at the pixel (x, y)
        const OFX::Noise::NoisePlane plane = OFX::Noise::noisePlane(sizeMat * invtransform * toCanonicalMat, z, xRotate, yRotate);
        noiseTransform = plane.matrix();
    }

    processor.setValues(mix,
                        processR, processG, processB, processA, replace,
                        noiseType, noiseColored,
#ifdef SENOISE_VORONOI
                        voronoiType, jitter, fbmScale,
#endif
                        octaves, lacunarity, gain,
                        noiseTransform, /*pixelCentres=*/version1,
                        type, point0, color0, point1, color1);
    processor.process();
} // SeNoisePlugin::setupAndProcess

bool
SeNoisePlugin::getInverseTransformCanonical(double time,
                                            Matrix3x3* invtransform) const
{
    // NON-GENERIC
    OfxPointD center;

    _center->getValueAtTime(time, center.x, center.y);
    OfxPointD translate;
    _translate->getValueAtTime(time, translate.x, translate.y);
    OfxPointD scaleParam;
    _scale->getValueAtTime(time, scaleParam.x, scaleParam.y);
    bool scaleUniform;
    _scaleUniform->getValueAtTime(time, scaleUniform);
    double rotate;
    _rotate->getValueAtTime(time, rotate);
    double skewX, skewY;
    int skewOrder;
    _skewX->getValueAtTime(time, skewX);
    _skewY->getValueAtTime(time, skewY);
    _skewOrder->getValueAtTime(time, skewOrder);

    OfxPointD scale;
    ofxsTransformGetScale(scaleParam, scaleUniform, &scale);

    double rot = ofxsToRadians(rotate);
    *invtransform = ofxsMatInverseTransformCanonical(translate.x, translate.y, scale.x, scale.y, skewX, skewY, (bool)skewOrder, rot, center.x, center.y);

    return true;
}

// the overridden render function
void
SeNoisePlugin::render(const RenderArguments& args)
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
        OFX::IO::persistentErrorAndThrow(*this, std::string("SeNoise: unsupported components of the output image: ") + mapPixelComponentEnumToStr(_dstClip->getPixelComponents()));
    } // switch
      // std::cout << "render! OK\n";
}

template <int nComponents>
void
SeNoisePlugin::renderForComponents(const RenderArguments& args)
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
        OFX::IO::persistentErrorAndThrow(*this, std::string("SeNoise: unsupported bit depth of the output image: ") + mapBitDepthEnumToStr(dstBitDepth));
    }
}

template <class PIX, int nComponents, int maxValue>
void
SeNoisePlugin::renderForBitDepth(const RenderArguments& args)
{
    SeNoiseProcessor<PIX, nComponents, maxValue> fred(*this, args);
    setupAndProcess(fred, args);
}

bool
SeNoisePlugin::isIdentity(const IsIdentityArguments& args,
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

    {
        bool processR;
        bool processG;
        bool processB;
        bool processA;
        _processR->getValueAtTime(time, processR);
        _processG->getValueAtTime(time, processG);
        _processB->getValueAtTime(time, processB);
        _processA->getValueAtTime(time, processA);
        if (!processR && !processG && !processB && !processA) {
            identityClip = _srcClip;

            return true;
        }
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
} // SeNoisePlugin::isIdentity

// Whether Reset Center's new Translate, translate + M d - d, stays finite, where d is the move of the center and
// M = R(-rotate) Skew(skewX, skewY) Scale(scale). Each factor's infinity norm is bounded: R's by 2, the skew's by
// (1 + |skewX|) (1 + |skewY|), the scale's by its largest |scale|. The bound of |M d| is checked against a quarter of
// DBL_MAX by divisions, so that the check itself doesn't overflow (no behaviour depends on testing for inf or NaN), and
// so are |translate| and |d|: the sum is then at most 3/4 DBL_MAX. A scale near DBL_MAX, with a center that moves,
// fails it. Every comparison is written so that it holds only for an input within its bound, so that any other input
// (also one that is not a number, which nothing tests for) fails the check, and Translate is left as it is.
static bool
resetCenterTranslateFits(const OfxPointD& translate,
                         const OfxPointD& scale,
                         double skewX,
                         double skewY,
                         const OfxPointD& d)
{
    const double limit = DBL_MAX / 4.;
    // each coordinate on its own (the max of two values keeps only one of them)
    for (const double v : { translate.x, translate.y, d.x, d.y, scale.x, scale.y }) {
        if (!(std::fabs(v) <= limit)) {
            return false;
        }
    }
    const double dMax = (std::max)(std::fabs(d.x), std::fabs(d.y));
    double budget = limit / 2.; // (2: the rotation)
    const double factors[3] = { 1. + std::fabs(skewX), 1. + std::fabs(skewY), (std::max)(std::fabs(scale.x), std::fabs(scale.y)) };
    for (const double f : factors) {
        if (!(f <= budget)) {
            return false;
        }
        if (f > 1.) { // (a factor below 1 only makes |M d| smaller)
            budget /= f;
        }
    }

    return dMax <= budget;
}

void
SeNoisePlugin::resetCenter(double time)
{
    if (!_srcClip) {
        return;
    }
    OfxRectD rod = _srcClip->getRegionOfDefinition(time);
    if ((rod.x1 <= kOfxFlagInfiniteMin) || (kOfxFlagInfiniteMax <= rod.x2) || (rod.y1 <= kOfxFlagInfiniteMin) || (kOfxFlagInfiniteMax <= rod.y2)) {
        return;
    }
    if (Coords::rectIsEmpty(rod)) {
        // default to project window
        OfxPointD offset = getProjectOffset();
        OfxPointD size = getProjectSize();
        rod.x1 = offset.x;
        rod.x2 = offset.x + size.x;
        rod.y1 = offset.y;
        rod.y2 = offset.y + size.y;
    }
    double currentRotation = 0.;
    if (_rotate) {
        _rotate->getValueAtTime(time, currentRotation);
    }
    double rot = ofxsToRadians(currentRotation);
    double skewX = 0.;
    double skewY = 0.;
    int skewOrder = 0;
    if (_skewX) {
        _skewX->getValueAtTime(time, skewX);
    }
    if (_skewY) {
        _skewY->getValueAtTime(time, skewY);
    }
    if (_skewOrder) {
        _skewOrder->getValueAtTime(time, skewOrder);
    }

    OfxPointD scaleParam = { 1., 1. };
    if (_scale) {
        _scale->getValueAtTime(time, scaleParam.x, scaleParam.y);
    }
    bool scaleUniform = true;
    if (_scaleUniform) {
        _scaleUniform->getValueAtTime(time, scaleUniform);
    }

    OfxPointD scale = { 1., 1. };
    ofxsTransformGetScale(scaleParam, scaleUniform, &scale);

    OfxPointD translate = { 0., 0. };
    if (_translate) {
        _translate->getValueAtTime(time, translate.x, translate.y);
    }
    OfxPointD center = { 0., 0. };
    if (_center) {
        _center->getValueAtTime(time, center.x, center.y);
    }

    Matrix3x3 Rinv = (ofxsMatRotation(-rot) * ofxsMatSkewXY(skewX, skewY, skewOrder) * ofxsMatScale(scale.x, scale.y));
    OfxPointD newCenter;
    newCenter.x = (rod.x1 + rod.x2) / 2;
    newCenter.y = (rod.y1 + rod.y2) / 2;
    EditBlock eb(*this, "resetCenter");
    if (_center) {
        _center->setValue(newCenter.x, newCenter.y);
    }
    // the new Translate keeps the noise where it is, unless it would overflow (a scale near DBL_MAX): then
    // Translate is left as it is
    const OfxPointD move = { newCenter.x - center.x, newCenter.y - center.y };
    if (_translate && resetCenterTranslateFits(translate, scale, skewX, skewY, move)) {
        double dxrot = move.x;
        double dyrot = move.y;
        Point3D dRot;
        dRot.x = dxrot;
        dRot.y = dyrot;
        dRot.z = 1;
        dRot = Rinv * dRot;
        if (dRot.z != 0) {
            dRot.x /= dRot.z;
            dRot.y /= dRot.z;
        }
        double dx = dRot.x;
        double dy = dRot.y;
        OfxPointD newTranslate;
        newTranslate.x = translate.x + dx - dxrot;
        newTranslate.y = translate.y + dy - dyrot;
        _translate->setValue(newTranslate.x, newTranslate.y);
    }
    // Clear the flag in the edit block, after the center (whose change sets it), so that undo restores it (#351).
    // Only set if necessary
    if (_centerChanged->getValue()) {
        _centerChanged->setValue(false);
    }
} // SeNoisePlugin::resetCenter

void
SeNoisePlugin::changedParam(const InstanceChangedArgs& args,
                            const string& paramName)
{
    if (gHostIsNatron && (paramName == kPageTransform) && (args.reason == eChangeUserEdit)) {
        bool isOpen = _pageTransform->getIsEnable() && !_pageTransform->getIsSecret();
        // DBG(std::printf("kPageTransform=%d\n",(int)isOpen));
        _transformInteractOpen->setValue(isOpen);
    } else if (!gHostIsNatron && (paramName == kGroupTransform) && (args.reason == eChangeUserEdit)) {
        // we have to track the group state by ourselves:
        // as per the specs, getIsOpen() only returns the initial state
        _transformInteractOpen->setValue(!_transformInteractOpen->getValue());
    } else if (gHostIsNatron && (paramName == kPageColor) && (args.reason == eChangeUserEdit)) {
        bool isOpen = _pageColor->getIsEnable() && !_pageColor->getIsSecret();
        // DBG(std::printf("kPageColor=%d\n",(int)isOpen));
        _rampInteractOpen->setValue(isOpen);
    } else if (!gHostIsNatron && (paramName == kGroupColor) && (args.reason == eChangeUserEdit)) {
        // we have to track the group state by ourselves:
        // as per the specs, getIsOpen() only returns the initial state
        _rampInteractOpen->setValue(!_rampInteractOpen->getValue());
    } else if ((paramName == kParamNoiseType) && (args.reason == eChangeUserEdit)) {
        int noiseType_i;
        _noiseType->getValue(noiseType_i);
        if ( (noiseType_i < 0) || ( noiseType_i >= _noiseType->getNOptions() ) ) {
            noiseType_i = kParamNoiseTypeDefault; // (the default, for a value out of range)
        }
        NoiseTypeEnum noiseType = (NoiseTypeEnum)noiseType_i;
        bool isfbm = (noiseType == eNoiseTypeFBM) || (noiseType == eNoiseTypeTurbulence)
#ifdef SENOISE_VORONOI
            || (noiseType == eNoiseTypeVoronoi)
#endif
            ;
#ifdef SENOISE_VORONOI
        bool isvoronoi = (noiseType == eNoiseTypeVoronoi);
        _voronoiType->setIsSecretAndDisabled(!isvoronoi);
        _jitter->setIsSecretAndDisabled(!isvoronoi);
        _fbmScale->setIsSecretAndDisabled(!isvoronoi);
#endif
        _octaves->setIsSecretAndDisabled(!isfbm);
        _lacunarity->setIsSecretAndDisabled(!isfbm);
        _gain->setIsSecretAndDisabled(!isfbm);
    } else if ((paramName == kParamRampType) && (args.reason == eChangeUserEdit)) {
        int type_i;
        _type->getValue(type_i);
        bool noramp = (type_i == eRampTypeNone); // (a value out of range is not None)
        _color0->setIsSecretAndDisabled(noramp);
        _point0->setIsSecretAndDisabled(noramp);
        _point1->setIsSecretAndDisabled(noramp);
        _rampInteractOpen->setIsSecretAndDisabled(noramp);
        _rampInteractive->setIsSecretAndDisabled(noramp);
    } else if (paramName == kParamTransformResetCenter) {
        resetCenter(args.time);
    } else if ((paramName == kParamTransformCenter) && ((args.reason == eChangeUserEdit) || (args.reason == eChangePluginEdit))) {
        // Only set if necessary
        if (!_centerChanged->getValue()) {
            _centerChanged->setValue(true);
        }
    }
}

void
SeNoisePlugin::changedClip(const InstanceChangedArgs& args,
                           const std::string& clipName)
{
    if ((clipName == kOfxImageEffectSimpleSourceClipName) && _srcClip && _srcClip->isConnected() && !_centerChanged->getValue() && (args.reason == eChangeUserEdit)) {
        resetCenter(args.time);
    }
}

// Draws with the DrawSuite when the host provides it: both helpers take the
// draw mode of the interact being created (see ofxsOverlayDraw.h).
class SeNoiseOverlayDescriptorV2
    : public DefaultEffectOverlayDescriptorV2<SeNoiseOverlayDescriptorV2, OverlayInteractFromHelpers2<TransformInteractHelper, RampInteractHelper>> {
};

mDeclarePluginFactoryVersioned(SeNoisePluginFactory, { ofxsThreadSuiteCheck(); }, {});

template <unsigned int majorVersion>
void
SeNoisePluginFactory<majorVersion>::describe(ImageEffectDescriptor& desc)
{
    desc.setIsObsolete(majorVersion < kPluginVersionMajor);
    // std::cout << "describe!\n";
    //  basic labels
    desc.setLabel(kPluginName);
    desc.setPluginGrouping(kPluginGrouping);
    desc.setPluginDescription(kPluginDescription);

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
    ofxsSetOverlayInteractDescriptorV2(desc, new SeNoiseOverlayDescriptorV2);

#ifdef OFX_EXTENSIONS_NATRON
    desc.setChannelSelector(ePixelComponentNone); // we have our own channel selector
#endif
    // std::cout << "describe! OK\n";
}

template <unsigned int majorVersion>
void
SeNoisePluginFactory<majorVersion>::describeInContext(ImageEffectDescriptor& desc,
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
    srcClip->addSupportedComponent(ePixelComponentAlpha);
    srcClip->setTemporalClipAccess(false);
    srcClip->setSupportsTiles(kSupportsTiles);
    srcClip->setIsMask(false);
    srcClip->setOptional(true);

    // create the mandated output clip
    ClipDescriptor* dstClip = desc.defineClip(kOfxImageEffectOutputClipName);
    dstClip->addSupportedComponent(ePixelComponentRGBA);
    dstClip->addSupportedComponent(ePixelComponentRGB);
    dstClip->addSupportedComponent(ePixelComponentXY);
    dstClip->addSupportedComponent(ePixelComponentAlpha);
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
        BooleanParamDescriptor* param = desc.defineBooleanParam(kNatronOfxParamProcessR);
        param->setLabel(kNatronOfxParamProcessRLabel);
        param->setHint(kNatronOfxParamProcessRHint);
        param->setDefault(true);
        param->setLayoutHint(eLayoutHintNoNewLine, 1);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        BooleanParamDescriptor* param = desc.defineBooleanParam(kNatronOfxParamProcessG);
        param->setLabel(kNatronOfxParamProcessGLabel);
        param->setHint(kNatronOfxParamProcessGHint);
        param->setDefault(true);
        param->setLayoutHint(eLayoutHintNoNewLine, 1);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        BooleanParamDescriptor* param = desc.defineBooleanParam(kNatronOfxParamProcessB);
        param->setLabel(kNatronOfxParamProcessBLabel);
        param->setHint(kNatronOfxParamProcessBHint);
        param->setDefault(true);
        param->setLayoutHint(eLayoutHintNoNewLine, 1);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        BooleanParamDescriptor* param = desc.defineBooleanParam(kNatronOfxParamProcessA);
        param->setLabel(kNatronOfxParamProcessALabel);
        param->setHint(kNatronOfxParamProcessAHint);
        param->setDefault(true);
        param->setLayoutHint(eLayoutHintNoNewLine, 1);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        BooleanParamDescriptor* param = desc.defineBooleanParam(kParamReplace);
        param->setLabel(kParamReplaceLabel);
        param->setHint(kParamReplaceHint);
        param->setDefault(false);
        if (page) {
            page->addChild(*param);
        }
    }

    // describe plugin params
    {
        BooleanParamDescriptor* param = desc.defineBooleanParam(kParamNoiseColored);
        param->setLabel(kParamNoiseColoredLabel);
        param->setHint(kParamNoiseColoredHint);
        param->setDefault(false);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        Double2DParamDescriptor* param = desc.defineDouble2DParam(kParamNoiseSize);
        param->setLabel(kParamNoiseSizeLabel);
        param->setHint(kParamNoiseSizeHint);
        param->setRange(0., 0., DBL_MAX, DBL_MAX);
        param->setDisplayRange(1., 1., 1000., 1000.);
        param->setDoubleType(eDoubleTypeXY); // also declares the default canonical (Support): Nuke defaults XY params to normalised
        param->setDefault(kParamNoiseSizeDefault);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        DoubleParamDescriptor* param = desc.defineDoubleParam(kParamNoiseZ);
        param->setLabel(kParamNoiseZLabel);
        param->setHint(kParamNoiseZHint);
        param->setDisplayRange(0., 5.);
        param->setDefault(kParamNoiseZDefault);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        DoubleParamDescriptor* param = desc.defineDoubleParam(kParamNoiseZSlope);
        param->setLabel(kParamNoiseZSlopeLabel);
        param->setHint(kParamNoiseZSlopeHint);
        param->setDisplayRange(0., 1.);
        param->setDefault(kParamNoiseZSlopeDefault);
        param->setAnimates(false);
        desc.addClipPreferencesSlaveParam(*param);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        ChoiceParamDescriptor* param = desc.defineChoiceParam(kParamNoiseType);
        param->setLabel(kParamNoiseTypeLabel);
        param->setHint(kParamNoiseTypeHint);
        assert(param->getNOptions() == eNoiseTypeCellNoise);
        param->appendOption(kParamNoiseTypeCellNoise);
        assert(param->getNOptions() == eNoiseTypeNoise);
        param->appendOption(kParamNoiseTypeNoise);
#ifdef SENOISE_PERLIN
        assert(param->getNOptions() == eNoiseTypePerlin);
        param->appendOption(kParamNoiseTypePerlin);
#endif
        assert(param->getNOptions() == eNoiseTypeFBM);
        param->appendOption(kParamNoiseTypeFBM);
        assert(param->getNOptions() == eNoiseTypeTurbulence);
        param->appendOption(kParamNoiseTypeTurbulence);
#ifdef SENOISE_VORONOI
        assert(param->getNOptions() == eNoiseTypeVoronoi);
        param->appendOption(kParamNoiseTypeVoronoi);
#endif
        param->setDefault(kParamNoiseTypeDefault);
        if (page) {
            page->addChild(*param);
        }
    }
#ifdef SENOISE_VORONOI
    {
        ChoiceParamDescriptor* param = desc.defineChoiceParam(kParamVoronoiType);
        param->setLabel(kParamVoronoiTypeLabel);
        param->setHint(kParamVoronoiTypeHint);
        assert(param->getNOptions() == eVoronoiTypeCell);
        param->appendOption(kParamVoronoiTypeCell);
        assert(param->getNOptions() == eVoronoiType2);
        param->appendOption(kParamVoronoiType2);
        assert(param->getNOptions() == eVoronoiType3);
        param->appendOption(kParamVoronoiType3);
        assert(param->getNOptions() == eVoronoiType4);
        param->appendOption(kParamVoronoiType4);
        assert(param->getNOptions() == eVoronoiType5);
        param->appendOption(kParamVoronoiType5);
        param->setDefault(kParamVoronoiTypeDefault);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        DoubleParamDescriptor* param = desc.defineDoubleParam(kParamJitter);
        param->setLabel(kParamJitterLabel);
        param->setHint(kParamJitterHint);
        param->setRange(1.e-3, 1.);
        param->setDisplayRange(1.e-3, 1.);
        param->setDefault(kParamJitterDefault);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        DoubleParamDescriptor* param = desc.defineDoubleParam(kParamFBMScale);
        param->setLabel(kParamFBMScaleLabel);
        param->setHint(kParamFBMScaleHint);
        param->setRange(0., 1.);
        param->setDisplayRange(0., 1.);
        param->setDoubleType(eDoubleTypeScale);
        param->setDefault(kParamFBMScaleDefault);
        if (page) {
            page->addChild(*param);
        }
    }
#endif
    {
        IntParamDescriptor* param = desc.defineIntParam(kParamOctaves);
        param->setLabel(kParamOctavesLabel);
        param->setHint(kParamOctavesHint);
        param->setRange(1, 1000);
        param->setDisplayRange(1, 10);
        param->setDefault(kParamOctavesDefault);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        DoubleParamDescriptor* param = desc.defineDoubleParam(kParamLacunarity);
        param->setLabel(kParamLacunarityLabel);
        param->setHint(kParamLacunarityHint);
        param->setRange(1., DBL_MAX);
        param->setDisplayRange(1., 10.);
        param->setDoubleType(eDoubleTypeScale);
        param->setDefault(kParamLacunarityDefault);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        DoubleParamDescriptor* param = desc.defineDoubleParam(kParamGain);
        param->setLabel(kParamGainLabel);
        param->setHint(kParamGainHint);
        param->setRange(0., 1.);
        param->setDisplayRange(0.1, 1.);
        param->setDoubleType(eDoubleTypeScale);
        param->setDefault(kParamGainDefault);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        DoubleParamDescriptor* param = desc.defineDoubleParam(kParamGamma);
        param->setLabel(kParamGammaLabel);
        param->setHint(kParamGammaHint);
        param->setRange(0., 1.);
        param->setDisplayRange(0., 1.);
        param->setDefault(kParamGammaDefault);
        param->setEnabled(false); // TODO: gamma parameter
        param->setIsSecret(true); // TODO: gamma parameter
        if (page) {
            page->addChild(*param);
        }
    }
    {
        PageParamDescriptor* subpage = page;
        if (gHostIsNatron) {
            subpage = desc.definePageParam(kPageTransform);
            subpage->setLabel(kPageTransformLabel);
            subpage->setHint(kPageTransformHint);
        }
        GroupParamDescriptor* group = NULL;
        if (!gHostIsNatron) {
            // Natron makes separate tabs for each parameter page,
            // but we have to use a group for Nuke and possibly others
            group = desc.defineGroupParam(kGroupTransform);
            group->setLabel(kPageTransformLabel);
            group->setHint(kPageTransformHint);
            group->setOpen(false);
        }
        ofxsTransformDescribeParams(desc, subpage, group, /*isOpen=*/false, /*oldParams=*/false, /*hasAmount=*/true, /*noTranslate=*/false);
        {
            DoubleParamDescriptor* param = desc.defineDoubleParam(kParamXRotate);
            param->setLabel(kParamXRotateLabel);
            param->setHint(kParamXRotateHint);
            param->setDisplayRange(0., 90.);
            param->setDoubleType(eDoubleTypeAngle);
            param->setDefault(kParamXRotateDefault);
            if (group) {
                param->setParent(*group);
            }
            if (subpage) {
                subpage->addChild(*param);
            }
        }
        {
            DoubleParamDescriptor* param = desc.defineDoubleParam(kParamYRotate);
            param->setLabel(kParamYRotateLabel);
            param->setHint(kParamYRotateHint);
            param->setDisplayRange(0., 90.);
            param->setDoubleType(eDoubleTypeAngle);
            param->setDefault(kParamYRotateDefault);
            if (group) {
                param->setParent(*group);
            }
            if (subpage) {
                subpage->addChild(*param);
            }
        }

        if (subpage && group) {
            subpage->addChild(*group);
        }
    }
    {
        PageParamDescriptor* subpage = page;
        if (gHostIsNatron) {
            subpage = desc.definePageParam(kPageColor);
            subpage->setLabel(kPageColorLabel);
            subpage->setHint(kPageColorHint);
        }
        GroupParamDescriptor* group = NULL;
        if (!gHostIsNatron) {
            // Natron makes separate tabs for each parameter page,
            // but we have to use a group for Nuke and possibly others
            group = desc.defineGroupParam(kGroupColor);
            group->setLabel(kPageColorLabel);
            group->setHint(kPageColorHint);
            group->setOpen(false);
        }
        ofxsRampDescribeParams(desc, subpage, group, eRampTypeNone, /*isOpen=*/false, /*oldParams=*/false);
        if (subpage && group) {
            subpage->addChild(*group);
        }
    }

    ofxsMaskMixDescribeParams(desc, page);
    // std::cout << "describeInContext! OK\n";
} // SeNoisePluginFactory::describeInContext

template <unsigned int majorVersion>
ImageEffect*
SeNoisePluginFactory<majorVersion>::createInstance(OfxImageEffectHandle handle,
                                                   ContextEnum /*context*/)
{
    const unsigned int major = this->getMajorVersion();

    return new SeNoisePlugin(handle,
                             ofxsMaskClampFromMajor(major, kPluginVersionMajorMaskClamp),
                             (major < kPluginVersionMajorNoisePlane) ? NoisePlaneEnum::eNoisePlaneVersion1 : NoisePlaneEnum::eNoisePlaneNoiseOFX);
}

static SeNoisePluginFactory<kPluginVersionMajor> p(kPluginIdentifier, kPluginVersionMinor);
mRegisterPluginFactoryInstance(p)
static SeNoisePluginFactory<1> p1(kPluginIdentifier, kPluginVersionMinorV1);
mRegisterPluginFactoryInstance(p1)

    OFXS_NAMESPACE_ANONYMOUS_EXIT
