/*
   OFX I/O utility functions.
   Adds OpenColorIO functionality to any plugin.

   Copyright (C) 2013-2018 INRIA
   Author: Frederic Devernay <frederic.devernay@inria.fr>

   Redistribution and use in source and binary forms, with or without modification,
   are permitted provided that the following conditions are met:

   Redistributions of source code must retain the above copyright notice, this
   list of conditions and the following disclaimer.

   Redistributions in binary form must reproduce the above copyright notice, this
   list of conditions and the following disclaimer in the documentation and/or
   other materials provided with the distribution.

   Neither the name of the {organization} nor the names of its
   contributors may be used to endorse or promote products derived from
   this software without specific prior written permission.

   THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND
   ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
   WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
   DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE FOR
   ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
   (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
   LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON
   ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
   (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
   SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

   INRIA
   Domaine de Voluceau
   Rocquencourt - B.P. 105
   78153 Le Chesnay Cedex - France

 */

#ifndef IO_Utility_h
#define IO_Utility_h

#include <algorithm>
#include <cassert>
#include <climits> // INT_MIN, INT_MAX
#include <cmath>
#include <cstdint>
#include <cstdio> // std::snprintf (proxyScaleFromFloat())
#include <cstdlib> // std::strtod (proxyScaleFromFloat())
#include <filesystem> // canonicalPathUtf8()
#include <functional>
#include <locale>
#include <optional>
#include <sstream>
#include <string>
#include <utility> // std::move

#include <cfloat> // DBL_MAX
#include <sys/types.h>
#include <sys/stat.h> // stat, chmod (POSIX); _wstat64 (MS Windows), for fileStamp()

#include "ofxsParamHelpers.h" // ofxsChoiceToEnum(), for the Choice params
#include "ofxsImageEffect.h"
#include "ofxsMacros.h" // OFXS_LN2
#include "ofxsFileOpen.h" // utf8_to_utf16 (MS Windows)

// The frame params (first/last frame, ...) and the plug-ins' other params with no range of their own (RunScript,
// OIIOText) get their range and display range from the Support library (the spec's defaults, e.g. INT_MIN..INT_MAX):
// frames may be negative, and Resolve clamps a param without a range to 0..0. A stale openfx would silently lose them.
#ifndef OFXS_SUPPORT_HAS_SPEC_PARAM_DEFAULTS
#error "openfx Support must set the spec's default param ranges (OFXS_SUPPORT_HAS_SPEC_PARAM_DEFAULTS, openfx 96a53ac4)"
#endif

#define NAMESPACE_OFX_ENTER namespace OFX {
#define NAMESPACE_OFX_EXIT }

#define NAMESPACE_OFX_IO_ENTER namespace IO {
#define NAMESPACE_OFX_IO_EXIT }

NAMESPACE_OFX_ENTER
NAMESPACE_OFX_IO_ENTER

inline std::string
basename(std::string const& pathname)
{
#if defined(_WIN32) || defined(__WIN32__) || defined(WIN32) || defined(WIN64)
    std::size_t found = pathname.find_last_of("/\\");
#else
    std::size_t found = pathname.find_last_of("/");
#endif

    return pathname.substr(found + 1);
}

inline std::string
dirname(std::string const& pathname)
{
#if defined(_WIN32) || defined(__WIN32__) || defined(WIN32) || defined(WIN64)
    std::size_t found = pathname.find_last_of("/\\");
#else
    std::size_t found = pathname.find_last_of("/");
#endif

    return pathname.substr(0, found);
}

inline std::string
extension(const std::string& filename)
{
    std::string::const_reverse_iterator pivot = std::find(filename.rbegin(), filename.rend(), '.');
    if (pivot == filename.rend()) {
        return "";
    }
    std::string ext;
    std::locale loc;
    for (std::string::const_iterator it = pivot.base(); it != filename.end(); ++it) {
        ext.append(1, std::tolower(*it, loc));
    }

    return ext;
}

/// numvals should be 256 for byte, 65536 for 16-bits, etc.
template <int numvals>
float
intToFloat(int value)
{
    return value / (float)(numvals - 1);
}

template <int numvals>
int
floatToInt(float value)
{
    // A NaN pixel value (image data may contain NaNs) fails every comparison and gives 0, without a NaN test (as
    // clampToInt() below: with -ffast-math, the compiler may assume that there is no NaN). Only a value in (0, 1)
    // reaches the conversion to int.
    if ((value > 0.f) && (value < 1.f)) {
        return (int)(value * (numvals - 1) + 0.5);
    }

    return (value >= 1.f) ? (numvals - 1) : 0; // value <= 0, or NaN
}

// v converted to int (rounded toward zero, as (int)v) after clamping it to [lo, hi], for a value that comes from the
// host or from a file: out of the range of int, the conversion is undefined behaviour (#184). Values in [lo, hi] are
// unchanged. A NaN fails both comparisons and gives lo; this is not a NaN test (as Coords::pixelToIntClamped(): with
// -ffinite-math-only, the compiler may assume that there is no NaN).
inline int
clampToInt(double v,
           int lo = INT_MIN,
           int hi = INT_MAX)
{
    assert(lo <= hi);
    if (v >= (double)hi) {
        return hi;
    }
    if (v > (double)lo) {
        return (int)v; // lo < v < hi
    }

    return lo; // v <= lo, or NaN
}

/**
 * @brief Upscales the bounds assuming this rectangle is the Nth level of mipmap
 **/
inline OfxRectI
upscalePowerOfTwo(const OfxRectI& r,
                  unsigned int thisLevel)
{
    if (thisLevel == 0) {
        return r;
    }
    // multiply rather than shift: left-shifting a negative value (e.g. an EXR data window with a negative
    // origin) is undefined behaviour before C++20. In 64 bits, clamped to the int range, i.e. to kOfxFlagInfiniteMin
    // and kOfxFlagInfiniteMax (ofxCore.h): the product overflowed an int for bounds near its limits (#371), and an
    // infinite bound stays infinite. Any int times 2^32 fits in 64 bits, and a level beyond 32 gives the same result.
    const long long scale = 1LL << (std::min)(thisLevel, 32u);
    const auto up = [scale](int v) {
        return (int)(std::max)((long long)kOfxFlagInfiniteMin, (std::min)((long long)kOfxFlagInfiniteMax, v * scale));
    };
    OfxRectI ret;
    ret.x1 = up(r.x1);
    ret.x2 = up(r.x2);
    ret.y1 = up(r.y1);
    ret.y2 = up(r.y2);

    return ret;
}

inline bool
isRectNull(const OfxRectI& r)
{
    return (r.x2 <= r.x1) || (r.y2 <= r.y1);
}

inline bool
intersect(const OfxRectI& r1,
          const OfxRectI& r2,
          OfxRectI* intersection)
{
    if (isRectNull(r1) || isRectNull(r2)) {
        return false;
    }

    if ((r1.x1 > r2.x2) || (r2.x1 > r1.x2) || (r1.y1 > r2.y2) || (r2.y1 > r1.y2)) {
        return false;
    }

    intersection->x1 = (std::max)(r1.x1, r2.x1);
    intersection->x2 = (std::min)(r1.x2, r2.x2);
    intersection->y1 = (std::max)(r1.y1, r2.y1);
    intersection->y2 = (std::min)(r1.y2, r2.y2);

    return true;
}

/**
 * @brief The part of renderWindow that is in bounds. Returns false if it is empty (*window is then (0,0,0,0)).
 * Unlike intersect() and Coords::rectIntersection(), which also return true for rectangles that only touch (with an
 * empty intersection), the intersection is strict.
 **/
inline bool
intersectWindow(const OfxRectI& renderWindow,
                const OfxRectI& bounds,
                OfxRectI* window)
{
    window->x1 = (std::max)(renderWindow.x1, bounds.x1);
    window->y1 = (std::max)(renderWindow.y1, bounds.y1);
    window->x2 = (std::min)(renderWindow.x2, bounds.x2);
    window->y2 = (std::min)(renderWindow.y2, bounds.y2);
    if ((window->x1 >= window->x2) || (window->y1 >= window->y2)) {
        window->x1 = window->y1 = window->x2 = window->y2 = 0;

        return false;
    }

    return true;
}

/**
 * @brief true if the render window is in the image bounds: x1 is in [bounds.x1, bounds.x2) and x2 in
 * (bounds.x1, bounds.x2], and likewise in y, and it is not reversed (x1 <= x2 and y1 <= y2). The render actions check
 * it before they write the render window into an image with these bounds (#534: OCIOPluginBase, GenericOCIO,
 * GenericReader and OIIOText), and the code after it assumes x1 <= x2 and y1 <= y2 (#545). An empty window (x1 == x2
 * or y1 == y2) whose ends are in the bounds is accepted.
 * The OFX spec doesn't say what a reversed window means. kOfxImageEffectPropRenderWindow is only "The region to be
 * rendered. [...] The order of the values is x1, y1, x2, y2. This will be in PixelCoordinates"
 * (ofxImageEffect.h:1925-1933), and OfxRectI says "Regions are x1 <= x < x2" (ofxCore.h:988-990), which makes it an
 * empty set. It is rejected rather than rendered as empty: it can only come from a host bug (swapped coordinates, a
 * wrong Y flip), which the render's error message then shows, as for a window out of the image (#534).
 **/
inline bool
renderWindowInBounds(const OfxRectI& renderWindow,
                     const OfxRectI& bounds)
{
    return (bounds.x1 <= renderWindow.x1) && (renderWindow.x1 < bounds.x2) && (bounds.y1 <= renderWindow.y1) && (renderWindow.y1 < bounds.y2)
        && (bounds.x1 < renderWindow.x2) && (renderWindow.x2 <= bounds.x2) && (bounds.y1 < renderWindow.y2) && (renderWindow.y2 <= bounds.y2)
        && (renderWindow.x1 <= renderWindow.x2) && (renderWindow.y1 <= renderWindow.y2);
}

/**
 * @brief The pixel aspect ratio par if it is valid, else 1. A PAR of 0 or less (or NaN) is invalid: the host and the
 * plug-ins divide by it.
 **/
inline double
validPixelAspectRatio(double par)
{
    return (par > 0.) ? par : 1.;
}

inline unsigned int
getLevelFromScale(double s)
{
    // a scale of 1 or more is level 0; a scale of 0 or less is invalid (std::log() would give -inf or NaN, which can
    // not be converted to int): use the full resolution
    if (!((s > 0.) && (s < 1.))) {
        return 0; // also a NaN scale, which fails both comparisons (#184)
    }
    int retval = -(int)std::floor(std::log(s) / OFXS_LN2 + 0.5);
    assert(retval >= 0);

    return retval;
}

/**
 * @brief The render scale, with each component that is not in (0, DBL_MAX] (invalid: it is divided by) replaced by 1.
 * A NaN fails both comparisons and gives 1 too, without a NaN test.
 **/
inline OfxPointD
validRenderScale(const OfxPointD& rs)
{
    OfxPointD ret;
    ret.x = ((rs.x > 0.) && (rs.x <= DBL_MAX)) ? rs.x : 1.;
    ret.y = ((rs.y > 0.) && (rs.y <= DBL_MAX)) ? rs.y : 1.;

    return ret;
}

/**
 * @brief Shows message as the persistent error of the effect, and fails the action with kOfxStatFailed: what the
 * actions of the plug-ins do when they can't go on. The OFX spec lists it as "something wrong, but no error code
 * appropriate, plugin to post message" (ofxImageEffect.h, kOfxImageEffectActionRender).
 **/
[[noreturn]] inline void
persistentErrorAndThrow(OFX::ImageEffect& effect,
                        const std::string& message)
{
    effect.setPersistentMessage(OFX::Message::eMessageError, "", message);
    OFX::throwSuiteStatusException(kOfxStatFailed);
    // not reached (throwSuiteStatusException() isn't declared [[noreturn]])
    throw OFX::Exception::Suite(kOfxStatFailed);
}

/**
 * @brief Fails the render (action names it in the message, e.g. "Premultiplying") unless the premultiplication and
 * unpremultiplication of GenericReader and GenericWriter can process these images: float RGBA (and rgbaSupported),
 * the same for the source and the destination. Their callers only pass such images, so it is a sanity check; it is an
 * error, not an assert, so that a release build never uses an unprocessed buffer.
 **/
inline void
checkPremultImages(OFX::ImageEffect& effect,
                   const char* action,
                   bool rgbaSupported,
                   OFX::PixelComponentEnum srcPixelComponents,
                   OFX::BitDepthEnum srcPixelDepth,
                   OFX::PixelComponentEnum dstPixelComponents,
                   OFX::BitDepthEnum dstBitDepth)
{
    if ((dstBitDepth == OFX::eBitDepthFloat) && (dstPixelComponents == OFX::ePixelComponentRGBA) && rgbaSupported
        && (srcPixelDepth == dstBitDepth) && (srcPixelComponents == dstPixelComponents)) {
        return;
    }
    persistentErrorAndThrow(effect, std::string(action) + ": the images must be 32-bit float RGBA images (source: " + OFX::mapBitDepthEnumToStr(srcPixelDepth) + ' '
                                + OFX::mapPixelComponentEnumToStr(srcPixelComponents) + ", output: " + OFX::mapBitDepthEnumToStr(dstBitDepth) + ' '
                                + OFX::mapPixelComponentEnumToStr(dstPixelComponents) + ").");
}

/**
 * @brief Fails a render action whose Choice param has a value that is not one of its options, as a project, a script
 * or a host can set (any int), e.g. WritePNG's "Depth: the value 2 is not one of its options (0 to 1)." The render
 * must not render or write another option in its place; the other actions use a default option (ofxsChoiceToEnum()).
 **/
[[noreturn]] inline void
invalidChoiceError(OFX::ImageEffect& effect,
                   const OFX::ChoiceParam& param,
                   int value)
{
    std::string label;
    param.getLabel(label);
    const int n = param.getNOptions();
    std::ostringstream ss;
    ss << label << ": the value " << value << " is not one of its options";
    if (n > 0) {
        ss << " (0 to " << (n - 1) << ')';
    }
    ss << '.';
    persistentErrorAndThrow(effect, ss.str());
}

/**
 * @brief Fails a render action (invalidChoiceError()) if value, the value of the Choice param that the render uses (read
 * as the render reads it: getValue(), or getValueAtTime() at the render's time), is not one of its options. A menu
 * without options (a dynamic one, e.g. the looks of an OCIO config that has none) selects nothing: it is not checked.
 **/
inline void
checkChoiceValue(OFX::ImageEffect& effect,
                 const OFX::ChoiceParam& param,
                 int value)
{
    const int n = param.getNOptions();
    if ( (n > 0) && ( (value < 0) || (value >= n) ) ) {
        invalidChoiceError(effect, param, value);
    }
}

/**
 * @brief Fails a render action at a render scale other than 1 with an error message that says why (#438), e.g.
 * renderScaleError(*this, "RunScript renders", args.renderScale): "RunScript renders at full resolution only (render
 * scale 1), but the host asked for a render scale of 0.5 x 0.5."
 **/
[[noreturn]] inline void
renderScaleError(OFX::ImageEffect& effect,
                 const char* whoRenders,
                 const OfxPointD& renderScale)
{
    std::ostringstream ss;
    ss << whoRenders << " at full resolution only (render scale 1), but the host asked for a render scale of " << renderScale.x << " x " << renderScale.y << '.';
    persistentErrorAndThrow(effect, ss.str());
}

/**
 * @brief The frame number that the host shows the user for the time t of an effect whose output clip is outputClip, as
 * text, for the messages only (#237): t plus the clip's kOfxImageClipPropDisplayTimeOffset ("Plugins should add this
 * value to internal OFX frame numbers when displayed in a plugin user interface", ofxImageEffect.h), 0 if the host
 * does not set it. With 15 significant digits, so that a large frame (e.g. a timecode offset of 1080000) prints as an
 * integer, not 1.08e+06. The frame params (e.g. the first and last frames) are stored as they are, never converted.
 **/
inline std::string
displayFrame(const OFX::Clip& outputClip,
             double t)
{
    std::ostringstream ss;
    ss.imbue(std::locale::classic());
    ss.precision(15);
    ss << (t + outputClip.getDisplayTimeOffset());

    return ss.str();
}

// Calls a function when it goes out of scope, unless release() was called: the cleanup of a function that has many
// exits, including exceptions (C++ Core Guidelines E.6, E.19):
// https://isocpp.github.io/CppCoreGuidelines/CppCoreGuidelines#re-raii
// https://isocpp.github.io/CppCoreGuidelines/CppCoreGuidelines#re-finally
template <class F>
class ScopeExit
{
public:
    explicit ScopeExit(F f)
        : _f(std::move(f))
    {
    }
    ScopeExit(const ScopeExit&) = delete;
    ScopeExit& operator=(const ScopeExit&) = delete;
    ~ScopeExit()
    {
        if (_active) {
            _f();
        }
    }

    void release() { _active = false; }

private:
    F _f;
    bool _active = true;
};

/**
 * @brief Helper class to make fast buffers that are ensured to be deallocated in a RAII style
 **/
class RamBuffer {
    unsigned char* data;

public:
    RamBuffer(std::size_t nBytes)
        : data(0)
    {
        data = (unsigned char*)malloc(nBytes);
    }

    unsigned char* getData() const
    {
        return data;
    }

    ~RamBuffer()
    {
        if (data) {
            free(data);
        }
    }
};

// #458: DaVinci Resolve runs the plug-ins with umask 000, so that the files that they create with the usual mode 0666
// (fopen(), and the open() of FFmpeg's avio, OpenImageIO and OpenEXR) were writable by everyone. A new file whose mode
// is 0666 was created with a umask that has none of the bits of 0666: the group and the others lose their write
// permission, as with the usual umask 022. Another umask is left as it is (e.g. 002 gives 0664). The umask itself is
// not read: umask() changes it for the whole process to read it, which is not thread-safe. Call it only on a file that
// the plug-in has just created, not on an existing file (whose mode may be 0666 on purpose). Not on MS Windows, which
// has no POSIX permissions.
inline void
removeWritePermissionOfAllFromNewFile(const std::string& filename)
{
#ifdef _WIN32
    (void)filename;
#else
    struct stat sb;
    if ((::stat(filename.c_str(), &sb) == 0) && S_ISREG(sb.st_mode) && ((sb.st_mode & 07777) == 0666)) {
        (void)::chmod(filename.c_str(), 0644); // (nothing better to do if it fails: the file is written)
    }
#endif
}

// The same for the file open on fd (POSIX only), without resolving its path again.
#ifndef _WIN32
inline void
removeWritePermissionOfAllFromNewFile(int fd)
{
    struct stat sb;
    if ((::fstat(fd, &sb) == 0) && S_ISREG(sb.st_mode) && ((sb.st_mode & 07777) == 0666)) {
        (void)::fchmod(fd, 0644);
    }
}
#endif

// The proxy scale (a float, the same in x and y) of a proxy file, which a writer wrote at its Proxy Scale
// (GenericWriter), an attribute that WriteOIIO and WriteEXR write, and that ReadOIIO and ReadEXR read to detect the
// scale of a proxy file (GenericReader's detectProxyScale(), proxyScaleFromFloat()). It is named after the reference
// host's proxy scale (its Root knob proxy_scale), but is our own: the reference host writes no proxy scale in its proxy
// files (in a black-box run, its EXR proxy differs from the full-size file only in its data and display windows and its
// node hash), so it is not written or read for compatibility with it, and the readers fall back to the ratio of the
// formats for the proxy files of other software. Not an "oiio:" name: those are hints to OpenImageIO, which its writers
// do not store (OpenImageIO's Metadata conventions). The formats that can hold an arbitrary attribute store it
// (OpenEXR: a float), the others drop it (e.g. TIFF, PNG).
// (a macro, so that hints can name it)
#define kIOProxyScaleAttribute "proxyScale"

// The relative tolerance of the comparisons of a render scale with a proxy scale (GenericWriter's Proxy Scale, the
// scale of a proxy file that GenericReader reads): a host computes the render scale in double precision from its own
// proxy setting (e.g. a ratio of format sizes, or a scale typed in its project), which may differ from the value of the
// param in the last bits, and a file holds its proxy scale as a float (kIOProxyScaleAttribute, a relative error of
// 6e-8). 1e-6 is above both, and below any scale that differs by a pixel in an image less than a million pixels wide.
constexpr double kIOProxyScaleRelativeTolerance = 1e-6;

// Whether the render scale scale (one axis) is the proxy scale proxyScale, within kIOProxyScaleRelativeTolerance
inline bool
isAtProxyScale(double scale,
               double proxyScale)
{
    return std::fabs(scale - proxyScale) <= std::fabs(proxyScale) * kIOProxyScaleRelativeTolerance;
}

// The proxy scale that a file holds as a float (kIOProxyScaleAttribute), as the shortest decimal that it is the float
// of (e.g. 0.33 for 0.33f, which is 0.33000001311...), so that a Proxy Scale typed as a decimal is detected exactly; at
// most 9 digits give every float. None if it is not in (0, 1].
inline std::optional<double>
proxyScaleFromFloat(float v)
{
    if (!((0.f < v) && (v <= 1.f))) {
        return std::nullopt;
    }
    double d = v;
    for (int digits = 1; digits <= 9; ++digits) {
        char text[32];
        std::snprintf(text, sizeof(text), "%.*g", digits, d);
        const double shortest = std::strtod(text, nullptr); // (in the same locale as snprintf())
        if (static_cast<float>(shortest) == v) {
            d = shortest;
            break;
        }
    }

    return d;
}

// The canonical form of a path given in UTF-8 (as are OFX strings), for WriteFFmpeg's movie paths and for
// GenericWriter's comparison of Proxy File with File: absolute, with the symbolic links, "." and ".." resolved, even if
// the file (or its directory) does not exist yet.
inline std::filesystem::path
canonicalPathUtf8(const std::string& utf8)
{
    namespace fs = std::filesystem;
#ifdef _WIN32
    const fs::path p(utf8_to_utf16(utf8));
#else
    const fs::path p(utf8);
#endif
    std::error_code ec;
    // A symbolic link whose target does not exist yet (weakly_canonical() does not resolve it, since its status
    // fails) is followed, so that its target is written, and the link kept, as when the movie was written in place.
    fs::path q = p;
    for (int depth = 0; (depth < 40) && fs::is_symlink(fs::symlink_status(q, ec)) && !fs::exists(q, ec); ++depth) {
        const fs::path target = fs::read_symlink(q, ec);
        if (ec) {
            break;
        }
        q = target.is_absolute() ? target : (q.parent_path() / target);
    }
    fs::path c = fs::weakly_canonical(q, ec);
    if (!ec) {
        return c;
    }
    // e.g. a directory that can not be read: at least an absolute, lexically normal path
    c = fs::absolute(p, ec);

    return (ec ? p : c).lexically_normal();
}

// Whether the UTF-8 paths a and b name the same file, or will once it is created (GenericWriter: Proxy File must not be
// File, Natron#2413):
// - two existing files are the same if std::filesystem::equivalent() says so: the same device and inode on POSIX (hard
//   links, and case variants on a case-insensitive volume), the same volume serial number and file index on MS Windows
//   (libstdc++, the C++ library of MSYS2 UCRT64, GCC 14.2 src/c++17/fs_ops.cc:826-890: GetFileInformationByHandle()
//   after the same st_dev, so a mapped drive and its UNC path are not found to be the same);
// - otherwise, the same canonical path (canonicalPathUtf8()), compared case-insensitively on MS Windows and macOS,
//   whose file systems usually ignore the case (NTFS, APFS by default), so that a proxy file that does not exist yet
//   is not a case variant of File. On a case-sensitive volume of macOS, this only refuses a name that differs in case
//   alone, while a miss would write over File. The case folding is that of ASCII letters only.
inline bool
sameFileUtf8(const std::string& a,
             const std::string& b)
{
    namespace fs = std::filesystem;
    const fs::path ca = canonicalPathUtf8(a);
    const fs::path cb = canonicalPathUtf8(b);
    std::error_code ec;
    if (fs::equivalent(ca, cb, ec) && !ec) {
        return true;
    }
#if defined(_WIN32) || defined(__APPLE__)
    const fs::path::string_type& na = ca.native();
    const fs::path::string_type& nb = cb.native();
    const auto fold = [](fs::path::value_type c) { return ((c >= 'A') && (c <= 'Z')) ? (fs::path::value_type)(c - 'A' + 'a') : c; };

    return (na.size() == nb.size()) && std::equal(na.begin(), na.end(), nb.begin(), [&fold](fs::path::value_type x, fs::path::value_type y) { return fold(x) == fold(y); });
#else

    return ca == cb;
#endif
}

// What GenericWriter's render() compares to know whether a render changed a file, and OCIOCDLTransform to know
// whether its CDL file changed since a failed read (#755): whether it exists, and its device, inode, size,
// modification time and status change time (nanoseconds where POSIX gives them). The writers remove the previous
// file and create a new one, or truncate it, so a file that they wrote, even in part, differs, even within the same
// second (MS Windows has no inodes, _wstat64() gives 0, and its times are in seconds).
struct FileStamp {
    bool exists = false;
    uint64_t device = 0;
    uint64_t inode = 0;
    int64_t size = 0;
    int64_t mtime = 0;
    int64_t mtimeNsec = 0;
    int64_t ctime = 0;

    friend bool operator==(const FileStamp& a, const FileStamp& b) noexcept
    {
        return (a.exists == b.exists) && (a.device == b.device) && (a.inode == b.inode) && (a.size == b.size)
            && (a.mtime == b.mtime) && (a.mtimeNsec == b.mtimeNsec) && (a.ctime == b.ctime);
    }
    friend bool operator!=(const FileStamp& a, const FileStamp& b) noexcept { return !(a == b); }
};

// The FileStamp of the file at the UTF-8 path filename (exists false if it can't be stat()ed)
inline FileStamp
fileStamp(const std::string& filename)
{
#ifdef _WIN32
    struct _stat64 sb;
    if (::_wstat64(utf8_to_utf16(filename).c_str(), &sb) != 0) {
        return FileStamp();
    }
#else
    struct stat sb;
    if (::stat(filename.c_str(), &sb) != 0) {
        return FileStamp();
    }
#endif
    FileStamp stamp;
    stamp.exists = true;
    stamp.device = static_cast<uint64_t>(sb.st_dev);
    stamp.inode = static_cast<uint64_t>(sb.st_ino);
    stamp.size = static_cast<int64_t>(sb.st_size);
    stamp.mtime = static_cast<int64_t>(sb.st_mtime);
#if defined(__APPLE__)
    stamp.mtimeNsec = static_cast<int64_t>(sb.st_mtimespec.tv_nsec);
#elif !defined(_WIN32)
    stamp.mtimeNsec = static_cast<int64_t>(sb.st_mtim.tv_nsec); // POSIX.1-2008
#endif
    stamp.ctime = static_cast<int64_t>(sb.st_ctime);

    return stamp;
}

NAMESPACE_OFX_IO_EXIT
NAMESPACE_OFX_EXIT

#endif // ifndef IO_Utility_h
