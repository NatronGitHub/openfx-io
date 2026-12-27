/*
 * ocio_gl_render_test — the OpenGL render of the OCIO plug-ins (OCIOPluginBase::renderGPU(), GenericOCIO::applyGL() in
 * IOSupport/GenericOCIOOpenGL.cpp, and OCIO's shader builder in IOSupport/glsl.cpp), compared with their CPU render
 * (#753). ctest test-ocio-gl-render-glctx.
 *
 * The host of ofx_test_host.h gets an OpenGL render suite that loads the clips' images into float textures, in the
 * offscreen OpenGL context of offscreen_gl_context.h (a software renderer: CGL's generic float renderer on macOS,
 * Mesa's llvmpipe through EGL on Linux), and renders the output into a float texture, as Natron does: the Output
 * clip's texture is attached to the bound framebuffer object, with a viewport and an orthographic projection where
 * OpenGL coordinates are pixels. The instance gets its context data from kOfxActionOpenGLContextAttached
 * (kNatronOfxImageEffectPropOpenGLContextData), which caches the shader.
 *
 * Each case renders a premultiplied RGBA float image, with values below 0 and above 1, alpha from 0 to 1, and three
 * non-finite components, on the CPU and with OpenGL, and every component of every other pixel must agree, by the
 * Maintainer Guide's threshold for a GPU render against the CPU render (Code (plug-ins)): the same class (NaN, +inf,
 * -inf or finite), and within the case's tolerance, by default a relative 1e-5 with an absolute floor of 1e-6, looser
 * only where the case says why (rounding, not bit for bit). The cases:
 *   - OCIOFileTransform version 2 (the shader that keeps the source's alpha: OCIO sees an alpha of 1) and version 1
 *     (the shader that hands alpha to OCIO) with a 4x4 matrix (.ctf) that reads and writes alpha, so that the two
 *     versions' outputs differ (checked on the CPU renders) and each OpenGL render must match its own version's;
 *   - OCIOCDLTransform version 2 and version 1, then version 2 again after a change of the grade (the cached shader
 *     must be rebuilt), and version 2 with the image and the render window off the origin (the host's projection is
 *     the render window's, as in Natron, and the plug-in draws at the source's bounds);
 *   - OCIOFileTransform version 2 with a 1D LUT (.spi1d) and with a 3D LUT (.spi3d), which the shader reads from
 *     textures (OCIO's LUT textures, after the source's);
 *   - OCIONamedTransform (the shader that keeps the source's alpha), with the named transform "both" of
 *     tests/ocio_nt/ntA.ocio (a matrix), given as its OCIO config file;
 *   - the features of the reference host's nodes (#766), with $OCIO, tests/ocio_features.ocio: OCIODisplay (the
 *     shader that hands alpha to OCIO) with the gain, the saturation and the gamma, in the inverse direction, and with
 *     the Matte overlay channel view (an overlay after OCIO's function in the shader), then the RGB channel view (the
 *     same processor without the overlay: the cached shader must be rebuilt); OCIOCDLTransform and OCIOFileTransform
 *     (a 1D LUT) in the working space x2.
 *
 * Usage: ocio_gl_render_test <tests/ocio_nt/ntA.ocio>   ($OCIO: tests/ocio_features.ocio, and OFX14_GL=1, see
 * tests/CMakeLists.txt; macOS, and Linux with EGL)
 * Exit status: 0 = all checks passed.
 */
#include "ofx_test_host.h"

#include "offscreen_gl_context.h"
// the OpenGL functions, through SupportExt's loader, as the plug-ins call them
#include "glad.h"
#include "ofxsOGLUtilities.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <string>
#include <system_error>
#include <vector>

namespace {

const char* const kCDLIdentifier = "fr.inria.openfx.OCIOCDLTransform";
const char* const kDisplayIdentifier = "fr.inria.openfx.OCIODisplay";
const char* const kFileTransformIdentifier = "fr.inria.openfx.OCIOFileTransform";
const char* const kNamedTransformIdentifier = "fr.inria.openfx.OCIONamedTransform";

constexpr int kW = 16;
constexpr int kH = 8;
// what the output texture is cleared to: a pixel that the OpenGL render doesn't write differs from the CPU render's
constexpr float kUnwritten = -7.f;
// the bottom left corner of the images and of the render window of the current case (kW x kH pixels)
OfxPointI gOrigin = { 0, 0 };

// ------------------------------------------------------------------ the OpenGL render suite
// The output: a float texture, attached to the framebuffer object
GLuint gFramebuffer = 0;
GLuint gOutputTexture = 0;

// The sampling parameters of the input textures, which the plug-in sets for its draw and must give back: neither GL's
// defaults (NEAREST_MIPMAP_LINEAR, REPEAT) nor what applyGL() sets (NEAREST, CLAMP_TO_EDGE), so that the check of
// glFreeTextureFloat() fails if the plug-in leaves its own or resets the defaults
constexpr GLint kHostMinFilter = GL_LINEAR;
constexpr GLint kHostMagFilter = GL_LINEAR;
constexpr GLint kHostWrap = GL_MIRRORED_REPEAT;

// A texture that clipLoadTexture returned: its property set (the handle) and its texture, which it owns unless it is
// the output's
struct LoadedTexture {
    PropSet props { PropSet::eImage };
    GLuint texture = 0;
    bool owned = false;
};
std::map<OfxPropertySetHandle, std::unique_ptr<LoadedTexture>> gTextures; // (the textures not freed yet)
int gTexturesLoaded = 0;

// The image of the clip as a texture with the properties of its image (the clip's RGBA float image of
// setupClipImage(), with bottom-up rows): for the Output clip, the output texture, and the framebuffer bound ("the host
// must bind the resulting texture as the current color buffer", ofxGPURender.h, clipLoadTexture); for an input clip,
// a new texture with its pixels. Only float RGBA (format NULL: the host chooses).
OfxStatus
glLoadTextureFloat(OfxImageClipHandle clipHandle, OfxTime, const char* format, const OfxRectD*, OfxPropertySetHandle* textureHandle)
{
    Clip* c = reinterpret_cast<Clip*>(clipHandle);
    if (!c || !textureHandle) return kOfxStatErrBadHandle;
    if ((format && std::strcmp(format, kOfxBitDepthFloat)) || (c->pixelRowBytes != (size_t)kW * 4 * sizeof(float)) || (c->rows != kH)) {
        return kOfxStatErrUnsupported;
    }
    auto t = std::make_unique<LoadedTexture>();
    t->props = c->image;
    t->props.props.erase(kOfxImagePropData);
    if (c->name == kOfxImageEffectOutputClipName) {
        t->texture = gOutputTexture;
        glBindFramebuffer(GL_FRAMEBUFFER, gFramebuffer);
    } else {
        const std::vector<uint8_t> pixels = packedPixels(c);
        glGenTextures(1, &t->texture);
        t->owned = true;
        glBindTexture(GL_TEXTURE_2D, t->texture);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F_ARB, kW, kH, 0, GL_RGBA, GL_FLOAT, pixels.data());
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, kHostMinFilter);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, kHostMagFilter);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, kHostWrap);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, kHostWrap);
        glBindTexture(GL_TEXTURE_2D, 0);
    }
    OfxPropertySetHandle h = PH(&t->props);
    pSetInt(h, kOfxImageEffectPropOpenGLTextureIndex, 0, (int)t->texture);
    pSetInt(h, kOfxImageEffectPropOpenGLTextureTarget, 0, GL_TEXTURE_2D);
    *textureHandle = h;
    gTextures[h] = std::move(t);
    ++gTexturesLoaded;

    return kOfxStatOK;
}

OfxStatus
glFreeTextureFloat(OfxPropertySetHandle textureHandle)
{
    auto it = gTextures.find(textureHandle);
    if (it == gTextures.end()) return kOfxStatErrBadHandle;
    if (it->second->owned) {
        // (the host's sampling parameters, which the plug-in sets for its draw and must give back)
        GLint previous = 0;
        glActiveTexture(GL_TEXTURE0);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &previous);
        glBindTexture(GL_TEXTURE_2D, it->second->texture);
        GLint minFilter = 0, magFilter = 0, wrapS = 0, wrapT = 0;
        glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, &minFilter);
        glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, &magFilter);
        glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, &wrapS);
        glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, &wrapT);
        glBindTexture(GL_TEXTURE_2D, ((GLuint)previous == it->second->texture) ? 0 : (GLuint)previous);
        check((minFilter == kHostMinFilter) && (magFilter == kHostMagFilter) && (wrapS == kHostWrap) && (wrapT == kHostWrap),
              "the source texture keeps the host's filters and wraps (min 0x%x, mag 0x%x, wrap 0x%x 0x%x)", (unsigned)minFilter, (unsigned)magFilter,
              (unsigned)wrapS, (unsigned)wrapT);
        glDeleteTextures(1, &it->second->texture);
    }
    gTextures.erase(it);

    return kOfxStatOK;
}

// The framebuffer object and its float output texture, in the current context
bool
createOutputFramebuffer()
{
    glGenTextures(1, &gOutputTexture);
    glBindTexture(GL_TEXTURE_2D, gOutputTexture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F_ARB, kW, kH, 0, GL_RGBA, GL_FLOAT, nullptr);
    glBindTexture(GL_TEXTURE_2D, 0);
    glGenFramebuffers(1, &gFramebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, gFramebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, gOutputTexture, 0);
    const bool complete = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    glBindFramebuffer(GL_FRAMEBUFFER, 0);

    return complete && (glGetError() == GL_NO_ERROR);
}

// ------------------------------------------------------------------ renders
// The non-finite components of the source image, in three pixels of alpha 1 ((x + y) % 5 == 4): +inf in R at (4, 0),
// NaN in G at (9, 0), -inf in B at (3, 1). compare() leaves these pixels out and checks that the others, their
// neighbours included, keep the CPU render's class.
struct NonFiniteComponent {
    int x, y, component;
    float value;
};
constexpr NonFiniteComponent kNonFiniteComponents[] = {
    { 4, 0, 0, std::numeric_limits<float>::infinity() },
    { 9, 0, 1, std::numeric_limits<float>::quiet_NaN() },
    { 3, 1, 2, -std::numeric_limits<float>::infinity() },
};

// The source image: RGB on a grid from -0.25 to 1.5, premultiplied by an alpha from 0 to 1 (bottom-up rows), with the
// non-finite components of kNonFiniteComponents
std::vector<float>
sourcePixels()
{
    std::vector<float> v((size_t)4 * kW * kH);
    for (int y = 0; y < kH; ++y) {
        for (int x = 0; x < kW; ++x) {
            float* p = &v[4 * ((size_t)y * kW + x)];
            const float a = (float)((x + y) % 5) / 4.f;
            p[0] = (-0.25f + 1.75f * x / (kW - 1)) * a;
            p[1] = (-0.25f + 1.75f * y / (kH - 1)) * a;
            p[2] = (1.5f - 1.75f * ((x * 7 + y * 3) % 11) / 10.f) * a;
            p[3] = a;
        }
    }
    for (const NonFiniteComponent& c : kNonFiniteComponents) {
        v[4 * ((size_t)c.y * kW + c.x) + c.component] = c.value;
    }

    return v;
}

// The render action's arguments at time 1, with the render window of the current case's images
PropSet
renderArgs()
{
    PropSet a = makeRenderInArgs(1., kW, kH);
    const int win[4] = { gOrigin.x, gOrigin.y, gOrigin.x + kW, gOrigin.y + kH };
    pSetIntN(PH(&a), kOfxImageEffectPropRenderWindow, 4, win);

    return a;
}

// Puts the image of the clip (setupClipImage()) and its region of definition at gOrigin
void
moveClipImage(Clip* c)
{
    const int bounds[4] = { gOrigin.x, gOrigin.y, gOrigin.x + kW, gOrigin.y + kH };
    pSetIntN(PH(&c->image), kOfxImagePropBounds, 4, bounds);
    pSetIntN(PH(&c->image), kOfxImagePropRegionOfDefinition, 4, bounds);
    const double rod[4] = { (double)bounds[0], (double)bounds[1], (double)bounds[2], (double)bounds[3] };
    pSetDoubleN(PH(&c->props), kOfxImageEffectPropRegionOfDefinition, 4, rod);
}

// The render at time 1 of inst into its output on the CPU (the output clip's image)
bool
renderCPU(OfxPlugin* p, Effect& inst, Clip* dst, std::vector<float>* out)
{
    fillUnwritten(reinterpret_cast<float*>(dst->buffer.data()), (size_t)4 * kW * kH);
    gPersistentError.clear();
    PropSet a = renderArgs();
    const OfxStatus st = p->mainEntry(kOfxImageEffectActionRender, EH(inst), PH(&a), nullptr);
    check(ok(st), "CPU render returns OK (status %d, error \"%s\")", st, gPersistentError.c_str());
    if (!ok(st)) return false;
    const std::vector<uint8_t> px = packedPixels(dst);
    out->assign((size_t)4 * kW * kH, 0.f);
    std::memcpy(out->data(), px.data(), px.size());

    return true;
}

// The render at time 1 of inst with OpenGL (kOfxImageEffectPropOpenGLEnabled), with the context data of
// kOfxActionOpenGLContextAttached, read back from the output texture. The host's setup, as Natron's: the output's
// framebuffer bound, a viewport of the render window's size, and an orthographic projection of the render window.
bool
renderGL(OfxPlugin* p, Effect& inst, void* contextData, std::vector<float>* out)
{
    glBindFramebuffer(GL_FRAMEBUFFER, gFramebuffer);
    glViewport(0, 0, kW, kH);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(gOrigin.x, gOrigin.x + kW, gOrigin.y, gOrigin.y + kH, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glClearColor(kUnwritten, kUnwritten, kUnwritten, kUnwritten);
    glClear(GL_COLOR_BUFFER_BIT);
    // (an error of the host's own setup, not to be blamed on the plug-in, whose render checks glGetError())
    const GLenum setupErr = glGetError();
    check(setupErr == GL_NO_ERROR, "no OpenGL error in the host's setup (0x%x)", (unsigned)setupErr);
    if (setupErr != GL_NO_ERROR) return false;
    gPersistentError.clear();
    const int loadedBefore = gTexturesLoaded;
    PropSet a = renderArgs();
    pSetInt(PH(&a), kOfxImageEffectPropOpenGLEnabled, 0, 1);
    pSetPointer(PH(&a), kNatronOfxImageEffectPropOpenGLContextData, 0, contextData);
    const OfxStatus st = p->mainEntry(kOfxImageEffectActionRender, EH(inst), PH(&a), nullptr);
    check(ok(st), "OpenGL render returns OK (status %d, error \"%s\")", st, gPersistentError.c_str());
    check(gTexturesLoaded - loadedBefore == 2, "the OpenGL render loads the source and output textures (%d loaded)", gTexturesLoaded - loadedBefore);
    check(gTextures.empty(), "the OpenGL render frees every texture it loads (%d not freed)", (int)gTextures.size());
    // (a leak is reported once, by the render that leaked)
    for (auto& kv : gTextures) {
        if (kv.second->owned) glDeleteTextures(1, &kv.second->texture);
    }
    gTextures.clear();
    // (the plug-in may leave its program in use: the host's readback doesn't depend on it)
    glUseProgram(0);
    glBindFramebuffer(GL_FRAMEBUFFER, gFramebuffer);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    out->assign((size_t)4 * kW * kH, 0.f);
    glReadPixels(0, 0, kW, kH, GL_RGBA, GL_FLOAT, out->data());
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    const GLenum err = glGetError();
    check(err == GL_NO_ERROR, "no OpenGL error (0x%x)", (unsigned)err);

    return ok(st) && (err == GL_NO_ERROR);
}

// The class of a component, which the OpenGL and CPU renders must share
enum class ValueClass {
    finite,
    nan,
    positiveInfinity,
    negativeInfinity,
};

ValueClass
valueClass(float v)
{
    if (std::isnan(v)) return ValueClass::nan;
    if (std::isinf(v)) return (v > 0) ? ValueClass::positiveInfinity : ValueClass::negativeInfinity;

    return ValueClass::finite;
}

// The tolerance of a case: a finite component of the OpenGL render within max(rel * |cpu|, floor) of the CPU render's,
// by default the guide's (see the top of this file), looser only where the case says why
struct Tolerance {
    double rel = 1e-5;
    double floor = 1e-6;
};
const Tolerance kGpuTolerance;

// The pixels of the source's non-finite components (kNonFiniteComponents), which compare() leaves out: the two renders
// need not agree on them. On the OpenGL side, the shader is GLSL 1.20 (OCIO::GPU_LANGUAGE_GLSL_1_2, "#version 120"),
// where "it is not required that the precision of internal processing match the IEEE floating-point specification for
// floating-point operations" and "treatment of conditions such as divide by 0 may lead to an unspecified result" (The
// OpenGL Shading Language 1.20, 4.1.4 Floats): llvmpipe (Mesa 26.2) drops the zero terms of OCIO's matrices (an
// infinite red leaves green finite), where CGL and the CPU give NaN. On the CPU side, OCIO's fast pow
// (OPTIMIZATION_FAST_LOG_EXP_POW, see main()) gives a finite value for an infinity, and its CDL and LUTs give finite
// values for some NaN or infinite inputs, where the shaders give NaN, an infinity or another value (measured on both
// renderers).
bool
isNonFiniteSourcePixel(size_t pixel)
{
    for (const NonFiniteComponent& c : kNonFiniteComponents) {
        if (pixel == (size_t)c.y * kW + c.x) return true;
    }

    return false;
}

// Every component of the OpenGL render agrees with the CPU render's, by tolerance: both have the same class (NaN, +inf,
// -inf or finite: a NaN matches a NaN, an infinity the infinity of the same sign), and a finite component is within
// max(tolerance.rel * |cpu|, tolerance.floor) of the CPU's; and the CPU render is not the source, so that the
// comparison tests a transform. Prints the largest relative difference of the components past the floor (the
// smallest rel that the case would pass with), which sets the tolerances of main().
void
compare(const char* what, const std::vector<float>& cpu, const std::vector<float>& gl, const std::vector<float>& src, const Tolerance& tolerance)
{
    double maxRel = 0., maxChange = 0.;
    int worst = -1, bad = 0, classMismatches = 0, firstMismatch = -1, nonFinite = 0;
    for (size_t i = 0; i < cpu.size(); ++i) {
        if (isNonFiniteSourcePixel(i / 4)) {
            continue;
        }
        const ValueClass c = valueClass(cpu[i]);
        if (c != valueClass(gl[i])) {
            ++classMismatches;
            if (firstMismatch < 0) firstMismatch = (int)i;
            continue;
        }
        if (c != ValueClass::finite) {
            ++nonFinite;
            continue;
        }
        const double d = std::fabs((double)gl[i] - (double)cpu[i]);
        // (the relative difference that the component needs: 0 within the floor)
        const double needed = (d <= tolerance.floor) ? 0. : d / std::fabs((double)cpu[i]);
        if (!(needed <= tolerance.rel)) ++bad;
        if (needed > maxRel) {
            maxRel = needed;
            worst = (int)i;
        }
        maxChange = (std::max)(maxChange, std::fabs((double)cpu[i] - (double)src[i]));
    }
    check(maxChange > 0.01, "%s: the CPU render changes the source (by up to %g)", what, maxChange);
    if (firstMismatch >= 0) {
        const int px = firstMismatch / 4;
        check(false, "%s: the OpenGL and CPU renders have the same NaN/inf class in every component (%d differ; first at pixel (%d, %d) component %d: OpenGL %g, CPU %g)",
              what, classMismatches, px % kW, px / kW, firstMismatch % 4, gl[firstMismatch], cpu[firstMismatch]);
    } else {
        check(true, "%s: the OpenGL and CPU renders have the same NaN/inf class in every component outside the source's non-finite pixels (%d non-finite)",
              what, nonFinite);
    }
    if (worst >= 0) {
        const int px = worst / 4;
        check(bad == 0, "%s: OpenGL render within a relative %g (floor %g) of the CPU render (largest relative difference %.3g, at pixel (%d, %d) component %d: OpenGL %.9g, CPU %.9g; %d components off)",
              what, tolerance.rel, tolerance.floor, maxRel, px % kW, px / kW, worst % 4, gl[worst], cpu[worst], bad);
    } else {
        check(true, "%s: OpenGL render within the floor %g of the CPU render", what, tolerance.floor);
    }
}

void
setOverrideDoubles(Effect* ctx, const char* name, std::vector<double> v)
{
    auto it = ctx->params.find(name);
    if (it == ctx->params.end()) {
        check(false, "the plug-in has the param %s", name);

        return;
    }
    it->second.hasOv = true;
    it->second.ov.d = std::move(v);
}

void
setGrade(Effect& ctx, const double sop[9], double saturation)
{
    setOverrideDoubles(&ctx, "slope", { sop[0], sop[1], sop[2] });
    setOverrideDoubles(&ctx, "offset", { sop[3], sop[4], sop[5] });
    setOverrideDoubles(&ctx, "power", { sop[6], sop[7], sop[8] });
    setOverrideDoubles(&ctx, "saturation", { saturation });
}

const double kGrade[9] = { 1.25, 0.875, 1.5, 0.0625, -0.03125, 0.1, 1.1, 0.9, 1.2 };
const double kGradeSaturation = 0.7;
const double kGrade2[9] = { 0.8, 1.1, 0.95, -0.05, 0.02, 0.04, 0.9, 1.15, 1.05 };
const double kGrade2Saturation = 1.3;

// One case: an instance of p in the filter context, with the params of setParams, Enable GPU Render on and (Un)premult
// off (the OpenGL render does neither premult nor mix), its images and render window at origin, rendered on the CPU
// and with OpenGL; then, if change is set, the instance after change(p, ctx, inst), rendered again with the same
// context data. Returns the first CPU render (empty if it failed).
struct CaseOptions {
    std::function<void(OfxPlugin* p, Effect& ctx, Effect& inst)> change;
    OfxPointI origin { 0, 0 };
};
std::vector<float>
testCase(const char* what,
         OfxPlugin* p,
         const std::function<void(Effect& ctx)>& setParams,
         const Tolerance& tolerance,
         const CaseOptions& options = {})
{
    std::printf("==== %s (version %u) ====\n", what, p ? p->pluginVersionMajor : 0u);
    if (!p) {
        check(false, "%s: the plug-in exists", what);

        return {};
    }
    Effect describeEffect, ctx, inst;
    if (loadAndDescribe(p, describeEffect, ctx, kOfxImageEffectContextFilter) != 0) {
        check(false, "%s: load and describe", what);

        return {};
    }
    struct Unload {
        OfxPlugin* p;
        ~Unload() { p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr); }
    } unload { p };
    setParams(ctx);
    setOverrideInt(&ctx, "enableGPU", 1);
    setOverrideInt(&ctx, "premult", 0);
    setOverrideInt(&ctx, "premultSet", 1);
    inst.delegate = &ctx;
    setInstanceProps(inst, kW, kH, 1, kOfxImageEffectContextFilter);
    Clip* src = ctx.clips[kOfxImageEffectSimpleSourceClipName];
    Clip* dst = ctx.clips[kOfxImageEffectOutputClipName];
    if (!src || !dst) {
        check(false, "%s: the plug-in has Source and Output clips", what);

        return {};
    }
    src->connected = true;
    dst->connected = true;
    setupClipImage(src, kW, kH, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
    setupClipImage(dst, kW, kH, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
    gOrigin = options.origin;
    struct ResetOrigin {
        ~ResetOrigin() { gOrigin = { 0, 0 }; }
    } resetOrigin;
    moveClipImage(src);
    moveClipImage(dst);
    const std::vector<float> source = sourcePixels();
    std::vector<uint8_t> sourceBytes(source.size() * sizeof(float));
    std::memcpy(sourceBytes.data(), source.data(), sourceBytes.size());
    setPackedPixels(src, sourceBytes);
    if (!ok(p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr))) {
        check(false, "%s: createInstance", what);

        return {};
    }
    struct Destroy {
        OfxPlugin* p;
        Effect& inst;
        ~Destroy() { p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr); }
    } destroy { p, inst };
    const char* glSupported = nullptr;
    pGetString(PH(&inst.props), kOfxImageEffectPropOpenGLRenderSupported, 0, &glSupported);
    check(glSupported && !std::strcmp(glSupported, "true"), "%s: OpenGL render supported (\"%s\")", what, glSupported ? glSupported : "");

    // the context data, as Natron gives it: kOfxActionOpenGLContextAttached creates it, every render gets it, and
    // kOfxActionOpenGLContextDetached deletes it
    PropSet attachOut;
    pSetPointer(PH(&attachOut), kNatronOfxImageEffectPropOpenGLContextData, 0, nullptr);
    OfxStatus st = p->mainEntry(kOfxActionOpenGLContextAttached, EH(inst), nullptr, PH(&attachOut));
    void* contextData = nullptr;
    pGetPointer(PH(&attachOut), kNatronOfxImageEffectPropOpenGLContextData, 0, &contextData);
    check(ok(st) && contextData, "%s: kOfxActionOpenGLContextAttached returns OK and context data (status %d)", what, st);
    if (!ok(st) || !contextData) return {};
    struct Detach {
        OfxPlugin* p;
        Effect& inst;
        void* contextData;
        ~Detach()
        {
            PropSet in;
            pSetPointer(PH(&in), kNatronOfxImageEffectPropOpenGLContextData, 0, contextData);
            const OfxStatus st = p->mainEntry(kOfxActionOpenGLContextDetached, EH(inst), PH(&in), nullptr);
            check(ok(st), "kOfxActionOpenGLContextDetached returns OK (status %d)", st);
        }
    } detach { p, inst, contextData };

    std::vector<float> cpu, gl;
    if (!renderCPU(p, inst, dst, &cpu)) return {};
    std::vector<float> firstCPU = cpu;
    if (renderGL(p, inst, contextData, &gl)) {
        compare(what, cpu, gl, source, tolerance);
    }
    if (options.change) {
        options.change(p, ctx, inst);
        const std::string after = std::string(what) + ", changed";
        if (renderCPU(p, inst, dst, &cpu) && renderGL(p, inst, contextData, &gl)) {
            compare(after.c_str(), cpu, gl, source, tolerance);
        }
    }

    return firstCPU;
}

// A 1D LUT (OCIO's .spi1d): a curve from 0 to 1.2 on [0, 1], with too few entries for a texture lookup without
// interpolation to match
void
write1DLut(const std::string& filename)
{
    std::ofstream f(filename);
    const int n = 17;
    f << "Version 1\nFrom 0.0 1.0\nLength " << n << "\nComponents 1\n{\n";
    for (int i = 0; i < n; ++i) {
        const double x = (double)i / (n - 1);
        f << "  " << 1.2 * std::pow(x, 1.8) << "\n";
    }
    f << "}\n";
}

// A 3D LUT (OCIO's .spi3d) of size 5: the channels mixed and curved, so that the lookups of each channel depend on
// the others
void
write3DLut(const std::string& filename)
{
    std::ofstream f(filename);
    const int n = 5;
    f << "SPILUT 1.0\n3 3\n" << n << " " << n << " " << n << "\n";
    for (int r = 0; r < n; ++r) {
        for (int g = 0; g < n; ++g) {
            for (int b = 0; b < n; ++b) {
                const double R = (double)r / (n - 1), G = (double)g / (n - 1), B = (double)b / (n - 1);
                f << r << " " << g << " " << b << " " << std::sqrt(0.7 * R + 0.3 * B) << " " << G * G << " "
                  << 0.5 * (R * G + B) << "\n";
            }
        }
    }
}

// A 4x4 matrix (an Autodesk CTF file, which OCIO reads with its alpha row and column): R' = R + 0.5 A,
// G' = G - 0.25 A, A' = 0.25 R + 0.5 A. With version 2, OCIO sees an alpha of 1 and the output alpha is the source's;
// with version 1, OCIO gets the source's alpha and writes A'.
void
writeAlphaMatrix(const std::string& filename)
{
    std::ofstream f(filename);
    f << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
         "<ProcessList version=\"1.7\" id=\"alpha-matrix\">\n"
         "  <Matrix inBitDepth=\"32f\" outBitDepth=\"32f\">\n"
         "    <Array dim=\"4 4 4\">\n"
         "      1 0 0 0.5\n"
         "      0 1 0 -0.25\n"
         "      0 0 1 0\n"
         "      0.25 0 0 0.5\n"
         "    </Array>\n"
         "  </Matrix>\n"
         "</ProcessList>\n";
}

// The largest difference between the CPU renders of the two versions, in R and in alpha
void
checkVersionsDiffer(const std::vector<float>& v2, const std::vector<float>& v1)
{
    if (v2.empty() || v1.empty() || (v2.size() != v1.size())) {
        check(false, "the CPU renders of versions 2 and 1 of the alpha matrix case exist");

        return;
    }
    double r = 0., a = 0.;
    for (size_t i = 0; i < v2.size(); i += 4) {
        r = (std::max)(r, std::fabs((double)v2[i] - (double)v1[i]));
        a = (std::max)(a, std::fabs((double)v2[i + 3] - (double)v1[i + 3]));
    }
    check(r > 0.1 && a > 0.1, "alpha matrix: versions 2 and 1 differ on the CPU (R by up to %g, alpha by up to %g)", r, a);
}

} // namespace

int
main(int argc, char** argv)
{
    if (argc != 2) {
        std::printf("FAIL: usage: ocio_gl_render_test <tests/ocio_nt/ntA.ocio>\n");

        return 1;
    }
    const std::string namedTransformConfig = argv[1];
    if (!std::getenv("OCIO")) {
        std::printf("FAIL: $OCIO is not set (see tests/CMakeLists.txt)\n");

        return 1;
    }
#ifdef IO_TESTS_EGL
    // Mesa's software renderer, llvmpipe, even with a GPU (unless the environment chose; other EGL vendors ignore it),
    // set before initHost() starts any library thread that could read the environment
    setenv("LIBGL_ALWAYS_SOFTWARE", "1", 0);
#endif
    initHost();
    if (!gOpenGLRender) {
        std::printf("FAIL: OFX14_GL is not set: the host has no OpenGL render suite (see tests/CMakeLists.txt)\n");

        return 1;
    }
    gOpenGLSuite.clipLoadTexture = glLoadTextureFloat;
    gOpenGLSuite.clipFreeTexture = glFreeTextureFloat;
    if (!createOffscreenGLContext(kW, kH)) {
        std::printf("FAIL: no offscreen OpenGL context\n");

        return 1;
    }
    if (!OFX::ofxsLoadOpenGLOnce() || !OFX::getOpenGLSupportFramebuffer() || !OFX::getOpenGLSupportsTextureFloat()) {
        std::printf("FAIL: OpenGL functions not loaded, or no framebuffer objects or float textures\n");

        return 1;
    }
    if (!createOutputFramebuffer()) {
        std::printf("FAIL: no float framebuffer object\n");

        return 1;
    }

    // a new scratch directory in the temporary directory, for the LUT files
    std::error_code ec;
    std::filesystem::path dirPath = std::filesystem::temp_directory_path(ec);
    if (ec) {
        dirPath = ".";
    }
    dirPath /= "ocio_gl_render_test." + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    if (!std::filesystem::create_directory(dirPath, ec) || ec) {
        std::printf("FAIL: cannot create directory %s\n", dirPath.string().c_str());

        return 1;
    }
    const std::string lut1d = (dirPath / "curve.spi1d").generic_string();
    const std::string lut3d = (dirPath / "mix.spi3d").generic_string();
    const std::string matrix = (dirPath / "alpha.ctf").generic_string();
    write1DLut(lut1d);
    write3DLut(lut3d);
    writeAlphaMatrix(matrix);

    // The tolerances: the default (kGpuTolerance) where the measured differences are within it (the matrices and the
    // LUTs: none past the floor), looser for the powers, with the largest relative differences past the floor measured
    // with CGL's generic float renderer (macOS 27, arm64) and llvmpipe (Mesa 26.2, x86-64, Ubuntu 26.04's OpenColorIO
    // 2.5.1). Their precision: the CPU render's OCIO processor (OPTIMIZATION_DEFAULT, GenericOCIO::applyProcessor())
    // includes OPTIMIZATION_FAST_LOG_EXP_POW ("For CPU processor, in SSE mode, use a faster approximation for log, exp,
    // and pow.", OpenColorIO 2.5's OpenColorTypes.h), whose error is up to a few 1e-5 of the power's value: the worst
    // components have the same CPU and OpenGL values on both renderers, so the difference is the CPU side's. The CDL's
    // saturation and OCIODisplay's saturation then mix the three channels, up to about 2, so that this error also lands
    // on outputs near 0, as an absolute difference past the default floor of 1e-6. (A check: with
    // OCIO_OPTIMIZATION_FLAGS=0xbbc3fc3, OPTIMIZATION_VERY_GOOD without OPTIMIZATION_FAST_LOG_EXP_POW, every case is
    // within the default tolerance.)
    // CDL (the power, then the saturation): with a floor of 2e-6, up to a relative 4.2e-5 on both renderers (with the
    // default floor, 5.1e-4 near 0). The floor is just above the largest absolute difference on outputs below 0.02,
    // 1.3e-6 on CGL and 1.4e-6 on llvmpipe: the fast pow's error, about 1e-5 of the channels that the saturation mixes
    // (up to about 0.1 for an output near 0), is absolute there.
    const Tolerance kCDLTolerance { 5e-5, 2e-6 };
    const auto alphaMatrix = [&matrix](Effect& ctx) { setOverrideString(&ctx, "file", matrix); };
    const std::vector<float> matrixV2 = testCase("OCIOFileTransform, alpha matrix, alpha kept", findPlugin(kFileTransformIdentifier, 2),
                                                 alphaMatrix, kGpuTolerance);
    const std::vector<float> matrixV1 = testCase("OCIOFileTransform, alpha matrix, alpha processed", findPlugin(kFileTransformIdentifier, 1),
                                                 alphaMatrix, kGpuTolerance);
    checkVersionsDiffer(matrixV2, matrixV1);
    const auto grade = [](Effect& ctx) { setGrade(ctx, kGrade, kGradeSaturation); };
    CaseOptions changeGrade;
    changeGrade.change = [](OfxPlugin* p, Effect& ctx, Effect& inst) {
        setGrade(ctx, kGrade2, kGrade2Saturation);
        instanceChanged(p, inst, "slope");
    };
    testCase("OCIOCDLTransform, alpha kept", findPlugin(kCDLIdentifier, 2), grade, kCDLTolerance, changeGrade);
    testCase("OCIOCDLTransform, alpha processed", findPlugin(kCDLIdentifier, 1), grade, kCDLTolerance);
    CaseOptions offOrigin;
    offOrigin.origin = { -3, 5 };
    testCase("OCIOCDLTransform, alpha kept, bounds (-3, 5) (13, 13)", findPlugin(kCDLIdentifier, 2), grade, kCDLTolerance, offOrigin);
    testCase("OCIOFileTransform, 1D LUT", findPlugin(kFileTransformIdentifier, 2),
             [&lut1d](Effect& ctx) { setOverrideString(&ctx, "file", lut1d); }, kGpuTolerance);
    testCase("OCIOFileTransform, 3D LUT", findPlugin(kFileTransformIdentifier, 2),
             [&lut3d](Effect& ctx) { setOverrideString(&ctx, "file", lut3d); }, kGpuTolerance);
    testCase("OCIONamedTransform, a matrix, alpha kept", findPlugin(kNamedTransformIdentifier, 1),
             [&namedTransformConfig](Effect& ctx) {
                 setOverrideString(&ctx, "ocioConfigFile", namedTransformConfig);
                 setOverrideString(&ctx, "namedTransform", "both");
             },
             kGpuTolerance);

    // the features of #766: OCIODisplay's powers (the square root of the view, the gamma) round as the CDL's (see
    // above): up to a relative 5.8e-5 with the default floor, on both renderers; in the inverse direction (the square,
    // the inverse gamma and saturation), with a floor of 1e-5, up to 1.24e-4 on both (with the default floor, 4.8e-3
    // near 0). The floor is just above the largest absolute difference on outputs below 0.08, 8.8e-6 on CGL and 8.9e-6
    // on llvmpipe: the same absolute error, from the larger channels that the inverse saturation mixes.
    const Tolerance kDisplayTolerance { 6e-5, 1e-6 };
    const Tolerance kDisplayInverseTolerance { 1.3e-4, 1e-5 };
    const auto display = [](Effect& ctx) {
        setOverrideString(&ctx, "ocioInputSpace", "x1");
        setOverrideString(&ctx, "display", "monitor");
        setOverrideString(&ctx, "view", "Square root");
        setOverrideDoubles(&ctx, "gain", { 2. });
        setOverrideDoubles(&ctx, "saturation", { 0.5 });
        setOverrideDoubles(&ctx, "gamma", { 1.25 });
    };
    testCase("OCIODisplay, gain, saturation and gamma", findPlugin(kDisplayIdentifier, 2), display, kDisplayTolerance);
    testCase("OCIODisplay, inverse", findPlugin(kDisplayIdentifier, 2),
             [&display](Effect& ctx) {
                 display(ctx);
                 setOverrideInt(&ctx, "direction", 1);
             },
             kDisplayInverseTolerance);
    CaseOptions toRGB;
    toRGB.change = [](OfxPlugin* p, Effect& ctx, Effect& inst) {
        setOverrideInt(&ctx, "channelSelector", 0); // RGB
        instanceChanged(p, inst, "channelSelector");
    };
    testCase("OCIODisplay, Matte overlay, then RGB", findPlugin(kDisplayIdentifier, 2),
             [&display](Effect& ctx) {
                 display(ctx);
                 setOverrideInt(&ctx, "channelSelector", 6); // Matte overlay
             },
             kDisplayTolerance, toRGB);
    testCase("OCIOCDLTransform, working space x2", findPlugin(kCDLIdentifier, 2),
             [&grade](Effect& ctx) {
                 grade(ctx);
                 setOverrideString(&ctx, "ocioInputSpace", "x2");
             },
             kCDLTolerance);
    testCase("OCIOFileTransform, 1D LUT, working space x2", findPlugin(kFileTransformIdentifier, 2),
             [&lut1d](Effect& ctx) {
                 setOverrideString(&ctx, "file", lut1d);
                 setOverrideString(&ctx, "ocioInputSpace", "x2");
             },
             kGpuTolerance);

    std::filesystem::remove_all(dirPath, ec);
    glDeleteFramebuffers(1, &gFramebuffer);
    glDeleteTextures(1, &gOutputTexture);
    destroyOffscreenGLContext();

    std::printf("\n%s (%d failure%s)\n", gFailures ? "FAILED" : "ALL PASSED", gFailures, gFailures == 1 ? "" : "s");

    return gFailures ? 1 : 0;
}
