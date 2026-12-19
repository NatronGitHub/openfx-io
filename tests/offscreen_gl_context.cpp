/*
 * offscreen_gl_context.cpp — the offscreen OpenGL context of offscreen_gl_context.h (CGL on macOS, EGL elsewhere).
 */
#include "offscreen_gl_context.h"

#if defined(__APPLE__)
#ifndef GL_SILENCE_DEPRECATION
#define GL_SILENCE_DEPRECATION
#endif
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#elif defined(IO_TESTS_EGL)
// (no X11 types in eglplatform.h: Xlib.h's macros, such as None and Status, could clash with a caller's names)
#ifndef EGL_NO_X11
#define EGL_NO_X11
#endif
#ifndef MESA_EGL_NO_X11_HEADERS
#define MESA_EGL_NO_X11_HEADERS
#endif
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GL/gl.h>
#endif

#include <cstdio>
#include <cstring>

#ifdef IO_TESTS_GL_CONTEXT

namespace {

// A string of EGL or OpenGL, or "?" if there is none (printf("%s") of NULL is undefined)
const char*
orUnknown(const void* s)
{
    return s ? static_cast<const char*>(s) : "?";
}

void
printGLVersion()
{
    std::printf("  OpenGL %s, %s\n", orUnknown(glGetString(GL_VERSION)), orUnknown(glGetString(GL_RENDERER)));
}

#if defined(__APPLE__)
CGLContextObj gGLContext = nullptr;
#else
#ifndef EGL_PLATFORM_SURFACELESS_MESA
#define EGL_PLATFORM_SURFACELESS_MESA 0x31DD // (EGL_MESA_platform_surfaceless, eglext.h)
#endif
EGLDisplay gEGLDisplay = EGL_NO_DISPLAY;
EGLSurface gEGLSurface = EGL_NO_SURFACE;
EGLContext gGLContext = EGL_NO_CONTEXT;
#endif

} // namespace

#if defined(__APPLE__)
bool
createOffscreenGLContext(int, int)
{
    CGLPixelFormatAttribute attribs[] = {
        kCGLPFAOpenGLProfile, (CGLPixelFormatAttribute)kCGLOGLPVersion_Legacy,
        kCGLPFARendererID, (CGLPixelFormatAttribute)kCGLRendererGenericFloatID,
        kCGLPFAColorSize, (CGLPixelFormatAttribute)24,
        kCGLPFAAlphaSize, (CGLPixelFormatAttribute)8,
        (CGLPixelFormatAttribute)0
    };
    CGLPixelFormatObj pix = nullptr;
    GLint npix = 0;
    if ((CGLChoosePixelFormat(attribs, &pix, &npix) != kCGLNoError) || !pix) {
        std::printf("  CGL: no pixel format for the generic float renderer\n");

        return false;
    }
    const CGLError err = CGLCreateContext(pix, nullptr, &gGLContext);
    CGLDestroyPixelFormat(pix);
    if ((err != kCGLNoError) || !gGLContext || (CGLSetCurrentContext(gGLContext) != kCGLNoError)) {
        std::printf("  CGL: no context (error %d)\n", (int)err);

        return false;
    }
    printGLVersion();

    return true;
}

void
setOffscreenGLContextCurrent(bool current)
{
    CGLSetCurrentContext(current ? gGLContext : nullptr);
}

void
destroyOffscreenGLContext()
{
    CGLSetCurrentContext(nullptr);
    if (gGLContext) CGLDestroyContext(gGLContext);
    gGLContext = nullptr;
}
#else // IO_TESTS_EGL
// The display: Mesa's surfaceless platform if libEGL has it, which needs no display server, else the default one
bool
createOffscreenGLContext(int w, int h)
{
    const char* clientExtensions = eglQueryString(EGL_NO_DISPLAY, EGL_EXTENSIONS); // (EGL_EXT_client_extensions)
    const auto getPlatformDisplay = reinterpret_cast<PFNEGLGETPLATFORMDISPLAYEXTPROC>(eglGetProcAddress("eglGetPlatformDisplayEXT"));
    if (getPlatformDisplay && clientExtensions && std::strstr(clientExtensions, "EGL_MESA_platform_surfaceless")) {
        gEGLDisplay = getPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, nullptr);
    }
    if (gEGLDisplay == EGL_NO_DISPLAY) gEGLDisplay = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    EGLint major = 0, minor = 0;
    if ((gEGLDisplay == EGL_NO_DISPLAY) || !eglInitialize(gEGLDisplay, &major, &minor)) {
        std::printf("  EGL: no display (error 0x%x)\n", (unsigned)eglGetError());
        gEGLDisplay = EGL_NO_DISPLAY;

        return false;
    }
    std::printf("  EGL %d.%d, %s\n", (int)major, (int)minor, orUnknown(eglQueryString(gEGLDisplay, EGL_VENDOR)));
    // desktop OpenGL (the compatibility profile, the default)
    const EGLint configAttribs[] = {
        EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT,
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
        EGL_NONE
    };
    EGLConfig config = nullptr;
    EGLint nConfigs = 0;
    const EGLint pbufferAttribs[] = { EGL_WIDTH, w, EGL_HEIGHT, h, EGL_NONE };
    if (!eglBindAPI(EGL_OPENGL_API) || !eglChooseConfig(gEGLDisplay, configAttribs, &config, 1, &nConfigs) || (nConfigs < 1)
        || ((gEGLSurface = eglCreatePbufferSurface(gEGLDisplay, config, pbufferAttribs)) == EGL_NO_SURFACE)
        || ((gGLContext = eglCreateContext(gEGLDisplay, config, EGL_NO_CONTEXT, nullptr)) == EGL_NO_CONTEXT)
        || !eglMakeCurrent(gEGLDisplay, gEGLSurface, gEGLSurface, gGLContext)) {
        std::printf("  EGL: no OpenGL context with a %dx%d RGBA pbuffer (%d configs, error 0x%x)\n", w, h, (int)nConfigs, (unsigned)eglGetError());

        return false;
    }
    printGLVersion();

    return true;
}

void
setOffscreenGLContextCurrent(bool current)
{
    if (gEGLDisplay == EGL_NO_DISPLAY) return;
    const EGLBoolean done = current ? eglMakeCurrent(gEGLDisplay, gEGLSurface, gEGLSurface, gGLContext)
                                    : eglMakeCurrent(gEGLDisplay, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    static bool failureShown = false;
    if (!done && !failureShown) {
        std::printf("  EGL: eglMakeCurrent(%s) failed (error 0x%x)\n", current ? "context" : "none", (unsigned)eglGetError());
        failureShown = true;
    }
}

void
destroyOffscreenGLContext()
{
    if (gEGLDisplay == EGL_NO_DISPLAY) return;
    eglMakeCurrent(gEGLDisplay, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    if (gGLContext != EGL_NO_CONTEXT) eglDestroyContext(gEGLDisplay, gGLContext);
    if (gEGLSurface != EGL_NO_SURFACE) eglDestroySurface(gEGLDisplay, gEGLSurface);
    eglTerminate(gEGLDisplay);
    gGLContext = EGL_NO_CONTEXT;
    gEGLSurface = EGL_NO_SURFACE;
    gEGLDisplay = EGL_NO_DISPLAY;
}
#endif

#endif // IO_TESTS_GL_CONTEXT
