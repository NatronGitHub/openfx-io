/*
 * offscreen_gl_context.h — an offscreen OpenGL context for the test programs, with no display server and a software
 * renderer, so that the pixels don't depend on the GPU: on macOS, CGL's generic float renderer (OpenGL is deprecated
 * there, but it is still the API of the OFX OpenGL render and of the V1 overlays; as in openfx's
 * Support/tests/functional/DrawContextOpenGLTest.cpp); on Linux and the other ELF systems (IO_TESTS_EGL, defined by
 * tests/CMakeLists.txt when it links OpenGL::EGL, #575), EGL on Mesa's llvmpipe, with a pbuffer surface, on Mesa's
 * surfaceless platform. None on MS Windows (its CI runners have no OpenGL 2 driver).
 *
 * The context has the legacy (macOS) or compatibility (EGL) profile: the V1 overlays and the OCIO plug-ins' OpenGL
 * render use the fixed-function pipeline and GLSL 1.20.
 *
 * Users: ofx14_host_test (OFX14_GLCTX, the V1 overlay draws: #201, #575) and ocio_gl_render_test (the OCIO plug-ins'
 * OpenGL render: #753). The functions use no OpenGL type, so that a caller can include its own OpenGL headers (the
 * system's, or SupportExt's glad.h).
 */
#ifndef IO_TESTS_OFFSCREEN_GL_CONTEXT_H
#define IO_TESTS_OFFSCREEN_GL_CONTEXT_H

#if defined(__APPLE__) || defined(IO_TESTS_EGL)
#define IO_TESTS_GL_CONTEXT 1

// Creates the context and makes it current; false, after printing why, if it can't. With EGL, the context draws into
// a w x h RGBA8 pbuffer; on macOS, it has no default framebuffer: the caller binds a framebuffer object. With EGL, set
// LIBGL_ALWAYS_SOFTWARE=1 first, before any thread that could read the environment starts, to get llvmpipe even with a
// GPU. Prints the OpenGL version and renderer.
bool createOffscreenGLContext(int w, int h);

// Makes the context current, or none (a failure is printed once)
void setOffscreenGLContextCurrent(bool current);

// Makes no context current and destroys the context (and its pbuffer and display, with EGL)
void destroyOffscreenGLContext();
#endif

#endif // IO_TESTS_OFFSCREEN_GL_CONTEXT_H
