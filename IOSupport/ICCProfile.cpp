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
 * The ICC profile that WriteOIIO and WritePNG embed (#82). See ICCProfile.h.
 */

#include "ICCProfile.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <optional>
#include <stdexcept>
#include <type_traits>

#include "ofxsFileOpen.h"

#include "GenericOCIO.h"

#ifdef OFX_IO_ICC_GENERATOR
#include <lcms2.h>
#endif

using std::string;

// The texts of the params (macros: string literals that are concatenated)
#define kParamICCProfileModeHint                                                                                         \
    "Embed an ICC profile, which describes the colours of the file, in the RGB and RGBA files of the formats that can " \
    "hold one (WriteOIIO: PNG, JPEG, TIFF, JPEG XL, and WebP with OpenImageIO 3.0.11 or later; otherwise this is "     \
    "disabled). The profile describes the values from 0 to 1 (also in float files, whose values above 1 it clips).\n" \
    "None: no profile, the file is written as without this param.\n"                                                    \
    "From OCIO Colour Space: a profile generated from the File Colorspace of the OCIO config, converted to CIE XYZ "    \
    "through the interchange roles of the config (aces_interchange for a scene-referred colour space, "                 \
    "cie_xyz_d65_interchange for a display-referred one). Without them, OpenColorIO tries to recognize a known colour " \
    "space of the config (e.g. a linear Rec.709 one); if it can't, the scene_linear colour space of the config is "     \
    "assumed to have linear Rec.709 primaries and the D65 white, and the render ends with a warning that says so. The " \
    "profile has the primaries, white point and tone curves of the colour space, or 3D tables if it is not made of "   \
    "them (e.g. a look or a gamut mapping).\n"                                                                          \
    "From File: the ICC Profile file (an RGB profile)."
#define kParamICCProfileModeNoGenerator " This build can't generate profiles (OpenColorIO and LittleCMS are needed): it fails the render."
#define kParamICCProfileModeOptionNone "None", "No ICC profile.", "none"
#define kParamICCProfileModeOptionFromOCIO "From OCIO Colour Space", "A profile generated from the File Colorspace.", "ocio"
#define kParamICCProfileModeOptionFromFile "From File", "The profile of the ICC Profile file.", "file"
#define kParamICCProfileFileHint "The ICC profile file (.icc, .icm) embedded with \"From File\"."
#define kParamICCProfileSaveHint "Enter the name of a file to write the profile generated from the File Colorspace "  \
                                 "(\"From OCIO Colour Space\") to, e.g. to install it or to check it, whatever the " \
                                 "format of the output file. An existing file is replaced."

NAMESPACE_OFX_ENTER
NAMESPACE_OFX_IO_ENTER

namespace {
// The size, signature and data colour space fields of the header of an ICC profile (ICC.1:2022 7.2: big-endian
// profile size at bytes 0-3, data colour space at 16-19, 'acsp' at 36-39; the header is 128 bytes)
constexpr std::size_t kICCHeaderSize = 128;

std::size_t
bigEndian32(const unsigned char* p)
{
    return (static_cast<std::size_t>(p[0]) << 24) | (static_cast<std::size_t>(p[1]) << 16) | (static_cast<std::size_t>(p[2]) << 8) | static_cast<std::size_t>(p[3]);
}

// the header checks of isRGBICCProfile(), for size bytes in all
bool
checkICCHeader(const unsigned char* header,
               std::size_t size,
               string* why)
{
    if (bigEndian32(header) != size) {
        *why = "the size in its header is not the size of the file";

        return false;
    }
    if (string(header + 36, header + 40) != "acsp") {
        *why = "it is not an ICC profile (no 'acsp' signature)";

        return false;
    }
    if (string(header + 16, header + 20) != "RGB ") {
        *why = "it is not a profile of RGB data (data colour space '" + string(header + 16, header + 20) + "')";

        return false;
    }

    return true;
}

struct FileCloser {
    void operator()(std::FILE* f) const { std::fclose(f); }
};
using FilePtr = std::unique_ptr<std::FILE, FileCloser>;
} // namespace

bool
isRGBICCProfile(const ICCProfileBytes& data,
                string* why)
{
    if (data.size() < kICCHeaderSize) {
        *why = "it is too short to be an ICC profile";

        return false;
    }

    return checkICCHeader(data.data(), data.size(), why);
}

#ifdef OFX_IO_ICC_GENERATOR
namespace OCIO = OCIO_NAMESPACE;

namespace {
// the profiles generated (iccProfileGenerations()): trivially destructible
std::atomic<unsigned long> gGenerations { 0 };

// The built-in config in which the interchange colour spaces of the user's config are found: the first one, of
// OpenColorIO 2.2, rather than "ocio://default", which changes with the OpenColorIO version. Its colour spaces
// ACES2065-1 and CIE-XYZ-D65 are its aces_interchange and cie_xyz_d65_interchange roles.
const char* const kBuiltinConfig = "cg-config-v1.0.0_aces-v1.3_ocio-v2.1";

// Linear Rec.709 (sRGB primaries, D65 white) to CIE XYZ, rows (ITU-R BT.709-6, IEC 61966-2-1): the fallback for a
// config without interchange roles (see makeToXYZ()), as a 4x4 OpenColorIO matrix
const double kRec709ToXYZ[16] = {
    0.4123908, 0.3575843, 0.1804808, 0., //
    0.2126390, 0.7151687, 0.0721923, 0., //
    0.0193308, 0.1191948, 0.9505322, 0., //
    0., 0., 0., 1.,
};

// The size of the 3D tables of a CLUT profile: 17 nodes per axis (29478 bytes for each of A2B0 and B2A0, 59.7 KB in
// all). For a saturation of sRGB values (tests/icc.ocio), the round trip through B2A0 is off by at most 0.036 with 17
// nodes and 0.012 with 33 (215622 bytes per table) on test-icc-profile's grid (9 values per channel, the 7 inside the
// cube: 1/8 to 7/8), and 0.044 and 0.009 on a grid of 9 values from 0.1 to 0.9; A2B0 gives a Delta E of 0.005 with
// both.
constexpr unsigned kCLUTSize = 17;
// The tone curves of a matrix/TRC profile: 1024 points
constexpr unsigned kTRCSize = 1024;
// The largest colour difference (CIE76 Delta E, CIELAB at the white of the colour space) between the colour space and
// a matrix/TRC profile at the sample points for which a matrix/TRC profile is written; otherwise, the CLUT profile.
// For a colour space that is a matrix and per-channel curves, the difference is the error of 32-bit float
// computations (below 0.001).
constexpr double kMaxMatrixTRCDeltaE = 0.5;
// the largest black (relative to the white Y) of a matrix/TRC profile, whose curves start at 0
constexpr double kMaxBlack = 1e-4;

// generator settings in the cache keys of ICCProfileParams: change when the profile that the code writes changes
const char* const kGeneratorSettings = "v2 clut17 trc1024 icc2.4";

struct ContextDeleter {
    void operator()(cmsContext c) const { cmsDeleteContext(c); }
};
struct ProfileDeleter {
    void operator()(void* p) const { cmsCloseProfile(p); }
};
struct ToneCurveDeleter {
    void operator()(cmsToneCurve* c) const { cmsFreeToneCurve(c); }
};
struct PipelineDeleter {
    void operator()(cmsPipeline* p) const { cmsPipelineFree(p); }
};
struct StageDeleter {
    void operator()(cmsStage* s) const { cmsStageFree(s); }
};
struct MLUDeleter {
    void operator()(cmsMLU* m) const { cmsMLUfree(m); }
};
using ContextPtr = std::unique_ptr<std::remove_pointer<cmsContext>::type, ContextDeleter>;
using ProfilePtr = std::unique_ptr<void, ProfileDeleter>;
using ToneCurvePtr = std::unique_ptr<cmsToneCurve, ToneCurveDeleter>;
using PipelinePtr = std::unique_ptr<cmsPipeline, PipelineDeleter>;
using StagePtr = std::unique_ptr<cmsStage, StageDeleter>;
using MLUPtr = std::unique_ptr<cmsMLU, MLUDeleter>;

// the errors of an lcms2 context (cmsSetLogErrorHandlerTHR()): the context's user data is a string
void
lcmsErrorHandler(cmsContext context,
                 cmsUInt32Number /*code*/,
                 const char* text)
{
    string* error = static_cast<string*>(cmsGetContextUserData(context));
    if (error && error->empty() && text) {
        *error = text;
    }
}

[[noreturn]] void
lcmsFailure(const char* what,
            const string& error)
{
    throw std::runtime_error(string("Cannot generate the ICC profile: ") + what + (error.empty() ? string() : ": " + error));
}

using Vec3 = std::array<double, 3>;
using Mat3 = std::array<Vec3, 3>; // rows

// The colour space's encoding to CIE XYZ (D65 white, as the OCIO interchange spaces), and its inverse (null if
// OpenColorIO can't invert it)
struct ToXYZ {
    OCIO::ConstCPUProcessorRcPtr forward;
    OCIO::ConstCPUProcessorRcPtr inverse;
    string warning; // the conversion is the fallback (no interchange role)

    Vec3 apply(double r,
               double g,
               double b) const
    {
        float p[3] = { static_cast<float>(r), static_cast<float>(g), static_cast<float>(b) };
        forward->applyRGB(p);

        return Vec3 { p[0], p[1], p[2] };
    }
};

// The conversion of the colour space to CIE XYZ as a group of transforms that hold their data (no file, nothing of
// the config: Processor::createGroupTransform()), and the warning of the fallback
struct XYZGroup {
    OCIO::GroupTransformRcPtr group;
    string warning;
};

XYZGroup
makeXYZGroup(const OCIO::ConstConfigRcPtr& config,
             const OCIO::ConstContextRcPtr& context,
             const string& colorspace)
{
    const OCIO::ConstColorSpaceRcPtr cs = config->getColorSpace(colorspace.c_str());
    if (!cs) {
        throw std::runtime_error("Cannot generate the ICC profile: the OCIO config has no colour space \"" + colorspace + "\"");
    }
    if (cs->isData()) {
        throw std::runtime_error("Cannot generate the ICC profile: the colour space \"" + colorspace + "\" is data (not colours): set Embed ICC Profile to None");
    }
    // (an OCIO 1 config has only scene-referred colour spaces, and so do the natron and nuke-default configs that
    // Natron 2.6 ships, from OpenColorIO-Configs Natron-v2.6_r2: neither has display_colorspaces)
    const bool display = (cs->getReferenceSpaceType() == OCIO::REFERENCE_SPACE_DISPLAY);
    if (display && !config->hasRole(OCIO::ROLE_INTERCHANGE_DISPLAY)) {
        // (OpenColorIO's heuristics only find scene-referred colour spaces, and a scene-referred interchange space
        // would add the config's default view transform to the conversion)
        throw std::runtime_error(string("Cannot generate the ICC profile of the display-referred colour space \"") + colorspace + "\": the OCIO config has no " + OCIO::ROLE_INTERCHANGE_DISPLAY + " role");
    }
    // Through the interchange spaces (OCIO::GetProcessorFromConfigs()): to the built-in config's CIE-XYZ-D65 for a
    // display-referred colour space; for a scene-referred one, to ACES2065-1, then to CIE XYZ with the D65 white
    // (Bradford), which is OCIO's own conversion between them (the built-in configs' CIE-XYZ-D65, and
    // ACES-AP0_to_CIE-XYZ-D65_BFD). IdentifyInterchangeSpace() gives the roles of the config, or without them, the
    // colour space that OpenColorIO's heuristics recognize (a linear Rec.709, P3-D65 or Rec.2020, ACEScg or ACES2065-1
    // one, OpenColorIO 2.5.1 ConfigUtils.cpp:36-44); it throws if there is none.
    const OCIO::ConstConfigRcPtr builtin = OCIO::Config::CreateFromBuiltinConfig(kBuiltinConfig);
    const char* const target = display ? "CIE-XYZ-D65" : "ACES2065-1";
    const char* srcInterchange = nullptr;
    const char* builtinInterchange = nullptr;
    XYZGroup g;
    try {
        OCIO::Config::IdentifyInterchangeSpace(&srcInterchange, &builtinInterchange, config, colorspace.c_str(), builtin, target);
    } catch (const OCIO::Exception&) {
        if (config->hasRole(OCIO::ROLE_INTERCHANGE_SCENE)) {
            throw; // (a config with the role: not the fallback)
        }
        srcInterchange = nullptr;
    }
    if (srcInterchange) {
        g.group = OCIO::Config::GetProcessorFromConfigs(context, config, colorspace.c_str(), srcInterchange,
                                                        builtin->getCurrentContext(), builtin, target, builtinInterchange)
                      ->createGroupTransform();
        if (!display) {
            OCIO::BuiltinTransformRcPtr toXYZ = OCIO::BuiltinTransform::Create();
            toXYZ->setStyle("UTILITY - ACES-AP0_to_CIE-XYZ-D65_BFD");
            g.group->appendTransform(toXYZ);
        }

        return g;
    }
    // The fallback, for the configs without interchange roles whose colour spaces OpenColorIO doesn't recognize, such
    // as OCIO 1 configs made before the roles existed. The configs that Natron 2.6 ships don't take it: natron (an OCIO
    // profile 2 config) and nuke-default (still OCIO 1) of OpenColorIO-Configs Natron-v2.6_r2 both have the
    // aces_interchange role, on their ACES2065-1 colour space (NatronGitHub/Natron#2154). The scene_linear colour
    // space is assumed to be linear Rec.709 (sRGB primaries, D65 white), as it is in natron and nuke-default.
    assert(!display);
    if (!config->hasRole(OCIO::ROLE_SCENE_LINEAR)) {
        throw std::runtime_error(string("Cannot generate the ICC profile of the colour space \"") + colorspace + "\": the OCIO config has no " + OCIO::ROLE_INTERCHANGE_SCENE + " role, and no " + OCIO::ROLE_SCENE_LINEAR + " role");
    }
    g.group = config->getProcessor(context, colorspace.c_str(), OCIO::ROLE_SCENE_LINEAR)->createGroupTransform();
    OCIO::MatrixTransformRcPtr toXYZ = OCIO::MatrixTransform::Create();
    toXYZ->setMatrix(kRec709ToXYZ);
    g.group->appendTransform(toXYZ);
    g.warning = string("The ICC profile of \"") + colorspace + "\": the OCIO config has no interchange role: assuming its " + OCIO::ROLE_SCENE_LINEAR + " colour space has linear Rec.709 primaries (D65).";

    return g;
}

ToXYZ
makeToXYZ(const OCIO::ConstConfigRcPtr& config,
          const OCIO::ConstContextRcPtr& context,
          const string& colorspace)
{
    XYZGroup g = makeXYZGroup(config, context, colorspace);
    ToXYZ t;
    t.warning = g.warning;
    // A raw config (version 2: for the BuiltinTransform), without processor cache: its key is the text of the
    // transform, which doesn't hold the values of the Lut1D and Lut3D transforms of createGroupTransform() (OpenColorIO
    // 2.6.0 Config.cpp:5450-5456), so that two colour spaces with LUTs could get the same processor (#526).
    const OCIO::ConstConfigRcPtr raw = OCIO::Config::CreateRaw();
    raw->setProcessorCacheFlags(OCIO::PROCESSOR_CACHE_OFF);
    OCIOOptimizedProcessorLock lock; // (taken under ICCProfileCache's mutex: see its lock order)
    t.forward = raw->getProcessor(g.group, OCIO::TRANSFORM_DIR_FORWARD)->getOptimizedCPUProcessor(OCIO::OPTIMIZATION_LOSSLESS);
    try {
        t.inverse = raw->getProcessor(g.group, OCIO::TRANSFORM_DIR_INVERSE)->getOptimizedCPUProcessor(OCIO::OPTIMIZATION_LOSSLESS);
    } catch (const OCIO::Exception&) {
        // no inverse: a profile without B2A0
    }

    return t;
}

double
labF(double t)
{
    return (t > 216. / 24389.) ? std::cbrt(t) : (t * 24389. / 27. + 16.) / 116.;
}

// CIELAB of xyz at white
Vec3
toLab(const Vec3& xyz,
      const Vec3& white)
{
    const double fx = labF(xyz[0] / white[0]);
    const double fy = labF(xyz[1] / white[1]);
    const double fz = labF(xyz[2] / white[2]);

    return Vec3 { 116. * fy - 16., 500. * (fx - fy), 200. * (fy - fz) };
}

double
deltaE(const Vec3& a,
       const Vec3& b,
       const Vec3& white)
{
    const Vec3 la = toLab(a, white);
    const Vec3 lb = toLab(b, white);

    return std::sqrt((la[0] - lb[0]) * (la[0] - lb[0]) + (la[1] - lb[1]) * (la[1] - lb[1]) + (la[2] - lb[2]) * (la[2] - lb[2]));
}

// the inverse of m, if it is not singular
std::optional<Mat3>
invert(const Mat3& m)
{
    const double det = m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0])
        + m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
    if (!(std::fabs(det) > 1e-9)) {
        return std::nullopt;
    }
    Mat3 inv;
    inv[0][0] = (m[1][1] * m[2][2] - m[1][2] * m[2][1]) / det;
    inv[0][1] = (m[0][2] * m[2][1] - m[0][1] * m[2][2]) / det;
    inv[0][2] = (m[0][1] * m[1][2] - m[0][2] * m[1][1]) / det;
    inv[1][0] = (m[1][2] * m[2][0] - m[1][0] * m[2][2]) / det;
    inv[1][1] = (m[0][0] * m[2][2] - m[0][2] * m[2][0]) / det;
    inv[1][2] = (m[0][2] * m[1][0] - m[0][0] * m[1][2]) / det;
    inv[2][0] = (m[1][0] * m[2][1] - m[1][1] * m[2][0]) / det;
    inv[2][1] = (m[0][1] * m[2][0] - m[0][0] * m[2][1]) / det;
    inv[2][2] = (m[0][0] * m[1][1] - m[0][1] * m[1][0]) / det;

    return inv;
}

cmsCIExyY
toxyY(const Vec3& xyz)
{
    const double sum = xyz[0] + xyz[1] + xyz[2];
    cmsCIExyY c;
    c.x = xyz[0] / sum;
    c.y = xyz[1] / sum;
    c.Y = 1.;

    return c;
}

// The matrix and tone curves of a matrix/TRC profile of t: XYZ(rgb) = M (trc_r(r), trc_g(g), trc_b(b)), relative to
// the white, XYZ(1, 1, 1) of Y 1, the curves from 0 to 1 at kTRCSize points.
struct MatrixTRC {
    Vec3 columns[3]; // XYZ of the primaries (1, 0, 0), (0, 1, 0), (0, 0, 1)
    std::vector<cmsUInt16Number> curves[3];
};

// The matrix/TRC model of t, or nothing if the colour space is not one (its black is not 0, the matrix is singular,
// or the error at the sample points is above kMaxMatrixTRCDeltaE). The comparisons are written so that a value that
// is not a number fails them (the forward transform of values from 0 to 1 gives numbers in practice: this is not a
// NaN test that a behaviour depends on).
std::optional<MatrixTRC>
fitMatrixTRC(const ToXYZ& t,
             double whiteY,
             const Vec3& white)
{
    const double s = 1. / whiteY;
    MatrixTRC fit;
    const Vec3 black = t.apply(0., 0., 0.);
    for (int c = 0; c < 3; ++c) {
        if (!(std::fabs(black[c] * s) <= kMaxBlack)) {
            return std::nullopt;
        }
    }
    Mat3 m; // rows
    for (int i = 0; i < 3; ++i) {
        const Vec3 p = t.apply(i == 0, i == 1, i == 2);
        fit.columns[i] = Vec3 { p[0] * s, p[1] * s, p[2] * s };
        if (!(fit.columns[i][0] + fit.columns[i][1] + fit.columns[i][2] > 1e-6)) {
            return std::nullopt; // (no chromaticity)
        }
        for (int r = 0; r < 3; ++r) {
            m[r][i] = fit.columns[i][r];
        }
    }
    const std::optional<Mat3> inv = invert(m);
    if (!inv) {
        return std::nullopt;
    }
    // trc[i][k]: the channel i of M^-1 XYZ(x e_i), x = k / (kTRCSize - 1), unclamped
    std::vector<double> trc[3];
    for (int i = 0; i < 3; ++i) {
        trc[i].resize(kTRCSize);
        for (unsigned k = 0; k < kTRCSize; ++k) {
            const double x = static_cast<double>(k) / (kTRCSize - 1);
            const Vec3 p = t.apply(i == 0 ? x : 0., i == 1 ? x : 0., i == 2 ? x : 0.);
            trc[i][k] = ((*inv)[i][0] * p[0] + (*inv)[i][1] * p[1] + (*inv)[i][2] * p[2]) * s;
        }
    }
    // the sample points: 12 values per channel (every 93rd point of the curves: 1023 = 11 x 93), 1728 colours, on
    // which M (trc_r(r), trc_g(g), trc_b(b)) must match XYZ(r, g, b) (this also checks the curves: clamped values, or
    // values out of 0 to 1, don't match)
    const unsigned kStep = (kTRCSize - 1) / 11;
    for (unsigned ir = 0; ir < kTRCSize; ir += kStep) {
        for (unsigned ig = 0; ig < kTRCSize; ig += kStep) {
            for (unsigned ib = 0; ib < kTRCSize; ib += kStep) {
                double c[3] = { trc[0][ir], trc[1][ig], trc[2][ib] };
                for (double& v : c) {
                    v = (std::max)(0., (std::min)(1., v)); // what the profile's curves hold
                }
                Vec3 predicted;
                for (int r = 0; r < 3; ++r) {
                    predicted[r] = fit.columns[0][r] * c[0] + fit.columns[1][r] * c[1] + fit.columns[2][r] * c[2];
                }
                const double d = kTRCSize - 1;
                const Vec3 p = t.apply(ir / d, ig / d, ib / d);
                const Vec3 actual { p[0] * s, p[1] * s, p[2] * s };
                if (!(deltaE(predicted, actual, white) <= kMaxMatrixTRCDeltaE)) {
                    return std::nullopt;
                }
            }
        }
    }
    for (int i = 0; i < 3; ++i) {
        fit.curves[i].resize(kTRCSize);
        for (unsigned k = 0; k < kTRCSize; ++k) {
            const double v = (std::max)(0., (std::min)(1., trc[i][k]));
            fit.curves[i][k] = static_cast<cmsUInt16Number>(std::lround(v * 65535.));
        }
    }

    return fit;
}

// the cargo of the CLUT samplers
struct Sampler {
    const ToXYZ* t;
    double whiteY; // Y of XYZ(1, 1, 1)
    cmsCIEXYZ white; // XYZ(1, 1, 1) / whiteY: the media white, adapted to D50 in the PCS
};

// A2B0: the encoding (0 to 1) to the PCS (Lab D50, the v4 16-bit encoding)
cmsInt32Number
sampleA2B(const cmsUInt16Number in[],
          cmsUInt16Number out[],
          void* cargo)
{
    const Sampler& s = *static_cast<const Sampler*>(cargo);
    const Vec3 p = s.t->apply(in[0] / 65535., in[1] / 65535., in[2] / 65535.);
    const cmsCIEXYZ xyz = { p[0] / s.whiteY, p[1] / s.whiteY, p[2] / s.whiteY };
    cmsCIEXYZ d50;
    cmsAdaptToIlluminant(&d50, &s.white, cmsD50_XYZ(), &xyz); // (Bradford)
    cmsCIELab lab;
    cmsXYZ2Lab(cmsD50_XYZ(), &lab, &d50);
    cmsFloat2LabEncoded(out, &lab); // (clamped to the encoding's range)

    return TRUE;
}

// B2A0: the PCS to the encoding, clamped to 0 to 1
cmsInt32Number
sampleB2A(const cmsUInt16Number in[],
          cmsUInt16Number out[],
          void* cargo)
{
    const Sampler& s = *static_cast<const Sampler*>(cargo);
    cmsCIELab lab;
    cmsLabEncoded2Float(&lab, in);
    cmsCIEXYZ d50;
    cmsLab2XYZ(cmsD50_XYZ(), &d50, &lab);
    cmsCIEXYZ xyz;
    cmsAdaptToIlluminant(&xyz, cmsD50_XYZ(), &s.white, &d50);
    // The nodes of the Lab grid outside the real colours have negative X or Z: clamped to 0 before the inverse, whose
    // curves (e.g. a pow or a log) may not be defined there (no NaN to rely on, also with -Ofast). Those nodes are
    // out of the gamut, and their values are clamped below anyway.
    float p[3] = { static_cast<float>((std::max)(0., xyz.X) * s.whiteY), static_cast<float>((std::max)(0., xyz.Y) * s.whiteY),
                   static_cast<float>((std::max)(0., xyz.Z) * s.whiteY) };
    s.t->inverse->applyRGB(p);
    for (int c = 0; c < 3; ++c) {
        const float v = (std::max)(0.f, (std::min)(1.f, p[c]));
        out[c] = static_cast<cmsUInt16Number>(v * 65535.f + 0.5f);
    }

    return TRUE;
}

// identity curves on 3 channels
StagePtr
identityCurves(cmsContext ctx)
{
    ToneCurvePtr id(cmsBuildGamma(ctx, 1.));
    if (!id) {
        return StagePtr();
    }
    cmsToneCurve* curves[3] = { id.get(), id.get(), id.get() };

    return StagePtr(cmsStageAllocToneCurves(ctx, 3, curves));
}

// a pipeline: identity curves, a 3D table of kCLUTSize nodes sampled by sampler, identity curves (lutAtoBType "A CLUT B",
// lutBtoAType "B CLUT A")
PipelinePtr
clutPipeline(cmsContext ctx,
             cmsSAMPLER16 sampler,
             Sampler* cargo)
{
    PipelinePtr lut(cmsPipelineAlloc(ctx, 3, 3));
    StagePtr pre = identityCurves(ctx);
    StagePtr clut(cmsStageAllocCLut16bit(ctx, kCLUTSize, 3, 3, nullptr));
    StagePtr post = identityCurves(ctx);
    if (!lut || !pre || !clut || !post || !cmsStageSampleCLut16bit(clut.get(), sampler, cargo, 0)) {
        return PipelinePtr();
    }
    // (the pipeline owns each stage once it is inserted: cmsPipelineInsertStage() links it before it checks the
    // pipeline)
    if (!cmsPipelineInsertStage(lut.get(), cmsAT_END, pre.release()) || !cmsPipelineInsertStage(lut.get(), cmsAT_END, clut.release())
        || !cmsPipelineInsertStage(lut.get(), cmsAT_END, post.release())) {
        return PipelinePtr();
    }

    return lut;
}

// set the description tag (UTF-8 text)
bool
setDescription(cmsContext ctx,
               cmsHPROFILE profile,
               const string& text)
{
    MLUPtr mlu(cmsMLUalloc(ctx, 1));
#if LCMS_VERSION >= 2160
    const bool set = mlu && cmsMLUsetUTF8(mlu.get(), "en", "US", text.c_str());
#else
    // (cmsMLUsetUTF8() is lcms2 2.16 and later: non-ASCII characters become '?')
    string ascii(text);
    for (char& c : ascii) {
        if (static_cast<unsigned char>(c) >= 0x80) {
            c = '?';
        }
    }
    const bool set = mlu && cmsMLUsetASCII(mlu.get(), "en", "US", ascii.c_str());
#endif

    return set && cmsWriteTag(profile, cmsSigProfileDescriptionTag, mlu.get());
}
} // namespace

GeneratedICCProfile
generateICCProfile(const OCIO::ConstConfigRcPtr& config,
                   const OCIO::ConstContextRcPtr& context,
                   const string& colorspace)
{
    if (!config) {
        throw std::runtime_error("Cannot generate the ICC profile: no OCIO config");
    }
    ToXYZ t;
    try {
        t = makeToXYZ(config, context, colorspace);
    } catch (const OCIO::Exception& e) {
        throw std::runtime_error("Cannot generate the ICC profile of the colour space \"" + colorspace + "\": " + e.what());
    }
    const Vec3 w = t.apply(1., 1., 1.);
    const double whiteY = w[1];
    if (!(whiteY > 1e-6) || !(w[0] > 0.) || !(w[2] > 0.)) {
        throw std::runtime_error("Cannot generate the ICC profile of the colour space \"" + colorspace + "\": its white (1, 1, 1) is not a colour");
    }
    const Vec3 white { w[0] / whiteY, 1., w[2] / whiteY }; // the media white, Y = 1
    const cmsCIExyY whitexyY = toxyY(white);

    string error; // the first error of ctx (declared before it: it outlives it)
    ContextPtr ctx(cmsCreateContext(nullptr, &error));
    if (!ctx) {
        lcmsFailure("no lcms2 context", error);
    }
    cmsSetLogErrorHandlerTHR(ctx.get(), lcmsErrorHandler);

    GeneratedICCProfile result;
    result.warning = t.warning;
    const std::optional<MatrixTRC> fit = fitMatrixTRC(t, whiteY, white);
    ProfilePtr profile;
    if (fit) {
        result.kind = ICCProfileKind::eMatrixTRC;
        ToneCurvePtr curves[3];
        for (int i = 0; i < 3; ++i) {
            curves[i].reset(cmsBuildTabulatedToneCurve16(ctx.get(), kTRCSize, fit->curves[i].data()));
            if (!curves[i]) {
                lcmsFailure("tone curves", error);
            }
        }
        const cmsCIExyYTRIPLE primaries = { toxyY(fit->columns[0]), toxyY(fit->columns[1]), toxyY(fit->columns[2]) };
        cmsToneCurve* trc[3] = { curves[0].get(), curves[1].get(), curves[2].get() };
        // (the colorants are adapted to D50 with Bradford, which the chad tag holds: a version 4 tag (ICC.1:2001-12),
        // which version 2 readers ignore as unknown, and which lcms2 writes whatever the version, cmsvirt.c:150, and
        // reads)
        profile.reset(cmsCreateRGBProfileTHR(ctx.get(), &whitexyY, &primaries, trc));
        if (!profile) {
            lcmsFailure("matrix/TRC profile", error);
        }
        // ICC version 2.4, which every reader handles (e.g. Firefox ignores version 4 profiles by default), with the
        // media white of the colour space in wtpt, as in version 2 display profiles (the sRGB profile of IEC
        // 61966-2-1); lcms2 writes the version 2 tag types (desc, curv) for it
        cmsSetProfileVersion(profile.get(), 2.4);
        const cmsCIEXYZ mediaWhite = { white[0], white[1], white[2] };
        if (!cmsWriteTag(profile.get(), cmsSigMediaWhitePointTag, &mediaWhite)) {
            lcmsFailure("media white", error);
        }
    } else {
        result.kind = ICCProfileKind::eCLUT;
        // the header, media white and chad tags, as for a matrix/TRC profile, without colorants and curves (a
        // version 4 profile: its tables are lutAtoBType and lutBtoAType)
        profile.reset(cmsCreateRGBProfileTHR(ctx.get(), &whitexyY, nullptr, nullptr));
        if (!profile) {
            lcmsFailure("CLUT profile", error);
        }
        cmsSetPCS(profile.get(), cmsSigLabData);
        Sampler cargo { &t, whiteY, { white[0], white[1], white[2] } };
        PipelinePtr a2b = clutPipeline(ctx.get(), sampleA2B, &cargo);
        if (!a2b || !cmsWriteTag(profile.get(), cmsSigAToB0Tag, a2b.get())) {
            lcmsFailure("A2B0 table", error);
        }
        if (t.inverse) {
            PipelinePtr b2a = clutPipeline(ctx.get(), sampleB2A, &cargo);
            if (!b2a || !cmsWriteTag(profile.get(), cmsSigBToA0Tag, b2a.get())) {
                lcmsFailure("B2A0 table", error);
            }
        } else {
            // without B2A0, only an input profile: the files can be read with it, not written to
            cmsSetDeviceClass(profile.get(), cmsSigInputClass);
        }
    }
    const char* const configName = config->getName();
    if (!setDescription(ctx.get(), profile.get(), colorspace + ((configName && configName[0]) ? string(" (") + configName + ')' : string()))) {
        lcmsFailure("description", error);
    }
    // The profile ID (header bytes 84-99) is a version 4 field: in version 2 these bytes are reserved and must be zero
    // (ICC.1:2001-04), and lcms2 writes the ID whatever the version (cmsio0.c:945), so it is only computed for the
    // CLUT profile.
    if ((result.kind == ICCProfileKind::eCLUT) && !cmsMD5computeID(profile.get())) {
        lcmsFailure("profile ID", error);
    }
    cmsUInt32Number size = 0;
    if (!cmsSaveProfileToMem(profile.get(), nullptr, &size) || (size == 0)) {
        lcmsFailure("profile size", error);
    }
    result.bytes.resize(size);
    if (!cmsSaveProfileToMem(profile.get(), result.bytes.data(), &size) || (size != result.bytes.size())) {
        lcmsFailure("profile", error);
    }
    ++gGenerations;

    return result;
} // generateICCProfile

unsigned long
iccProfileGenerations()
{
    return gGenerations.load();
}
#endif // OFX_IO_ICC_GENERATOR

void
describeICCProfileParams(ImageEffectDescriptor& desc,
                         PageParamDescriptor* page)
{
    {
        ChoiceParamDescriptor* param = desc.defineChoiceParam(kParamICCProfileMode);
        param->setLabel(kParamICCProfileModeLabel);
#ifdef OFX_IO_ICC_GENERATOR
        param->setHint(kParamICCProfileModeHint);
#else
        param->setHint(kParamICCProfileModeHint kParamICCProfileModeNoGenerator);
#endif
        assert(param->getNOptions() == eICCProfileModeNone);
        param->appendOption(kParamICCProfileModeOptionNone);
        assert(param->getNOptions() == eICCProfileModeFromOCIO);
        param->appendOption(kParamICCProfileModeOptionFromOCIO);
        assert(param->getNOptions() == eICCProfileModeFromFile);
        param->appendOption(kParamICCProfileModeOptionFromFile);
        param->setDefault(eICCProfileModeNone);
        param->setAnimates(false);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        StringParamDescriptor* param = desc.defineStringParam(kParamICCProfileFile);
        param->setLabel(kParamICCProfileFileLabel);
        param->setHint(kParamICCProfileFileHint);
        param->setStringType(eStringTypeFilePath);
        param->setFilePathExists(true);
        param->setAnimates(false);
        param->setEnabled(false); // (enabled by "From File")
        if (page) {
            page->addChild(*param);
        }
    }
    {
        // a file param that writes the profile when it is set, as OCIOCDLTransform's Export (a push button can't
        // ask for a file name)
        StringParamDescriptor* param = desc.defineStringParam(kParamICCProfileSave);
        param->setLabel(kParamICCProfileSaveLabel);
        param->setHint(kParamICCProfileSaveHint);
        param->setStringType(eStringTypeFilePath);
        param->setFilePathExists(false); // (an output file)
        param->setEvaluateOnChange(false);
        param->setIsPersistent(false);
        param->setAnimates(false);
        param->setEnabled(false); // (enabled by "From OCIO Colour Space")
        if (page) {
            page->addChild(*param);
        }
    }
}

ICCProfileParams::ICCProfileParams(ImageEffect& effect,
                                   const GenericOCIO* ocio)
    : _effect(effect)
    , _ocio(ocio)
    , _mode(effect.fetchChoiceParam(kParamICCProfileMode))
    , _file(effect.fetchStringParam(kParamICCProfileFile))
    , _save(effect.fetchStringParam(kParamICCProfileSave))
{
    assert(_mode && _file && _save);
}

void
ICCProfileParams::refresh(bool formatCanEmbed)
{
    const int mode = _mode->getValue(); // (not animated)
    _mode->setEnabled(formatCanEmbed);
    _file->setEnabled(formatCanEmbed && (mode == eICCProfileModeFromFile));
    // (also for a format without profiles: the profile can be saved whatever the format)
    _save->setEnabled(mode == eICCProfileModeFromOCIO);
}

void
ICCProfileParams::changedParam(const InstanceChangedArgs& args,
                               const string& paramName,
                               bool formatCanEmbed)
{
    if (paramName == kParamICCProfileMode) {
        refresh(formatCanEmbed);
    } else if ((paramName == kParamICCProfileSave) && (args.reason == eChangeUserEdit)) {
        // (its own reset, setValue(""), is not a user edit)
        saveProfile(args.time);
    }
}

ICCProfileModeEnum
ICCProfileParams::getMode(double time) const
{
    const int mode = _mode->getValueAtTime(time);

    return ((mode >= eICCProfileModeNone) && (mode <= eICCProfileModeFromFile)) ? static_cast<ICCProfileModeEnum>(mode) : eICCProfileModeNone;
}

void
ICCProfileParams::beginSequence(double time,
                                bool formatCanEmbed,
                                bool rgb)
{
    _lastTime = time;
    _embedded = false;
    if (formatCanEmbed && rgb && (getMode(time) == eICCProfileModeFromOCIO)) {
        (void)generatedProfile(time);
    }
}

#ifdef OFX_IO_ICC_GENERATOR
string
ICCProfileParams::cacheKey(const OCIO::ConstConfigRcPtr& config,
                           const OCIO::ConstContextRcPtr& context,
                           const string& colorspace)
{
    // the config's cache ID with the context covers the config, its context variables and the files it uses
    // (OpenColorIO Config::getCacheID())
    return string(config->getCacheID(context)) + '\n' + colorspace + '\n' + kGeneratorSettings;
}
#endif

string
ICCProfileParams::warning()
{
#ifdef OFX_IO_ICC_GENERATOR
    const double time = _lastTime.load();
    if (!_ocio || !_embedded || (getMode(time) != eICCProfileModeFromOCIO)) {
        return string();
    }
    try {
        const OCIO::ConstConfigRcPtr config = _ocio->getConfig();
        if (!config) {
            return string();
        }
        const OCIO::ConstContextRcPtr context = _ocio->getLocalContext(config, time);
        string colorspace;
        _ocio->getOutputColorspaceAtTime(time, colorspace);
        const std::optional<ICCProfileEntry> entry = _cache.find(cacheKey(config, context, colorspace));

        return entry ? entry->warning : string();
    } catch (const std::exception&) {
        return string(); // (an error of the config: the frames reported it)
    }
#else
    return string();
#endif
}

ICCProfileEntry
ICCProfileParams::getGeneratedProfile(double time,
                                      string* error)
{
#ifdef OFX_IO_ICC_GENERATOR
    try {
        const OCIO::ConstConfigRcPtr config = _ocio ? _ocio->getConfig() : OCIO::ConstConfigRcPtr(); // (this render's copy, see GenericOCIO.h)
        if (!config) {
            *error = "Cannot generate the ICC profile: no OCIO config";

            return ICCProfileEntry();
        }
        const OCIO::ConstContextRcPtr context = _ocio->getLocalContext(config, time);
        string colorspace;
        _ocio->getOutputColorspaceAtTime(time, colorspace);
        return _cache.get(cacheKey(config, context, colorspace), [&]() {
            AutoSetAndRestoreThreadLocale locale;
            GeneratedICCProfile generated = generateICCProfile(config, context, colorspace);

            return ICCProfileEntry { std::make_shared<const ICCProfileBytes>(std::move(generated.bytes)), generated.warning };
        });
    } catch (const std::exception& e) {
        *error = e.what();
    }
#else
    (void)time;
    (void)_ocio;
    *error = "Cannot generate the ICC profile: this build of the plug-in has no ICC profile generator (it needs OpenColorIO and LittleCMS)";
#endif

    return ICCProfileEntry();
}

ICCProfilePtr
ICCProfileParams::readProfileFile(double time)
{
    // read at each use (a small file, which the user may have changed), not cached: the header first, which says the
    // size, then the rest
    string filename;
    _file->getValueAtTime(time, filename);
    if (filename.empty()) {
        persistentErrorAndThrow(_effect, "Embed ICC Profile is From File, but the ICC Profile file is not set");
    }
    FilePtr f(OFX::fopen_utf8(filename.c_str(), "rb"));
    if (!f) {
        persistentErrorAndThrow(_effect, "Cannot read the ICC profile file " + filename);
    }
    auto profile = std::make_shared<ICCProfileBytes>(kICCHeaderSize);
    if (std::fread(profile->data(), 1, kICCHeaderSize, f.get()) != kICCHeaderSize) {
        persistentErrorAndThrow(_effect, "The ICC profile file " + filename + " can't be embedded: it is too short to be an ICC profile");
    }
    const std::size_t size = bigEndian32(profile->data());
    if ((size < kICCHeaderSize) || (size > kMaxICCProfileSize)) {
        persistentErrorAndThrow(_effect, "The ICC profile file " + filename + " can't be embedded: the size in its header is not that of an ICC profile");
    }
    profile->resize(size);
    // (one more byte: the file must end there)
    unsigned char extra;
    if ((std::fread(profile->data() + kICCHeaderSize, 1, size - kICCHeaderSize, f.get()) != size - kICCHeaderSize)
        || (std::fread(&extra, 1, 1, f.get()) != 0)) {
        persistentErrorAndThrow(_effect, "The ICC profile file " + filename + " can't be embedded: the size in its header is not the size of the file");
    }
    string why;
    if (!checkICCHeader(profile->data(), size, &why)) {
        persistentErrorAndThrow(_effect, "The ICC profile file " + filename + " can't be embedded: " + why);
    }

    return profile;
}

ICCProfilePtr
ICCProfileParams::generatedProfile(double time)
{
    string error;
    ICCProfileEntry entry = getGeneratedProfile(time, &error);
    if (!entry.profile) {
        persistentErrorAndThrow(_effect, error);
    }

    return entry.profile;
}

ICCProfilePtr
ICCProfileParams::getProfile(double time)
{
    _lastTime = time;
    checkChoiceValue(_effect, *_mode, _mode->getValueAtTime(time)); // (rather than embed no profile, as getMode() gives)
    switch (getMode(time)) {
    case eICCProfileModeNone:
        return ICCProfilePtr();
    case eICCProfileModeFromOCIO: {
        ICCProfilePtr profile = generatedProfile(time);
        _embedded = true;

        return profile;
    }
    case eICCProfileModeFromFile:
        return readProfileFile(time);
    }

    return ICCProfilePtr();
} // ICCProfileParams::getProfile

void
ICCProfileParams::saveProfile(double time)
{
    string filename;
    _save->getValueAtTime(time, filename);
    _save->setValue(string()); // (always reset: the param is not a setting)
    if (filename.empty()) {
        return;
    }
    string error;
    const ICCProfileEntry entry = getGeneratedProfile(time, &error);
    if (!entry.profile) {
        _effect.sendMessage(Message::eMessageError, "", error);

        return;
    }
    FilePtr f(OFX::fopen_utf8(filename.c_str(), "wb"));
    const bool written = f && (std::fwrite(entry.profile->data(), 1, entry.profile->size(), f.get()) == entry.profile->size());
    const bool closed = f && (std::fclose(f.release()) == 0);
    if (!written || !closed) {
        _effect.sendMessage(Message::eMessageError, "", "Cannot write the ICC profile to " + filename);
    } else if (!entry.warning.empty()) {
        _effect.sendMessage(Message::eMessageWarning, "", entry.warning);
    }
}

NAMESPACE_OFX_IO_EXIT
NAMESPACE_OFX_EXIT
