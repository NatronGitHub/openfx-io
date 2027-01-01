/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of openfx-io <https://github.com/NatronGitHub/openfx-io>,
 * (C) 2018-2026 The Natron Developers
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
 * OFX oiio Writer plugin.
 * Writes an image using the OpenImageIO library.
 */

#include <algorithm> // std::any_of(), std::find(), std::replace()
#include <array>
#include <atomic>
#include <cerrno>
#include <cfloat> // DBL_MAX
#include <charconv> // std::from_chars()
#include <climits> // INT_MAX
#include <cstdint>
#include <cstdio>
#include <cstdlib> // std::getenv()
#include <cstring> // std::memcpy(), std::strlen()
#include <ctime> // std::strftime(), gmtime_r(), gmtime_s()
#include <iterator> // std::begin(), std::end(), std::size()
#include <limits>
#include <list>
#include <map>
#include <memory>
#include <mutex> // std::call_once()
#include <optional>
#include <set>
#include <sstream>
#include <system_error> // std::generic_category()

#include "ofxsMacros.h"

#include "OIIOGlobal.h"
// clang-format off
GCC_DIAG_OFF(unused-parameter)
#include <OpenImageIO/imageio.h>
#include <OpenImageIO/filesystem.h>
#include <OpenImageIO/imagebuf.h>
#include <OpenImageIO/imagebufalgo.h>
#include <OpenImageIO/strutil.h>
GCC_DIAG_ON(unused-parameter)
// clang-format on

#include "GenericOCIO.h"
#include "GenericWriter.h"
#include "ICCProfile.h"

#include <ofxsCoords.h>
#include <ofxsMultiPlane.h>

using namespace OFX;
using namespace OFX::IO;
#ifdef OFX_IO_USING_OCIO
namespace OCIO = OCIO_NAMESPACE;
#endif
OIIO_NAMESPACE_USING

using std::map;
using std::string;
using std::stringstream;
using std::vector;

OFXS_NAMESPACE_ANONYMOUS_ENTER

#define kPluginName "WriteOIIO"
#define kPluginGrouping "Image/Writers"
#define kPluginDescription "Write images using OpenImageIO."
#define kPluginIdentifier "fr.inria.openfx.WriteOIIO"
#define kPluginVersionMajor 1 // Incrementing this number means that you have broken backwards compatibility of the plug-in.
#define kPluginVersionMinor 7 // Increment this when you have fixed a bug or made it faster.
#define kPluginEvaluation 91 // plugin quality from 0 (bad) to 100 (perfect) or -1 if not evaluated

#define kSupportsRGBA true
#define kSupportsRGB true
#define kSupportsXY true
#define kSupportsAlpha true

#define kParamBitDepth "bitDepth"
#define kParamBitDepthLabel "Bit Depth"
#define kParamBitDepthHint \
    "Number of bits per sample in the file [TIFF,DPX,TGA,DDS,ICO,IFF,PNM,PIC]."

#define kParamBitDepthOptionAuto "auto", "Guess from the output format", "auto"
//#define kParamBitDepthNone     "none"
#define kParamBitDepthOption8 "8i", "8  bits integer", "8i"
#define kParamBitDepthOption10 "10i", "10 bits integer", "10i"
#define kParamBitDepthOption12 "12i", "12 bits integer", "12i"
#define kParamBitDepthOption16 "16i", "16 bits integer", "16i"
#define kParamBitDepthOption16f "16f", "16 bits floating point", "16f"
#define kParamBitDepthOption32 "32i", "32 bits integer", "32i"
#define kParamBitDepthOption32f "32f", "32 bits floating point", "32f"
#define kParamBitDepthOption64 "64i", "64 bits integer", "64i"
#define kParamBitDepthOption64f "64f", "64 bits floating point", "64f"

enum ETuttlePluginBitDepth {
    eTuttlePluginBitDepthAuto = 0,
    eTuttlePluginBitDepth8,
    eTuttlePluginBitDepth10,
    eTuttlePluginBitDepth12,
    eTuttlePluginBitDepth16,
    eTuttlePluginBitDepth16f,
    eTuttlePluginBitDepth32,
    eTuttlePluginBitDepth32f,
    eTuttlePluginBitDepth64,
    eTuttlePluginBitDepth64f
};

enum ETuttlePluginComponents {
    eTuttlePluginComponentsAuto = 0,
    eTuttlePluginComponentsGray,
    eTuttlePluginComponentsRGB,
    eTuttlePluginComponentsRGBA
};

#define kParamOutputQuality "quality"
#define kParamOutputQualityLabel "Quality"
#define kParamOutputQualityHint \
    "Indicates the quality of compression to use (0-100), for those plugins and compression methods that allow a variable amount of compression, with higher numbers indicating higher image fidelity. [JPEG, JPEG XL (100 is lossless), TIFF w/ JPEG comp., WEBP]"
#define kParamOutputQualityDefault 100

#define kParamOutputDWACompressionLevel "dwaCompressionLevel"
#define kParamOutputDWACompressionLevelLabel "DWA Compression Level"
#define kParamOutputDWACompressionLevelHint \
    "Amount of compression when using Dreamworks DWAA or DWAB compression options. These lossy formats are variable in quality and can minimize the compression artifacts. Higher values will result in greater compression and likewise smaller file size, but increases the chance for artifacts. Values from 45 to 150 are usually correct for production shots, whereas HDR vacation photos could use up to 500. Values below 45 should give no visible imprrovement on photographs. [EXR w/ DWAa or DWAb comp.]"
#define kParamOutputDWACompressionLevelDefault 45

#define kParamOutputZIPCompressionLevel "zipCompressionLevel"
#define kParamOutputZIPCompressionLevelLabel "ZIP Compression Level"
#define kParamOutputZIPCompressionLevelHint \
    "Compression level for zip/deflate compression, on a scale from 1 (fastest, minimal compression) to 9 (slowest, maximal compression) [EXR, TIFF or Zfile w/ zip or zips comp.]"
#define kParamOutputZIPCompressionLevelDefault 4

#define kParamOutputZSTDCompressionLevel "zstdCompressionLevel"
#define kParamOutputZSTDCompressionLevelLabel "ZSTD Compression Level"
#define kParamOutputZSTDCompressionLevelHint \
    "Compression level for Zstandard compression, on a scale from 1 (fastest, minimal compression) to 22 (slowest, maximal compression). Needs OpenImageIO >= 3.2.1. [EXR w/ ZSTD comp.]"
#define kParamOutputZSTDCompressionLevelDefault 5

// the range and default of OpenEXR 3.5 (MIN/MAX_LOSSY_HTJ2K_QUALITY in OpenEXRCore/internal_ht_quality.h, the default
// in OpenEXRCore/base.c), which OpenImageIO passes on (v3.2.1.0 exroutput.cpp:1088-1090: 110 for a quality out of
// 1..150). An int: OpenImageIO decodes "lj2k:N" as an int (decode_compression_metadata(), v3.2.1.0
// exroutput.cpp:1039-1041), so a fractional value could not reach OpenEXR. The 90..110 recommendation is OpenImageIO's
// (v3.2.1.0 exroutput.cpp:1083-1087).
#define kParamOutputLJ2KQuality "lj2kQuality"
#define kParamOutputLJ2KQualityLabel "LJ2K Quality"
#define kParamOutputLJ2KQualityHint \
    "Quality of the lossy HTJ2K (lj2k) compression, from 1 (smallest files) to 150 (best quality, largest files). Values below 97 are the JPEG 2000 Qfactor for 8-bit images; 97 to 150 extend it for higher bit depths. The default, 110, is OpenEXR's; OpenImageIO recommends 90 to 110 for a balance of quality and size. Needs OpenImageIO 3.2.1 or later, built with OpenEXR 3.5 or later. [EXR w/ lj2k comp.]"
#define kParamOutputLJ2KQualityMin 1
#define kParamOutputLJ2KQualityMax 150
#define kParamOutputLJ2KQualityDefault 110

#define kParamOutputLineOrder "lineOrder"
#define kParamOutputLineOrderLabel "Line Order"
#define kParamOutputLineOrderHint "Order in which the scanlines (or tiles) are stored in the file. Only matters for downstream tools that depend on the storage order; the image itself is the same. [EXR]"

#define kParamOutputLineOrderOptionIncreasingY "increasingY", "First scanline stored in the file is the top of the image (lowest y in the EXR data window). This is the default.", "increasingY"
#define kParamOutputLineOrderOptionDecreasingY "decreasingY", "First scanline stored in the file is the bottom of the image (highest y in the EXR data window). Requires OpenImageIO 2.6.2 or later.", "decreasingY"
// randomY: the lineOrder written in the header of a tiled EXR file (and of a texture, which is tiled), for readers
// that expect it. OpenImageIO writes it only in a tiled file, and writes a scan-line file as increasingY (OpenImageIO
// 3.2.3 exroutput.cpp:1357-1368). It says that the tiles may be in any order; WriteOIIO writes them from top to bottom.
#define kParamOutputLineOrderOptionRandomY "randomY", "Tiled files and textures only: the header says that the tiles may be stored in any order (they are still written from top to bottom). A scan-line file is written increasingY.", "randomY"

enum EParamLineOrder {
    eParamLineOrderIncreasingY = 0,
    eParamLineOrderDecreasingY,
    eParamLineOrderRandomY
};

#define kParamOutputOrientation "orientation"
#define kParamOutputOrientationLabel "Orientation"
#define kParamOutputOrientationHint                                                     \
    "The orientation of the image data [DPX,TIFF,JPEG,HDR,FITS].\n"                     \
    "By default, image pixels are ordered from the top of the display to the bottom, "  \
    "and within each scanline, from left to right (i.e., the same ordering as English " \
    "text and scan progression on a CRT). But the \"Orientation\" parameter can "       \
    "suggest that it should be displayed with a different orientation, according to "   \
    "the TIFF/EXIF conventions."
/*
   TIFF defines these values:

   1 = The 0th row represents the visual top of the image, and the 0th column represents the visual left-hand side.
   2 = The 0th row represents the visual top of the image, and the 0th column represents the visual right-hand side.
   3 = The 0th row represents the visual bottom of the image, and the 0th column represents the visual right-hand side.
   4 = The 0th row represents the visual bottom of the image, and the 0th column represents the visual left-hand side.
   5 = The 0th row represents the visual left-hand side of the image, and the 0th column represents the visual top.
   6 = The 0th row represents the visual right-hand side of the image, and the 0th column represents the visual top.
   7 = The 0th row represents the visual right-hand side of the image, and the 0th column represents the visual bottom.
   8 = The 0th row represents the visual left-hand side of the image, and the 0th column represents the visual bottom.
 */
#define kParamOutputOrientationNormal "normal", "normal (top to bottom, left to right)", "normal"
#define kParamOutputOrientationFlop "flop", "flipped horizontally (top to bottom, right to left)", "flop"
#define kParamOutputOrientationR180 "180", "rotate 180deg (bottom to top, right to left)", "180"
#define kParamOutputOrientationFlip "flip", "flipped vertically (bottom to top, left to right)", "flip"
#define kParamOutputOrientationTransposed "transposed", "transposed (left to right, top to bottom)", "transposed"
#define kParamOutputOrientationR90Clockwise "90clockwise", "rotated 90deg clockwise (right to left, top to bottom)", "90clockwise"
#define kParamOutputOrientationTransverse "transverse", "transverse (right to left, bottom to top)", "transverse"
#define kParamOutputOrientationR90CounterClockwise "90counter-clockwise", "rotated 90deg counter-clockwise (left to right, bottom to top)", "90counter-clockwise"
enum EOutputOrientation {
    eOutputOrientationNormal = 0,
    eOutputOrientationFlop,
    eOutputOrientationR180,
    eOutputOrientationFlip,
    eOutputOrientationTransposed,
    eOutputOrientationR90Clockwise,
    eOutputOrientationTransverse,
    eOutputOrientationR90CounterClockwise,
};

#define kParamOutputCompression "compression"
#define kParamOutputCompressionLabel "Compression"
#define kParamOutputCompressionHint                                                                                            \
    "Compression type [TIFF,EXR,DDS,IFF,SGI,TGA]\n"                                                                            \
    "Indicates the type of compression the file uses. Supported compression modes will vary from format to format. "           \
    "As an example, the TIFF format supports \"none\", \"lzw\", \"ccittrle\", \"zip\" (the default), \"jpeg\", \"packbits\", " \
    "and the EXR format supports \"none\", \"rle\", \"zip\" (the default), \"zips\", \"piz\", \"pxr24\", \"b44\", "            \
    "\"b44a\", \"dwaa\", \"dwab\", \"htj2k256\", \"htj2k32\" (OpenImageIO built with OpenEXR 3.4 or later), "                  \
    "\"zstd\" and \"lj2k\" (lossy HTJ2K; OpenImageIO 3.2.1 or later, built with OpenEXR 3.5 or later). An EXR "                \
    "compression that OpenImageIO does not support falls back to \"zip\". The DWA, ZIP and ZSTD Compression Level "            \
    "parameters set the level of the dwaa/dwab, zip/zips and zstd compressions, and LJ2K Quality the quality of the lj2k "     \
    "compression."

#define kParamOutputCompressionOptionAuto "default", "Guess from the output format", "default"
#define kParamOutputCompressionOptionNone "none", "No compression [EXR, TIFF, IFF]", "none"
#define kParamOutputCompressionOptionZip "zip", "Zlib/Deflate compression (lossless) [EXR, TIFF, Zfile]", "zip"
#define kParamOutputCompressionOptionZips "zips", "Zlib compression (lossless), one scan line at a time [EXR]", "zips"
#define kParamOutputCompressionOptionRle "rle", "Run Length Encoding (lossless) [DPX, IFF, EXR, TGA, RLA]", "rle"
#define kParamOutputCompressionOptionPiz "piz", "Piz-based wavelet compression [EXR]", "piz"
#define kParamOutputCompressionOptionPxr24 "pxr24", "Lossy 24bit float compression [EXR]", "pxr24"
#define kParamOutputCompressionOptionB44 "b44", "Lossy 4-by-4 pixel block compression, fixed compression rate [EXR]", "b44"
#define kParamOutputCompressionOptionB44a "b44a", "Lossy 4-by-4 pixel block compression, flat fields are compressed more [EXR]", "b44a"
#define kParamOutputCompressionOptionDWAa "dwaa", "lossy DCT based compression, in blocks of 32 scanlines. More efficient for partial buffer access. [EXR]", "dwaa"
#define kParamOutputCompressionOptionDWAb "dwab", "lossy DCT based compression, in blocks of 256 scanlines. More efficient space wise and faster to decode full frames than DWAA. [EXR]", "dwab"
#define kParamOutputCompressionOptionHTJ2K256 "htj2k256", "JPEG 2000 lossless coding, in blocks of 256 scanlines and using the High-Throughput (HT) block coder. Offers both speed and high-coding efficiency. Requires OpenImageIO built with OpenEXR >= 3.4, falls back to zip otherwise. [EXR]", "htj2k256"
#define kParamOutputCompressionOptionHTJ2K32 "htj2k32", "JPEG 2000 lossless coding, in blocks of 32 scanlines and using the High-Throughput (HT) block coder. Offers both speed and high-coding efficiency. Requires OpenImageIO built with OpenEXR >= 3.4, falls back to zip otherwise. [EXR]", "htj2k32"
#define kParamOutputCompressionOptionZSTD "zstd", "Zstandard compression (lossless). Requires OpenImageIO >= 3.2.1 built with OpenEXR >= 3.5, falls back to zip otherwise. [EXR]", "zstd"
#define kParamOutputCompressionOptionLJ2K "lj2k", "High-Throughput JPEG 2000, lossy, in blocks of 256 scanlines. Smaller files than htj2k256, with some loss; LJ2K Quality sets the quality. Requires OpenImageIO >= 3.2.1 built with OpenEXR >= 3.5, falls back to zip otherwise. [EXR]", "lj2k"
#define kParamOutputCompressionOptionLZW "lzw", "Lempel-Ziv Welsch compression (lossless) [TIFF]", "lzw"
#define kParamOutputCompressionOptionCCITTRLE "ccittrle", "CCITT modified Huffman RLE (lossless) [TIFF]", "ccittrle"
#define kParamOutputCompressionOptionJPEG "jpeg", "JPEG [TIFF]", "jpeg"
#define kParamOutputCompressionOptionPACKBITS "packbits", "Macintosh RLE (lossless) [TIFF]", "packbits"

enum EParamCompression {
    eParamCompressionAuto = 0,
    eParamCompressionNone,
    eParamCompressionZip,
    eParamCompressionZips,
    eParamCompressionRle,
    eParamCompressionPiz,
    eParamCompressionPxr24,
    eParamCompressionB44,
    eParamCompressionB44a,
    eParamCompressionDWAa,
    eParamCompressionDWAb,
    eParamCompressionLZW,
    eParamCompressionCCITTRLE,
    eParamCompressionJPEG,
    eParamCompressionPACKBITS,
    // New options must be appended at the end, to keep the index of existing ones, which projects and scripts store
    // (OFX: "Plugins should never reorder existing options"). Where they appear in the menu is set by the order
    // argument of appendOption() (kOfxParamPropChoiceOrder), e.g. to list the EXR options before the TIFF ones.
    eParamCompressionHTJ2K256,
    eParamCompressionHTJ2K32,
    eParamCompressionZSTD,
    eParamCompressionLJ2K,
    eParamCompressionLast = eParamCompressionLJ2K, // the last option: update it when appending one
};

#define kParamTileSize "tileSize"
#define kParamTileSizeLabel "Tile Size"
#define kParamTileSizeHint "Size of a tile in the output file for formats that support tiles. If scan-line based, the whole image will have a single tile. Custom: the Tile Width and Tile Height params."
#define kParamTileSizeOptionScanLineBased "Scan-Line Based", "", "0"
#define kParamTileSizeOption64 "64", "", "64"
#define kParamTileSizeOption128 "128", "", "128"
#define kParamTileSizeOption256 "256", "", "256"
#define kParamTileSizeOption512 "512", "", "512"
#define kParamTileSizeOptionCustom "Custom", "The Tile Width and Tile Height params.", "custom"

// (the options of 1.0 keep their index: Custom is the last)
enum EParamTileSize {
    eParamTileSizeScanLineBased = 0,
    eParamTileSize64,
    eParamTileSize128,
    eParamTileSize256,
    eParamTileSize512,
    eParamTileSizeCustom
};

// #619: a free tile size, also not square (OpenImageIO gives both sizes to the writer, e.g. to OpenEXR's
// TileDescription, OpenImageIO 3.1.17 exroutput.cpp:1017-1021; the dwaa/dwab exception: exroutput.cpp:935-942)
#define kParamTileWidth "tileWidth"
#define kParamTileWidthLabel "Tile Width"
#define kParamTileHeight "tileHeight"
#define kParamTileHeightLabel "Tile Height"
#define kParamTileCustomHint                                                                                           \
    "The width and the height of a tile, in pixels, for Tile Size Custom. A tile may be larger than the image, up to " \
    "the image size rounded up to a multiple of 16, or, for a power of two, up to the smallest power of two that "     \
    "holds the image: a larger one is reduced to it, so that a single-channel DWA EXR keeps its compression. TIFF "    \
    "tiles are multiples of 16 pixels. In EXR, OpenImageIO writes a single-channel image with the dwaa or dwab "       \
    "compression as zip if a tile size is not a power of two, or if both are less than 16."
#define kParamTileCustomDefault 64

// #619: the ACES container of SMPTE ST 2065-4, which OpenImageIO 3.1.7 and later write and check with
// openexr:ACESContainerPolicy (OpenImageIO 3.1.17 exroutput.cpp:290-470, :1022-1040). EXR only: the container is an
// OpenEXR file.
#define kParamACESCompliant "acesCompliant"
#define kParamACESCompliantLabel "ACES Compliant"
#define kParamACESCompliantHint                                                                                  \
    "Write an ACES container (SMPTE ST 2065-4): a single-part, scan-line file of 16-bit half floats without "    \
    "compression, with the ACES AP0 chromaticities and acesImageContainerFlag 1. The image is converted to "     \
    "ACES2065-1 (the colorspace of the OCIO config with the Color Interop ID lin_ap0_scene, else its "           \
    "aces_interchange role; the render fails if there is none), and Output Colorspace, Bit Depth, Compression, " \
    "Tile Size and Parts are not used. The channels are R, G, B and maybe A; a stereo image has the right view " \
    "as R, G, B, A and the left one as left.R, left.G, left.B, left.A, which Hero View right gives. Other "      \
    "channels (e.g. another layer or view), or a Texture Format, fail the render. Requires OpenImageIO 3.1.7 "   \
    "or later. [EXR]"

// #619: the data window shrunk to the pixels that are not 0, as the reference host's autocrop. For the formats that
// store a data window offset (supports("origin")).
#define kParamAutocrop "autocrop"
#define kParamAutocropLabel "Autocrop"
#define kParamAutocropHint                                                                                             \
    "Shrink the data window of the file to the smallest rectangle that holds every pixel with a channel that is not "  \
    "0 (in a single part, those of all its views and layers; with Parts, those of each part). The display window "     \
    "stays. An image whose pixels are all 0 is written as its bottom-left pixel. Only for the formats that store the " \
    "position of the data window (e.g. EXR, TIFF, DPX)."

// #619: the names of the channels and the order of the parts, as the reference host writes them. Hero View, Standard
// Layer Names and Truncate Channel Names are EXR-only: only the EXR writer holds several views in an image, and 31
// bytes is the limit of OpenEXR 1.x. First Part Layer applies to any format that writes several images (Parts).
#define kParamStandardLayerNames "standardLayerNames"
#define kParamStandardLayerNamesLabel "Standard Layer Names"
#define kParamStandardLayerNamesHint                                                                                \
    "In a single part with several views, name the channels of a view other than the hero view layer.view.channel " \
    "(e.g. depth.right.Z), as OpenEXR's multi-view files do, instead of view.layer.channel (right.depth.Z). [EXR]"
#define kParamTruncateChannelNames "truncateChannelNames"
#define kParamTruncateChannelNamesLabel "Truncate Channel Names"
#define kParamTruncateChannelNamesHint                                                                                  \
    "Cut the channel names to 31 bytes, the limit of OpenEXR 1.x readers. Names that become the same fail the render. " \
    "[EXR]"
#define kParamHeroView "heroView"
#define kParamHeroViewLabel "Hero View"
#define kParamHeroViewHint                                                                                           \
    "In a single part with several views, the view whose channels have no view name (e.g. R, G, B), and that comes " \
    "first in the multiView attribute. First View: the first view written. [EXR]"
#define kParamHeroViewOptionFirst "First View"
#define kParamFirstPart "firstPart"
#define kParamFirstPartLabel "First Part Layer"
#define kParamFirstPartHint                                                                                         \
    "With Parts Split Views,Layers, the layer whose parts come first in the file (e.g. depth; rgba for the colour " \
    "layer), followed by the other layers in alphanumeric order, as the reference host writes them. Empty: the "    \
    "colour layer first, then the others in the order of the input. A layer that is not written fails the render."

#define kParamOutputTextureformat "textureFormat"
#define kParamOutputTextureformatLabel "Texture Format"
#define kParamOutputTextureformatHint                                                                                      \
    "Write the image as a tiled, MIP-mapped texture, as made by OpenImageIO's maketx. "                                    \
    "Only available for the formats that OpenImageIO writes with tiles and MIP-map levels, with a single layer and view. " \
    "Uses the Tile Size param (64x64 if scan-line based). Each level is half the size of the previous one, rounded "     \
    "down (in EXR, MIP-map levels with the round-down rounding mode)."                                                   \
    " [EXR, TIFF]"
// (OpenImageIO's make_texture() writes EXR textures with MIP-map levels rounded down, whatever the spec says,
// OpenImageIO 3.2.3 maketexture.cpp:726-734, and halves each level, :854-857; it has no RIP-map levels and no
// cube-face environment maps: maketx's --envcube is not implemented, maketx.cpp:339, and MakeTextureMode has no such
// mode, imagebufalgo.h:2524-2531. The EXR writer writes the tiles of a level only at the levels (n, n),
// exroutput.cpp:2093-2102, so it can't write the other levels of a RIP-map at all. It does write round-up levels and
// cube-face environment maps whose levels the caller makes and appends, exroutput.cpp:1211-1242 and :740-760, but
// WriteOIIO would then have to make and filter every level itself, instead of make_texture().)
#define kParamOutputTextureformatOptionNone "None", "Write a regular image.", "none"
#define kParamOutputTextureformatOptionPlain "Plain Texture", "Ordinary MIP-mapped 2D texture (maketx default).", "texture"
#define kParamOutputTextureformatOptionLatLong "LatLong Environment", "MIP-mapped latitude-longitude environment map (maketx --envlatl).", "envlatl"
#define kParamOutputTextureformatOptionShadow "Shadow", "Shadow map (maketx --shadow).", "shadow"

enum EParamTextureformat {
    eParamTextureformatNone = 0,
    eParamTextureformatPlain,
    eParamTextureformatLatLong,
    eParamTextureformatShadow
};

// #81, #835: the "wrapmodes" attribute of a texture, "s,t", which tells a renderer how to look it up outside of its
// image (OpenImageIO's TextureSystem, and maketx --swrap and --twrap); not shown for LatLong, for which make_texture()
// writes periodic,clamp (OpenImageIO 3.1.17 maketexture.cpp:1641-1643)
#define kParamOutputWrapModeS "wrapModeS"
#define kParamOutputWrapModeSLabel "Wrap Mode S"
#define kParamOutputWrapModeSHint                                                                                     \
    "How a renderer that reads the texture looks it up left and right of the image (s, the horizontal direction: the " \
    "first mode of the \"wrapmodes\" attribute of the file, as maketx --swrap writes it). Textures whose data window " \
    "is not the display window are written with black,black unless each mode is clamp or black. [EXR, TIFF textures]"
#define kParamOutputWrapModeT "wrapModeT"
#define kParamOutputWrapModeTLabel "T"
#define kParamOutputWrapModeTHint                                                                                   \
    "How a renderer that reads the texture looks it up above and below the image (t, the vertical direction: the "   \
    "second mode of the \"wrapmodes\" attribute of the file, as maketx --twrap writes it). Textures whose data "    \
    "window is not the display window are written with black,black unless each mode is clamp or black. [EXR, TIFF " \
    "textures]"
// (the option IDs are the wrap mode names of the "wrapmodes" attribute)
#define kWrapModeBlack "black"
#define kWrapModeClamp "clamp"
#define kWrapModePeriodic "periodic"
#define kWrapModeMirror "mirror"
#define kParamOutputWrapModeOptionBlack "Black", "Black outside of the image (the default).", kWrapModeBlack
#define kParamOutputWrapModeOptionClamp "Clamp", "The edge pixels are repeated.", kWrapModeClamp
#define kParamOutputWrapModeOptionPeriodic "Periodic", "The image is tiled.", kWrapModePeriodic
#define kParamOutputWrapModeOptionMirror "Mirror", "The image is tiled, every other copy mirrored.", kWrapModeMirror

enum EParamWrapMode {
    eParamWrapModeBlack = 0,
    eParamWrapModeClamp,
    eParamWrapModePeriodic,
    eParamWrapModeMirror
};

// #81: metadata attributes, given to OpenImageIO as attributes of the ImageSpec (as oiiotool --attrib does), so that
// each writer stores those that its format can hold
#define kParamOutputMetadata "metadata"
#define kParamOutputMetadataLabel "Metadata"
#define kParamOutputMetadataHint                                                                                   \
    "Metadata attributes written to the file, for example:\n"                                                      \
    "Artist = Jane Doe\n"                                                                                          \
    "float[3] whitePoint = 0.31 0.33 1\n"                                                                          \
    "One attribute per line, \"name = value\" or \"type name = value\"; a line that starts with # is a comment. "  \
    "The type is an OpenImageIO type: int, float, double, string, matrix, vector, color, point, normal, rational " \
    "(also written a/b), box2i, or an array such as float[3]; a value has exactly the numbers of its type, "       \
    "written in decimal and separated by blanks or commas. A SMPTE time code is \"timecode smpte:TimeCode = "      \
    "hh:mm:ss:ff\" (hh:mm:ss;ff for drop frame; frames below 30), and a key code \"keycode smpte:KeyCode =\" and " \
    "its 7 numbers (film manufacturer code, film type, prefix, count, perforation offset, perforations per "       \
    "frame, perforations per count). OpenEXR stores both; DPX the time code and part of the key code. Without a "  \
    "type, the value is an int, a float or a string, from how it reads (as with oiiotool --attrib; nan and inf "   \
    "are strings). Each format stores the attributes it can hold (OpenEXR: most of them, e.g. numbers, strings, "  \
    "vectors, matrices, rationals; other formats: their standard ones, e.g. ImageDescription, Artist, Copyright, " \
    "Exif:*) and ignores the others. A name that the format itself defines (e.g. OpenEXR's version, "              \
    "chromaticities) must have that format's type, or it is dropped or converted. The names that this plug-in "    \
    "writes from its other params (compression, CompressionQuality, Orientation, PixelAspectRatio, ICCProfile, "   \
    "multiView, view, openexr:lineOrder, textureformat, dataWindow, displayWindow, and wrapmodes in a texture), "   \
    "the proxy scale that it writes at a render scale other than 1 (" kIOProxyScaleAttribute "), and the names "    \
    "that start with oiio: or maketx: (instructions to OpenImageIO) are refused. wrapmodes, the standard OpenEXR "   \
    "attribute of the wrap modes of a texture map (e.g. \"wrapmodes = clamp,periodic\"), can be set on an image "    \
    "that is not a texture. A line that can't be read fails the render, with its line number.\n"                     \
    "EXR and TIFF files hold the time of the render as DateTime, unless it is given here (DateTime = YYYY:MM:DD "    \
    "HH:MM:SS) or the environment variable SOURCE_DATE_EPOCH gives it (in seconds since 1970-01-01 00:00:00 UTC, "   \
    "written in UTC), so that a file doesn't depend on when it is rendered. The other formats that can store "       \
    "DateTime have it only if it is given in one of these ways."

static string addMetadataAttributes(const string& text, bool texture, ImageSpec* spec);

#define kParamOutputChannels kNatronOfxParamOutputChannels
#define kParamOutputChannelsChoice kParamOutputChannels "Choice"
#define kParamOutputChannelsLabel "Layer(s)"
#define kParamOutputChannelsHint "Select the layer to write to the file. To write all layers, check \"All Planes\" instead. " \
                                 "It is not yet possible to append a layer to an existing file."

#define kParamPartsSplitting "partSplitting"
#define kParamPartsSplittingLabel "Parts"
#define kParamPartsSplittingHint "Defines whether to separate views/layers in different EXR parts or not. " \
                                 "Note that multi-part files are only supported by OpenEXR >= 2"

#define kParamPartsSinglePart kParamPartsSinglePartOption, kParamPartsSinglePartOptionHint, kParamPartsSinglePartOptionEnum
#define kParamPartsSinglePartOption "Single Part"
#define kParamPartsSinglePartOptionHint "All views and layers will be in the same part, ensuring compatibility with OpenEXR 1.x"
#define kParamPartsSinglePartOptionEnum "single"

#define kParamPartsSplitViews kParamPartsSplitViewsOption, kParamPartsSplitViewsOptionHint, kParamPartsSplitViewsOptionEnum
#define kParamPartsSplitViewsOption "Split Views"
#define kParamPartsSplitViewsOptionHint "Each view will have its own part, and each part will contain all layers. This will produce an EXR optimized in size that " \
                                        "can be opened only with applications supporting OpenEXR 2"
#define kParamPartsSplitViewsOptionEnum "views"

#define kParamPartsSplitViewsLayers kParamPartsSplitViewsLayersOption, kParamPartsSplitViewsLayersOptionHint, kParamPartsSplitViewsLayersOptionEnum
#define kParamPartsSplitViewsLayersOption "Split Views,Layers"
#define kParamPartsSplitViewsLayersOptionHint "Each layer of each view will have its own part. This will produce an EXR optimized for decoding speed that " \
                                              "can be opened only with applications supporting OpenEXR 2"
#define kParamPartsSplitViewsLayersOptionEnum "views_layers"

#define kParamViewsSelector "viewsSelector"
#define kParamViewsSelectorLabel "Views"
#define kParamViewsSelectorHint "Select the views to render. When choosing All, make sure the output filename does not have a %v or %V view " \
                                "pattern in which case each view would be written to a separate file."

#define kParamLibraryInfo "libraryInfo"
#define kParamLibraryInfoLabel "OpenImageIO Info...", "Display information about the underlying library."

static bool gIsMultiplanarV2 = false;

struct WriteOIIOEncodePlanesData;

class WriteOIIOPlugin
    : public GenericWriterPlugin {
    // counts this instance: the first one starts OpenImageIO's thread pool, the last one stops it (OIIOGlobal.h).
    // (A member of this class, constructed before and destroyed after the bodies of its constructor and
    // destructor: the base class doesn't use the pools.)
    OIIOThreadsUser _oiioThreads;

public:
    WriteOIIOPlugin(OfxImageEffectHandle handle, const vector<string>& extensions);

    virtual ~WriteOIIOPlugin();

    virtual void changedParam(const InstanceChangedArgs& args, const string& paramName) OVERRIDE FINAL;
    virtual void getClipPreferences(ClipPreferencesSetter& clipPreferences) OVERRIDE FINAL;
    virtual OfxStatus getClipComponents(const ClipComponentsArguments& args, ClipComponentsSetter& clipComponents) OVERRIDE FINAL;

private:
    virtual LayerViewsPartsEnum getPartsSplittingPreference() const OVERRIDE FINAL;
    virtual int getViewToRender() const OVERRIDE FINAL;
    virtual void checkChoiceParams(std::optional<double> time) OVERRIDE FINAL;
    void checkOutputLayer(double time);
    virtual void onOutputFileChanged(const string& filename, bool setColorSpace) OVERRIDE FINAL;
    virtual void refreshOutputComponentsVisibility() OVERRIDE FINAL;

    /**
     * @brief Does the given filename support alpha channel.
     **/
    virtual bool supportsAlpha(const std::string&) const OVERRIDE FINAL;

    virtual void encode(const string& filename,
                        const OfxTime time,
                        const string& viewName,
                        const float* pixelData,
                        const OfxRectI& bounds,
                        const OfxPointD& renderScale,
                        const float pixelAspectRatio,
                        const int pixelDataNComps,
                        const int pixelDataNCompsStartIndex,
                        const int dstNComps,
                        const int rowBytes) OVERRIDE FINAL
    {
        string rawComps(kFnOfxImagePlaneColour);

        switch (dstNComps) {
        case 1:
            rawComps = kOfxImageComponentAlpha;
            break;
        case 3:
            rawComps = kOfxImageComponentRGB;
            break;
        case 4:
            rawComps = kOfxImageComponentRGBA;
            break;
        case 2:
            rawComps = kFnOfxImageComponentMotionVectors;
            break;
        default:
            throwSuiteStatusException(kOfxStatFailed);

            return;
        }

        std::list<string> comps;
        comps.push_back(rawComps);
        EncodePlanesLocalData_RAII data(this);
        map<int, string> viewsToRender;
        viewsToRender[0] = viewName;

        vector<int> packingMapping(dstNComps);
        for (int i = 0; i < dstNComps; ++i) {
            packingMapping[i] = pixelDataNCompsStartIndex + i;
        }

        map<int, OfxRectI> viewsBounds;
        viewsBounds[0] = bounds;

        beginEncodeParts(data.getData(), filename, time, renderScale, pixelAspectRatio, eLayerViewsSinglePart, viewsToRender, comps, false, packingMapping, viewsBounds);
        encodePart(data.getData(), filename, pixelData, pixelDataNComps, 0, rowBytes);
        endEncodeParts(data.getData());
    }

    virtual void encodePart(void* user_data, const string& filename, const float* pixelData, int pixelDataNComps, int planeIndex, int rowBytes) OVERRIDE FINAL;
    virtual void beginEncodeParts(void* user_data,
                                  const string& filename,
                                  OfxTime time,
                                  const OfxPointD& renderScale,
                                  float pixelAspectRatio,
                                  LayerViewsPartsEnum partsSplitting,
                                  const map<int, string>& viewsToRender,
                                  const std::list<string>& planes,
                                  const bool packingRequired,
                                  const vector<int>& packingMapping,
                                  const map<int, OfxRectI>& viewsBounds) OVERRIDE FINAL;
    int setPartWindows(const ImageOutput& output, const OfxRectI& display, const OfxRectI& bounds, ImageSpec& spec);
    // Removes the existing file, just before openOutput() writes it (not a texture: see writePart()).
    void removeExistingFile(const string& filename);
    // Opens data.output with the parts of data.specs, in the order of data.fileOrder, after removeExistingFile().
    void openOutput(WriteOIIOEncodePlanesData& data);
    // Writes the image of a part (firstRow is its top row) with spec, the spec of the part in the file; the part at
    // index fileIndex of the file, which is opened first if it is not the first part.
    void writePart(WriteOIIOEncodePlanesData& data, int fileIndex, const ImageSpec& spec, const char* firstRow, stride_t xStride, stride_t yStride);

    void endEncodeParts(void* user_data) OVERRIDE FINAL;

    virtual void* allocateEncodePlanesUserData() OVERRIDE FINAL;
    virtual void destroyEncodePlanesUserData(void* data) OVERRIDE FINAL;
    virtual void beginEncode(const string& filename, const OfxRectI& rodPixel, float pixelAspectRatio, const BeginSequenceRenderArguments& args) OVERRIDE FINAL;
    virtual void endEncode(const EndSequenceRenderArguments& args) OVERRIDE FINAL;
    virtual bool isImageFile(const string& fileExtension) const OVERRIDE FINAL;
    virtual PreMultiplicationEnum getExpectedInputPremultiplication() const OVERRIDE FINAL { return eImagePreMultiplied; }

    virtual bool displayWindowSupportedByFormat(const string& filename) const OVERRIDE FINAL;

    // fileChanged: the file name changed, or the instance is new (or loaded). Only then is Views shown or hidden from
    // the format: after these, Natron hides it for a %v or %V view pattern (Node::refreshViewsSelectorVisibility()),
    // which it replaces in the file name that the plug-in gets, so the other refreshes leave Views as it is (they
    // only hide it when there is no format). While Views is shown, getViewToRender() follows it, which with All
    // would write every view into the file of view 0.
    void refreshParamsVisibility(const string& filename, bool fileChanged);

    void refreshCheckboxesLabels();

private:
    // #619: true if ACES Compliant is checked, and shown (an EXR file, and an OpenImageIO that writes the container)
    bool writesACESContainer() const { return !_acesCompliant->getIsSecret() && _acesCompliant->getValue(); }

    // the Texture Format of a file written by output: None if its format can't write textures
    EParamTextureformat getTextureformat(const ImageOutput& output) const;
    // Sets the error of the last failed call on data.output (and the write error of data.file, if any) as the
    // persistent message, and fails the render.
    [[noreturn]] void reportOutputError(const WriteOIIOEncodePlanesData& data);
    static string outputError(const WriteOIIOEncodePlanesData& data);
    // Sets "Cannot write filename: error" as the persistent message, and fails the render.
    [[noreturn]] void reportWriteError(const string& filename, const string& error);
    // #378: returns call(), a call to OpenImageIO that writes filename; if it throws a std::exception, sets its message
    // as the persistent message and fails the render. OpenImageIO's JPEG 2000 writer, with OpenJPH (htj2k compressions,
    // and .j2c files), lets OpenJPH's std::runtime_error ("ojph error") through on a write error, e.g. a full disk
    // (OpenImageIO 3.1.17 jpeg2000output.cpp:386-392, OpenJPH 0.33.0 ojph_codestream_local.cpp:1174), and when the
    // file can't be created (jpeg2000output.cpp:818-819). Uncaught, it failed the render without a message, or ended a
    // host that doesn't catch it (oiiotool aborts).
    template <class Call>
    bool callOIIO(const string& filename,
                  Call&& call)
    {
        try {
            return call();
        } catch (const std::exception& e) {
            reportWriteError(filename, e.what());
        }
    }

    ChoiceParam* _bitDepth;
    IntParam* _quality;
    DoubleParam* _dwaCompressionLevel;
    IntParam* _zipCompressionLevel;
    IntParam* _zstdCompressionLevel;
    IntParam* _lj2kQuality;
    ChoiceParam* _lineOrder;
    ChoiceParam* _orientation;
    ChoiceParam* _compression;
    ChoiceParam* _textureformat;
    ChoiceParam* _wrapModeS;
    ChoiceParam* _wrapModeT;
    StringParam* _metadata;
    ChoiceParam* _tileSize;
    IntParam* _tileWidth;
    IntParam* _tileHeight;
    BooleanParam* _acesCompliant;
    BooleanParam* _autocrop;
    ChoiceParam* _outputLayers;
    ChoiceParam* _parts;
    ChoiceParam* _views;
    BooleanParam* _standardLayerNames;
    BooleanParam* _truncateChannelNames;
    ChoiceParam* _heroView;
    StringParam* _firstPart;
    ICCProfileParams _icc; // Embed ICC Profile (#82)
    std::list<string> _currentInputComponents;
    std::list<string> _availableViews;
    // the compression ("zstd" or "lj2k") that a file of this sequence render was written with as zip (#171), or NULL:
    // set by endEncodeParts() (on render threads), reset by beginEncode() and taken by endEncode()
    // (beginSequenceRender and endSequenceRender, while no frame of the sequence renders)
    std::atomic<const char*> _compressionWrittenAsZip { nullptr };
    // the writer of a file of this sequence render whose alpha channel was dropped (no alpha in the writer), e.g.
    // "pnm writer (.pfm)", or empty: set by endEncodeParts(), reset by beginEncode() and taken by endEncode(), as
    // _compressionWrittenAsZip, under _alphaDroppedMutex
    std::mutex _alphaDroppedMutex;
    string _alphaDroppedWriter;
};

WriteOIIOPlugin::WriteOIIOPlugin(OfxImageEffectHandle handle,
                                 const vector<string>& extensions)
    : GenericWriterPlugin(handle, extensions, kSupportsRGBA, kSupportsRGB, kSupportsXY, kSupportsAlpha)
    , _bitDepth(NULL)
    , _quality(NULL)
    , _dwaCompressionLevel(NULL)
    , _zipCompressionLevel(NULL)
    , _zstdCompressionLevel(NULL)
    , _lj2kQuality(NULL)
    , _lineOrder(NULL)
    , _orientation(NULL)
    , _compression(NULL)
    , _textureformat(NULL)
    , _wrapModeS(NULL)
    , _wrapModeT(NULL)
    , _metadata(NULL)
    , _tileSize(NULL)
    , _tileWidth(NULL)
    , _tileHeight(NULL)
    , _acesCompliant(NULL)
    , _autocrop(NULL)
    , _outputLayers(NULL)
    , _parts(NULL)
    , _views(NULL)
    , _standardLayerNames(NULL)
    , _truncateChannelNames(NULL)
    , _heroView(NULL)
    , _firstPart(NULL)
#ifdef OFX_IO_USING_OCIO
    , _icc(*this, _ocio.get())
#else
    , _icc(*this, nullptr)
#endif
    , _currentInputComponents()
    , _availableViews()
{

    _bitDepth = fetchChoiceParam(kParamBitDepth);
    _quality = fetchIntParam(kParamOutputQuality);
    _dwaCompressionLevel = fetchDoubleParam(kParamOutputDWACompressionLevel);
    _zipCompressionLevel = fetchIntParam(kParamOutputZIPCompressionLevel);
    _zstdCompressionLevel = fetchIntParam(kParamOutputZSTDCompressionLevel);
    _lj2kQuality = fetchIntParam(kParamOutputLJ2KQuality);
    _orientation = fetchChoiceParam(kParamOutputOrientation);
    _compression = fetchChoiceParam(kParamOutputCompression);
    _lineOrder = fetchChoiceParam(kParamOutputLineOrder);
    _textureformat = fetchChoiceParam(kParamOutputTextureformat);
    _wrapModeS = fetchChoiceParam(kParamOutputWrapModeS);
    _wrapModeT = fetchChoiceParam(kParamOutputWrapModeT);
    _metadata = fetchStringParam(kParamOutputMetadata);
    _tileSize = fetchChoiceParam(kParamTileSize);
    _tileWidth = fetchIntParam(kParamTileWidth);
    _tileHeight = fetchIntParam(kParamTileHeight);
    _acesCompliant = fetchBooleanParam(kParamACESCompliant);
    _autocrop = fetchBooleanParam(kParamAutocrop);
    if (gIsMultiplanarV2) {
        _outputLayers = fetchChoiceParam(kParamOutputChannels);

        {
            FetchChoiceParamOptions args = FetchChoiceParamOptions::createFetchChoiceParamOptionsForOutputPlane(/*keepMissingOption=*/true);
            args.dependsClips.push_back(_inputClip);
            // When the input loses the selected layer, the menu keeps it (it would otherwise move to another layer,
            // which the render would write instead), and the render fails (checkOutputLayer()). So does a project or a
            // preset loaded while its input already lacks the layer, on a host that gives the saved option to a menu
            // described with keepsMissingOption (Natron's kNatronOfxParamPropChoiceKeepsMissingOption,
            // describeInContext()); other hosts have replaced it before the menu is built. The kept layer stays
            // selected only if the host selects the same option name again after the options change, as Natron 2.5.0
            // and 2.6 do (see FetchChoiceParamOptions::keepMissingOption).
            fetchDynamicMultiplaneChoiceParameter(kParamOutputChannels, args);
        }
        onAllParametersFetched();
        _parts = fetchChoiceParam(kParamPartsSplitting);
        _views = fetchChoiceParam(kParamViewsSelector);
        _standardLayerNames = fetchBooleanParam(kParamStandardLayerNames);
        _truncateChannelNames = fetchBooleanParam(kParamTruncateChannelNames);
        _heroView = fetchChoiceParam(kParamHeroView);
        _firstPart = fetchStringParam(kParamFirstPart);
    }

    string filename;
    _fileParam->getValue(filename);
    refreshParamsVisibility(filename, /*fileChanged=*/true);
#ifdef OFX_IO_USING_OCIO
    // #619: ACES Compliant converts to ACES2065-1, whatever the Output Colorspace
    _ocio->setOutputForcedToACES2065_1([this](double /*time*/) { return writesACESContainer(); });
    _ocio->refreshInputAndOutputState(0);
#endif
}

WriteOIIOPlugin::~WriteOIIOPlugin()
{
}

namespace {
static bool
hasListChanged(const std::list<string>& oldList,
               const std::list<string>& newList)
{
    if (oldList.size() != newList.size()) {
        return true;
    }

    std::list<string>::const_iterator itNew = newList.begin();
    for (std::list<string>::const_iterator it = oldList.begin(); it != oldList.end(); ++it, ++itNew) {
        if (*it != *itNew) {
            return true;
        }
    }

    return false;
}
}

// The version of the OpenEXR library of OpenImageIO, e.g. "3.5.4" from "openexr:OpenEXR 3.5.4" in its "library_list"
// attribute (OIIO v3.2.1.0 exroutput.cpp:295-298, openexr_imageio_library_version()); empty if it is not there.
static string
oiioOpenEXRVersion()
{
    const string libs = OIIO::get_string_attribute("library_list");
    const string key = "openexr:OpenEXR ";
    const size_t pos = libs.find(key);
    if (pos == string::npos) {
        return string();
    }
    const size_t begin = pos + key.size();

    return libs.substr(begin, libs.find(';', begin) - begin);
}

// #171: true if OpenImageIO writes EXR files with the zstd and lj2k compressions. For a compression that it or its
// OpenEXR does not support, OpenImageIO's EXR writer keeps the default zip compression without an error
// (OpenEXROutput::put_parameter(): `header.compression() = Imf::ZIP_COMPRESSION;  // Default`, exroutput.cpp:1155 in
// OIIO v3.1.7.0, :1317 in v3.2.1.0), and no OpenImageIO API lists the compressions of a format, so this is a version
// check, specific to these two: they need OpenImageIO 3.2.1 at runtime (v3.2.1.0 exroutput.cpp:1348-1350,
// `#ifdef IMF_LJ2K_COMPRESSION`, and :1352-1354, `#ifdef IMF_ZSTD_COMPRESSION`), built with OpenEXR 3.5 or later
// (IMF_LJ2K_COMPRESSION and IMF_ZSTD_COMPRESSION are defined in OpenEXR v3.5.0 ImfCRgbaFile.h:90-91, not in v3.4.0).
static bool
oiioWritesEXRZstdAndLJ2K()
{
    static const bool writes = []() {
        constexpr int kOIIOVersion = 30201; // OpenImageIO 3.2.1
        if (openimageio_version() < kOIIOVersion) {
            return false;
        }
        int major = 0;
        int minor = 0;
        if (std::sscanf(oiioOpenEXRVersion().c_str(), "%d.%d", &major, &minor) != 2) {
            return false;
        }

        return (major > 3) || ((major == 3) && (minor >= 5));
    }();

    return writes;
}

// #619: true if OpenImageIO writes and checks the ACES container of an EXR file (openexr:ACESContainerPolicy, added in
// OpenImageIO 3.1.7, AcademySoftwareFoundation/OpenImageIO#4907); an older one would write the policy as an ordinary
// attribute, and the file without the container's attributes
static bool
oiioWritesACESContainer()
{
    return openimageio_version() >= 30107; // OpenImageIO 3.1.7
}

#ifdef OFX_IO_USING_OCIO
// The Color Interop ID of the color space colorspace in config (ColorSpace::getInteropID()), or an empty string (no
// such color space, or no ID)
static string
ocioInteropID(const OCIO::ConstConfigRcPtr& config,
              const string& colorspace)
{
    if (config) {
        try {
            const OCIO::ConstColorSpaceRcPtr cs = config->getColorSpace(colorspace.c_str());
            const char* interopID = cs ? cs->getInteropID() : nullptr;
            if (interopID) {
                return interopID;
            }
        } catch (const OCIO::Exception&) {
        }
    }

    return string();
}
#endif // OFX_IO_USING_OCIO

static bool canEmbedICCProfile(const ImageOutput& output);

void
WriteOIIOPlugin::changedParam(const InstanceChangedArgs& args,
                              const string& paramName)
{
    if (paramName == kParamLibraryInfo) {
        sendMessage(Message::eMessageMessage, "", oiioLibraryInfo());
    } else if ((paramName == kParamOutputCompression) || (paramName == kParamOutputTextureformat) || (paramName == kParamTileSize)
               || (paramName == kParamACESCompliant) || (paramName == kParamPartsSplitting) || (paramName == kParamViewsSelector)) {
        // (the params of the compression, e.g. Quality, are shown with it, and the Wrap Modes with a Texture Format,
        // whoever sets them: a user edit, or a script, whose change is a plug-in edit in Natron; the constructor sets
        // them for a new or loaded instance)
        string filename;
        _fileParam->getValue(filename);
        refreshParamsVisibility(filename, /*fileChanged=*/false);
#ifdef OFX_IO_USING_OCIO
        if (paramName == kParamACESCompliant) {
            // (the output colorspace is disabled while ACES Compliant forces it, see the constructor)
            GenericOCIO::InstanceChanged ocioInstanceChanged(_ocio.get());
            _ocio->refreshInputAndOutputState(args.time);
        }
#endif
    } else if ((paramName == kParamICCProfileMode) || (paramName == kParamICCProfileSave)) {
        string filename;
        _fileParam->getValue(filename);
        std::unique_ptr<ImageOutput> output = createFormatOutput(filename);
        _icc.changedParam(args, paramName, output && canEmbedICCProfile(*output));
    } else if (paramName == kParamOutputChannels) {
    }

    GenericWriterPlugin::changedParam(args, paramName);

    if ((paramName == kParamOutputMetadata) || (paramName == kParamOutputTextureformat) || (paramName == kOfxImageEffectFileParamName)) {
        // show an error in the text at once, not only at the render, which may come after a long render of the
        // inputs (#81). (After GenericWriterPlugin::changedParam(), which clears the persistent message at each
        // param change, and thus this one once the text is valid.) Also when the file or the Texture Format
        // changes, which decide whether wrapmodes is refused (#835).
        string metadata;
        _metadata->getValue(metadata);
        string filename;
        _fileParam->getValue(filename);
        const std::unique_ptr<ImageOutput> output = createFormatOutput(filename);
        ImageSpec checked;
        const string error = addMetadataAttributes(metadata, output && (getTextureformat(*output) != eParamTextureformatNone), &checked);
        if (!error.empty()) {
            setPersistentMessage(Message::eMessageError, "", error);
        }
    }
}

// Output Components is hidden while the output plane can not be found (e.g. an input that is not connected yet). This
// runs inside GenericWriterPlugin::getClipPreferences(), which then sets the clip preferences and the Process
// checkboxes from it in the same call (#536).
void
WriteOIIOPlugin::refreshOutputComponentsVisibility()
{
    if (!gIsMultiplanarV2) {
        return;
    }
    MultiPlane::ImagePlaneDesc plane;
    OFX::Clip* clip = 0;
    int channelIndex = -1;
    // getClipPreferences has no time: the params are read at the timeline's time
    MultiPlane::MultiPlaneEffect::GetPlaneNeededRetCodeEnum stat = getPlaneNeeded(timeLineGetTime(), _outputLayers->getName(), &clip, &plane, &channelIndex);

    if (stat == MultiPlane::MultiPlaneEffect::eGetPlaneNeededRetCodeFailed) {
        _outputComponents->setIsSecretAndDisabled(true);
        for (int i = 0; i < 4; ++i) {
            _processChannels[i]->setIsSecretAndDisabled(true);
        }
    } else {
        _outputComponents->setIsSecretAndDisabled(false);
    }
}

void
WriteOIIOPlugin::getClipPreferences(ClipPreferencesSetter& clipPreferences)
{
    GenericWriterPlugin::getClipPreferences(clipPreferences);

    if (_views) {
        // Now build the views choice
        std::list<string> views;
        int nViews = getViewCount();
        for (int i = 0; i < nViews; ++i) {
            string view = getViewName(i);
            views.push_back(view);
        }
        if (hasListChanged(_availableViews, views)) {
            _availableViews = views;
            if (_views) {
                _views->resetOptions();
                _views->appendOption("All");
                for (std::list<string>::iterator it = views.begin(); it != views.end(); ++it) {
                    _views->appendOption(*it);
                }
            }
            if (_heroView) {
                _heroView->resetOptions();
                _heroView->appendOption(kParamHeroViewOptionFirst);
                for (const string& view : views) {
                    _heroView->appendOption(view);
                }
            }
            // (Hero View and Standard Layer Names are shown with several views; Views is left as it is, which the host
            // may have hidden for a view pattern in the file name, see refreshParamsVisibility())
            string filename;
            _fileParam->getValue(filename);
            refreshParamsVisibility(filename, /*fileChanged=*/false);
        }
    }
}

OfxStatus
WriteOIIOPlugin::getClipComponents(const ClipComponentsArguments& args,
                                   ClipComponentsSetter& clipComponents)
{
    MultiPlane::ImagePlaneDesc dstPlane;

    OFX::Clip* clip = 0;
    int channelIndex = -1;
    MultiPlane::MultiPlaneEffect::GetPlaneNeededRetCodeEnum stat = getPlaneNeeded(args.time, _outputLayers->getName(), &clip, &dstPlane, &channelIndex);
    if (stat == MultiPlane::MultiPlaneEffect::eGetPlaneNeededRetCodeFailed) {
        // the default, not a failure (#494): the render fails instead, with a message that names the layer
        // (checkOutputLayer()), and doesn't write the default plane in its place. A failure of this action reaches the
        // host (the Support library passes it on), but gains nothing: Natron 2.6 then takes the default planes too
        // (uncached), and Natron 2.5.0 leaves the planes and the pass-through time unset and caches that
        return kOfxStatReplyDefault;
    }

    if (stat == MultiPlane::MultiPlaneEffect::eGetPlaneNeededRetCodeReturnedAllPlanes) {
        vector<string> components;
        _inputClip->getPlanesPresent(&components);
        for (vector<string>::const_iterator it = components.begin(); it != components.end(); ++it) {
            clipComponents.addClipPlane(*_inputClip, *it);
            clipComponents.addClipPlane(*_outputClip, *it);
        }
    } else {
        assert(stat == MultiPlane::MultiPlaneEffect::eGetPlaneNeededRetCodeReturnedPlane);
        std::string ofxComponentsStr = MultiPlane::ImagePlaneDesc::mapPlaneToOFXPlaneString(dstPlane);
        clipComponents.addClipPlane(*_inputClip, ofxComponentsStr);
        clipComponents.addClipPlane(*_outputClip, ofxComponentsStr);
    }
    return kOfxStatOK;
}

int
WriteOIIOPlugin::getViewToRender() const
{
    if (!_views || _views->getIsSecret()) {
        return -2;
    } else {
        int view_i;
        _views->getValue(view_i);
        if ( (view_i < 0) || ( view_i >= _views->getNOptions() ) ) {
            return kGenericWriterViewDefault; // (the default, for a value out of range: checkChoiceParams())
        }

        return view_i - 1;
    }
}

void
WriteOIIOPlugin::checkChoiceParams(std::optional<double> time)
{
    // (read as beginEncodeParts() reads them, with getValue(); the hidden ones are not used, their visibility follows
    // the file name)
    for (ChoiceParam* param : { _bitDepth, _orientation, _compression, _lineOrder, _tileSize, _textureformat, _wrapModeS, _wrapModeT, _parts, _views, _heroView }) {
        if ( param && !param->getIsSecret() ) {
            checkChoiceValue(*this, *param, param->getValue());
        }
    }
    if (time) {
        checkOutputLayer(*time);
    }
    GenericWriterPlugin::checkChoiceParams(time);
}

// Fails the render if the layer selected in Layer(s) is not in the input: the menu keeps a layer that the input lost
// (keepMissingOption), and getPlaneNeeded() fails for it. getClipComponents() then replies the default (see there), so
// the host asks for the colour plane, which would be written in its place. An input that gives no planes at all (a host
// that doesn't list them, or no input) is not checked: the host gives its colour plane, as before. (The planes listed
// now are read here, while getPlaneNeeded() reads those of the last getClipPreferences, which rebuilt the menu: the
// same planes on a host that calls it after each change of its input, as Natron does.)
void
WriteOIIOPlugin::checkOutputLayer(double time)
{
    if (!gIsMultiplanarV2 || !_outputLayers) {
        return;
    }
    vector<string> planesPresent;
    _inputClip->getPlanesPresent(&planesPresent);
    if (planesPresent.empty()) {
        return;
    }
    MultiPlane::ImagePlaneDesc plane;
    OFX::Clip* clip = nullptr;
    int channelIndex = -1;
    if (getPlaneNeeded(time, _outputLayers->getName(), &clip, &plane, &channelIndex) != MultiPlane::MultiPlaneEffect::eGetPlaneNeededRetCodeFailed) {
        return;
    }
    int value = 0;
    _outputLayers->getValueAtTime(time, value);
    string label;
    if ((value >= 0) && (value < _outputLayers->getNOptions())) {
        _outputLayers->getOption(value, label);
    }
    if (label.empty()) {
        // (a value that is not one of the options, as a project or a script can set)
        persistentErrorAndThrow(*this, "No layer is selected in " kParamOutputChannelsLabel " (its value, " + std::to_string(value) + ", is not one of its options): select a layer.");
    }
    persistentErrorAndThrow(*this, "The layer \"" + label + "\" selected in " kParamOutputChannelsLabel " is not in the input: connect an input that has it, or select another layer.");
}

LayerViewsPartsEnum
WriteOIIOPlugin::getPartsSplittingPreference() const
{
    if (!_parts || _parts->getIsSecret() || writesACESContainer()) { // (an ACES container has a single part)
        return eLayerViewsSinglePart;
    }
    int index = _parts->getValue();
    if ( (index < 0) || ( index >= _parts->getNOptions() ) ) {
        return eLayerViewsSinglePart; // (the default, for a value out of range: checkChoiceParams())
    }
    string optionEnum;
    _parts->getEnum(index, optionEnum);
    if (optionEnum.empty()) {
        // for backward compatibility
        string option;
        _parts->getOption(index, option);
        if (option == kParamPartsSinglePartOption) {
            return eLayerViewsSinglePart;
        } else if (option == kParamPartsSplitViewsOption) {
            return eLayerViewsSplitViews;
        } else if (option == kParamPartsSplitViewsLayersOption) {
            return eLayerViewsSplitViewsLayers;
        }

        return eLayerViewsSinglePart;
    } else if (optionEnum == kParamPartsSinglePartOptionEnum) {
        return eLayerViewsSinglePart;
    } else if (optionEnum == kParamPartsSplitViewsOptionEnum) {
        return eLayerViewsSplitViews;
    } else if (optionEnum == kParamPartsSplitViewsLayersOptionEnum) {
        return eLayerViewsSplitViewsLayers;
    }

    return eLayerViewsSinglePart;
}

/**
 * Deduce the best bitdepth when it hasn't been set by the user
 * (by extension: OpenImageIO has no query for the usual bit depth of a format, #335; and not by the format name of the
 * writer, ImageOutput::format_name(): the "pnm" writer writes both PNM files, PPM, PGM and PBM, 8-bit by default here,
 * and PFM files, 32-bit float by default here, from their extension)
 */
static ETuttlePluginBitDepth
getDefaultBitDepth(const string& filepath,
                   ETuttlePluginBitDepth bitDepth)
{
    if (bitDepth != eTuttlePluginBitDepthAuto) {
        return bitDepth;
    }
    string format = Filesystem::extension(filepath);
    Strutil::to_lower(format);
    if ((format == ".exr")) {
        return eTuttlePluginBitDepth16f; // 16f is the most commonly used bit depth in the EXR world
    } else if ((format == ".hdr") || (format == ".rgbe") || (format == ".pfm")) {
        return eTuttlePluginBitDepth32f;
    } else if ((format == ".jpg") || (format == ".jpe") || (format == ".jpeg") || (format == ".jif") || (format == ".jfif") || (format == ".jfi") || (format == ".bmp") || (format == ".dds") || (format == ".ico") || (format == ".pgm") || (format == ".pnm") || (format == ".ppm") || (format == ".pbm") || (format == ".pic") || (format == ".tga") || (format == ".tpic") || (format == ".png")) {
        return eTuttlePluginBitDepth8;
    } else {
        // e.g. dpx, fits, heic, heif, j2k, j2c, jp2, sgi, tif, tiff, webp
        return eTuttlePluginBitDepth16;
    }

    return bitDepth;
}

bool
WriteOIIOPlugin::displayWindowSupportedByFormat(const string& filename) const
{
    std::unique_ptr<ImageOutput> output = createFormatOutput(filename);
    if (output) {
        return output->supports("displaywindow");
    } else {
        return false;
    }
}

static bool
has_suffix(const string& str,
           const string& suffix)
{
    return (str.size() >= suffix.size() && str.compare(str.size() - suffix.size(), suffix.size(), suffix) == 0);
}

void
WriteOIIOPlugin::onOutputFileChanged(const string& filename,
                                     bool setColorSpace)
{
    if (setColorSpace) {
#ifdef OFX_IO_USING_OCIO
        // (the default, for a value out of range)
        const ETuttlePluginBitDepth bitDepth = ofxsChoiceToEnum(_bitDepth->getValue(), eTuttlePluginBitDepth64f).value_or(eTuttlePluginBitDepthAuto);
        ETuttlePluginBitDepth finalBitDepth = getDefaultBitDepth(filename, bitDepth);

        // no colorspace... we'll probably have to try something else, then.
        // we set the following defaults:
        // sRGB for 8-bit images
        // Rec709 for 10-bits, 12-bits or 16-bits integer images
        // Linear for anything else
        // (the colorspace of the config for a usual name, GenericOCIO::colorspaceNameInConfig(), if it has one)
        auto setOutputColorspaceIfInConfig = [this](const char* name) {
            const string colorspace = _ocio->colorspaceNameInConfig(name);
            if (_ocio->hasColorspace(colorspace.c_str())) {
                _ocio->setOutputColorspace(colorspace.c_str());
            }
        };
        switch (finalBitDepth) {
        case eTuttlePluginBitDepth8:
            setOutputColorspaceIfInConfig("sRGB");
            break;
        case eTuttlePluginBitDepth10:
        case eTuttlePluginBitDepth12:
        case eTuttlePluginBitDepth16:
            // (by extension: OpenImageIO has no query for the usual transfer function of a format, #335)
            if (has_suffix(filename, ".cin") || has_suffix(filename, ".dpx") || has_suffix(filename, ".CIN") || has_suffix(filename, ".DPX")) {
                // Cineon or DPX file
                setOutputColorspaceIfInConfig("KodakLog");
            } else {
                setOutputColorspaceIfInConfig("Rec709");
            }
            break;
        default:
            _ocio->setOutputColorspace(OCIO::ROLE_SCENE_LINEAR);
        } // switch
#endif // ifdef OFX_IO_USING_OCIO
    }

    refreshParamsVisibility(filename, /*fileChanged=*/true);
} // WriteOIIOPlugin::onOutputFileChanged

/**
 * @brief Does the given filename support alpha channel.
 **/
bool
WriteOIIOPlugin::supportsAlpha(const std::string& filename) const
{
    std::unique_ptr<ImageOutput> output = createFormatOutput(filename);

    // output is NULL if OIIO cannot write this format (#80)
    return kSupportsRGBA && output && output->supports("alpha");
}

// The formats with a quality (and a single compression type, named after the format). OIIO has no generic query (#335):
// search for uses of decode_compression_metadata() in OIIO source code. output->supports("quality") still returns false
// for all formats, but may be implemented someday, see https://github.com/OpenImageIO/oiio/issues/3859
// (jpegxl: jxloutput.cpp, OpenImageIO 2.6.2 and later; quality 100 is lossless)
static const char* const kQualityFormats[] = { "jpeg", "jpegxl", "webp", "heic", "avif" };

static bool
isQualityFormat(const char* formatName)
{
    for (const char* f : kQualityFormats) {
        if (strcmp(formatName, f) == 0) {
            return true;
        }
    }

    return false;
}

// Whether output writes the tiles of a tiled spec. OpenImageIO's JPEG 2000 writer says that it supports tiles, but it
// only keeps them in a buffer, which its close() never writes: close() returns at once while the stream of the file
// is not open (OpenImageIO 3.1.17 jpeg2000output.cpp:349-358), so that the file had only its headers (121 bytes, or
// none) and close() succeeded; with OpenJPH (htj2k), the render crashed. Its files are written by scan lines (the
// tiles of a JPEG 2000 file are its own, not those of the ImageSpec). A named format: OpenImageIO has no query for a
// writer that only emulates tiles (#335).
static bool
writesTiles(const ImageOutput& output)
{
    return output.supports("tiles") && (strcmp(output.format_name(), "jpeg2000") != 0);
}

// Whether ImageBufAlgo::make_texture() can write a texture in the format of output (#81): a tiled file, with its MIP
// levels as MIP levels or as subimages (as TIFF does), which make_texture() checks with the same queries (OpenImageIO
// 3.1.17 maketexture.cpp:716 and :1212)
static bool
supportsTextureOutput(const ImageOutput& output)
{
    return writesTiles(output) && (output.supports("mipmap") || output.supports("multiimage"));
}

EParamTextureformat
WriteOIIOPlugin::getTextureformat(const ImageOutput& output) const
{
    return supportsTextureOutput(output)
        ? ofxsChoiceToEnum(_textureformat->getValue(), eParamTextureformatShadow).value_or(eParamTextureformatNone)
        : eParamTextureformatNone;
}

// The formats whose OpenImageIO writer embeds the "ICCProfile" attribute of the spec in the file, and whose reader
// reads it back (#82). OpenImageIO has no supports() query for it (#335), so they are listed by name; each one was
// checked with a write and a read-back with OpenImageIO 3.1.17 (png_pvt.h:697-708, jpegoutput.cpp:322-351,
// tiffoutput.cpp:884-893, jxloutput.cpp:544-558, webpoutput.cpp:144-207). PNG, JPEG and TIFF also write it in
// OpenImageIO 2.5; WebP only from OpenImageIO 3.0.11 (webpoutput.cpp:149; none in 2.5.19 or 3.0.10); there is no
// JPEG XL writer before 3.0. Not HEIF/AVIF: its writer drops the profile (heifoutput.cpp has no ICC code in 2.5.19
// or 3.1.17), and not PSD, which OpenImageIO only reads.
static const char* const kICCProfileFormats[] = { "png", "jpeg", "tiff", "jpegxl" };
constexpr int kOIIOVersionWebPICC = 30011; // OpenImageIO 3.0.11

static bool
canEmbedICCProfile(const ImageOutput& output)
{
    const char* const format = output.format_name();
    for (const char* f : kICCProfileFormats) {
        if (strcmp(format, f) == 0) {
            return true;
        }
    }

    return (strcmp(format, "webp") == 0) && (openimageio_version() >= kOIIOVersionWebPICC);
}

// #81: the names that WriteOIIO writes from its other params, which a Metadata line can't set: the line would be
// ignored, or win only when the param writes nothing (PixelAspectRatio is written only when it isn't 1), or, for
// ICCProfile, multiView and view, be read as bytes or strings whatever its type. With the prefixes of OpenImageIO's
// instructions to its writers: oiio: (e.g. oiio:UnassociatedAlpha changes the pixels that are written) and maketx:
// (they change the texture). This is the plug-in's list, not a format's (#335). (CompressionQuality is the quality
// that OpenImageIO reads when the compression has none: the Quality param's.) textureformat is the Texture Format
// param's (make_texture() writes it, OpenImageIO 3.1.17 maketexture.cpp:1636-1647): in a regular image, the OpenEXR
// writer would read it as an instruction to write MIP levels, which WriteOIIO does not write (exroutput.cpp:1077-1089).
// dataWindow and displayWindow are the windows, which WriteOIIO writes from the format and Clip To RoD: the OpenEXR
// writer copies an attribute of either name over the window of the ImageSpec, since its list of the header attributes
// that it drops has no entry for them (exroutput.cpp:1126-1148), so that "box2i dataWindow = 0 0 1 1" cropped the
// image to 2x2 pixels.
static const char* const kMetadataPluginNames[] = { "compression", "CompressionQuality", "Orientation",
                                                    "PixelAspectRatio", "ICCProfile", "multiView", "view",
                                                    "openexr:lineOrder", "textureformat", "dataWindow",
                                                    "displayWindow", kIOProxyScaleAttribute };
// #835: the names that WriteOIIO writes from its other params only in a texture: wrapmodes, from Wrap Mode S and T
// (make_texture() copies it from its config over the line). In an image that is not a texture, nothing writes it, and
// a line may give it: it is a standard OpenEXR attribute (ImfStandardAttributes.h, "wrapmodes"), which OpenImageIO's
// OpenEXR writer stores as a string and its TIFF writer as TIFFTAG_PIXAR_WRAPMODES (3.1.17 tiffoutput.cpp:1069-1070).
static const char* const kMetadataTextureNames[] = { "wrapmodes" };
static const char* const kMetadataRefusedPrefixes[] = { "oiio:", "maketx:", "ICCProfile:" };
// the most numbers in a typed value (e.g. float[1024]): a header attribute, not image data, and the size of the
// attribute that OpenImageIO allocates (a typo such as matrix[2000000000] would ask for 128 GB)
#define kMetadataMaxValues 1024

// Whether token reads as a decimal number: an optional sign, then a digit or a '.', and no x (so that nan, inf,
// infinity, hex floats and +-5, which strtod() or std::from_chars() read, are not numbers). A textual test, not a
// test of the value (no NaN detection).
static bool
looksLikeDecimalNumber(string_view token)
{
    size_t i = 0;
    if ((i < token.size()) && ((token[i] == '+') || (token[i] == '-'))) {
        ++i;
    }

    return (i < token.size()) && ((('0' <= token[i]) && (token[i] <= '9')) || (token[i] == '.'))
        && (token.find_first_of("xX") == string_view::npos);
}

// Stores token, a number of type T, at out; false if it is not one, or out of the range of T.
template <typename T>
static bool
parseMetadataInteger(string_view token,
                     unsigned char* out)
{
    const char* first = token.data();
    const char* const last = first + token.size();
    if ((first != last) && (*first == '+')) {
        ++first; // (std::from_chars() reads no '+')
    }
    T value;
    const std::from_chars_result r = std::from_chars(first, last, value);
    if ((r.ec != std::errc()) || (r.ptr != last)) {
        return false;
    }
    std::memcpy(out, &value, sizeof(T));

    return true;
}

// Whether token, a decimal number (see looksLikeDecimalNumber()) that strtod() reads whole, is below
// 10^(max_exponent10 of T), from its text: the decimal exponent of its first nonzero digit plus the exponent after e
// or E. A test of the text, not of the value (an overflow gives an infinity, which code compiled with
// -ffinite-math-only may not see). It also refuses the values from 10^max_exponent10 to the largest one of T (e.g.
// 1e38 to 3.4e38 for float), which no metadata needs.
template <typename T>
static bool
isDecimalNumberInRange(string_view token)
{
    const size_t e = token.find_first_of("eE");
    const string_view mantissa = token.substr(0, e);
    long long exponent = 0; // of the first nonzero digit of the mantissa
    bool nonzero = false;
    long long position = 0; // of the current digit: 0 for the units, 1 for the tens, -1 for the tenths, ...
    {
        const size_t point = mantissa.find('.');
        const size_t firstDigit = mantissa.find_first_of("0123456789");
        const size_t intEnd = (point == string_view::npos) ? mantissa.size() : point;
        if (firstDigit != string_view::npos) {
            position = (firstDigit < intEnd) ? (long long)(intEnd - firstDigit) - 1 : -(long long)(firstDigit - intEnd);
        }
        for (size_t k = (firstDigit == string_view::npos) ? mantissa.size() : firstDigit; k < mantissa.size(); ++k) {
            const char c = mantissa[k];
            if (c == '.') {
                continue;
            }
            if (c != '0') {
                exponent = position;
                nonzero = true;
                break;
            }
            --position;
        }
    }
    if (!nonzero) {
        return true; // (0)
    }
    if (e != string_view::npos) {
        const char* first = token.data() + e + 1;
        const char* const last = token.data() + token.size();
        if ((first != last) && (*first == '+')) {
            ++first; // (std::from_chars() reads no '+')
        }
        int written = 0;
        const std::from_chars_result r = std::from_chars(first, last, written);
        if (r.ec == std::errc::result_out_of_range) {
            return *first == '-'; // (a huge negative exponent gives 0)
        }
        if ((r.ec != std::errc()) || (r.ptr != last)) {
            return false;
        }
        exponent += written;
    }

    return exponent < std::numeric_limits<T>::max_exponent10;
}

// Stores token, a number of type T (float or double), at out; false if it is not one, or out of the range of T.
template <typename T>
static bool
parseMetadataFloat(string_view token,
                   unsigned char* out)
{
    if (!Strutil::string_is_float(token) || !isDecimalNumberInRange<T>(token)) {
        return false;
    }
    // (locale-independent; finite and in the range of T: see looksLikeDecimalNumber() and isDecimalNumberInRange())
    const T value = static_cast<T>(Strutil::stod(token));
    std::memcpy(out, &value, sizeof(T));

    return true;
}

// Stores token, a number of the base type of type, at out; false if it is not one.
static bool
parseMetadataNumber(TypeDesc type,
                    string_view token,
                    unsigned char* out)
{
    if (!looksLikeDecimalNumber(token)) {
        return false;
    }
    switch (type.basetype) {
    case TypeDesc::INT16:
        return parseMetadataInteger<short>(token, out);
    case TypeDesc::UINT16:
        return parseMetadataInteger<unsigned short>(token, out);
    case TypeDesc::INT:
        return parseMetadataInteger<int>(token, out);
    case TypeDesc::UINT:
        return parseMetadataInteger<unsigned int>(token, out);
    case TypeDesc::INT64:
        return parseMetadataInteger<int64_t>(token, out);
    case TypeDesc::UINT64:
        return parseMetadataInteger<uint64_t>(token, out);
    case TypeDesc::FLOAT:
        return parseMetadataFloat<float>(token, out);
    case TypeDesc::DOUBLE:
        return parseMetadataFloat<double>(token, out);
    default:
        return false;
    }
}

// #81: the SMPTE time code value, "hh:mm:ss:ff" (or "hh:mm:ss;ff", drop frame), as the 2 ints of OpenImageIO's
// TypeTimeCode: the time and flags, in OpenEXR's packing for 60-field television (OpenEXR 3.5.5 ImfTimeCode.h:49-70:
// binary-coded decimal frames in bits 0-5, the drop frame flag in bit 6, seconds in 8-14, minutes in 16-22, hours in
// 24-29), which OpenImageIO's TypeDesc::tostring() unpacks (OpenImageIO 3.1.17 typedesc.cpp:640-648), and the user
// data, 0. Packed here, as OpenImageIO unpacks it, so that WriteOIIO does not link OpenEXR. The ranges are those of
// Imf::TimeCode (OpenEXR 3.5.5 ImfTimeCode.h:21-25): frames 0 to 29, whose tens digit has 2 bits (a frame from 40 on
// would set the drop frame flag). Returns nothing if value is not a time code (see kMetadataTimecodeError).
#define kMetadataTimecodeError                                                                                      \
    "a timecode is hh:mm:ss:ff, or hh:mm:ss;ff for drop frame, with hours below 24, minutes and seconds below 60, " \
    "and frames below 30"
static std::optional<std::array<unsigned int, 2>>
parseMetadataTimecode(string_view value)
{
    unsigned int fields[4] = { 0, 0, 0, 0 }; // hours, minutes, seconds, frames
    bool dropFrame = false;
    size_t pos = 0;
    for (int i = 0; i < 4; ++i) {
        if (i > 0) {
            if ((pos >= value.size()) || ((value[pos] != ':') && ((i != 3) || (value[pos] != ';')))) {
                return std::nullopt;
            }
            dropFrame = (value[pos] == ';');
            ++pos;
        }
        const size_t begin = pos;
        while ((pos < value.size()) && (pos - begin < 2) && ('0' <= value[pos]) && (value[pos] <= '9')) {
            fields[i] = fields[i] * 10 + static_cast<unsigned int>(value[pos] - '0');
            ++pos;
        }
        if (pos == begin) {
            return std::nullopt;
        }
    }
    if ((pos != value.size()) || (fields[0] > 23) || (fields[1] > 59) || (fields[2] > 59) || (fields[3] > 29)) {
        return std::nullopt;
    }
    const auto bcd = [](unsigned int v) { return ((v / 10) << 4) | (v % 10); };
    const unsigned int timeAndFlags = bcd(fields[3]) | (dropFrame ? (1u << 6) : 0u) | (bcd(fields[2]) << 8) | (bcd(fields[1]) << 16) | (bcd(fields[0]) << 24);

    return std::array<unsigned int, 2> { timeAndFlags, 0u };
}

// #81: the ranges of the 7 ints of a SMPTE key code (OpenImageIO's TypeKeyCode), those of OpenEXR's KeyCode (OpenEXR
// 3.5.5 ImfKeyCode.h:14-44), in the order of its members (ImfKeyCode.h:139-145), which OpenImageIO copies
// (OpenImageIO 3.1.17 exroutput.cpp:1466-1470). OpenEXR's reader refuses a file whose
// key code is out of them (exrheader: "Invalid key code number of perforations per frame (must be between 1 and
// 15)"), so the line is refused instead.
struct MetadataKeyCodeField {
    const char* name;
    int min;
    int max;
};
static const MetadataKeyCodeField kMetadataKeyCodeFields[] = { { "film manufacturer code", 0, 99 },
                                                               { "film type", 0, 99 },
                                                               { "prefix", 0, 999999 },
                                                               { "count", 0, 9999 },
                                                               { "perforation offset", 0, 119 },
                                                               { "perforations per frame", 1, 15 },
                                                               { "perforations per count", 20, 120 } };

// Adds the attribute name of the type typeName (an OpenImageIO type name) to spec, from value. Returns an empty
// string, or why it can't. The value has exactly the numbers of the type, separated by blanks or commas; a rational
// may also be a/b, as oiiotool --attrib reads it. A string is the whole value. The value is parsed here, not by
// OpenImageIO, whose parser stops at the first character that is not a number and leaves the other values at 0
// (OpenImageIO 2.5.3 paramlist.cpp:127-178).
static string
addTypedMetadataAttribute(string_view typeName,
                          string_view name,
                          string_view value,
                          ImageSpec* spec)
{
    TypeDesc type;
    const string unsupported = "unsupported type \"" + string(typeName) + "\" (int, float, double, string, or their arrays, vectors and matrices, timecode, keycode)";
    if ((type.fromstring(typeName) != typeName.size()) || (type.arraylen < 0)) {
        return unsupported;
    }
    if (type == TypeDesc::STRING) {
        spec->attribute(name, value);

        return string();
    }
    const bool number = (type.basetype == TypeDesc::INT16) || (type.basetype == TypeDesc::UINT16)
        || (type.basetype == TypeDesc::INT) || (type.basetype == TypeDesc::UINT) || (type.basetype == TypeDesc::INT64)
        || (type.basetype == TypeDesc::UINT64) || (type.basetype == TypeDesc::FLOAT) || (type.basetype == TypeDesc::DOUBLE);
    if (!number) {
        return unsupported; // (e.g. pointer, or an array of strings)
    }
    if (type.vecsemantics == TypeDesc::TIMECODE) {
        if (type != TypeTimeCode) {
            return unsupported; // (e.g. timecode[3]; "timecode[2]" reads as timecode, whose 2 ints are an array)
        }
        const std::optional<std::array<unsigned int, 2>> packed = parseMetadataTimecode(value);
        if (!packed) {
            return kMetadataTimecodeError;
        }
        spec->attribute(name, TypeTimeCode, packed->data());

        return string();
    }
    if ((type.vecsemantics == TypeDesc::KEYCODE) && (type != TypeKeyCode)) {
        return unsupported; // (e.g. keycode[2])
    }
    if (type.arraylen > kMetadataMaxValues) {
        return "more than " + std::to_string(kMetadataMaxValues) + " values";
    }
    const size_t count = type.basevalues();
    if (count > kMetadataMaxValues) {
        return "more than " + std::to_string(kMetadataMaxValues) + " values";
    }
    vector<unsigned char> data(type.size());
    string numbers(value);
    if (type.vecsemantics == TypeDesc::RATIONAL) {
        std::replace(numbers.begin(), numbers.end(), '/', ' ');
    }
    vector<string_view> tokens;
    const string_view rest(numbers);
    for (size_t first = rest.find_first_not_of(" \t,"); first != string_view::npos; first = rest.find_first_not_of(" \t,", first)) {
        const size_t end = (std::min)(rest.find_first_of(" \t,", first), rest.size());
        tokens.push_back(rest.substr(first, end - first));
        first = end;
    }
    if (tokens.size() != count) {
        return "a " + string(typeName) + " has " + std::to_string(count) + (count == 1 ? " value" : " values") + ", not "
            + std::to_string(tokens.size());
    }
    const size_t valueBytes = type.basesize();
    for (size_t i = 0; i < count; ++i) {
        // (i < count: in data. Not &data[(i + 1) * valueBytes] for the end of the element, which is data[size()] for
        // the last one, an out-of-bounds operator[] that libstdc++'s and libc++'s hardened modes abort on.)
        unsigned char* const element = data.data() + i * valueBytes;
        if (!parseMetadataNumber(type, tokens[i], element)) {
            const string typeOfValue = TypeDesc((TypeDesc::BASETYPE)type.basetype).c_str();
            const bool isFloat = (type.basetype == TypeDesc::FLOAT) || (type.basetype == TypeDesc::DOUBLE);
            if (isFloat && looksLikeDecimalNumber(tokens[i]) && Strutil::string_is_float(tokens[i])) {
                // (a decimal number that isDecimalNumberInRange() refused)
                const int maxExponent10 = (type.basetype == TypeDesc::FLOAT) ? std::numeric_limits<float>::max_exponent10
                                                                             : std::numeric_limits<double>::max_exponent10;
                return "\"" + string(tokens[i]) + "\" is out of the range of " + typeOfValue + " (below 1e" + std::to_string(maxExponent10) + ")";
            }
            return "\"" + string(tokens[i]) + "\" is not a number of type " + typeOfValue;
        }
        // (readers divide by the denominator of a rational: OpenEXR's Rational converts to a double)
        if ((type.vecsemantics == TypeDesc::RATIONAL) && (i % 2 == 1)
            && std::all_of(element, element + valueBytes, [](unsigned char b) { return b == 0; })) {
            return "a rational's denominator cannot be 0";
        }
    }
    if (type == TypeKeyCode) {
        static_assert(std::size(kMetadataKeyCodeFields) == 7, "the 7 ints of a key code");
        for (size_t i = 0; i < count; ++i) {
            int v;
            std::memcpy(&v, data.data() + i * sizeof(int), sizeof(int));
            const MetadataKeyCodeField& f = kMetadataKeyCodeFields[i];
            if ((v < f.min) || (f.max < v)) {
                return "the " + string(f.name) + " of a keycode is " + std::to_string(f.min) + " to " + std::to_string(f.max) + ", not " + std::to_string(v);
            }
        }
    }
    spec->attribute(name, type, data.data());

    return string();
}

// The DateTime attribute for the environment variable SOURCE_DATE_EPOCH, "YYYY:MM:DD HH:MM:SS" in UTC, so that a
// build that renders images gives the same files each time (https://reproducible-builds.org/specs/source-date-epoch/:
// "the number of seconds since the Unix epoch", in decimal). Returns an empty string if the variable is not set, or is
// not such a number up to the year 3000, the last one of Windows' gmtime_s() (https://learn.microsoft.com/en-us/cpp/
// c-runtime-library/reference/gmtime-s-gmtime32-s-gmtime64-s).
static string
sourceDateEpochDateTime()
{
    const char* const text = std::getenv("SOURCE_DATE_EPOCH");
    if (!text) {
        return string();
    }
    static constexpr int64_t kMaxSeconds = 32535215999; // 3000-12-31 23:59:59
    const char* const end = text + std::strlen(text);
    int64_t seconds = -1;
    const std::from_chars_result r = std::from_chars(text, end, seconds);
    if ((r.ec != std::errc()) || (r.ptr != end) || (seconds < 0) || (seconds > kMaxSeconds)) {
        return string();
    }
    const std::time_t time = static_cast<std::time_t>(seconds);
    std::tm utc = {};
#ifdef _WIN32
    if (gmtime_s(&utc, &time) != 0) {
        return string();
    }
#else
    if (!gmtime_r(&time, &utc)) {
        return string();
    }
#endif
    char dateTime[20]; // with the terminating null
    return (std::strftime(dateTime, sizeof(dateTime), "%Y:%m:%d %H:%M:%S", &utc) > 0) ? string(dateTime) : string();
}

// #81: adds the attributes of text, the value of the Metadata param (see kParamOutputMetadataHint), to spec. Returns
// an empty string, or the error of the first line that can't be read. Without a type, the value is an int, a float or
// a string, as oiiotool --attrib guesses it (OpenImageIO 3.1.17 oiiotool.cpp:1480-1491), except that nan, inf and hex
// floats are strings, and that an integer out of the range of int (e.g. 99999999999) is a float, not clamped. texture
// tells whether the file is a texture, in which the names of kMetadataTextureNames are refused too.
static string
addMetadataAttributes(const string& text,
                      bool texture,
                      ImageSpec* spec)
{
    std::map<string, int> lineOfName; // the line of each name, in lower case (find_attribute() ignores the case)
    std::istringstream lines(text);
    string rawLine;
    for (int lineNumber = 1; std::getline(lines, rawLine); ++lineNumber) {
        const string_view line = Strutil::strip(rawLine, " \t\r");
        if (line.empty() || (line[0] == '#')) {
            continue;
        }
        const string where = "Metadata line " + std::to_string(lineNumber) + " \"" + string(line) + "\": ";
        const size_t equal = line.find('=');
        if (equal == string_view::npos) {
            return where + "expected \"name = value\" or \"type name = value\"";
        }
        string_view name = Strutil::strip(line.substr(0, equal), " \t");
        const string_view value = Strutil::strip(line.substr(equal + 1), " \t");
        string_view typeName;
        const size_t blank = name.find_first_of(" \t");
        if (blank != string_view::npos) {
            typeName = name.substr(0, blank);
            name = Strutil::strip(name.substr(blank), " \t");
            if (name.find_first_of(" \t") != string_view::npos) {
                return where + "a name cannot contain blanks";
            }
        }
        if (name.empty()) {
            return where + "no name";
        }
        const auto owns = [&](const auto& names) {
            return std::any_of(std::begin(names), std::end(names), [&](const char* owned) { return Strutil::iequals(name, owned); });
        };
        const bool ownedInTexture = texture && owns(kMetadataTextureNames);
        if (owns(kMetadataPluginNames) || ownedInTexture) {
            return where + "\"" + string(name) + "\" is written by this plug-in from "
                + (ownedInTexture ? "Wrap Mode S and T in a texture" : "its params");
        }
        for (const char* prefix : kMetadataRefusedPrefixes) {
            if (Strutil::istarts_with(name, prefix)) {
                return where + "the names that start with \"" + prefix + "\" are instructions to OpenImageIO, not metadata";
            }
        }
        const auto previous = lineOfName.emplace(Strutil::lower(name), lineNumber);
        if (!previous.second) {
            return where + "\"" + string(name) + "\" is already given on line " + std::to_string(previous.first->second);
        }
        if (!typeName.empty()) {
            const string error = addTypedMetadataAttribute(typeName, name, value, spec);
            if (!error.empty()) {
                return where + error;
            }
        } else {
            // (with the same number rule as a typed value: e.g. nan and inf are strings)
            int i;
            float f;
            if (parseMetadataNumber(TypeDesc::INT, value, reinterpret_cast<unsigned char*>(&i))) {
                spec->attribute(name, i);
            } else if (parseMetadataNumber(TypeDesc::FLOAT, value, reinterpret_cast<unsigned char*>(&f))) {
                spec->attribute(name, f);
            } else {
                spec->attribute(name, value);
            }
        }
    }

    return string();
}

// Whether OpenImageIO's writer of output is its OpenEXR writer. OpenImageIO has no supports() query for what this is
// used for (#335): the "openexr:lineOrder" attribute, which only the OpenEXR writer reads, several views in one file
// (only the OpenEXR writer writes the "multiView" attribute), the compression names of the OpenEXR writer, and its
// version check for zstd and lj2k (oiioWritesEXRZstdAndLJ2K()).
static bool
isOpenEXROutput(const ImageOutput& output)
{
    return strcmp(output.format_name(), "openexr") == 0;
}

void
WriteOIIOPlugin::refreshParamsVisibility(const string& filename,
                                         bool fileChanged)
{
    std::unique_ptr<ImageOutput> output = createFormatOutput(filename);
    if (output) {
        const bool isEXR = isOpenEXROutput(*output);
        const bool aces = isEXR && oiioWritesACESContainer() && _acesCompliant->getValue();
        // (no tiles in an ACES container)
        const bool tiles = writesTiles(*output) && !aces;
        _tileSize->setIsSecretAndDisabled(!tiles);
        const bool customTiles = tiles && (_tileSize->getValue() == eParamTileSizeCustom);
        _tileWidth->setIsSecretAndDisabled(!customTiles);
        _tileHeight->setIsSecretAndDisabled(!customTiles);
        _acesCompliant->setIsSecretAndDisabled(!isEXR || !oiioWritesACESContainer());
        _autocrop->setIsSecretAndDisabled(!output->supports("origin"));
        if (_truncateChannelNames) {
            _truncateChannelNames->setIsSecretAndDisabled(!isEXR);
        }
        //_outputLayers->setIsSecretAndDisabled(!output->supports("nchannels"));

        // hasQuality: see kQualityFormats
        bool hasQuality = isQualityFormat(output->format_name()) || output->supports("quality");
        bool hasDWA = false;
        bool hasZIP = false;
        bool hasZSTD = false;
        bool hasLJ2K = false;
        // (the compression names of the TIFF writer: OpenImageIO has no query for them either)
        bool isTIFF = strcmp(output->format_name(), "tiff") == 0;
        if (isEXR || isTIFF) {
            // (the default, for a value out of range)
            const EParamCompression compression = ofxsChoiceToEnum(_compression->getValue(), eParamCompressionLast).value_or(eParamCompressionAuto);
            // (JPEG compression is a TIFF option: OpenEXR has none, and no quality)
            hasQuality = isTIFF && (compression == eParamCompressionJPEG);
            hasZIP = (compression == eParamCompressionZip);
            if (isEXR) {
                hasDWA = (compression == eParamCompressionDWAa) || (compression == eParamCompressionDWAb);
                hasZIP |= (compression == eParamCompressionZips);
                hasZSTD = (compression == eParamCompressionZSTD);
                hasLJ2K = (compression == eParamCompressionLJ2K);
            }
        }
        _dwaCompressionLevel->setIsSecretAndDisabled(!hasDWA);
        _zipCompressionLevel->setIsSecretAndDisabled(!hasZIP);
        _zstdCompressionLevel->setIsSecretAndDisabled(!hasZSTD);
        _lj2kQuality->setIsSecretAndDisabled(!hasLJ2K);
        _quality->setIsSecretAndDisabled(!hasQuality);
        _bitDepth->setIsSecretAndDisabled(aces);
        _compression->setIsSecretAndDisabled(aces);
        if (aces) {
            _dwaCompressionLevel->setIsSecretAndDisabled(true);
            _zipCompressionLevel->setIsSecretAndDisabled(true);
            _zstdCompressionLevel->setIsSecretAndDisabled(true);
            _lj2kQuality->setIsSecretAndDisabled(true);
            _quality->setIsSecretAndDisabled(true);
        }
        if (_views && fileChanged) {
            _views->setIsSecretAndDisabled(!isEXR);
        }
        if (_lineOrder) {
            _lineOrder->setIsSecretAndDisabled(!isEXR);
        }
        const bool hasTexture = supportsTextureOutput(*output);
        if (_textureformat) {
            _textureformat->setIsSecretAndDisabled(!hasTexture);
            // (make_texture() keeps the wrap modes of Plain Texture and Shadow only)
            const int textureformat = _textureformat->getValue();
            const bool wrapModes = hasTexture && ((textureformat == eParamTextureformatPlain) || (textureformat == eParamTextureformatShadow));
            for (ChoiceParam* param : { _wrapModeS, _wrapModeT }) {
                param->setIsSecretAndDisabled(!wrapModes);
            }
        }
        if (_parts) {
            _parts->setIsSecretAndDisabled(!output->supports("multiimage") || aces);
        }
        // #619: shown only where they apply (after Parts and ACES Compliant, which getPartsSplittingPreference()
        // reads): Hero View and Standard Layer Names name the views of a single part, which only EXR holds; First
        // Part Layer orders the parts of Split Views,Layers, in any format that writes several images
        const LayerViewsPartsEnum parts = getPartsSplittingPreference();
        const bool severalViewsInAPart = isEXR && (parts == eLayerViewsSinglePart) && (getViewToRender() == kGenericWriterViewAll) && (getViewCount() > 1);
        if (_standardLayerNames) {
            _standardLayerNames->setIsSecretAndDisabled(!severalViewsInAPart);
        }
        if (_heroView) {
            _heroView->setIsSecretAndDisabled(!severalViewsInAPart);
        }
        if (_firstPart) {
            _firstPart->setIsSecretAndDisabled(parts != eLayerViewsSplitViewsLayers);
        }
        _icc.refresh(canEmbedICCProfile(*output));
    } else {
        _tileSize->setIsSecretAndDisabled(true);
        _tileWidth->setIsSecretAndDisabled(true);
        _tileHeight->setIsSecretAndDisabled(true);
        _acesCompliant->setIsSecretAndDisabled(true);
        _autocrop->setIsSecretAndDisabled(true);
        for (BooleanParam* param : { _standardLayerNames, _truncateChannelNames }) {
            if (param) {
                param->setIsSecretAndDisabled(true);
            }
        }
        if (_heroView) {
            _heroView->setIsSecretAndDisabled(true);
        }
        if (_firstPart) {
            _firstPart->setIsSecretAndDisabled(true);
        }
        //_outputLayers->setIsSecretAndDisabled(true);
        _quality->setIsSecretAndDisabled(true);
        _dwaCompressionLevel->setIsSecretAndDisabled(true);
        _zipCompressionLevel->setIsSecretAndDisabled(true);
        _zstdCompressionLevel->setIsSecretAndDisabled(true);
        _lj2kQuality->setIsSecretAndDisabled(true);
        // (whatever fileChanged: without a format, Views is hidden, which never shows what the host hid)
        if (_views) {
            _views->setIsSecretAndDisabled(true);
        }
        if (_lineOrder) {
            _lineOrder->setIsSecretAndDisabled(true);
        }
        if (_textureformat) {
            _textureformat->setIsSecretAndDisabled(true);
        }
        for (ChoiceParam* param : { _wrapModeS, _wrapModeT }) {
            param->setIsSecretAndDisabled(true);
        }
        if (_parts) {
            _parts->setIsSecretAndDisabled(true);
        }
        _icc.refresh(false);
    }
}

// The file that an ImageOutput writes through (ImageOutput::set_ioproxy()). It keeps the first write error, because
// OpenImageIO does not report every one: its PNG writer ignores them, and its JPEG writer, when it writes to a "file"
// proxy, exits the process on them (libjpeg's default error_exit()) (#362).
// It uses IOFile(FILE*, Mode) and its protected m_file. If a writer does not use the proxy after all, it writes the file
// by name, as without it.
// - proxytype() is not "file", so that the JPEG writer encodes into memory, then writes that through this proxy
//   (OpenImageIO 3.1.17 jpegoutput.cpp:150-157).
// - The file is created by the first write, so that a writer that ignores the proxy and writes the file by name
//   (JPEG 2000 with OpenJPH: jpeg2000output.cpp:228-236, :818-819) is left alone.
// Used by one ImageOutput, which is not called concurrently: no mutex.
class CheckedFile final
    : public Filesystem::IOFile
{
public:
    explicit CheckedFile(const string& filename)
        : IOFile(static_cast<FILE*>(nullptr), Write)
        , _filename(filename)
    {
    }

    CheckedFile(const CheckedFile&) = delete;
    CheckedFile& operator=(const CheckedFile&) = delete;
    ~CheckedFile() override { close(); }

    const char* proxytype() const override { return "checkedfile"; }
    bool seek(int64_t offset) override
    {
        if (!m_file) { // the file is not created yet: it will be positioned there
            m_pos = offset;
            return offset >= 0;
        }
        return IOFile::seek(offset);
    }
    size_t write(const void* buf, size_t size) override { return checked(size, create() ? IOFile::write(buf, size) : 0); }
    // (on MS Windows, IOFile::pwrite() calls seek() and write(), so a short write is checked twice: harmless)
    size_t pwrite(const void* buf, size_t size, int64_t offset) override { return checked(size, create() ? IOFile::pwrite(buf, size, offset) : 0); }
#if OIIO_VERSION >= 30000
    void flush() override
#else
    void flush() const override // const before OpenImageIO 3.0
#endif
    {
        if (m_file && (std::fflush(m_file) != 0)) {
            fail();
        }
    }
    // fclose() writes what stdio buffers, so it may fail too
    void close() override
    {
        if (m_file && (std::fclose(m_file) != 0)) {
            fail();
        }
        m_file = nullptr;
        m_mode = Closed;
    }

    // The first error (empty if none). Call it after close().
    const string& failure() const { return _failure; }
    // false if the writer never wrote through this proxy (it wrote the file by name)
    bool used() const { return _created; }

private:
    // true if the file is open (created on the first call)
    bool create()
    {
        if (m_file) {
            return true;
        }
        if (_created || (m_mode != Write)) {
            return false;
        }
        _created = true;
        m_file = Filesystem::fopen(_filename, "w+b"); // as IOFile (UTF-8 paths on MS Windows)
        if (!m_file || ((m_pos != 0) && (Filesystem::fseek(m_file, m_pos, SEEK_SET) != 0))) {
            fail();
            return false;
        }
        return true;
    }
    size_t checked(size_t size, size_t written)
    {
        if (written != size) {
            fail();
        }
        return written;
    }
    // records errno, if it is the first error (const, for flush() before OpenImageIO 3.0)
    void fail() const
    {
        if (_failure.empty()) {
            const int e = errno;
            _failure = e ? std::generic_category().message(e) : string("write error");
        }
    }

    const string _filename;
    bool _created = false;
    mutable string _failure;
};

struct WriteOIIOEncodePlanesData {
    // The file of output, if the format supports ioproxy (#362). Declared before output, whose destructor may still
    // write to it.
    std::unique_ptr<CheckedFile> file;
    std::unique_ptr<ImageOutput> output;
    vector<ImageSpec> specs;
    string filename; // the file that output writes (for the error messages of endEncodeParts())
    // an EXR file with the zstd or lj2k compression, which OpenImageIO writes as zip (#171): that compression, or NULL
    const char* compressionWrittenAsZip = nullptr;
    // the format of the file, if its writer has no alpha and the alpha of an image that has one was dropped, or NULL
    // (OpenImageIO's format_name(), which every OpenImageIO writer returns as a string literal: the pointer outlives
    // the writer)
    const char* alphaDroppedFormat = nullptr;
    bool makeTexture = false;
    ImageBufAlgo::MakeTextureMode textureMode = ImageBufAlgo::MakeTxTexture;
    string textureWrapModes = kWrapModeBlack "," kWrapModeBlack; // the "wrapmodes" attribute of a texture (make_texture()'s default)
    // the columns at the left of the image of each part (specs) that are not written, for a format that holds no
    // negative origin (#81)
    vector<int> cropX;
    // #619: Autocrop, which encodePart() does on the pixels of each part (specs, in the order of the parts that
    // encodePart() gets)
    bool autocrop = false;
    // #619: the parts in the order of the file (indices in specs; empty: the same order), for First Part Layer
    vector<int> fileOrder;
    // #619: the file is opened once every part has its pixels (with Autocrop, whose windows they give, or the parts
    // in another order): encodePart() keeps a copy of each part until the last, then writes them all
    bool deferred = false;
    bool opened = false; // output is open (openOutput())
    // the number of channels of each part (indices in specs) of 1 or 2 channels that openOutput() padded to 3, for a
    // writer that refuses them (0: not padded): writePart() writes them from a copy of 3 channels
    vector<int> padded;
    struct Pixels {
        vector<float> copy; // (empty for the last part, which is written from the host's buffer)
        const char* firstRow = nullptr; // the top row of the image of the part
        stride_t xStride = 0;
        stride_t yStride = 0;
    };
    vector<Pixels> pixels; // (deferred) the pixels of each part of specs
};

void*
WriteOIIOPlugin::allocateEncodePlanesUserData()
{
    WriteOIIOEncodePlanesData* data = new WriteOIIOEncodePlanesData;

    return data;
}

void
WriteOIIOPlugin::destroyEncodePlanesUserData(void* data)
{
    assert(data);
    WriteOIIOEncodePlanesData* d = (WriteOIIOEncodePlanesData*)data;
    delete d;
}

// Sets the data window (bounds), the display window and the tiles of the spec of a part, and returns the columns at the
// left of bounds that are not written (WriteOIIOEncodePlanesData::cropX). With a part per view, each view has its own
// bounds (#593), and every part has the same display window.
//
// The data and display windows, for the formats that hold them (#81: they were set only for the formats that
// OpenImageIO writes with tiles, and a DPX or RLA file written with Clip To RoD, which GenericWriter shows when
// the format holds a display window, displayWindowSupportedByFormat(), had neither its origin nor its display
// window). One rule for every output format (#558):
// 1. the display window is the output format with Clip To RoD, else the data window (the union of the bounds of the
//    views, see beginEncodeParts()); y is flipped in the display window (as ReadOIIO's specWindows() reads it back):
//    the file's y is display.y1 + display.y2 - y;
// 2. a format that holds no negative origin also stores no display window origin (OpenImageIO has no query for
//    the latter, but its writers that hold negative origins, OpenEXR and RLA, are those that store full_x and
//    full_y; DPX stores only the data window offset and the display window size, OpenImageIO 3.2.3
//    dpxoutput.cpp:352-355, and TIFF and IFF no display window): both windows move so that the display window is
//    at (0,0), which keeps the image at its place in the display window;
// 3. what is still at negative coordinates there is out of the display window, and is cropped.
// Without Clip To RoD, the data window of a single view is the display window, which 2. only moves; with Clip To RoD
// and an output format at (0,0), 3. only crops.
int
WriteOIIOPlugin::setPartWindows(const ImageOutput& output,
                                const OfxRectI& display,
                                const OfxRectI& bounds,
                                ImageSpec& spec)
{
    // (the windows of ImageSpec's constructor, for the formats that hold none)
    spec.x = spec.y = spec.full_x = spec.full_y = 0;
    spec.width = spec.full_width = bounds.x2 - bounds.x1;
    spec.height = spec.full_height = bounds.y2 - bounds.y1;
    int partCropX = 0;
    if (output.supports("origin") || output.supports("displaywindow")) {
        // (in 64 bits: a window may end near INT_MAX, and the flip and the move sum two coordinates)
        std::int64_t x = bounds.x1;
        std::int64_t y = (std::int64_t)display.y1 + display.y2 - bounds.y2;
        std::int64_t fullX = display.x1;
        std::int64_t fullY = display.y1;
        if (!output.supports("negativeorigin")) {
            x -= fullX;
            y -= fullY;
            fullX = 0;
            fullY = 0;
            if ((x < 0) || (y < 0)) {
                // Crop the data window to x >= 0 and y >= 0: the rows at the top are left out by the smaller height,
                // and the columns at the left by the returned cropX (see encodePart()).
                const std::int64_t cropX = (std::max)((std::int64_t)0, -x);
                const std::int64_t cropY = (std::max)((std::int64_t)0, -y);
                if ((cropX >= spec.width) || (cropY >= spec.height)) {
                    // (see the hint of Clip To RoD; the alternative would be a black 1x1 image at (0,0))
                    persistentErrorAndThrow(*this, string(output.format_name()) + " cannot hold negative coordinates, and the image is all left of or above the format");
                }
                partCropX = (int)cropX;
                x += cropX;
                spec.width -= (int)cropX;
                y += cropY;
                spec.height -= (int)cropY;
            }
        }
        const std::int64_t fullWidth = (std::int64_t)display.x2 - display.x1;
        const std::int64_t fullHeight = (std::int64_t)display.y2 - display.y1;
        for (std::int64_t v : { x, y, x + spec.width, y + spec.height, fullX, fullY, fullWidth, fullHeight }) {
            if ((v < INT_MIN) || (v > INT_MAX)) {
                persistentErrorAndThrow(*this, string(output.format_name()) + ": the data or display window is out of the range of int");
            }
        }
        spec.x = (int)x;
        spec.y = (int)y;
        spec.full_x = (int)fullX;
        spec.full_y = (int)fullY;
        spec.full_width = (int)fullWidth;
        spec.full_height = (int)fullHeight;
    }
    if (writesTiles(output) && !writesACESContainer()) { // (an ACES container is scan-line based)
        const EParamTileSize tileSizeE = ofxsChoiceToEnum(_tileSize->getValue(), eParamTileSizeCustom).value_or(eParamTileSizeScanLineBased);
        // (a tile may be larger than the image: OpenEXR stores the edge tiles cropped, and a TIFF smaller than its
        // tiles stores one padded tile. The tiles are not shrunk to the image, which made the TIFF tiles of a narrow
        // image a size that is not a multiple of 16, which libtiff refuses, OpenImageIO 3.1.17 tiffoutput.cpp:482-488;
        // but a Custom size is at most the image size rounded up to a multiple of 16, so that a typo such as 100000
        // does not ask the writer for huge tile buffers. A power of two stays one: it is at most the smallest power of
        // two that is at least the image size and 16, since OpenImageIO writes a single-channel dwaa or dwab EXR as zip
        // if a tile size is not a power of two, OpenImageIO 3.2.3 exroutput.cpp:1045-1052)
        auto customTileSize = [](int value, int imageSize) {
            const std::int64_t v = (std::max)(1, value);
            const std::int64_t size = (std::max)(imageSize, 1);
            std::int64_t bound = (size + 15) / 16 * 16; // (in 64 bits: no int overflow)
            if ((v & (v - 1)) == 0) {
                bound = 16;
                while (bound < size) {
                    bound *= 2;
                }
            }
            return (int)(std::min)(v, bound);
        };
        switch (tileSizeE) {
        case eParamTileSize64:
            spec.tile_width = spec.tile_height = 64;
            break;
        case eParamTileSize128:
            spec.tile_width = spec.tile_height = 128;
            break;
        case eParamTileSize256:
            spec.tile_width = spec.tile_height = 256;
            break;
        case eParamTileSize512:
            spec.tile_width = spec.tile_height = 512;
            break;
        case eParamTileSizeCustom:
            spec.tile_width = customTileSize(_tileWidth->getValue(), spec.width);
            spec.tile_height = customTileSize(_tileHeight->getValue(), spec.height);
            break;
        case eParamTileSizeScanLineBased:
        default:
            break;
        }
    }

    return partCropX;
} // WriteOIIOPlugin::setPartWindows

void
WriteOIIOPlugin::beginEncodeParts(void* user_data,
                                  const string& filename,
                                  OfxTime time,
                                  const OfxPointD& renderScale,
                                  float pixelAspectRatio,
                                  LayerViewsPartsEnum partsSplitting,
                                  const map<int, string>& viewsToRender,
                                  const std::list<string>& planes,
                                  const bool packingRequired,
                                  const vector<int>& packingMapping,
                                  const map<int, OfxRectI>& viewsBounds)
{
    assert((packingRequired && planes.size() == 1) || !packingRequired);

    assert(!viewsToRender.empty());
    assert(viewsBounds.size() == viewsToRender.size());
    assert(user_data);
    WriteOIIOEncodePlanesData* data = (WriteOIIOEncodePlanesData*)user_data;
    data->filename = filename;
    data->output = ImageOutput::create(filename);
    if (!data->output.get()) {
        // output is NULL: retrieve OpenImageIO's error (#228)
        const string reason = OIIO::geterror();
        persistentErrorAndThrow(*this, string("Cannot create output file ") + filename + (reason.empty() ? string() : ": " + reason));
    }

    if (!data->output->supports("multiimage") && (partsSplitting != eLayerViewsSinglePart)) {
        stringstream ss;
        ss << data->output->format_name() << " does not support writing multiple views/layers into a single file.";
        persistentErrorAndThrow(*this, ss.str());
    }

    bool isEXR = isOpenEXROutput(*data->output);
    if (!isEXR && (viewsToRender.size() > 1)) {
        stringstream ss;
        ss << data->output->format_name() << " format cannot render multiple views in a single file, use %v or %V in filename to render separate files per view";
        persistentErrorAndThrow(*this, ss.str());
    }

    OIIO::TypeDesc oiioBitDepth;
    // size_t sizeOfChannel = 0;
    int bitsPerSample = 0;
    // (checkChoiceParams() checked the values, read the same way: the defaults below are for an edit since, on another
    // thread)
    const ETuttlePluginBitDepth bitDepth = ofxsChoiceToEnum(_bitDepth->getValue(), eTuttlePluginBitDepth64f).value_or(eTuttlePluginBitDepthAuto);
    ETuttlePluginBitDepth finalBitDepth = getDefaultBitDepth(filename, bitDepth);

    switch (finalBitDepth) {
    case eTuttlePluginBitDepthAuto:
        persistentErrorAndThrow(*this, "Unsupported bit depth (Auto)");
    case eTuttlePluginBitDepth8:
        oiioBitDepth = TypeDesc::UINT8;
        bitsPerSample = 8;
        // sizeOfChannel = 1;
        break;
    case eTuttlePluginBitDepth10:
        oiioBitDepth = TypeDesc::UINT16;
        bitsPerSample = 10;
        // sizeOfChannel = 2;
        break;
    case eTuttlePluginBitDepth12:
        oiioBitDepth = TypeDesc::UINT16;
        bitsPerSample = 12;
        // sizeOfChannel = 2;
        break;
    case eTuttlePluginBitDepth16:
        oiioBitDepth = TypeDesc::UINT16;
        bitsPerSample = 16;
        // sizeOfChannel = 2;
        break;
    case eTuttlePluginBitDepth16f:
        oiioBitDepth = TypeDesc::HALF;
        bitsPerSample = 16;
        // sizeOfChannel = 2;
        break;
    case eTuttlePluginBitDepth32:
        oiioBitDepth = TypeDesc::UINT32;
        bitsPerSample = 32;
        // sizeOfChannel = 4;
        break;
    case eTuttlePluginBitDepth32f:
        oiioBitDepth = TypeDesc::FLOAT;
        bitsPerSample = 32;
        // sizeOfChannel = 4;
        break;
    case eTuttlePluginBitDepth64:
        oiioBitDepth = TypeDesc::UINT64;
        bitsPerSample = 64;
        // sizeOfChannel = 8;
        break;
    case eTuttlePluginBitDepth64f:
        oiioBitDepth = TypeDesc::DOUBLE;
        bitsPerSample = 64;
        // sizeOfChannel = 8;
        break;
    } // switch

    // Base spec with a stub nChannels and size (setPartWindows() below sets the windows of each part)
    const OfxRectI& firstBounds = viewsBounds.begin()->second;
    ImageSpec spec(firstBounds.x2 - firstBounds.x1, firstBounds.y2 - firstBounds.y1, 4, oiioBitDepth);
    // The display window of every part (setPartWindows()): OpenEXR refuses a multi-part file whose parts have different
    // display windows, a shared attribute (MultiPartOutputFile, overrideSharedAttributes false by default, OpenEXR
    // ImfMultiPartOutputFile.h). With Clip To RoD, the bounds are the input RoDs and the display window is the format
    // selected by the user, in the source's pixels; else it is the union of the bounds of the views (their formats:
    // with Format Input in a host without the clip format, each view's format is its own RoD).
    OfxRectI display = firstBounds;
    for (map<int, OfxRectI>::const_iterator it = viewsBounds.begin(); it != viewsBounds.end(); ++it) {
        Coords::rectBoundingBox(display, it->second, &display);
    }
    {
        bool clipToRoD = false;
        if (_clipToRoD && !_clipToRoD->getIsSecret()) {
            _clipToRoD->getValue(clipToRoD);
        }
        if (clipToRoD) {
            // The file has the source's pixels and PAR (pixelAspectRatio, see getOutputRoD()) at the render scale (the
            // bounds): the format, in canonical coordinates, is converted to them, to the nearest pixel
            // (toPixelNearest()), so that the file is consistent when the format has another PAR (PAL from a source of
            // PAR 2: 784.8 / 2 = 392 pixels, not 720), and at a render scale other than 1 (Natron#2413).
            OfxRectI format;
            double formatPar;
            getSelectedOutputFormat(time, viewsToRender.begin()->first, &format, &formatPar);
            Coords::toPixelNearest(Coords::formatToCanonical(format, formatPar), renderScale, pixelAspectRatio, &display);
        }
    }
    {
        // the Metadata param (#81; it can't give the names that the other params set below, kMetadataPluginNames,
        // nor, in a texture, kMetadataTextureNames)
        string metadata;
        _metadata->getValue(metadata);
        const string error = addMetadataAttributes(metadata, getTextureformat(*data->output) != eParamTextureformatNone, &spec);
        if (!error.empty()) {
            persistentErrorAndThrow(*this, error);
        }
        if (!spec.find_attribute("DateTime")) {
            // else OpenImageIO's EXR and TIFF writers and make_texture() set it to the current time (v3.1.8.0
            // exroutput.cpp:962-973, tiffoutput.cpp:860-871, maketexture.cpp:1605-1609)
            const string dateTime = sourceDateEpochDateTime();
            if (!dateTime.empty()) {
                spec.attribute("DateTime", dateTime);
            }
        }
    }
    if ((renderScale.x != 1.) || (renderScale.y != 1.)) {
        // A file written at a render scale other than 1 is Proxy File, at Proxy Scale (GenericWriter's outputFile(),
        // Natron#2413), which ReadOIIO and ReadEXR read to detect the scale of a proxy file (kIOProxyScaleAttribute): the
        // formats that can't hold it drop it
        spec.attribute(kIOProxyScaleAttribute, static_cast<float>(_proxyScaleParam->getValueAtTime(time)));
    }
    int quality = 100;
    if (!_quality->getIsSecret()) {
        _quality->getValue(quality);
    }
    double dwaCompressionLevel = 45.;
    if (!_dwaCompressionLevel->getIsSecret()) {
        _dwaCompressionLevel->getValue(dwaCompressionLevel);
    }
    int zipCompressionLevel = 4;
    if (!_zipCompressionLevel->getIsSecret()) {
        _zipCompressionLevel->getValue(zipCompressionLevel);
    }
    int zstdCompressionLevel = kParamOutputZSTDCompressionLevelDefault;
    if (!_zstdCompressionLevel->getIsSecret()) {
        _zstdCompressionLevel->getValue(zstdCompressionLevel);
    }
    int lj2kQuality = kParamOutputLJ2KQualityDefault;
    if (!_lj2kQuality->getIsSecret()) {
        _lj2kQuality->getValue(lj2kQuality);
    }
    const EOutputOrientation orientation = ofxsChoiceToEnum(_orientation->getValue(), eOutputOrientationR90CounterClockwise).value_or(eOutputOrientationNormal);
    const EParamCompression compressionE = ofxsChoiceToEnum(_compression->getValue(), eParamCompressionLast).value_or(eParamCompressionAuto);
    string compression;
    const EParamLineOrder lineOrderE = ofxsChoiceToEnum(_lineOrder->getValue(), eParamLineOrderRandomY).value_or(eParamLineOrderIncreasingY);
    string lineOrder;

    switch (compressionE) {
    case eParamCompressionAuto: {
        // Set compression string for formats that only have a single compression type: the formats with a quality
        if (isQualityFormat(data->output->format_name())) {
            compression = data->output->format_name();
        }
    } break;
    case eParamCompressionNone: // EXR, TIFF, IFF
        compression = "none";
        break;
    case eParamCompressionZip: // EXR, TIFF, Zfile
        compression = "zip";
        break;
    case eParamCompressionZips: // EXR
        compression = "zips";
        break;
    case eParamCompressionRle: // DPX, IFF, EXR, TGA, RLA
        compression = "rle";
        break;
    case eParamCompressionPiz: // EXR
        compression = "piz";
        break;
    case eParamCompressionPxr24: // EXR
        compression = "pxr24";
        break;
    case eParamCompressionB44: // EXR
        compression = "b44";
        break;
    case eParamCompressionB44a: // EXR
        compression = "b44a";
        break;
    case eParamCompressionDWAa: // EXR
        compression = "dwaa";
        break;
    case eParamCompressionDWAb: // EXR
        compression = "dwab";
        break;
    case eParamCompressionHTJ2K256: // EXR
        compression = "htj2k256";
        break;
    case eParamCompressionHTJ2K32: // EXR
        compression = "htj2k32";
        break;
    case eParamCompressionZSTD: // EXR
        compression = "zstd";
        break;
    case eParamCompressionLJ2K: // EXR
        compression = "lj2k";
        break;
    case eParamCompressionLZW: // TIFF
        compression = "lzw";
        break;
    case eParamCompressionCCITTRLE: // TIFF
        compression = "ccittrle";
        break;
    case eParamCompressionJPEG: // TIFF
        compression = "jpeg";
        break;
    case eParamCompressionPACKBITS: // TIFF
        compression = "packbits";
        break;
    }
    if (isEXR && ((compressionE == eParamCompressionZSTD) || (compressionE == eParamCompressionLJ2K)) && !oiioWritesEXRZstdAndLJ2K()) {
        data->compressionWrittenAsZip = (compressionE == eParamCompressionZSTD) ? "zstd" : "lj2k";
    }

    switch (lineOrderE) {
    case eParamLineOrderIncreasingY:
        lineOrder = "increasingY";
        break;
    case eParamLineOrderDecreasingY:
#if OIIO_VERSION < 20602
        // OpenImageIO < 2.6.2 reads out of bounds when writing decreasingY EXR files
        // (fixed by https://github.com/AcademySoftwareFoundation/OpenImageIO/pull/4215)
        if (isEXR) {
            persistentErrorAndThrow(*this, "Line Order decreasingY requires OpenImageIO 2.6.2 or later.");
        }
#endif
        lineOrder = "decreasingY";
        break;
    case eParamLineOrderRandomY:
        lineOrder = "randomY";
        break;
    }

    spec.attribute("oiio:BitsPerSample", bitsPerSample);
    // oiio:UnassociatedAlpha should be set if the data buffer is unassociated/unpremultiplied.
    // However, WriteOIIO::getExpectedInputPremultiplication() stated that input to the encode()
    // function should always be premultiplied/associated
    // spec.attribute("oiio:UnassociatedAlpha", premultiply);
#ifdef OFX_IO_USING_OCIO
    string ocioColorspace;
    _ocio->getOutputColorspaceAtTime(time, ocioColorspace);
    // the names of the param's value (a role, as a menu edit saves it, an alias or a colorspace), any of which may be
    // one of the names below (colorspaceNamesToMatch(): the name of its colorspace in the config, e.g. compositing_log
    // is Cineon Log Curve in Natron's natron config and color_picking is sRGB in nuke-default, then that colorspace's
    // aliases, e.g. Gamma2.2 for "Gamma 2.2 Encoded Rec.709" in Natron's natron config, then the value)
    const std::vector<string> names = _ocio->colorspaceNamesToMatch(ocioColorspace);
    auto is = [&](const char* name) { return std::find(names.begin(), names.end(), name) != names.end(); };
    float gamma = 0.f;
    string colorSpaceStr;
    if (is("Gamma1.8") || is("g18_rec709")) {
        // Gamma1.8 in nuke-default
        // g18_rec709 (and g22_rec709 below) in OCIO's built-in studio configs, which have no Gamma1.8 or Gamma2.2
        colorSpaceStr = "GammaCorrected";
        gamma = 1.8f;
    } else if (is("Gamma2.2") || is("g22_rec709") || is("vd8") || is("vd10") || is("vd16") || is("VD16")) {
        // Gamma2.2 in nuke-default
        // vd8, vd10, vd16 in spi-anim and spi-vfx
        // VD16 in blender
        colorSpaceStr = "GammaCorrected";
        gamma = 2.2f;
    } else if (is("sRGB") || is("sRGB Curve") || is("sRGB D65") || is("sRGB (D60 sim.)") || is("out_srgbd60sim") || is("rrt_srgb") || is("srgb8")) {
        // sRGB in nuke-default and blender
        // sRGB Curve (the color_picking role) in natron, as in WritePNG and WriteFFmpeg
        // out_srgbd60sim or "sRGB (D60 sim.)" in aces 1.0.0
        // rrt_srgb in aces
        // srgb8 in spi-vfx
        colorSpaceStr = "sRGB";
    } else if (is("Rec709") || is("nuke_rec709") || is("Rec 709 Curve") || is("Rec.709 - Full") || is("out_rec709full") || is("rrt_rec709") || is("hd10")) {
        // Rec709 in nuke-default
        // nuke_rec709 in blender
        // out_rec709full or "Rec.709 - Full" in aces 1.0.0
        // rrt_rec709 in aces
        // hd10 in spi-anim and spi-vfx
        colorSpaceStr = "Rec709";
    } else if (is("KodakLog") || is("Cineon") || is("Cineon Log Curve") || is("REDlogFilm") || is("lg10")) {
        // Cineon in nuke-default
        // REDlogFilm in aces 1.0.0
        // lg10 in spi-vfx and blender
        colorSpaceStr = "KodakLog";
    } else if (is(OCIO::ROLE_SCENE_LINEAR) || is("Linear") || is("linear") || is("ACES2065-1") || is("aces") || is("lnf") || is("ln16")) {
        // linear in nuke-default
        // ACES2065-1 in aces 1.0.0
        // aces in aces
        // lnf, ln16 in spi-anim and spi-vfx
        colorSpaceStr = "Linear";
    } else if (is(OCIO::ROLE_DATA) || is("raw") || is("Raw") || is("ncf")) {
        // raw in nuke-default
        // raw in aces
        // Raw in blender
        // ncf in spi-anim and spi-vfx
        // leave empty
    } else {
        // Another color-space (#82): its Color Interop ID in the OCIO config, if it has one (OpenColorIO 2.5 and
        // later), e.g. "srgb_p3d65_display" for Display P3. OpenImageIO 3.1 and later recognize these IDs and
        // write the color space metadata that the format can hold from them (e.g. a cICP chunk in a PNG file),
        // instead of the sRGB metadata that some writers default to (PNG, OpenImageIO 3.1.17 png_pvt.h:638-639).
        // Otherwise, don't do anything.
        colorSpaceStr = ocioInteropID(_ocio->getConfig(), ocioColorspace);
    }
    if (!colorSpaceStr.empty()) {
        spec.attribute("oiio:ColorSpace", colorSpaceStr);
    }
    if (gamma != 0.) {
        spec.attribute("oiio:Gamma", gamma);
    }
#endif // ifdef OFX_IO_USING_OCIO
    if (!_quality->getIsSecret()) {
        compression += ':' + std::to_string(quality);
    } else if (!_dwaCompressionLevel->getIsSecret()) {
        compression += ':' + std::to_string((int)dwaCompressionLevel);
    } else if (!_zipCompressionLevel->getIsSecret()) {
        compression += ':' + std::to_string(zipCompressionLevel); // zip and zips compression level 1 to 9 range
    } else if (!_zstdCompressionLevel->getIsSecret()) {
        compression += ':' + std::to_string(zstdCompressionLevel); // zstd compression level 1 to 22 range
    } else if (!_lj2kQuality->getIsSecret()) {
        compression += ':' + std::to_string(lj2kQuality); // lj2k quality 1 to 150 range
    }
    spec.attribute("Orientation", static_cast<int>(orientation) + 1);
    if (isEXR && !lineOrder.empty()) {
        spec.attribute("openexr:lineOrder", lineOrder);
    }
    if (!compression.empty()) { // some formats have a good value for the default compression
        spec.attribute("compression", compression);
    }
    if (pixelAspectRatio != 1.) {
        spec.attribute("PixelAspectRatio", pixelAspectRatio);
    }
    if (writesACESContainer()) {
        // #619: the container's half floats without compression, whatever Bit Depth and Compression say (as the
        // reference host, which writes no compression), and the ACES2065-1 colour space, which the strict policy
        // requires (OpenImageIO 3.1.17 exroutput.cpp:401-409); the strict policy fails open() with the reason for
        // what it can't write (the channels, a Texture Format, the Metadata param's attributes), and adds the AP0
        // chromaticities and acesImageContainerFlag (exroutput.cpp:427-434)
        spec.set_format(TypeDesc::HALF);
        spec.attribute("oiio:BitsPerSample", 16);
        spec.attribute("compression", "none");
        spec.attribute("oiio:ColorSpace", "lin_ap0_scene");
        spec.attribute("openexr:ACESContainerPolicy", "strict");
        data->compressionWrittenAsZip = nullptr;
    }

    assert(!planes.empty());
    // #619: the names of the channels of a plane: the name of its layer if it is not the colour plane, and viewName if
    // it is not empty (a view other than the hero view, in a single part), view.layer.channel, or layer.view.channel
    // with Standard Layer Names (as OpenEXR's multi-view files name them, OpenEXR ImfMultiView.h), and the name of its
    // layer, empty for the colour plane.
    const bool standardLayerNames = _standardLayerNames && !_standardLayerNames->getIsSecret() && _standardLayerNames->getValue();
    struct PlaneChannels {
        vector<string> channels;
        string layer;
    };
    auto planeChannelNames = [&](const string& ofxPlane, const string& viewName) {
        const bool isColor = ((ofxPlane == kFnOfxImagePlaneColour) || (ofxPlane == kOfxImageComponentRGB) || (ofxPlane == kOfxImageComponentAlpha) || (ofxPlane == kOfxImageComponentRGBA));
        const string rawComponents = (ofxPlane == kFnOfxImagePlaneColour) ? _inputClip->getPixelComponentsProperty() : ofxPlane;
        MultiPlane::ImagePlaneDesc plane, pairedPlane;
        MultiPlane::ImagePlaneDesc::mapOFXComponentsTypeStringToPlanes(rawComponents, &plane, &pairedPlane);
        PlaneChannels result;
        result.layer = ((plane.getNumComponents() > 0) && !isColor) ? plane.getPlaneLabel() : string();
        const string layerPrefix = result.layer.empty() ? string() : result.layer + '.';
        const string viewPrefix = viewName.empty() ? string() : viewName + '.';
        const string prefix = standardLayerNames ? layerPrefix + viewPrefix : viewPrefix + layerPrefix;
        const std::vector<std::string> planeChannels = plane.getChannels();
        if (!packingRequired) {
            for (const string& c : planeChannels) {
                result.channels.push_back(prefix + c);
            }
        } else {
            // packingMapping holds the selected R/G/B/A checkboxes (and -1 for padding): a selected channel
            // may be missing from the plane (A of an RGB plane), so don't index past planeChannels (#90)
            static const char* const rgbaNames[4] = { "R", "G", "B", "A" };
            for (std::size_t i = 0; i < packingMapping.size(); ++i) {
                const int c = packingMapping[i];
                if ((c >= 0) && (c < (int)planeChannels.size())) {
                    result.channels.push_back(prefix + planeChannels[c]);
                } else {
                    result.channels.push_back(prefix + rgbaNames[(c >= 0 && c < 4) ? c : (i < 4 ? i : 3)]);
                }
            }
        }

        return result;
    };
    // A writer that has no alpha (supports("alpha") false) gets the RGB of an RGBA part, without its alpha: some of
    // them refuse more than 3 channels, e.g. OpenImageIO's pnm writer (PFM, PPM) and its hdr writer (Radiance HDR),
    // which claim only "ioproxy" (OpenImageIO 3.2.3 pnmoutput.cpp:21-24 and :219-220, hdroutput.cpp:21-24 and
    // :203-204), while the jpeg writer drops the channels after the third itself (jpegoutput.cpp:209-213). Only the
    // channels R, G, B, A are changed: a layer written alone comes through encode(), which names them so. Layer names
    // (e.g. "mask.A") come only with several layers or views, in parts, which these writers refuse (no "multiimage"),
    // or in a single part, where a 4th channel such as mask.A is a layer that the user asked for, not the alpha of the
    // image: dropping it would lose it, so that case is not touched. The pixels need no change: encodePart()
    // passes OpenImageIO the stride of the source's pixels, so it reads only their first 3 channels, which GenericWriter
    // made the RGB of a format without alpha (supportsAlpha(), the same query): a premultiplied input as it is (over
    // black), never unpremultiplied (fetchPlaneConvertAndCopy()).
    // The alpha that is dropped is then warned about (endEncode()), as WriteFFmpeg warns when its encoder writes no
    // alpha, unless the image is opaque: Input Premult set to Opaque, or a source without alpha (whose alpha
    // GenericWriter made 1). An Alpha image (one channel) is never dropped: it is written as gray.
    const bool writesAlpha = data->output->supports("alpha");
    const bool opaque = (ofxsChoiceToEnum(_premult->getValueAtTime(time), eImageUnPreMultiplied).value_or(eImagePreMultiplied) == eImageOpaque)
        || (_inputClip->getPixelComponents() != ePixelComponentRGBA);
    auto isAlphaName = [](const string& name) { return (name == "A") || (name == "alpha"); };
    auto setChannels = [&](ImageSpec& partSpec, vector<string> channels) {
        if ((channels.size() == 4) && isAlphaName(channels[3])) {
            if (writesAlpha) {
                partSpec.alpha_channel = 3;
            } else {
                channels.pop_back();
                partSpec.alpha_channel = -1;
                if (!opaque) {
                    data->alphaDroppedFormat = data->output->format_name();
                }
            }
        } else if ((channels.size() == 1) && isAlphaName(channels[0])) {
            // Alpha component only
            partSpec.alpha_channel = 0;
        } else {
            // no alpha
            partSpec.alpha_channel = -1;
        }
        partSpec.nchannels = channels.size();
        partSpec.channelnames = channels;
    };
    // the layer of each part, with Split Views,Layers (First Part Layer)
    vector<string> partLayers;
    switch (partsSplitting) {
    case eLayerViewsSinglePart: {
        data->specs.resize(1);
        data->cropX.resize(1);

        ImageSpec partSpec = spec;
        // #619: the hero view, whose channels have no view name, and which is the first of multiView (the default
        // view of OpenEXR, ImfMultiView.h): Hero View, or the first view
        int heroView = viewsToRender.begin()->first;
        if (_heroView && !_heroView->getIsSecret() && (viewsToRender.size() > 1)) {
            const int hero_i = _heroView->getValue();
            if ((hero_i > 0) && (hero_i < _heroView->getNOptions())) {
                string heroName;
                _heroView->getOption(hero_i, heroName);
                std::map<int, string>::const_iterator hero = std::find_if(viewsToRender.begin(), viewsToRender.end(), [&](const std::pair<const int, string>& v) { return v.second == heroName; });
                if (hero == viewsToRender.end()) {
                    persistentErrorAndThrow(*this, "The hero view, " + heroName + ", is not one of the views written");
                }
                heroView = hero->first;
            }
        }
        // the names of the views in the file
        map<int, string> viewNames = viewsToRender;
        if (writesACESContainer() && (viewsToRender.size() > 1)) {
            // #619: a stereo ACES container has the views right, unprefixed, and left, with its channels left.R...
            // and multiView "right", "left" (SMPTE ST 2065-4:2023 4.2, 8.44), which OpenImageIO's strict policy
            // checks only for the channels; the views are matched whatever their case (Natron's are Left and Right)
            if (viewsToRender.size() != 2) {
                persistentErrorAndThrow(*this, "ACES Compliant: an ACES container holds one view, or the two views right and left");
            }
            for (std::pair<const int, string>& view : viewNames) {
                const char* const name = (view.first == heroView) ? "right" : "left";
                if (!Strutil::iequals(view.second, name)) {
                    persistentErrorAndThrow(*this, "ACES Compliant: a stereo ACES container holds the right view as R, G, B, A and the left one as left.R, left.G, left.B, left.A: name the views right and left, and set Hero View to right (the views are " + viewsToRender.begin()->second + " and " + viewsToRender.rbegin()->second + ", and the hero view is " + viewsToRender.at(heroView) + ")");
                }
                view.second = name;
            }
        }

        if (viewNames.size() > 1) {
            vector<ustring> ustrvec;
            ustrvec.push_back(ustring(viewNames.at(heroView)));
            for (map<int, string>::const_iterator it = viewNames.begin(); it != viewNames.end(); ++it) {
                if (it->first != heroView) {
                    ustrvec.push_back(ustring(it->second));
                }
            }
            partSpec.attribute("multiView", TypeDesc(TypeDesc::STRING, (int)ustrvec.size()), &ustrvec[0]);
        }
        vector<string> channels;

        for (map<int, string>::const_iterator view = viewNames.begin(); view != viewNames.end(); ++view) {
            /// Prefix the view name for all views except the hero view
            const string viewName = ((viewNames.size() > 1) && (view->first != heroView)) ? view->second : string();
            for (std::list<string>::const_iterator it = planes.begin(); it != planes.end(); ++it) {
                const vector<string> planeChannels = planeChannelNames(*it, viewName).channels;
                channels.insert(channels.end(), planeChannels.begin(), planeChannels.end());
            }
        }
        setChannels(partSpec, std::move(channels));
        // (every view has the union of the windows)
        data->cropX[0] = setPartWindows(*data->output, display, viewsBounds.at(viewsToRender.begin()->first), partSpec);
        data->specs[0] = partSpec;
        break;
    }
    case eLayerViewsSplitViews: {
        data->specs.resize(viewsToRender.size());
        data->cropX.resize(viewsToRender.size());

        int specIndex = 0;
        for (map<int, string>::const_iterator view = viewsToRender.begin(); view != viewsToRender.end(); ++view) {
            ImageSpec partSpec = spec;
            if (viewsToRender.size() > 1) {
                partSpec.attribute("view", view->second);
            }
            vector<string> channels;
            for (std::list<string>::const_iterator it = planes.begin(); it != planes.end(); ++it) {
                const vector<string> planeChannels = planeChannelNames(*it, string()).channels;
                channels.insert(channels.end(), planeChannels.begin(), planeChannels.end());
            }
            setChannels(partSpec, std::move(channels));
            data->cropX[specIndex] = setPartWindows(*data->output, display, viewsBounds.at(view->first), partSpec);
            data->specs[specIndex] = partSpec;
            ++specIndex;
        }
        break;
    }
    case eLayerViewsSplitViewsLayers: {
        data->specs.resize(viewsToRender.size() * planes.size());
        data->cropX.resize(viewsToRender.size() * planes.size());

        int specIndex = 0;
        for (map<int, string>::const_iterator view = viewsToRender.begin(); view != viewsToRender.end(); ++view) {
            for (std::list<string>::const_iterator it = planes.begin(); it != planes.end(); ++it) {
                ImageSpec partSpec = spec;
                PlaneChannels planeChannels = planeChannelNames(*it, string());
                setChannels(partSpec, std::move(planeChannels.channels));
                partLayers.push_back(std::move(planeChannels.layer));
                if (viewsToRender.size() > 1) {
                    partSpec.attribute("view", view->second);
                }
                data->cropX[specIndex] = setPartWindows(*data->output, display, viewsBounds.at(view->first), partSpec);
                data->specs[specIndex] = partSpec;

                ++specIndex;
            }
        }
        break;
    }
    } // switch

    // #619: Truncate Channel Names, to the 31 bytes of OpenEXR 1.x (not inside a UTF-8 character); two channels of a
    // part with the same name would be one in the file (OpenEXR's ChannelList is a map)
    if (_truncateChannelNames && !_truncateChannelNames->getIsSecret() && _truncateChannelNames->getValue()) {
        const std::size_t kMaxName = 31;
        for (ImageSpec& partSpec : data->specs) {
            std::set<string> names;
            for (string& name : partSpec.channelnames) {
                if (name.size() > kMaxName) {
                    std::size_t n = kMaxName;
                    while ((n > 0) && ((static_cast<unsigned char>(name[n]) & 0xC0) == 0x80)) {
                        --n; // (name[n] continues a UTF-8 character)
                    }
                    name.resize(n);
                }
                if (!names.insert(name).second) {
                    persistentErrorAndThrow(*this, "Truncate Channel Names: two channels would be named " + name);
                }
            }
        }
    }
    // #619: First Part Layer: the parts of that layer first (the colour layer is rgba, as the reference host names it)
    if (_firstPart && !_firstPart->getIsSecret() && (partsSplitting == eLayerViewsSplitViewsLayers)) {
        string firstLayer;
        _firstPart->getValue(firstLayer);
        if (!firstLayer.empty()) {
            vector<int> first, others;
            auto layerName = [&](int i) { return partLayers[i].empty() ? string("rgba") : partLayers[i]; };
            for (int i = 0; i < (int)partLayers.size(); ++i) {
                (Strutil::iequals(layerName(i), firstLayer) ? first : others).push_back(i);
            }
            if (first.empty()) {
                persistentErrorAndThrow(*this, "First Part Layer: the layer " + firstLayer + " is not written");
            }
            // (the other layers in alphanumeric order, as the reference host writes them, ignoring case as the match
            // above does; the parts of a layer keep the order of the views)
            std::stable_sort(others.begin(), others.end(), [&](int a, int b) { return Strutil::iless(layerName(a), layerName(b)); });
            // (appended one by one: GCC 14 warns, -Wstringop-overflow, about the memmove of a range insert() here,
            // which it can't prove copies within the new storage, although the two vectors are distinct)
            first.reserve(first.size() + others.size());
            for (int i : others) {
                first.push_back(i);
            }
            if (!std::is_sorted(first.begin(), first.end())) {
                data->fileOrder = first;
            }
        }
    }
    data->autocrop = !_autocrop->getIsSecret() && _autocrop->getValue();
    data->deferred = data->autocrop || !data->fileOrder.empty();

    // #82: the ICC profile, in the RGB and RGBA images of the formats that hold one (generated once, see
    // ICCProfileCache; a failure fails the render with a persistent message)
    if (canEmbedICCProfile(*data->output)) {
        ICCProfilePtr icc;
        for (ImageSpec& partSpec : data->specs) {
            if (partSpec.nchannels < 3) {
                continue;
            }
            if (!icc) {
                icc = _icc.getProfile(time);
                if (!icc) {
                    break; // None
                }
            }
            // (the size is at most kMaxICCProfileSize, or that of a generated profile)
            partSpec.attribute("ICCProfile", TypeDesc(TypeDesc::UINT8, static_cast<int>(icc->size())), icc->data());
            // The profile describes the colours, without other colour metadata: a PNG file should have at most one of
            // iCCP and sRGB (PNG Third Edition, 11.3.2.5), and libpng 1.6.45 and later write both if asked. "unknown"
            // is a name that no OpenImageIO from 2.4 to 3.2 takes for sRGB, a gamma or a CICP: with an empty or
            // missing name, OpenImageIO 3.2 writes an sRGB chunk (v3.2.2.0 png_pvt.h:697, color_ocio.cpp:3599-3611),
            // and so does 3.1 for the names and Color Interop IDs that are sRGB (v3.1.17.0 png_pvt.h:638-639,
            // :689-694).
            partSpec.attribute("oiio:ColorSpace", "unknown");
        }
    }

    const EParamTextureformat textureformat = getTextureformat(*data->output);
    if (textureformat != eParamTextureformatNone) {
        // Textures are written by ImageBufAlgo::make_texture() in encodePart(), which
        // creates the tiled, MIP-mapped file itself.
        if (data->specs.size() != 1) {
            persistentErrorAndThrow(*this, "Texture output only supports writing a single layer and view.");
        }
        if (writesACESContainer()) {
            persistentErrorAndThrow(*this, "An ACES container can't be a texture: uncheck ACES Compliant, or set Texture Format to None.");
        }
        data->makeTexture = true;
        {
            // (s,t, as maketx --swrap and --twrap write them)
            static const char* const kWrapModes[] = { kWrapModeBlack, kWrapModeClamp, kWrapModePeriodic, kWrapModeMirror }; // EParamWrapMode
            const auto wrapMode = [](const ChoiceParam& param) {
                return kWrapModes[ofxsChoiceToEnum(param.getValue(), eParamWrapModeMirror).value_or(eParamWrapModeBlack)];
            };
            data->textureWrapModes = string(wrapMode(*_wrapModeS)) + ',' + wrapMode(*_wrapModeT);
        }
        switch (textureformat) {
        case eParamTextureformatLatLong:
            data->textureMode = ImageBufAlgo::MakeTxEnvLatl;
            break;
        case eParamTextureformatShadow:
            if (data->specs[0].nchannels != 1) {
                persistentErrorAndThrow(*this, "Shadow maps require a single-channel image (e.g. depth or alpha).");
            }
            data->textureMode = ImageBufAlgo::MakeTxShadow;
            break;
        case eParamTextureformatPlain:
        default:
            data->textureMode = ImageBufAlgo::MakeTxTexture;
            break;
        }

        return;
    }
    if (!data->deferred) {
        openOutput(*data);
    }
} // WriteOIIOPlugin::beginEncodeParts

// If the file exists (which means "overwrite" was checked), removes it (Natron #666). Called by openOutput(), just
// before the file is written, after every check of beginEncodeParts(), so that a refused render leaves the existing
// file.
void
WriteOIIOPlugin::removeExistingFile(const string& filename)
{
    if (Filesystem::exists(filename)) {
        string err;
        if (!Filesystem::remove(filename, err)) {
            persistentErrorAndThrow(*this, err);
        }
    }
}

void
WriteOIIOPlugin::openOutput(WriteOIIOEncodePlanesData& data)
{
    assert(!data.opened);
    removeExistingFile(data.filename);
    // opens data.output with every part of data.specs (in the order of the file); false, or an exception, on failure
    auto openParts = [&]() {
        if (data.output->supports("ioproxy")) {
            data.file = std::make_unique<CheckedFile>(data.filename);
            // set_ioproxy(), not the oiio:ioproxy attribute, which the multi-part EXR writer ignores (OpenImageIO
            // 3.1.17 exroutput.cpp:765-790); true, since the output supports ioproxy
            (void)data.output->set_ioproxy(data.file.get());
        }
        vector<ImageSpec> specs;
        if (data.fileOrder.empty()) {
            specs = data.specs;
        } else {
            for (int i : data.fileOrder) {
                specs.push_back(data.specs[i]);
            }
        }
        // Some formats only support opening all subimages at once.
        // See https://openimageio.readthedocs.io/en/stable/imageoutput.html
        return data.output->open(data.filename, specs.size(), &specs.front());
    };
    if (!callOIIO(data.filename, openParts)) {
        // A writer may refuse 1 or 2 channels, which GenericWriter gives for an Alpha image, an XY plane (motion
        // vectors, disparity) or one or two checked channels. In OpenImageIO 3.2.3, the writers of PFM and PPM (pnm),
        // BMP, HEIF and AVIF, and JPEG 2000 refuse 2 channels, and those of Radiance HDR, GIF, WebP and IFF 1 and 2
        // (e.g. pnmoutput.cpp:219-220, hdroutput.cpp:203-204, iffoutput.cpp:161-165), while others write them
        // (OpenEXR, TIFF, PNG as gray and alpha, JPEG as gray or as the first 2 channels of RGB,
        // jpegoutput.cpp:214-228). OpenImageIO has no query for the numbers of channels that a writer takes, so a
        // failed open() with a part of 1 or 2 channels is taken to be about that number: the parts of 1 or 2 channels
        // (all of them, in a file of several parts) are opened again, once, as 3 channels, as WritePFM writes them
        // (copyLine()): a single channel replicated in R, G and B (gray), 2 channels with a third of zeros. If that
        // fails too, both errors are reported (the second, once the number of channels is accepted, may be the
        // cause, e.g. a directory that doesn't exist). Only a writer that wrote nothing through the proxy is opened
        // again (the proxy creates the file at the first write); the writers that open 1 or 2 channels are unchanged.
        // ACES Compliant is never retried: its strict policy refuses the channels of an Alpha or 2-channel image
        // (OpenImageIO 3.2.3 exroutput.cpp:364-392), and gray or a zero B would make a container of other data.
        const bool fewChannels = std::any_of(data.specs.begin(), data.specs.end(), [](const ImageSpec& s) { return (s.nchannels == 1) || (s.nchannels == 2); });
        const string error = outputError(data);
        if (!fewChannels || writesACESContainer() || (data.file && data.file->used())) {
            reportWriteError(data.filename, error);
        }
        data.output.reset(); // (before the file, which its destructor may still use)
        data.file.reset();
        data.output = ImageOutput::create(data.filename);
        if (!data.output) {
            (void)OIIO::geterror();
            reportWriteError(data.filename, error);
        }
        data.padded.assign(data.specs.size(), 0);
        for (std::size_t part = 0; part < data.specs.size(); ++part) {
            ImageSpec& spec = data.specs[part];
            if (spec.nchannels == 1) {
                spec.channelnames = { "R", "G", "B" };
                spec.alpha_channel = -1; // (gray, not alpha)
            } else if (spec.nchannels == 2) {
                // (OpenImageIO's default name of the third channel, ImageSpec::default_channel_names(), unless the
                // part has it)
                const bool hasB = std::find(spec.channelnames.begin(), spec.channelnames.end(), "B") != spec.channelnames.end();
                spec.channelnames.push_back(hasB ? "channel2" : "B");
            } else {
                continue;
            }
            data.padded[part] = spec.nchannels;
            spec.nchannels = 3;
        }
        bool reopened = false;
        string retryError;
        try {
            reopened = openParts();
            if (!reopened) {
                retryError = outputError(data);
            }
        } catch (const std::exception& e) {
            retryError = e.what();
        }
        if (!reopened) {
            reportWriteError(data.filename, error + "; as 3 channels: " + (retryError.empty() ? string("failed") : retryError));
        }
    }
    data.opened = true;
}

// The error of data.output (which it clears), with the failure of its file
string
WriteOIIOPlugin::outputError(const WriteOIIOEncodePlanesData& data)
{
    string error = data.output->geterror();
    // e.g. "File too large", which the error of OpenImageIO may not say ("Failed OpenEXR write: ... File output failed.")
    if (data.file && !data.file->failure().empty() && (error.find(data.file->failure()) == string::npos)) {
        error += (error.empty() ? "" : " (") + data.file->failure() + (error.empty() ? "" : ")");
    }

    return error;
}

void
WriteOIIOPlugin::reportOutputError(const WriteOIIOEncodePlanesData& data)
{
    reportWriteError(data.filename, outputError(data));
}

void
WriteOIIOPlugin::reportWriteError(const string& filename,
                                  const string& error)
{
    persistentErrorAndThrow(*this, "Cannot write " + filename + (error.empty() ? string() : ": " + error));
}

// #378: writes the image of a tiled spec by rows of tiles, as ImageOutput::write_image() does, but stops at the first
// row that fails. write_image() goes on with the next rows (OpenImageIO 3.1.17 imageoutput.cpp:658-668, "ok &="), and
// OpenEXR's TiledOutputFile::writeTiles() then waits forever for the tile buffer that the failed write left locked
// (OpenEXR 3.5.5 ImfTiledOutputFile.cpp:1288-1308: no post() when bufferedTileWrite() throws), so that a tiled EXR
// file hung the render on a full disk. firstRow is the first row of the image, ystride may be negative.
static bool
writeTileRows(ImageOutput& output,
              TypeDesc format,
              const char* firstRow,
              stride_t xstride,
              stride_t ystride)
{
    const ImageSpec& spec = output.spec();
    assert(spec.tile_height > 0);
    for (int y = 0; y < spec.height; y += spec.tile_height) {
        const int yend = (std::min)(y + spec.tile_height, spec.height);
        if (!output.write_tiles(spec.x, spec.x + spec.width, spec.y + y, spec.y + yend, spec.z, spec.z + 1, format,
                                firstRow + (ptrdiff_t)y * ystride, xstride, ystride, AutoStride)) {
            return false;
        }
    }

    return true;
}

// #605: the ImageOutput that ImageBufAlgo::make_texture() writes a texture with (its "maketx:fileformatname" config
// attribute, OpenImageIO 3.1.17 maketexture.cpp:1203-1206): it forwards every call to the ImageOutput of the texture's
// format, but once a write of pixels has failed, the next ones fail at once, without reaching that writer.
// make_texture() writes each MIP level with ImageOutput::write_image() (maketexture.cpp:791, imagebuf.cpp:1621), which
// goes on with the next row of tiles after a failed one (imageoutput.cpp:658-668, "ok &="), and OpenEXR then waits
// forever for the tile buffer that the failed write left locked (OpenEXR 3.5.5 ImfTiledOutputFile.cpp:1288-1308: no
// post() when bufferedTileWrite() throws), so that a texture hung the render when the disk filled, as the tiled images
// that writeTileRows() writes did. Not a format-specific case: it wraps the writer of any texture format.
// make_texture() creates it by its format name, kTextureOutputFormat (declared once, by declareTextureOutput()), and
// the creator takes no argument: it takes the name of the format to wrap from the TextureOutput::Format that the
// make_texture() call holds.
// Known limitation: the creator points into this plug-in's binary, and it can't be removed. OpenImageIO has no call
// that undeclares a format (imageio.h declares only declare_imageio_format()), and it keeps the first creator of a
// name (OpenImageIO 3.2.3 imageioplugin.cpp:100-101), so a host that unloads this binary while libOpenImageIO stays
// loaded leaves a dangling creator, which a reloaded binary does not replace, and the next texture write calls it.
// Natron never unloads plug-in binaries, so only such other hosts are concerned.
// (The format has no extension, so only its name creates it. make_texture() also reads the name to resize a LatLong
// Environment for OpenEXR (OpenImageIO 3.2.3 maketexture.cpp:1803-1810), which it then does only for a .exr file
// name, as before this format, when the name was not set.)
#define kTextureOutputFormat "openfxiotexture" // (no '.': ImageOutput::create() takes what follows one for an extension)

class TextureOutput FINAL
    : public ImageOutput {
public:
    explicit TextureOutput(std::unique_ptr<ImageOutput> output)
        : _output(std::move(output))
    {
        assert(_output);
    }

    TextureOutput(const TextureOutput&) = delete;
    TextureOutput& operator=(const TextureOutput&) = delete;

    // Sets the format that the TextureOutputs wrap while it exists (a make_texture() call). One Format exists at a
    // time: the texture writes of other renders wait for this one. (Not a thread_local: a binary with thread-local
    // variables is never unloaded by macOS (io-plugin-unload checks it); and make_texture() may create its output
    // on any thread.) formatName is an ImageOutput::format_name(), a string literal, so that a creation that reads it
    // as this Format ends still has a valid name.
    class Format {
    public:
        explicit Format(const char* formatName)
            : _lock(mutex())
        {
            _current.store(formatName);
        }
        Format(const Format&) = delete;
        Format& operator=(const Format&) = delete;
        ~Format() { _current.store(nullptr); }

    private:
        friend class TextureOutput;
        static std::mutex& mutex()
        {
            // never destroyed: a host may unload the plug-ins from its own static destructors or atexit handlers
            // (as in OIIOGlobal.cpp)
            static std::mutex& m = *new std::mutex;
            return m;
        }
        static std::atomic<const char*> _current; // (also read by a creation outside a make_texture() call)
        std::lock_guard<std::mutex> _lock;
    };

    // The creator of kTextureOutputFormat (ImageOutput::Creator): nullptr outside a Format, or if the format has no
    // writer (ImageOutput::create() then reports that it found none).
    static ImageOutput* create()
    {
        const char* const formatName = Format::_current.load();
        if (!formatName) {
            return nullptr;
        }
        std::unique_ptr<ImageOutput> output = ImageOutput::create(formatName);
        return output ? new TextureOutput(std::move(output)) : nullptr;
    }

    const char* format_name() const OVERRIDE { return _output->format_name(); }
    int supports(string_view feature) const OVERRIDE { return _output->supports(feature); }
    // (the proxy of the wrapped output, which says if it supports one)
    bool set_ioproxy(Filesystem::IOProxy* ioproxy) OVERRIDE { return forwarded(_output->set_ioproxy(ioproxy)); }
    bool open(const std::string& name, const ImageSpec& spec, OpenMode mode = Create) OVERRIDE
    {
        _output->threads(threads());
        return synced(_output->open(name, spec, mode));
    }
    bool open(const std::string& name, int subimages, const ImageSpec* specs) OVERRIDE
    {
        _output->threads(threads());
        return synced(_output->open(name, subimages, specs));
    }
    bool close() OVERRIDE { return forwarded(_output->close()); }
    bool set_thumbnail(const ImageBuf& thumb) OVERRIDE { return forwarded(_output->set_thumbnail(thumb)); }

    // (the pointer versions, which the others call by default, e.g. OpenImageIO 3.1.17 imageoutput.cpp:229-240)
    using ImageOutput::write_rectangle;
    using ImageOutput::write_scanline;
    using ImageOutput::write_scanlines;
    using ImageOutput::write_tile;
    using ImageOutput::write_tiles;
    bool write_scanline(int y, int z, TypeDesc format, const void* data, stride_t xstride = AutoStride) OVERRIDE
    {
        return written([&] { return _output->write_scanline(y, z, format, data, xstride); });
    }
    bool write_scanlines(int ybegin, int yend, int z, TypeDesc format, const void* data, stride_t xstride = AutoStride,
                         stride_t ystride = AutoStride) OVERRIDE
    {
        return written([&] { return _output->write_scanlines(ybegin, yend, z, format, data, xstride, ystride); });
    }
    bool write_tile(int x, int y, int z, TypeDesc format, const void* data, stride_t xstride = AutoStride,
                    stride_t ystride = AutoStride, stride_t zstride = AutoStride) OVERRIDE
    {
        return written([&] { return _output->write_tile(x, y, z, format, data, xstride, ystride, zstride); });
    }
    bool write_tiles(int xbegin, int xend, int ybegin, int yend, int zbegin, int zend, TypeDesc format,
                     const void* data, stride_t xstride = AutoStride, stride_t ystride = AutoStride,
                     stride_t zstride = AutoStride) OVERRIDE
    {
        return written([&] {
            return _output->write_tiles(xbegin, xend, ybegin, yend, zbegin, zend, format, data, xstride, ystride, zstride);
        });
    }
    bool write_rectangle(int xbegin, int xend, int ybegin, int yend, int zbegin, int zend, TypeDesc format,
                         const void* data, stride_t xstride = AutoStride, stride_t ystride = AutoStride,
                         stride_t zstride = AutoStride) OVERRIDE
    {
        return written([&] {
            return _output->write_rectangle(xbegin, xend, ybegin, yend, zbegin, zend, format, data, xstride, ystride,
                                            zstride);
        });
    }

private:
    // ok, after giving the error of the wrapped output, if any, as this one's
    bool forwarded(bool ok)
    {
        if (_output->has_error()) {
            errorfmt("{}", _output->geterror());
        }
        return ok;
    }
    // forwarded(ok), with the spec of the wrapped output, which ImageOutput::write_image() reads (m_spec)
    bool synced(bool ok)
    {
        m_spec = _output->spec();
        return forwarded(ok);
    }
    // the result of write(), a write of pixels, or false at once if one failed before
    template <typename Write>
    bool written(Write write)
    {
        if (_failed) {
            return false;
        }
        _failed = !forwarded(write());
        return !_failed;
    }

    std::unique_ptr<ImageOutput> _output;
    bool _failed = false;
};

std::atomic<const char*> TextureOutput::Format::_current { nullptr };

// declares kTextureOutputFormat to OpenImageIO, once
static void
declareTextureOutput()
{
    static std::once_flag once;
    std::call_once(once, [] {
        // (after OpenImageIO has catalogued its own formats, which it does on the first query if it has no formats:
        // imageioplugin.cpp:171-176)
        (void)OIIO::get_string_attribute("format_list");
        // (never undeclared: see the limitation above kTextureOutputFormat, a host that unloads and reloads this
        // binary while libOpenImageIO stays loaded keeps the first, dangling, creator)
        OIIO::declare_imageio_format(kTextureOutputFormat, nullptr, nullptr, &TextureOutput::create, nullptr, nullptr);
    });
}

// #619: Autocrop: shrinks the data window of spec to the pixels of its image (firstRow is its top row) that have a
// channel that is not 0, and moves firstRow to the first of them; an image whose pixels are all 0
// becomes its bottom-left pixel, as with the reference host's autocrop.
static void
autocropPart(ImageSpec& spec,
             const char*& firstRow,
             stride_t xStride,
             stride_t yStride)
{
    int x0 = spec.width, x1 = 0, y0 = spec.height, y1 = 0; // (x1 and y1 past the box)
    for (int y = 0; y < spec.height; ++y) {
        const char* row = firstRow + (ptrdiff_t)y * yStride;
        for (int x = 0; x < spec.width; ++x) {
            const float* pixel = (const float*)(row + (ptrdiff_t)x * xStride);
            for (int c = 0; c < spec.nchannels; ++c) {
                if (pixel[c] != 0.f) {
                    x0 = (std::min)(x0, x);
                    x1 = (std::max)(x1, x + 1);
                    y0 = (std::min)(y0, y);
                    y1 = y + 1;
                    break;
                }
            }
        }
    }
    if (x0 >= x1) { // (all 0; the rows go down)
        x0 = 0;
        x1 = 1;
        y0 = spec.height - 1;
        y1 = spec.height;
    }
    firstRow += (ptrdiff_t)y0 * yStride + (ptrdiff_t)x0 * xStride;
    spec.x += x0;
    spec.y += y0;
    spec.width = x1 - x0;
    spec.height = y1 - y0;
}

void
WriteOIIOPlugin::encodePart(void* user_data,
                            const string& filename,
                            const float* pixelData,
                            int pixelDataNComps,
                            int planeIndex,
                            int rowBytes)
{
    assert(user_data);
    WriteOIIOEncodePlanesData* data = (WriteOIIOEncodePlanesData*)user_data;
    assert(filename == data->filename);
    (void)filename;
    ImageSpec& spec = data->specs[planeIndex];
    // (invert y; the rows above spec.height and the columns left of data->cropX are not written, see setPartWindows())
    const char* firstRow = (const char*)pixelData + (ptrdiff_t)(spec.height - 1) * (ptrdiff_t)rowBytes
        + (ptrdiff_t)data->cropX[planeIndex] * (ptrdiff_t)(sizeof(float) * pixelDataNComps);
    // do not use auto-stride as the buffer may have more components that what we want to write
    const stride_t xStride = sizeof(float) * pixelDataNComps;
    const stride_t yStride = -(stride_t)rowBytes;
    if (data->autocrop) {
        autocropPart(spec, firstRow, xStride, yStride);
    }
    if (!data->deferred) {
        writePart(*data, planeIndex, spec, firstRow, xStride, yStride);

        return;
    }
    // #619: the parts are written once the last one has its pixels (the window of each with Autocrop, the order of
    // the file with First Part Layer): until then, a copy of each (the host's buffer of a part may be freed after
    // this call), the rows from the top, of the columns of the part
    data->pixels.resize(data->specs.size());
    WriteOIIOEncodePlanesData::Pixels& pixels = data->pixels[planeIndex];
    if (planeIndex + 1 < (int)data->specs.size()) {
        const std::size_t rowFloats = (std::size_t)spec.width * (std::size_t)pixelDataNComps;
        pixels.copy.resize(rowFloats * (std::size_t)spec.height);
        for (int y = 0; y < spec.height; ++y) {
            std::memcpy(&pixels.copy[rowFloats * (std::size_t)y], firstRow + (ptrdiff_t)y * yStride, rowFloats * sizeof(float));
        }
        pixels.firstRow = (const char*)pixels.copy.data();
        pixels.xStride = xStride;
        pixels.yStride = (stride_t)(rowFloats * sizeof(float));

        return;
    }
    pixels.firstRow = firstRow;
    pixels.xStride = xStride;
    pixels.yStride = yStride;
    if (!data->makeTexture) {
        openOutput(*data);
    }
    for (int fileIndex = 0; fileIndex < (int)data->specs.size(); ++fileIndex) {
        const int part = data->fileOrder.empty() ? fileIndex : data->fileOrder[fileIndex];
        const WriteOIIOEncodePlanesData::Pixels& p = data->pixels[part];
        writePart(*data, fileIndex, data->specs[part], p.firstRow, p.xStride, p.yStride);
        data->pixels[part].copy = vector<float>(); // (written)
    }
}

void
WriteOIIOPlugin::writePart(WriteOIIOEncodePlanesData& data,
                           int fileIndex,
                           const ImageSpec& spec,
                           const char* firstRow,
                           stride_t xStride,
                           stride_t yStride)
{
    if (data.makeTexture) {
        assert(fileIndex == 0);
        ImageSpec srcSpec(spec.width, spec.height, spec.nchannels, TypeDesc::FLOAT);
        srcSpec.x = spec.x;
        srcSpec.y = spec.y;
        srcSpec.full_x = spec.full_x;
        srcSpec.full_y = spec.full_y;
        srcSpec.full_width = spec.full_width;
        srcSpec.full_height = spec.full_height;
        srcSpec.channelnames = spec.channelnames;
        srcSpec.alpha_channel = spec.alpha_channel;
        ImageBuf src(srcSpec);
        // do not use auto-stride as the buffer may have more components that what we want to write
        if (!src.set_pixels(src.roi(), TypeDesc::FLOAT,
                            firstRow,
                            xStride,
                            yStride)) {
            persistentErrorAndThrow(*this, src.geterror());
        }
        // The output spec carries the data format, tile size, compression and metadata.
        ImageSpec config = spec;
        if (config.tile_width == 0 || config.tile_height == 0) {
            config.tile_width = 64;
            config.tile_height = 64;
            config.tile_depth = 1;
        }
        // (make_texture() writes black,black by default, OpenImageIO 3.1.17 maketexture.cpp:1604-1605, and copies the
        // "wrapmodes" of config over it, maketx_merge_spec() at :668-679, called at :2004)
        config.attribute("wrapmodes", data.textureWrapModes);
        // #605: written through a TextureOutput, which stops at the first failed write
        declareTextureOutput();
        config.attribute("maketx:fileformatname", kTextureOutputFormat);
        // (no removeExistingFile(): make_texture() writes a temporary file, which it renames over the existing one
        // (OpenImageIO v3.1.17 src/libOpenImageIO/maketexture.cpp:1156-1167, :2022-2031), so that the file is new
        // (Natron #666) and a failed write keeps the old one)
        const TextureOutput::Format textureOutputFormat(data.output->format_name());
        std::stringstream err;
        (void)OIIO::geterror(); // clear any stale error message, which would be reported if make_texture fails
        if (!ImageBufAlgo::make_texture(data.textureMode, src, data.filename, config, &err)) {
            // make_texture reports its errors through OIIO::geterror(); outstream gets the verbose output
            string msg = OIIO::geterror();
            if (msg.empty()) {
                msg = err.str();
            }
            // (the message names make_texture()'s temporary file, e.g. on a write error)
            reportWriteError(data.filename, msg.empty() ? string("could not write the texture file") : msg);
        }

        return;
    }
    const string& filename = data.filename;
    // a part of 1 or 2 channels that openOutput() padded to 3: a copy of its pixels, the single channel replicated,
    // or the 2 channels and a third of zeros
    vector<float> paddedPixels;
    const int part = data.fileOrder.empty() ? fileIndex : data.fileOrder[fileIndex];
    const int sourceChannels = data.padded.empty() ? 0 : data.padded[part];
    if (sourceChannels) {
        assert(spec.nchannels == 3);
        const std::size_t width = (std::size_t)spec.width;
        paddedPixels.assign(width * (std::size_t)spec.height * 3, 0.f);
        for (int y = 0; y < spec.height; ++y) {
            const char* row = firstRow + (ptrdiff_t)y * yStride;
            float* dst = &paddedPixels[width * 3 * (std::size_t)y];
            for (std::size_t x = 0; x < width; ++x, dst += 3) {
                const char* pix = row + (ptrdiff_t)x * xStride;
                if (sourceChannels == 1) {
                    float gray;
                    std::memcpy(&gray, pix, sizeof(float));
                    dst[0] = dst[1] = dst[2] = gray;
                } else {
                    std::memcpy(dst, pix, 2 * sizeof(float));
                }
            }
        }
        firstRow = (const char*)paddedPixels.data();
        xStride = 3 * sizeof(float);
        yStride = (stride_t)(width * 3 * sizeof(float));
    }
    if (fileIndex != 0) {
        if (!callOIIO(filename, [&] { return data.output->open(filename, spec, ImageOutput::AppendSubimage); })) {
            reportOutputError(data);
        }
    }

    const TypeDesc format = TypeDesc::FLOAT;
    // (the tiles of the opened output: a writer may make tiles, e.g. IFF's in OpenImageIO 3.1, iffoutput.cpp:194-197,
    // whose write_scanline() fails, :336)
    const ImageSpec& outSpec = data.output->spec();
    const bool written = callOIIO(filename, [&] {
        if ((outSpec.tile_width > 0) && (outSpec.tile_height > 0)) {
            return writeTileRows(*data.output, format, firstRow, xStride, yStride);
        }
#if OIIO_VERSION < 30201
        // #476: before OpenImageIO 3.2.1, write_image() writes a scanline file in chunks of about 64 MiB, each with a
        // write_scanlines() call, and a writer that reverses the rows of each call (PNMOutput::write_scanlines(), for
        // PFM, which is stored bottom row first) writes the rows of a larger file rotated. One write_scanlines() call
        // for the whole image has no chunks. Fixed in OpenImageIO 3.2.1 by AcademySoftwareFoundation/OpenImageIO#5492
        // and #5644. (Not a format-specific case: every scanline file is written so.)
        return data.output->write_scanlines(spec.y, spec.y + spec.height, spec.z, format, firstRow, xStride,
                                            yStride);
#else
        return data.output->write_image(format, firstRow, xStride, yStride, AutoStride);
#endif
    });
    // A failed write (e.g. a full disk) must fail the render, or the host reports a truncated file as written (#292).
    if (!written) {
        reportOutputError(data);
    }
}

// The error that reading the file back gives (empty if it reads, or if OpenImageIO has no reader for its format): a
// writer that ignores the proxy writes the file by name, and its write errors may be lost. OpenJPH (JPEG 2000 with a
// htj2k compression, OpenImageIO 3.2.3 jpeg2000output.cpp:227-237, :829-830) ignores the result of the writes of the
// coded data (OpenJPH 0.33.0 ojph_precinct.cpp:289, :311, :322) and of fclose() (ojph_file.cpp:92-97), and
// OpenImageIO's close() then returns true (jpeg2000output.cpp:371-378): on a full disk, the file was truncated and the
// render succeeded. Every subimage is read (not deep ones), by rows of tiles or strips of scan lines into one buffer, so
// that the memory read back stays small.
static string
readBackError(const string& filename)
{
    std::unique_ptr<ImageInput> in = ImageInput::create(filename);
    if (!in) { // (no reader for the format)
        (void)OIIO::geterror();
        return string();
    }
    const string readError = "the file can not be read back";
    ImageSpec spec;
    if (!in->open(filename, spec)) {
        const string error = in->geterror();
        return readError + (error.empty() ? string() : ": " + error);
    }
    vector<unsigned char> rows;
    for (int subimage = 0; in->seek_subimage(subimage, 0); ++subimage) {
        spec = in->spec();
        if (spec.deep) {
            continue;
        }
        // (tiles of a positive size only, so that a malformed spec can't loop forever)
        const bool tiled = (spec.tile_width > 0) && (spec.tile_height > 0);
        const int strip = tiled ? spec.tile_height : 64;
        const int depth = (std::max)(spec.depth, 1);
        rows.resize(spec.pixel_bytes(/*native=*/true) * (std::size_t)spec.width * (std::size_t)strip
                    * (std::size_t)depth);
        for (int y = spec.y; y < spec.y + spec.height; y += strip) {
            const int yend = (std::min)(y + strip, spec.y + spec.height);
            const bool read = tiled
                ? in->read_tiles(subimage, 0, spec.x, spec.x + spec.width, y, yend, spec.z, spec.z + depth, 0,
                                 spec.nchannels, TypeDesc::UNKNOWN, rows.data())
                : in->read_scanlines(subimage, 0, y, yend, spec.z, 0, spec.nchannels, TypeDesc::UNKNOWN, rows.data());
            if (!read) {
                const string error = in->geterror();
                return readError + (error.empty() ? string() : ": " + error);
            }
        }
    }
    (void)in->geterror(); // (seek_subimage() past the last one sets an error)

    return string();
}

void
WriteOIIOPlugin::endEncodeParts(void* user_data)
{
    assert(user_data);
    WriteOIIOEncodePlanesData* data = (WriteOIIOEncodePlanesData*)user_data;
    if (!data->makeTexture) { // (a texture is written by encodePart())
        if (!data->opened) { // (deferred: a part was not given)
            reportWriteError(data->filename, "not every part of the file was rendered");
        }
        // Many formats only write (or flush) the file when it is closed (#292).
        // Not ImageOutput::has_error(): OpenImageIO 3.1's TIFF writer records an error for the Exif directory of files
        // without Exif metadata ("failed TIFFWriteCustomDirectory() of the Exif data"), and close() succeeds.
        if (!callOIIO(data->filename, [&] { return data->output->close(); })) {
            reportOutputError(*data);
        }
        // Clear that error: OIIO keeps the errors of each ImageOutput in a thread_local map, from which ~ImageOutput()
        // does not erase them (OIIO 3.1.17 imageoutput.cpp, ~ImageOutput(): the output_error_messages erase is
        // commented out), so it would grow by one string per frame.
        (void)data->output->geterror();
        if (data->file) {
            data->file->close();
            if (!data->file->failure().empty()) {
                reportWriteError(data->filename, data->file->failure());
            }
            // the writer wrote the file by name, so its write errors were not checked: the file must read back
            if (!data->file->used()) {
                string error;
                (void)callOIIO(data->filename, [&] { error = readBackError(data->filename); return true; });
                if (!error.empty()) {
                    reportWriteError(data->filename, error);
                }
            }
        }
    }
    if (data->compressionWrittenAsZip) {
        _compressionWrittenAsZip = data->compressionWrittenAsZip;
    }
    if (data->alphaDroppedFormat) {
        // (the extension of the file, e.g. .pfm for the pnm writer)
        const string writer = string(data->alphaDroppedFormat) + " writer (" + Filesystem::extension(data->filename) + ")";
        std::lock_guard<std::mutex> lock(_alphaDroppedMutex);
        _alphaDroppedWriter = writer;
    }
}

void
WriteOIIOPlugin::beginEncode(const string& filename,
                             const OfxRectI& /*rodPixel*/,
                             float /*pixelAspectRatio*/,
                             const BeginSequenceRenderArguments& args)
{
    _compressionWrittenAsZip = nullptr;
    {
        std::lock_guard<std::mutex> lock(_alphaDroppedMutex);
        _alphaDroppedWriter.clear();
    }
    // #82: the ICC profile of From OCIO Colour Space, generated here (an RGB or RGBA output: the images that get one)
    std::unique_ptr<ImageOutput> output = createFormatOutput(filename);
    const int comps = _outputComponents->getValueAtTime(args.frameRange.min);
    const bool rgb = (comps >= 0) && (comps < static_cast<int>(_outputComponentsTable.size()))
        && ((_outputComponentsTable[comps] == ePixelComponentRGB) || (_outputComponentsTable[comps] == ePixelComponentRGBA));
    _icc.beginSequence(args.frameRange.min, output && canEmbedICCProfile(*output), rgb);
}

void
WriteOIIOPlugin::endEncode(const EndSequenceRenderArguments& /*args*/)
{
    // #171: shown after the sequence render, since GenericWriterPlugin::renderFile() clears the persistent message
    // after each frame. A warning, not an error, so that the projects that use zstd or lj2k still render.
    // #82: the warning of the ICC profile (a config without interchange roles)
    // The flags are taken (cleared): GenericWriter also calls endEncode() at the end of a rejected beginSequenceRender,
    // which must not show the warnings of the previous sequence render again.
    string warning = _icc.warning();
    if (const char* compression = _compressionWrittenAsZip.exchange(nullptr)) {
        const string exrVersion = oiioOpenEXRVersion();
        warning = "The " + string(compression) + " compression needs OpenImageIO 3.2.1 or later, built with OpenEXR 3.5 or later (running with OpenImageIO "
            + oiioVersionString(openimageio_version()) + ", OpenEXR " + (exrVersion.empty() ? string("unknown") : exrVersion)
            + "): the EXR files were written with the zip compression." + (warning.empty() ? string() : '\n' + warning);
    }
    string alphaDroppedWriter;
    {
        std::lock_guard<std::mutex> lock(_alphaDroppedMutex);
        alphaDroppedWriter.swap(_alphaDroppedWriter);
    }
    if (!alphaDroppedWriter.empty()) {
        // (WriteFFmpeg's wording, encodeWarnings())
        warning = "The image has an alpha channel, but OpenImageIO's " + alphaDroppedWriter
            + " writes no alpha channel: the alpha channel is dropped." + (warning.empty() ? string() : '\n' + warning);
    }
    setEndOfSequenceWarning(warning); // (not instead of the error of a failed frame, #527)
}

bool
WriteOIIOPlugin::isImageFile(const string& /*fileExtension*/) const
{
    return true;
}

mDeclareWriterPluginFactory(WriteOIIOPluginFactory, ;, false);
void
WriteOIIOPluginFactory::unload()
{
    // stop OpenImageIO's thread pool if this was the last OIIO plug-in loaded
    OIIOPluginUnloaded(getUID());
}

void
WriteOIIOPluginFactory::load()
{
    _extensions.clear();
    // get extensions from OIIO: extension_list has the extensions of all formats, readers and writers, so
    // keep only those of the formats in output_format_list (e.g. OIIO reads but can't write Cineon, #80),
    // and among them those that a writer accepts (e.g. the BMP writer takes .bmp but not .dib), see below
    string extensions_list;
    getattribute("extension_list", extensions_list);
    string output_format_list;
    getattribute("output_format_list", output_format_list);
    std::set<string> outputFormats;
    {
        stringstream outputss(output_format_list);
        string outputFormat;
        while (std::getline(outputss, outputFormat, ',')) {
            outputFormats.insert(outputFormat);
        }
    }
    stringstream formatss(extensions_list);
    string format;
    std::list<string> extensionsl;
    while (std::getline(formatss, format, ';')) {
        stringstream extensionss(format);
        string extension;
        std::getline(extensionss, extension, ':'); // extract the format
        if (!outputFormats.empty() && (outputFormats.count(extension) == 0)) {
            continue; // OIIO has no writer for this format
        }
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
        "mpg", // FFmpeg extensions - better supported by WriteFFmpeg
        "gif", // animated GIFs are only supported by FFmpeg
        "null", "nul", // OIIO's null output (discards the image)
        "term", // OIIO's terminal output
#ifndef OFX_IO_OIIO_JPH_OUTPUT_OK
        // .jph (HTJ2K in a JPH file), unless the configure-time check (cmake/IOCheckOIIOJphOutput.cmake) found that
        // this OpenImageIO writes JPH files correctly: OpenImageIO 3.2.3 lists it for its JPEG 2000 writer when built
        // with OpenJPH, but writes with OpenJPH only a .j2c file name or a compression that starts with "htj2k" (and
        // then a raw J2C codestream, not a JPH file), jpeg2000output.cpp:217-238; any other .jph goes to OpenJPEG:
        // create() and open() succeed, but OpenJPEG has no codec for .jph (create_compressor(),
        // jpeg2000output.cpp:529-540, called by save_image(), :412), and write_scanline() drops that failure
        // (:331-334), so the file is left empty (Natron's oiio-3.2.3-jpeg2000-small-write.patch reports it as "Cannot
        // create a JPEG 2000 encoder"; its oiio-3.2.3-jpeg2000-jph-output.patch writes JPH files, and the check then
        // passes). A format-specific case: OpenImageIO has no generic way to tell before the pixels are written, so
        // the check writes .jph files at configure time. Without it, HTJ2K is written as .j2c; reading .jph is not
        // concerned. The other bugs that the check looks for: openfx-io#733.
        "jph",
#endif
        NULL
    };
    for (const char* const* e = extensions_denylist; *e != NULL; ++e) {
        extensionsl.remove(*e);
    }
    // keep only the extensions that OIIO can actually write
    for (std::list<string>::iterator it = extensionsl.begin(); it != extensionsl.end();) {
        if (createFormatOutput("x." + *it)) {
            ++it;
        } else {
            it = extensionsl.erase(it);
        }
    }
    _extensions.assign(extensionsl.begin(), extensionsl.end());
    // MS Windows: OpenEXROutput's constructor (ImageOutput::create("x.exr") above) starts OpenEXR's pool
    // (pvt::set_exr_threads()), outside of any instance: stop it now, a host may exit without kOfxActionUnload
    // (#256). A no-op while an instance uses it; the next ExrThreadsUser starts it again (OpenImageIO would not: it
    // caches the thread count it set).
    stopUnusedExrThreads();
    // last: only count a successful load (if load throws, the host does not call unload)
    OIIOPluginLoaded(getUID());
}

/** @brief The basic describe function, passed a plugin descriptor */
void
WriteOIIOPluginFactory::describe(ImageEffectDescriptor& desc)
{
    GenericWriterDescribe(desc, eRenderFullySafe, _extensions, kPluginEvaluation, true, true);

    // basic labels
    desc.setLabel(kPluginName);
    // the list of extensions that OIIO can actually write (see load())
    string description = "Write images using OpenImageIO.\n\n"
                         "The OpenImageIO library used by this plug-in can write files with the following extensions:\n";
    for (std::size_t i = 0; i < _extensions.size(); ++i) {
        description += (i == 0 ? "" : ", ");
        description += _extensions[i];
    }
    description += ".";
    desc.setPluginDescription(description);

#if defined(OFX_EXTENSIONS_NATRON) && defined(OFX_EXTENSIONS_NUKE)
    gIsMultiplanarV2 = (getImageEffectHostDescription()->supportsDynamicChoices && getImageEffectHostDescription()->isMultiPlanar && fetchSuite(kFnOfxImageEffectPlaneSuite, 2, true));
#else
    gIsMultiplanarV2 = false;
#endif
} // WriteOIIOPluginFactory::describe

/** @brief The describe in context function, passed a plugin descriptor and a context */
void
WriteOIIOPluginFactory::describeInContext(ImageEffectDescriptor& desc,
                                          ContextEnum context)
{
    // make some pages and to things in
    PageParamDescriptor* page = GenericWriterDescribeInContextBegin(desc, context,
                                                                    kSupportsRGBA,
                                                                    kSupportsRGB,
                                                                    kSupportsXY,
                                                                    kSupportsAlpha,
                                                                    "scene_linear", "scene_linear", true);
    // GenericWriter's Clip To RoD, in the formats that hold no negative coordinates (#81, see setPartWindows())
    if (ParamDescriptor* clipToRoD = desc.getParamDescriptor(kParamClipToRoD)) {
        clipToRoD->setHint(clipToRoD->getPropertySet().propGetString(kOfxParamPropHint)
                           + "\nIn a format that holds no negative coordinates (e.g. DPX), the part of the image left of or "
                             "above the format is not written, and a frame whose image is all there fails to render.");
    }
    {
        ChoiceParamDescriptor* param = desc.defineChoiceParam(kParamTileSize);
        param->setLabel(kParamTileSizeLabel);
        param->setHint(kParamTileSizeHint);
        assert(param->getNOptions() == eParamTileSizeScanLineBased);
        param->appendOption(kParamTileSizeOptionScanLineBased);
        assert(param->getNOptions() == eParamTileSize64);
        param->appendOption(kParamTileSizeOption64);
        assert(param->getNOptions() == eParamTileSize128);
        param->appendOption(kParamTileSizeOption128);
        assert(param->getNOptions() == eParamTileSize256);
        param->appendOption(kParamTileSizeOption256);
        assert(param->getNOptions() == eParamTileSize512);
        param->appendOption(kParamTileSizeOption512);
        assert(param->getNOptions() == eParamTileSizeCustom);
        param->appendOption(kParamTileSizeOptionCustom);
        param->setDefault(eParamTileSizeScanLineBased);
        if (page) {
            page->addChild(*param);
        }
    }
    for (const char* name : { kParamTileWidth, kParamTileHeight }) {
        IntParamDescriptor* param = desc.defineIntParam(name);
        param->setLabel((std::strcmp(name, kParamTileWidth) == 0) ? kParamTileWidthLabel : kParamTileHeightLabel);
        param->setHint(kParamTileCustomHint);
        param->setRange(1, INT_MAX);
        param->setDisplayRange(16, 1024);
        param->setDefault(kParamTileCustomDefault);
        param->setAnimates(false);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        ChoiceParamDescriptor* param = desc.defineChoiceParam(kParamBitDepth);
        param->setLabel(kParamBitDepthLabel);
        param->setHint(kParamBitDepthHint);
        assert(param->getNOptions() == eTuttlePluginBitDepthAuto);
        param->appendOption(kParamBitDepthOptionAuto);
        assert(param->getNOptions() == eTuttlePluginBitDepth8);
        param->appendOption(kParamBitDepthOption8);
        assert(param->getNOptions() == eTuttlePluginBitDepth10);
        param->appendOption(kParamBitDepthOption10);
        assert(param->getNOptions() == eTuttlePluginBitDepth12);
        param->appendOption(kParamBitDepthOption12);
        assert(param->getNOptions() == eTuttlePluginBitDepth16);
        param->appendOption(kParamBitDepthOption16);
        assert(param->getNOptions() == eTuttlePluginBitDepth16f);
        param->appendOption(kParamBitDepthOption16f);
        assert(param->getNOptions() == eTuttlePluginBitDepth32);
        param->appendOption(kParamBitDepthOption32);
        assert(param->getNOptions() == eTuttlePluginBitDepth32f);
        param->appendOption(kParamBitDepthOption32f);
        assert(param->getNOptions() == eTuttlePluginBitDepth64);
        param->appendOption(kParamBitDepthOption64);
        assert(param->getNOptions() == eTuttlePluginBitDepth64f);
        param->appendOption(kParamBitDepthOption64f);
        param->setDefault(eTuttlePluginBitDepthAuto);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        IntParamDescriptor* param = desc.defineIntParam(kParamOutputQuality);
        param->setLabel(kParamOutputQualityLabel);
        param->setHint(kParamOutputQualityHint);
        param->setRange(0, 100);
        param->setDisplayRange(0, 100);
        param->setDefault(kParamOutputQualityDefault);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        DoubleParamDescriptor* param = desc.defineDoubleParam(kParamOutputDWACompressionLevel);
        param->setLabel(kParamOutputDWACompressionLevelLabel);
        param->setHint(kParamOutputDWACompressionLevelHint);
        param->setRange(0, DBL_MAX);
        param->setDisplayRange(45, 200);
        param->setDefault(kParamOutputDWACompressionLevelDefault);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        IntParamDescriptor* param = desc.defineIntParam(kParamOutputZIPCompressionLevel);
        param->setLabel(kParamOutputZIPCompressionLevelLabel);
        param->setHint(kParamOutputZIPCompressionLevelHint);
        param->setRange(1, 9);
        param->setDisplayRange(1, 9);
        param->setDefault(kParamOutputZIPCompressionLevelDefault);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        IntParamDescriptor* param = desc.defineIntParam(kParamOutputZSTDCompressionLevel);
        param->setLabel(kParamOutputZSTDCompressionLevelLabel);
        param->setHint(kParamOutputZSTDCompressionLevelHint);
        param->setRange(1, 22);
        param->setDisplayRange(1, 22);
        param->setDefault(kParamOutputZSTDCompressionLevelDefault);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        IntParamDescriptor* param = desc.defineIntParam(kParamOutputLJ2KQuality);
        param->setLabel(kParamOutputLJ2KQualityLabel);
        param->setHint(kParamOutputLJ2KQualityHint);
        param->setRange(kParamOutputLJ2KQualityMin, kParamOutputLJ2KQualityMax);
        param->setDisplayRange(kParamOutputLJ2KQualityMin, kParamOutputLJ2KQualityMax);
        param->setDefault(kParamOutputLJ2KQualityDefault);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        ChoiceParamDescriptor* param = desc.defineChoiceParam(kParamOutputOrientation);
        param->setLabel(kParamOutputOrientationLabel);
        param->setHint(kParamOutputOrientationHint);
        assert(param->getNOptions() == eOutputOrientationNormal);
        param->appendOption(kParamOutputOrientationNormal);
        assert(param->getNOptions() == eOutputOrientationFlop);
        param->appendOption(kParamOutputOrientationFlop);
        assert(param->getNOptions() == eOutputOrientationR180);
        param->appendOption(kParamOutputOrientationR180);
        assert(param->getNOptions() == eOutputOrientationFlip);
        param->appendOption(kParamOutputOrientationFlip);
        assert(param->getNOptions() == eOutputOrientationTransposed);
        param->appendOption(kParamOutputOrientationTransposed);
        assert(param->getNOptions() == eOutputOrientationR90Clockwise);
        param->appendOption(kParamOutputOrientationR90Clockwise);
        assert(param->getNOptions() == eOutputOrientationTransverse);
        param->appendOption(kParamOutputOrientationTransverse);
        assert(param->getNOptions() == eOutputOrientationR90CounterClockwise);
        param->appendOption(kParamOutputOrientationR90CounterClockwise);
        param->setDefault(0);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        ChoiceParamDescriptor* param = desc.defineChoiceParam(kParamOutputCompression);
        param->setLabel(kParamOutputCompressionLabel);
        param->setHint(kParamOutputCompressionHint);
        // The second argument is the option's position in the menu (kOfxParamPropChoiceOrder, OFX 1.5; hosts without it
        // list the options in their index order): the EXR options first, then the TIFF ones.
        assert(param->getNOptions() == eParamCompressionAuto);
        param->appendOption(kParamOutputCompressionOptionAuto, 0);
        assert(param->getNOptions() == eParamCompressionNone);
        param->appendOption(kParamOutputCompressionOptionNone, 1);
        assert(param->getNOptions() == eParamCompressionZip);
        param->appendOption(kParamOutputCompressionOptionZip, 2);
        assert(param->getNOptions() == eParamCompressionZips);
        param->appendOption(kParamOutputCompressionOptionZips, 3);
        assert(param->getNOptions() == eParamCompressionRle);
        param->appendOption(kParamOutputCompressionOptionRle, 4);
        assert(param->getNOptions() == eParamCompressionPiz);
        param->appendOption(kParamOutputCompressionOptionPiz, 5);
        assert(param->getNOptions() == eParamCompressionPxr24);
        param->appendOption(kParamOutputCompressionOptionPxr24, 6);
        assert(param->getNOptions() == eParamCompressionB44);
        param->appendOption(kParamOutputCompressionOptionB44, 7);
        assert(param->getNOptions() == eParamCompressionB44a);
        param->appendOption(kParamOutputCompressionOptionB44a, 8);
        assert(param->getNOptions() == eParamCompressionDWAa);
        param->appendOption(kParamOutputCompressionOptionDWAa, 9);
        assert(param->getNOptions() == eParamCompressionDWAb);
        param->appendOption(kParamOutputCompressionOptionDWAb, 10);
        assert(param->getNOptions() == eParamCompressionLZW);
        param->appendOption(kParamOutputCompressionOptionLZW, 15);
        assert(param->getNOptions() == eParamCompressionCCITTRLE);
        param->appendOption(kParamOutputCompressionOptionCCITTRLE, 16);
        assert(param->getNOptions() == eParamCompressionJPEG);
        param->appendOption(kParamOutputCompressionOptionJPEG, 17);
        assert(param->getNOptions() == eParamCompressionPACKBITS);
        param->appendOption(kParamOutputCompressionOptionPACKBITS, 18);
        assert(param->getNOptions() == eParamCompressionHTJ2K256);
        param->appendOption(kParamOutputCompressionOptionHTJ2K256, 11);
        assert(param->getNOptions() == eParamCompressionHTJ2K32);
        param->appendOption(kParamOutputCompressionOptionHTJ2K32, 12);
        assert(param->getNOptions() == eParamCompressionZSTD);
        param->appendOption(kParamOutputCompressionOptionZSTD, 14);
        assert(param->getNOptions() == eParamCompressionLJ2K);
        param->appendOption(kParamOutputCompressionOptionLJ2K, 13);
        assert(param->getNOptions() == eParamCompressionLast + 1);
        param->setDefault(eParamCompressionAuto);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        ChoiceParamDescriptor* param = desc.defineChoiceParam(kParamOutputLineOrder);
        param->setLabel(kParamOutputLineOrderLabel);
        param->setHint(kParamOutputLineOrderHint);
        assert(param->getNOptions() == eParamLineOrderIncreasingY);
        param->appendOption(kParamOutputLineOrderOptionIncreasingY);
        assert(param->getNOptions() == eParamLineOrderDecreasingY);
        param->appendOption(kParamOutputLineOrderOptionDecreasingY);
        assert(param->getNOptions() == eParamLineOrderRandomY);
        param->appendOption(kParamOutputLineOrderOptionRandomY);
        param->setDefault(eParamLineOrderIncreasingY);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        ChoiceParamDescriptor* param = desc.defineChoiceParam(kParamOutputTextureformat);
        param->setLabel(kParamOutputTextureformatLabel);
        param->setHint(kParamOutputTextureformatHint);
        assert(param->getNOptions() == eParamTextureformatNone);
        param->appendOption(kParamOutputTextureformatOptionNone);
        assert(param->getNOptions() == eParamTextureformatPlain);
        param->appendOption(kParamOutputTextureformatOptionPlain);
        assert(param->getNOptions() == eParamTextureformatLatLong);
        param->appendOption(kParamOutputTextureformatOptionLatLong);
        assert(param->getNOptions() == eParamTextureformatShadow);
        param->appendOption(kParamOutputTextureformatOptionShadow);
        param->setDefault(eParamTextureformatNone);
        if (page) {
            page->addChild(*param);
        }
    }
    for (const bool s : { true, false }) {
        ChoiceParamDescriptor* param = desc.defineChoiceParam(s ? kParamOutputWrapModeS : kParamOutputWrapModeT);
        param->setLabel(s ? kParamOutputWrapModeSLabel : kParamOutputWrapModeTLabel);
        param->setHint(s ? kParamOutputWrapModeSHint : kParamOutputWrapModeTHint);
        assert(param->getNOptions() == eParamWrapModeBlack);
        param->appendOption(kParamOutputWrapModeOptionBlack);
        assert(param->getNOptions() == eParamWrapModeClamp);
        param->appendOption(kParamOutputWrapModeOptionClamp);
        assert(param->getNOptions() == eParamWrapModePeriodic);
        param->appendOption(kParamOutputWrapModeOptionPeriodic);
        assert(param->getNOptions() == eParamWrapModeMirror);
        param->appendOption(kParamOutputWrapModeOptionMirror);
        param->setDefault(eParamWrapModeBlack);
        if (s) {
            param->setLayoutHint(eLayoutHintNoNewLine, 1);
        }
        if (page) {
            page->addChild(*param);
        }
    }
    {
        StringParamDescriptor* param = desc.defineStringParam(kParamOutputMetadata);
        param->setLabel(kParamOutputMetadataLabel);
        param->setHint(kParamOutputMetadataHint);
        param->setStringType(eStringTypeMultiLine);
        param->setAnimates(false);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        BooleanParamDescriptor* param = desc.defineBooleanParam(kParamACESCompliant);
        param->setLabel(kParamACESCompliantLabel);
        param->setHint(kParamACESCompliantHint);
        param->setDefault(false);
        param->setAnimates(false);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        BooleanParamDescriptor* param = desc.defineBooleanParam(kParamAutocrop);
        param->setLabel(kParamAutocropLabel);
        param->setHint(kParamAutocropHint);
        param->setDefault(false);
        param->setAnimates(false);
        if (page) {
            page->addChild(*param);
        }
    }

    if (gIsMultiplanarV2) {

        // the instance fetches it with keepMissingOption: a loaded layer that the input lacks is kept too
        MultiPlane::Factory::describeInContextAddPlaneChoice(desc, page, kParamOutputChannels, kParamOutputChannelsLabel, kParamOutputChannelsHint,
                                                             /*keepsMissingOption=*/true);
        MultiPlane::Factory::describeInContextAddAllPlanesOutputCheckbox(desc, page);
        {
            ChoiceParamDescriptor* param = desc.defineChoiceParam(kParamPartsSplitting);
            param->setLabel(kParamPartsSplittingLabel);
            param->setHint(kParamPartsSplittingHint);
            param->appendOption(kParamPartsSinglePart);
            param->appendOption(kParamPartsSplitViews);
            param->appendOption(kParamPartsSplitViewsLayers);
            param->setDefault(2);
            param->setAnimates(false);
            if (page) {
                page->addChild(*param);
            }
        }
        {
            ChoiceParamDescriptor* param = desc.defineChoiceParam(kParamViewsSelector);
            param->setLabel(kParamViewsSelectorLabel);
            param->setHint(kParamViewsSelectorHint);
            param->appendOption("All");
            param->setAnimates(false);
            param->setDefault(0);
            if (page) {
                page->addChild(*param);
            }
        }
        {
            // (its options are the views of the project, set by getClipPreferences(), as those of Views)
            ChoiceParamDescriptor* param = desc.defineChoiceParam(kParamHeroView);
            param->setLabel(kParamHeroViewLabel);
            param->setHint(kParamHeroViewHint);
            param->appendOption(kParamHeroViewOptionFirst);
            param->setAnimates(false);
            param->setDefault(0);
            if (page) {
                page->addChild(*param);
            }
        }
        {
            BooleanParamDescriptor* param = desc.defineBooleanParam(kParamStandardLayerNames);
            param->setLabel(kParamStandardLayerNamesLabel);
            param->setHint(kParamStandardLayerNamesHint);
            param->setDefault(false);
            param->setAnimates(false);
            if (page) {
                page->addChild(*param);
            }
        }
        {
            BooleanParamDescriptor* param = desc.defineBooleanParam(kParamTruncateChannelNames);
            param->setLabel(kParamTruncateChannelNamesLabel);
            param->setHint(kParamTruncateChannelNamesHint);
            param->setDefault(false);
            param->setAnimates(false);
            if (page) {
                page->addChild(*param);
            }
        }
        {
            StringParamDescriptor* param = desc.defineStringParam(kParamFirstPart);
            param->setLabel(kParamFirstPartLabel);
            param->setHint(kParamFirstPartHint);
            param->setAnimates(false);
            if (page) {
                page->addChild(*param);
            }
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
} // WriteOIIOPluginFactory::describeInContext

/** @brief The create instance function, the plugin must return an object derived from the \ref ImageEffect class */
ImageEffect*
WriteOIIOPluginFactory::createInstance(OfxImageEffectHandle handle,
                                       ContextEnum /*context*/)
{
    WriteOIIOPlugin* ret = new WriteOIIOPlugin(handle, _extensions);

    ret->restoreStateFromParams();

    return ret;
}

static WriteOIIOPluginFactory p(kPluginIdentifier, kPluginVersionMajor, kPluginVersionMinor);
mRegisterPluginFactoryInstance(p)

    OFXS_NAMESPACE_ANONYMOUS_EXIT
