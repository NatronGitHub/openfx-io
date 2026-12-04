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
 * OFX PNG writer plugin.
 * Writes an image in the PNG format
 */

#include <algorithm>
#include <cstddef> // std::ptrdiff_t
#include <cstdio> // fopen, fwrite...
#include <vector>

#include <png.h>
#include <zlib.h>

#include "GenericOCIO.h"

#include "GenericWriter.h"
#include "ICCProfile.h"
#include "IOMutex.h"
#include "ofxsFileOpen.h"
#include "ofxsLut.h"
#include "ofxsMacros.h"

#include "PNGError.h"

using namespace OFX;
using namespace OFX::IO;
#ifdef OFX_IO_USING_OCIO
namespace OCIO = OCIO_NAMESPACE;
#endif

using std::string;
using std::vector;

OFXS_NAMESPACE_ANONYMOUS_ENTER

#define kPluginName "WritePNG"
#define kPluginGrouping "Image/Writers"
#define kPluginDescription "Write PNG files."
#define kPluginIdentifier "fr.inria.openfx.WritePNG"
#define kPluginVersionMajor 1 // Incrementing this number means that you have broken backwards compatibility of the plug-in.
#define kPluginVersionMinor 1 // Increment this when you have fixed a bug or made it faster.
#define kPluginEvaluation 92 // plugin quality from 0 (bad) to 100 (perfect) or -1 if not evaluated. Better than WriteOIIO

#define kSupportsRGBA true
#define kSupportsRGB true
#define kSupportsXY false
#define kSupportsAlpha false

#define kWritePNGParamCompression "compression"
#define kWritePNGParamCompressionLabel "Compression"
#define kWritePNGParamCompressionHint "Compression used by the internal zlib library when encoding the file. This parameter is used to tune the compression algorithm.\n" \
                                      "Filtered data consists mostly of small values with a somewhat "                                                                    \
                                      "random distribution.  In this case, the compression algorithm is tuned to "                                                        \
                                      "compress them better.  The effect of Filtered is to force more Huffman "                                                           \
                                      "coding and less string matching; it is somewhat intermediate between "                                                             \
                                      "Default and Huffman Only.  RLE is designed to be almost as "                                                                       \
                                      "fast as Huffman Only, but give better compression for PNG image data.  The "                                                       \
                                      "strategy parameter only affects the compression ratio but not the "                                                                \
                                      "correctness of the compressed output even if it is not set appropriately. "                                                        \
                                      "Fixed prevents the use of dynamic Huffman codes, allowing for a simpler "                                                          \
                                      "decoder for special applications."
#define kWritePNGParamCompressionDefault "Default", "Use this for normal data", "default"
#define kWritePNGParamCompressionFiltered "Filtered", "Use this for data produced by a filter (or predictor)", "filtered"
#define kWritePNGParamCompressionHuffmanOnly "Huffman Only", "Forces Huffman encoding only (nostring match)", "huffman"
#define kWritePNGParamCompressionRLE "RLE", "Limit match distances to one (run-length encoding)", "rle"
#define kWritePNGParamCompressionFixed "Fixed", "Prevents the use of dynamic Huffman codes, allowing for a simpler decoder for special applications", "fixed"

#define kWritePNGParamCompressionLevel "compressionLevel"
#define kWritePNGParamCompressionLevelLabel "Compression Level"
#define kWritePNGParamCompressionLevelHint "Between 0 and 9:\n "                                                          \
                                           "1 gives best speed, 9 gives best compression, 0 gives no compression at all " \
                                           "(the input data is simply copied a block at a time). Default compromise between speed and compression is 6."

#define kWritePNGParamBitDepth "bitDepth"
#define kWritePNGParamBitDepthLabel "Depth"
#define kWritePNGParamBitDepthHint "The depth of the internal PNG. Only 8bit and 16bit are supported by this writer"

#define kWritePNGParamBitDepthUByte "8-bit", "", "8u"
#define kWritePNGParamBitDepthUShort "16-bit", "", "16u"

enum PNGBitDepthEnum {
    ePNGBitDepthUByte = 0,
    ePNGBitDepthUShort,
};

#define kWritePNGParamDither "enableDithering"
#define kWritePNGParamDitherLabel "Dithering"
#define kWritePNGParamDitherHint "When checked, conversion from float input buffers to 8-bit PNG will use a dithering algorithm to reduce quantization artifacts. This has no effect when writing to 16bit PNG"

#define kParamLibraryInfo "libraryInfo"
#define kParamLibraryInfoLabel "libpng Info...", "Display information about the underlying library."

static Color::LutManager<IOMutex>* gLutManager;

// Try to deduce endianness
#if (defined(_WIN32) || defined(__i386__) || defined(__x86_64__))
#ifndef __LITTLE_ENDIAN__
#define __LITTLE_ENDIAN__ 1
#undef __BIG_ENDIAN__
#endif
#endif

inline bool
littleendian(void)
{
#if defined(__BIG_ENDIAN__)

    return false;
#elif defined(__LITTLE_ENDIAN__)

    return true;
#else
    // Otherwise, do something quick to compute it
    int i = 1;

    return *((char*)&i);
#endif
}

/// Change endian-ness of one or more data items that are each 2, 4,
/// or 8 bytes.  This should work for any of short, unsigned short, int,
/// unsigned int, float, long long, pointers.
template <class T>
inline void
swap_endian(T* f,
            int len = 1)
{
    for (char* c = (char*)f; len--; c += sizeof(T)) {
        if (sizeof(T) == 2) {
            std::swap(c[0], c[1]);
        } else if (sizeof(T) == 4) {
            std::swap(c[0], c[3]);
            std::swap(c[1], c[2]);
        } else if (sizeof(T) == 8) {
            std::swap(c[0], c[7]);
            std::swap(c[1], c[6]);
            std::swap(c[2], c[5]);
            std::swap(c[3], c[4]);
        }
    }
}

/// A PNG file open for writing, with its png_struct, whose errors are stored in error (see PNGError.h), and its
/// png_info. The destructor frees them and closes the file, on every path (including the exceptions of the OFX
/// Support library).
class PNGWriteFile {
public:
    PNGWriteFile()
        : file(NULL)
        , png(NULL)
        , info(NULL)
        , error()
    {
    }

    ~PNGWriteFile() { close(); }

    /// Free the PNG structures and close the file: false if the file could not be closed (e.g. the last buffered
    /// writes failed).
    bool close()
    {
        if (png) {
            png_destroy_write_struct(&png, info ? &info : NULL);
        }
        png = NULL;
        info = NULL;
        bool ok = true;
        if (file) {
            ok = (std::fclose(file) == 0);
            file = NULL;
        }

        return ok;
    }

    /// Create the file and the PNG structures. On failure, return false with the reason in *errorMessage
    /// (everything is closed and freed by the destructor).
    bool open(const string& filename, string* errorMessage)
    {
        close();
        file = fopen_utf8(filename.c_str(), "wb");
        if (!file) {
            *errorMessage = "Could not open file: " + filename;

            return false;
        }
        png = png_create_write_struct(PNG_LIBPNG_VER_STRING, &error, PNGError::errorFn, NULL);
        if (!png) {
            *errorMessage = "Could not create PNG write structure";

            return false;
        }
        info = png_create_info_struct(png);
        if (!info) {
            *errorMessage = "Could not create PNG info structure";

            return false;
        }

        return true;
    }

    std::FILE* file;
    png_structp png;
    png_infop info;
    PNGError error;

    PNGWriteFile(const PNGWriteFile&) = delete; // noncopyable (error is the error pointer of png)
    PNGWriteFile& operator=(const PNGWriteFile&) = delete;
};

/// The gamma (gAMA, or sRGB and cHRM) chunks of the file
enum PNGGammaEnum {
    ePNGGammaNone = 0,
    ePNGGammasRGB, // sRGB, gAMA and cHRM
    ePNGGamma18,
    ePNGGamma22,
    ePNGGammaLinear,
};

PNGGammaEnum
pngGammaFromColorspace(const string& ocioColorspace)
{
    if ((ocioColorspace == "sRGB") || (ocioColorspace == "sRGB D65") || (ocioColorspace == "sRGB (D60 sim.)") || (ocioColorspace == "out_srgbd60sim") || (ocioColorspace == "rrt_srgb") || (ocioColorspace == "srgb8")) {
        return ePNGGammasRGB;
    } else if (ocioColorspace == "Gamma1.8") {
        return ePNGGamma18;
    } else if ((ocioColorspace == "Gamma2.2") || (ocioColorspace == "vd8") || (ocioColorspace == "vd10") || (ocioColorspace == "vd16") || (ocioColorspace == "VD16")) {
        return ePNGGamma22;
    } else if (
#ifdef OFX_IO_USING_OCIO
        (ocioColorspace == OCIO::ROLE_SCENE_LINEAR) ||
#else
        (ocioColorspace == "scene_linear") ||
#endif
        (ocioColorspace == "Linear") || (ocioColorspace == "linear") || (ocioColorspace == "ACES2065-1") || (ocioColorspace == "aces") || (ocioColorspace == "lnf") || (ocioColorspace == "ln16")) {
        return ePNGGammaLinear;
    }

    return ePNGGammaNone;
}

/// Set the compression and write the PNG header. With its own setjmp (PNGError.h): return false after a libpng
/// error.
bool
writePNGHeader(png_structp sp,
               png_infop ip,
               std::FILE* file,
               int compressionLevel,
               int compressionStrategy,
               int color_type,
               int x1,
               int y1,
               int width,
               int height,
               double par,
               PNGGammaEnum gamma,
               const ICCProfileBytes* icc,
               PNGBitDepthEnum bitdepth)
{
    if (setjmp(png_jmpbuf(sp))) {
        return false;
    }
    png_init_io(sp, file);
    png_set_compression_level(sp, compressionLevel);
    png_set_compression_strategy(sp, compressionStrategy);

    int pixelBytes = bitdepth == ePNGBitDepthUByte ? sizeof(unsigned char) : sizeof(unsigned short);

    png_set_IHDR(sp, ip, width, height, pixelBytes * 8, color_type, PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
    if (x1 != 0 || y1 != 0) {
        png_set_oFFs(sp, ip, x1, y1, PNG_OFFSET_PIXEL);
    }

    if (icc) {
        // #82: the profile describes the colours, without the gamma chunks: a PNG file should have at most one of
        // iCCP and sRGB (PNG Third Edition, 11.3.2.5), and iCCP overrides gAMA and cHRM. (libpng checks the profile:
        // isRGBICCProfile() checked what makes it fail, the size and the colour space of an RGB image.)
        png_set_iCCP(sp, ip, "ICC Profile", PNG_COMPRESSION_TYPE_BASE, icc->data(), static_cast<png_uint_32>(icc->size()));
        gamma = ePNGGammaNone;
    }
#if defined(PNG_GAMMA_SUPPORTED)
    switch (gamma) {
    case ePNGGammasRGB:
        png_set_sRGB_gAMA_and_cHRM(sp, ip, PNG_sRGB_INTENT_ABSOLUTE);
        break;
    case ePNGGamma18:
#ifdef PNG_GAMMA_MAC_18 // appeared in libpng 1.5.4
        png_set_gAMA_fixed(sp, ip, PNG_GAMMA_MAC_18);
#else
        png_set_gAMA(sp, ip, 1.0f / 1.8);
#endif
        break;
    case ePNGGamma22:
        png_set_gAMA(sp, ip, 1.0f / 2.2);
        break;
    case ePNGGammaLinear:
#ifdef PNG_GAMMA_LINEAR // appeared in libpng 1.5.4
        png_set_gAMA_fixed(sp, ip, PNG_GAMMA_LINEAR);
#else
        png_set_gAMA_fixed(sp, ip, PNG_FP_1);
        // png_set_gAMA(sp, ip, 1.0);
#endif
        break;
    case ePNGGammaNone:
        break;
    }
#endif

#ifdef PNG_pHYs_SUPPORTED
    // pHYs chunk does not need to be written (unless we has real metadata or there is a PARE)
    if (par != 1.) {
        // PAR values:
        // PAL 4:3 is 59:54 or 12:11
        // PAL 16:9 is 118:81 or 16:11
        // NTSC 4:3 is 10:11
        // NTSC 16:9 is 40:33
        // HDV is 4:3
        // We scale by the least common multiple of all the denominators, eg 9*6*9*11 = 5346
        // in order to get integer values in most cases.
        png_set_pHYs(sp, ip, (png_uint_32)(5346), (png_uint_32)(5346 * par + 0.5), PNG_RESOLUTION_UNKNOWN);
    }
#endif

    png_write_info(sp, ip);
    png_set_packing(sp); // Pack 1, 2, 4 bit into bytes

    return true;
}

/// Write the rows of the image after writePNGHeader() (the rows of data are bottom-up: the last one is written
/// first), and the end of the file. With its own setjmp (PNGError.h): return false after a libpng error.
bool
writePNGRows(png_structp sp,
             png_infop ip,
             unsigned char* data,
             std::size_t rowBytes,
             int height)
{
    if (setjmp(png_jmpbuf(sp))) {
        return false;
    }
    // Y is top down in PNG, so invert it now
    for (int y = height - 1; y >= 0; --y) {
        png_write_row(sp, (png_byte*)data + y * rowBytes);
    }
    png_write_end(sp, ip);

    return true;
}

/// Helper function - writes a single parameter.
///
/*inline bool
   put_parameter (png_structp& sp, png_infop& ip, const string &_name,
               TypeDesc type, const void *data, vector<png_text>& text)
   {
    string name = _name;

    // Things to skip
   if (Strutil::iequals(name, "planarconfig"))  // No choice for PNG files
        return false;
    if (Strutil::iequals(name, "compression"))
        return false;
    if (Strutil::iequals(name, "ResolutionUnit") ||
        Strutil::iequals(name, "XResolution") || Strutil::iequals(name, "YResolution"))
        return false;

    // Remap some names to PNG conventions
    if (Strutil::iequals(name, "Artist") && type == TypeDesc::STRING)
        name = "Author";
    if ((Strutil::iequals(name, "name") || Strutil::iequals(name, "DocumentName")) &&
        type == TypeDesc::STRING)
        name = "Title";
    if ((Strutil::iequals(name, "description") || Strutil::iequals(name, "ImageDescription")) &&
        type == TypeDesc::STRING)
        name = "Description";

    if (Strutil::iequals(name, "DateTime") && type == TypeDesc::STRING) {
        png_time mod_time;
        int year, month, day, hour, minute, second;
        if (sscanf (*(const char **)data, "%4d:%02d:%02d %2d:%02d:%02d",
                    &year, &month, &day, &hour, &minute, &second) == 6) {
            mod_time.year = year;
            mod_time.month = month;
            mod_time.day = day;
            mod_time.hour = hour;
            mod_time.minute = minute;
            mod_time.second = second;
            png_set_tIME (sp, ip, &mod_time);
            return true;
        } else {
            return false;
        }
    }

    if (type == TypeDesc::STRING) {
        png_text t;
        t.compression = PNG_TEXT_COMPRESSION_NONE;
        t.key = (char *)ustring(name).c_str();
        t.text = *(char **)data;   // Already uniquified
        text.push_back (t);
    }

    return false;
   }*/

inline unsigned int
hashFunction(unsigned int a)
{
    a = (a ^ 61) ^ (a >> 16);
    a = a + (a << 3);
    a = a ^ (a >> 4);
    a = a * 0x27d4eb2d;
    a = a ^ (a >> 15);

    return a;
}

struct alias_cast_float {
    alias_cast_float()
        : raw(0) {}; // initialize to 0 in case sizeof(T) < 8

    union {
        unsigned int raw;
        float data;
    };
};

inline unsigned int
pseudoRandomHashSeed(OfxTime time,
                     unsigned int seed)
{
    // Initialize the random function with a hash that takes time and seed into account
    unsigned int hash32 = 0;

    hash32 += seed;

    alias_cast_float ac;
    ac.data = (float)time;
    hash32 += ac.raw;

    return hash32;
}

inline unsigned int
generatePseudoRandomHash(unsigned int lastRandomHash)
{
    return hashFunction(lastRandomHash);
}

inline int
convertPseudoRandomHashToRange(unsigned int lastRandomHash,
                               int min,
                               int max)
{
    return ((double)lastRandomHash / (double)0x100000000LL) * (max - min) + min;
}

class WritePNGPlugin
    : public GenericWriterPlugin {
public:
    WritePNGPlugin(OfxImageEffectHandle handle, const vector<string>& extensions);

    virtual ~WritePNGPlugin();

private:
    virtual void encode(const string& filename,
                        const OfxTime time,
                        const string& viewName,
                        const float* pixelData,
                        const OfxRectI& bounds,
                        const float pixelAspectRatio,
                        const int pixelDataNComps,
                        const int dstNCompsStartIndex,
                        const int dstNComps,
                        const int rowBytes) OVERRIDE FINAL;
    virtual bool isImageFile(const string& fileExtension) const OVERRIDE FINAL;
    virtual PreMultiplicationEnum getExpectedInputPremultiplication() const OVERRIDE FINAL { return eImageUnPreMultiplied; }

    virtual void onOutputFileChanged(const string& newFile, bool setColorSpace) OVERRIDE FINAL;

    virtual void changedParam(const InstanceChangedArgs& args, const string& paramName) OVERRIDE FINAL;
    virtual void checkChoiceParams(std::optional<double> time) OVERRIDE FINAL;

    virtual void beginEncode(const string& filename, const OfxRectI& rodPixel, float pixelAspectRatio, const BeginSequenceRenderArguments& args) OVERRIDE FINAL;
    virtual void endEncode(const EndSequenceRenderArguments& args) OVERRIDE FINAL;

    /**
     * @brief Does the given filename support alpha channel.
     **/
    virtual bool supportsAlpha(const std::string&) const OVERRIDE FINAL { return kSupportsRGBA; }

    template <int srcNComps, int dstNComps>
    void add_dither_for_components(OfxTime time,
                                   unsigned int seed,
                                   const float* src_pixels,
                                   const OfxRectI& bounds,
                                   unsigned char* dst_pixels,
                                   int srcRowElements,
                                   int dstRowElements,
                                   int dstNCompsStartIndex);

    void add_dither(OfxTime time,
                    unsigned int seed,
                    const float* src_pixels,
                    const OfxRectI& bounds,
                    unsigned char* dst_pixels,
                    int srcRowElements,
                    int dstRowElements,
                    int dstNCompsStartIndex,
                    int srcNComps,
                    int dstNComps);

    ChoiceParam* _compression;
    IntParam* _compressionLevel;
    ChoiceParam* _bitdepth;
    BooleanParam* _ditherEnabled;
    const Color::Lut* _ditherLut;
    ICCProfileParams _icc; // Embed ICC Profile (#82)
};

WritePNGPlugin::WritePNGPlugin(OfxImageEffectHandle handle,
                               const vector<string>& extensions)
    : GenericWriterPlugin(handle, extensions, kSupportsRGBA, kSupportsRGB, kSupportsXY, kSupportsAlpha)
    , _compression(NULL)
    , _compressionLevel(NULL)
    , _bitdepth(NULL)
    , _ditherEnabled(NULL)
    , _ditherLut(gLutManager->linearLut())
#ifdef OFX_IO_USING_OCIO
    , _icc(*this, _ocio.get())
#else
    , _icc(*this, nullptr)
#endif
{
    _compression = fetchChoiceParam(kWritePNGParamCompression);
    _compressionLevel = fetchIntParam(kWritePNGParamCompressionLevel);
    _bitdepth = fetchChoiceParam(kWritePNGParamBitDepth);
    _ditherEnabled = fetchBooleanParam(kWritePNGParamDither);
    assert(_compression && _compressionLevel && _bitdepth && _ditherEnabled);
    _icc.refresh(true);
}

WritePNGPlugin::~WritePNGPlugin()
{
}

void
WritePNGPlugin::changedParam(const InstanceChangedArgs& args,
                             const string& paramName)
{
    if (paramName == kParamLibraryInfo) {
        string msg = (string() + "libpng version (compiled with / running with): " + PNG_LIBPNG_VER_STRING + '/' + png_libpng_ver + '\n' + "zlib version (compiled with / running with): " + ZLIB_VERSION + '/' + zlib_version + '\n' + png_get_copyright(NULL));
        sendMessage(Message::eMessageMessage, "", msg);
    } else {
        _icc.changedParam(args, paramName, true); // (#82)
        GenericWriterPlugin::changedParam(args, paramName);
    }
}

void
WritePNGPlugin::checkChoiceParams(std::optional<double> time)
{
    // (read as encode() reads them)
    if (time) {
        checkChoiceValue(*this, *_bitdepth, _bitdepth->getValueAtTime(*time));
    }
    checkChoiceValue(*this, *_compression, _compression->getValue());
    GenericWriterPlugin::checkChoiceParams(time);
}

void
WritePNGPlugin::beginEncode(const string& /*filename*/,
                            const OfxRectI& /*rodPixel*/,
                            float /*pixelAspectRatio*/,
                            const BeginSequenceRenderArguments& args)
{
    // #82: the ICC profile of From OCIO Colour Space, generated here (an RGB or RGBA output: the images that get one)
    const int comps = _outputComponents->getValueAtTime(args.frameRange.min);
    const bool rgb = (comps >= 0) && (comps < static_cast<int>(_outputComponentsTable.size()))
        && ((_outputComponentsTable[comps] == ePixelComponentRGB) || (_outputComponentsTable[comps] == ePixelComponentRGBA));
    _icc.beginSequence(args.frameRange.min, true, rgb);
}

void
WritePNGPlugin::endEncode(const EndSequenceRenderArguments& /*args*/)
{
    // #82: the warning of the ICC profile (a config without interchange roles), after the frames (GenericWriterPlugin
    // clears the persistent message after each frame)
    setEndOfSequenceWarning(_icc.warning()); // (not instead of the error of a failed frame, #527)
}

template <int srcNComps, int dstNComps>
void
WritePNGPlugin::add_dither_for_components(OfxTime time,
                                          unsigned int seed,
                                          const float* src_pixels,
                                          const OfxRectI& bounds,
                                          unsigned char* dst_pixels,
                                          int srcRowElements,
                                          int dstRowElements,
                                          int dstNCompsStartIndex)
{
    unsigned int randHash = pseudoRandomHashSeed(time, seed);

    assert(srcNComps >= 3 && dstNComps >= 3);

    int width = bounds.x2 - bounds.x1;

    for (int y = bounds.y1; y < bounds.y2; ++y) {
        // (signed: srcRowElements may be negative)
        const float* src_row = src_pixels + (std::ptrdiff_t)(y - bounds.y1) * srcRowElements;
        unsigned char* dst_row = dst_pixels + (std::ptrdiff_t)(y - bounds.y1) * dstRowElements;
        randHash = generatePseudoRandomHash(randHash);
        int start = convertPseudoRandomHashToRange(randHash, 0, (bounds.x2 - bounds.x1));

        for (int backward = 0; backward < 2; ++backward) {
            int index = backward ? start - 1 : start;
            assert(backward == 1 || (index >= 0 && index < width));
            unsigned error_r = 0x80;
            unsigned error_g = 0x80;
            unsigned error_b = 0x80;

            while (index < width && index >= 0) {
                int src_col = index * srcNComps + dstNCompsStartIndex;
                int dst_col = index * dstNComps;
                error_r = (error_r & 0xff) + _ditherLut->toColorSpaceUint8xxFromLinearFloatFast(src_row[src_col]);
                error_g = (error_g & 0xff) + _ditherLut->toColorSpaceUint8xxFromLinearFloatFast(src_row[src_col + 1]);
                error_b = (error_b & 0xff) + _ditherLut->toColorSpaceUint8xxFromLinearFloatFast(src_row[src_col + 2]);
                assert(error_r < 0x10000 && error_g < 0x10000 && error_b < 0x10000);

                dst_row[dst_col] = (unsigned char)(error_r >> 8);
                dst_row[dst_col + 1] = (unsigned char)(error_g >> 8);
                dst_row[dst_col + 2] = (unsigned char)(error_b >> 8);

                if (dstNComps == 4) {
                    dst_row[dst_col + 3] = (srcNComps == 4) ? Color::floatToInt<256>(src_row[src_col + 3]) : 255;
                }

                if (backward) {
                    --index;
                } else {
                    ++index;
                }
            }
        }
    }
}

void
WritePNGPlugin::add_dither(OfxTime time,
                           unsigned int seed,
                           const float* src_pixels,
                           const OfxRectI& bounds,
                           unsigned char* dst_pixels,
                           int srcRowElements,
                           int dstRowElements,
                           int dstNCompsStartIndex,
                           int srcNComps,
                           int dstNComps)
{
    if (srcNComps == 3) {
        if (dstNComps == 3) {
            add_dither_for_components<3, 3>(time, seed, src_pixels, bounds, dst_pixels, srcRowElements, dstRowElements, dstNCompsStartIndex);
        } else if (dstNComps == 4) {
            add_dither_for_components<3, 4>(time, seed, src_pixels, bounds, dst_pixels, srcRowElements, dstRowElements, dstNCompsStartIndex);
        }
    } else if (srcNComps == 4) {
        if (dstNComps == 3) {
            add_dither_for_components<4, 3>(time, seed, src_pixels, bounds, dst_pixels, srcRowElements, dstRowElements, dstNCompsStartIndex);
        } else if (dstNComps == 4) {
            add_dither_for_components<4, 4>(time, seed, src_pixels, bounds, dst_pixels, srcRowElements, dstRowElements, dstNCompsStartIndex);
        }
    }
}

void
WritePNGPlugin::encode(const string& filename,
                       const OfxTime time,
                       const string& /*viewName*/,
                       const float* pixelData,
                       const OfxRectI& bounds,
                       const float pixelAspectRatio,
                       const int pixelDataNComps,
                       const int dstNCompsStartIndex,
                       const int dstNComps,
                       const int rowBytes)
{
    if ((dstNComps != 4) && (dstNComps != 3) && (dstNComps != 2) && (dstNComps != 1)) {
        persistentErrorAndThrow(*this, "WritePNG: can only write RGBA, RGB, IA or Alpha components images");
    }

    // If the file exists (which means "overwrite" was checked), remove it first.
    // See https://github.com/NatronGitHub/Natron/issues/666
    if (OFX::exists_utf8(filename.c_str())) {
        OFX::remove_utf8(filename.c_str());
    }

    static const int colorTypes[4] = { PNG_COLOR_TYPE_GRAY, PNG_COLOR_TYPE_GRAY_ALPHA, PNG_COLOR_TYPE_RGB, PNG_COLOR_TYPE_RGB_ALPHA };
    const int color_type = colorTypes[dstNComps - 1];

    PNGWriteFile f; // closed and freed on every path
    string error;
    if (!f.open(filename, &error)) {
        persistentErrorAndThrow(*this, error);
    }

    int compressionLevelParam;
    _compressionLevel->getValue(compressionLevelParam);
    assert(compressionLevelParam >= 0 && compressionLevelParam <= 9);
    int compressionLevel = (std::max)((std::min)(compressionLevelParam, Z_BEST_COMPRESSION), Z_NO_COMPRESSION);

    int compression_i;
    _compression->getValue(compression_i);
    int compressionStrategy;
    switch (compression_i) {
    case 1:
        compressionStrategy = Z_FILTERED;
        break;
    case 2:
        compressionStrategy = Z_HUFFMAN_ONLY;
        break;
    case 3:
        compressionStrategy = Z_RLE;
        break;
    case 4:
        compressionStrategy = Z_FIXED;
        break;
    case 0:
    default:
        compressionStrategy = Z_DEFAULT_STRATEGY;
        break;
    }

    PNGBitDepthEnum pngDepth = ePNGBitDepthUByte; // (checkChoiceParams() checked the value, read the same way)
    (void)ofxsChoiceToEnum(_bitdepth->getValueAtTime(time), ePNGBitDepthUShort, &pngDepth);
    string ocioColorspace;
#ifdef OFX_IO_USING_OCIO
    _ocio->getOutputColorspace(ocioColorspace);
#endif
    // #82: the ICC profile of an RGB or RGBA image (an RGB profile: libpng refuses it in a grey image)
    const ICCProfilePtr icc = (dstNComps >= 3) ? _icc.getProfile(time) : ICCProfilePtr();
    if (!writePNGHeader(f.png, f.info, f.file, compressionLevel, compressionStrategy, color_type, bounds.x1, bounds.y1, bounds.x2 - bounds.x1, bounds.y2 - bounds.y1, pixelAspectRatio, pngGammaFromColorspace(ocioColorspace), icc.get(), pngDepth)) {
        persistentErrorAndThrow(*this, "WritePNG: cannot write " + filename + ": " + f.error.text());
    }

    int bitDepthSize = ((pngDepth == ePNGBitDepthUShort) ? sizeof(unsigned short) : sizeof(unsigned char));

    // Convert the float buffer to the buffer used by PNG
    int dstRowElements = (bounds.x2 - bounds.x1) * dstNComps;
    std::size_t pngRowBytes = dstRowElements * bitDepthSize;
    std::size_t scratchBufBytes = (bounds.y2 - bounds.y1) * pngRowBytes;

    RamBuffer scratchBuffer(scratchBufBytes);
    if (!scratchBuffer.getData()) {
        setPersistentMessage(Message::eMessageError, "", "WritePNG: cannot write " + filename + ": not enough memory");
        throwSuiteStatusException(kOfxStatErrMemory);

        return;
    }
    int nComps = (std::min)(dstNComps, pixelDataNComps);
    // the rows of pixelData are packed and bottom-up (GenericWriter.h, asserted below): walking them with the signed
    // rowBytes is only defensive (a host's rowBytes may be negative or padded, #456)
    const int srcRowElements = rowBytes / (int)sizeof(float);
    const int width = bounds.x2 - bounds.x1;
    const int height = bounds.y2 - bounds.y1;
    const size_t numPixels = (size_t)width * (size_t)height;

    assert(srcRowElements == width * pixelDataNComps);
    assert(scratchBufBytes == numPixels * dstNComps * bitDepthSize);

    if (pngDepth == ePNGBitDepthUByte) {
        bool ditherEnabled = _ditherEnabled->getValue();

        unsigned char* dstPixelData = scratchBuffer.getData();

        // no dither
        if (!ditherEnabled || (nComps < 3)) {
            for (int y = 0; y < height; ++y) {
                const float* src_pixels = pixelData + (std::ptrdiff_t)y * srcRowElements;
                unsigned char* dst_pixels = dstPixelData + (size_t)y * dstRowElements;
                for (int x = 0; x < width; ++x, dst_pixels += dstNComps, src_pixels += pixelDataNComps) {
                    for (int c = 0; c < nComps; ++c) {
                        dst_pixels[c] = floatToInt<256>(src_pixels[dstNCompsStartIndex + c]);
                    }
                }
            }
        } else {
            assert(nComps >= 3);
            const unsigned int ditherSeed = 2000;
            add_dither(time, ditherSeed, pixelData, bounds, dstPixelData, srcRowElements, dstRowElements, dstNCompsStartIndex, pixelDataNComps, dstNComps);
        }
    } else {
        assert(pngDepth == ePNGBitDepthUShort);

        unsigned short* dstPixelData = reinterpret_cast<unsigned short*>(scratchBuffer.getData());

        for (int y = 0; y < height; ++y) {
            const float* src_pixels = pixelData + (std::ptrdiff_t)y * srcRowElements;
            unsigned short* dst_pixels = dstPixelData + (size_t)y * dstRowElements;
            for (int x = 0; x < width; ++x, dst_pixels += dstNComps, src_pixels += pixelDataNComps) {
                for (int c = 0; c < nComps; ++c) {
                    dst_pixels[c] = floatToInt<65536>(src_pixels[dstNCompsStartIndex + c]);
                }
            }
        }
        // PNG is always big endian
        if (littleendian()) {
            swap_endian(dstPixelData, numPixels * dstNComps);
        }
    }

    if (!writePNGRows(f.png, f.info, scratchBuffer.getData(), pngRowBytes, bounds.y2 - bounds.y1)) {
        persistentErrorAndThrow(*this, "WritePNG: cannot write " + filename + ": " + f.error.text());
    }
    if (!f.close()) {
        persistentErrorAndThrow(*this, "WritePNG: cannot write " + filename + ": error closing the file");
    }
} // WritePNGPlugin::encode

bool
WritePNGPlugin::isImageFile(const string& /*fileExtension*/) const
{
    return true;
}

void
WritePNGPlugin::onOutputFileChanged(const string& /*filename*/,
                                    bool setColorSpace)
{
    if (setColorSpace) {
        PNGBitDepthEnum bitdepth = ePNGBitDepthUByte; // (the default, for a value out of range)
        (void)ofxsChoiceToEnum(_bitdepth->getValue(), ePNGBitDepthUShort, &bitdepth);
#ifdef OFX_IO_USING_OCIO
        switch (bitdepth) {
        case ePNGBitDepthUByte: {
            // use sRGB for PNG
            if (_ocio->hasColorspace("sRGB")) {
                // nuke-default, blender, natron
                _ocio->setOutputColorspace("sRGB");
            } else if (_ocio->hasColorspace("sRGB D65")) {
                // blender-cycles
                _ocio->setOutputColorspace("sRGB D65");
            } else if (_ocio->hasColorspace("sRGB (D60 sim.)")) {
                // out_srgbd60sim or "sRGB (D60 sim.)" in aces 1.0.0
                _ocio->setOutputColorspace("sRGB (D60 sim.)");
            } else if (_ocio->hasColorspace("out_srgbd60sim")) {
                // out_srgbd60sim or "sRGB (D60 sim.)" in aces 1.0.0
                _ocio->setOutputColorspace("out_srgbd60sim");
            } else if (_ocio->hasColorspace("rrt_Gamma2.2")) {
                // rrt_Gamma2.2 in aces 0.7.1
                _ocio->setOutputColorspace("rrt_Gamma2.2");
            } else if (_ocio->hasColorspace("rrt_srgb")) {
                // rrt_srgb in aces 0.1.1
                _ocio->setOutputColorspace("rrt_srgb");
            } else if (_ocio->hasColorspace("srgb8")) {
                // srgb8 in spi-vfx
                _ocio->setOutputColorspace("srgb8");
            }
            break;
        }
        case ePNGBitDepthUShort: {
            _ocio->setOutputColorspace(OCIO::ROLE_SCENE_LINEAR);
            break;
        }
        }
#endif
    }
} // WritePNGPlugin::onOutputFileChanged

class WritePNGPluginFactory
    : public PluginFactoryHelper<WritePNGPluginFactory> {
public:
    WritePNGPluginFactory(const string& id,
                          unsigned int verMaj,
                          unsigned int verMin)
        : PluginFactoryHelper<WritePNGPluginFactory>(id, verMaj, verMin)
        , _extensions()
    {
    }

    virtual void load();
    virtual void unload();
    virtual ImageEffect* createInstance(OfxImageEffectHandle handle, ContextEnum context);
    bool isVideoStreamPlugin() const { return false; }

    virtual void describe(ImageEffectDescriptor& desc);
    virtual void describeInContext(ImageEffectDescriptor& desc, ContextEnum context);

private:
    vector<string> _extensions;
};

void
WritePNGPluginFactory::load()
{
    _extensions.clear();
    _extensions.push_back("png");
    gLutManager = new Color::LutManager<IOMutex>;
}

void
WritePNGPluginFactory::unload()
{
    delete gLutManager;
    gLutManager = NULL;
}

/** @brief The basic describe function, passed a plugin descriptor */
void
WritePNGPluginFactory::describe(ImageEffectDescriptor& desc)
{
    GenericWriterDescribe(desc, eRenderFullySafe, _extensions, kPluginEvaluation, false, false);
    // basic labels
    desc.setLabel(kPluginName);
    desc.setPluginDescription(kPluginDescription);
}

/** @brief The describe in context function, passed a plugin descriptor and a context */
void
WritePNGPluginFactory::describeInContext(ImageEffectDescriptor& desc,
                                         ContextEnum context)
{
    // make some pages and to things in
    PageParamDescriptor* page = GenericWriterDescribeInContextBegin(desc, context,
                                                                    kSupportsRGBA,
                                                                    kSupportsRGB,
                                                                    kSupportsXY,
                                                                    kSupportsAlpha,
                                                                    "scene_linear", "sRGB", false);

    {
        ChoiceParamDescriptor* param = desc.defineChoiceParam(kWritePNGParamCompression);
        param->setLabel(kWritePNGParamCompressionLabel);
        param->setHint(kWritePNGParamCompressionHint);
        param->appendOption(kWritePNGParamCompressionDefault);
        param->appendOption(kWritePNGParamCompressionFiltered);
        param->appendOption(kWritePNGParamCompressionHuffmanOnly);
        param->appendOption(kWritePNGParamCompressionRLE);
        param->appendOption(kWritePNGParamCompressionFixed);
        param->setDefault(0);
        param->setLayoutHint(eLayoutHintNoNewLine);
        if (page) {
            page->addChild(*param);
        }
    }

    {
        IntParamDescriptor* param = desc.defineIntParam(kWritePNGParamCompressionLevel);
        param->setLabel(kWritePNGParamCompressionLevelLabel);
        param->setHint(kWritePNGParamCompressionLevelHint);
        param->setRange(0, 9);
        param->setDisplayRange(0, 9); // Resolve requires range and display range or values are clamped to (0,0)
        param->setDefault(6);
        if (page) {
            page->addChild(*param);
        }
    }

    {
        ChoiceParamDescriptor* param = desc.defineChoiceParam(kWritePNGParamBitDepth);
        param->setLabel(kWritePNGParamBitDepthLabel);
        param->setHint(kWritePNGParamBitDepthHint);
        assert(param->getNOptions() == ePNGBitDepthUByte);
        param->appendOption(kWritePNGParamBitDepthUByte);
        assert(param->getNOptions() == ePNGBitDepthUShort);
        param->appendOption(kWritePNGParamBitDepthUShort);
        param->setDefault(0);
        param->setLayoutHint(eLayoutHintNoNewLine);
        if (page) {
            page->addChild(*param);
        }
    }

    {
        BooleanParamDescriptor* param = desc.defineBooleanParam(kWritePNGParamDither);
        param->setLabel(kWritePNGParamDitherLabel);
        param->setHint(kWritePNGParamDitherHint);
        param->setDefault(true);
        if (page) {
            page->addChild(*param);
        }
    }

    describeICCProfileParams(desc, page);

    {
        PushButtonParamDescriptor* param = desc.definePushButtonParam(kParamLibraryInfo);
        param->setLabelAndHint(kParamLibraryInfoLabel);
        if (page) {
            page->addChild(*param);
        }
    }

    GenericWriterDescribeInContextEnd(desc, context, page);
} // WritePNGPluginFactory::describeInContext

/** @brief The create instance function, the plugin must return an object derived from the \ref ImageEffect class */
ImageEffect*
WritePNGPluginFactory::createInstance(OfxImageEffectHandle handle,
                                      ContextEnum /*context*/)
{
    WritePNGPlugin* ret = new WritePNGPlugin(handle, _extensions);

    ret->restoreStateFromParams();

    return ret;
}

static WritePNGPluginFactory p(kPluginIdentifier, kPluginVersionMajor, kPluginVersionMinor);
mRegisterPluginFactoryInstance(p)

    OFXS_NAMESPACE_ANONYMOUS_EXIT
