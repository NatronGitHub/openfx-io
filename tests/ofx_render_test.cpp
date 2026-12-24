/*
 * ofx_render_test — full render/encode/decode integration tests for the openfx-io
 * FFmpeg plugins (WriteFFmpeg, ReadFFmpeg), WriteOIIO, the PFM plug-ins (WritePFM, ReadPFM), WritePNG and
 * GenericWriter (with a test writer), DIRECTLY LINKED with the OFX C++ Support library and driven by a
 * minimal in-process OFX host (no bundle / no dlopen / no external host).
 *
 * Unlike the describe-only tests, this creates plugin instances and drives the
 * full render pipeline through the plugin code.
 *
 *   WriteFFmpeg test:
 *     - CreateInstance (Writer context), set the "filename" param to an output file
 *     - beginSequenceRender -> render each frame (host supplies a source image whose
 *       gray level ramps with frame number) -> endSequenceRender
 *     - the plugin encodes a video file on disk
 *     - verify the file exists and is non-empty (the ReadFFmpeg test below then
 *       decodes it back, which validates the encoded content)
 *
 *   ReadFFmpeg test:
 *     - CreateInstance (Reader context), set "filename" to the file just written
 *     - getClipPreferences + getRegionOfDefinition + render each frame into a host
 *       output image, then verify the decoded gray level ramps with frame number
 *       (i.e. the decode round-trips the encode)
 *
 *   WriteFFmpeg codec/format options (issue #71):
 *     - encode MPEG-4 part 2 with Keyframe Interval = 5 and the Codec Options "g=1": every decoded
 *       frame must be an I frame (the user option overrides the plug-in param), whereas without it
 *       there are P frames
 *     - Format Options "movflags=+faststart": the moov atom must precede the mdat atom
 *     - an unknown key must produce a warning naming it, and the file must still be written
 *     - a syntax error must make beginSequenceRender fail with an error message; issue #127: a hint for the ffmpeg
 *       command line ("-preset slow"), positions in UTF-8 characters, empty quoted values and keys, double quotes
 *
 *   WriteFFmpeg views (issues #116, #129):
 *     - render views 1 and 0 of each frame (view 1 first, then view 0 first): the movie must be view 0
 *     - the same, with beginSequenceRender for view 1: the movie must be view 1; without
 *       kFnOfxImageEffectPropView in beginSequenceRender (an OFX 1.4 host): view 0
 *     - beginSequenceRender for view 1, only view 1 rendered: the movie must be view 1
 *     - beginSequenceRender for view 1, then an interactive one for view 0, which must fail: the movie must be view 1
 *     - beginSequenceRender for view 0, only view 1 rendered: endSequenceRender must fail ("No frame was written")
 *     - nothing rendered, or every render aborted: endSequenceRender must succeed
 *
 *   WriteFFmpeg start timecode test (issue #78):
 *     - write a short .mov/.mp4 with the "startTimecode" param set, and read the
 *       timecode back with libavformat (the timecode track and the video stream
 *       metadata, as ffprobe shows them)
 *     - an invalid timecode must make beginSequenceRender fail, and write nothing
 *     - issue #110: 119.88 fps drop-frame is written at 120000/1001 fps; no 255 fps limit when no
 *       timecode (tmcd) track is written (3gp, write_tmcd=0); the persistent message shows all the
 *       errors in the settings (timecode and codec/container), whatever param is edited
 *
 *   WriteFFmpeg color tags and levels (issue #135):
 *     - encode a black and a white frame, and read the stream back with libavformat/libavcodec (the
 *       properties that ffprobe -show_streams shows, and the decoded levels)
 *     - ProRes 4444, 4444 XQ and 422 HQ are tagged with their Y'CbCr matrix (SMPTE 170M in SD)
 *     - DNxHD/DNxHR with Output Range = Full/Video: the decoded levels match the range the stream is tagged
 *       with; DNxHR 444 (RGB) is full range; HQX and 444 are 10-bit (and their hints do not say 12 bit: with
 *       --dnxhd-profiles)
 *
 *   WriteFFmpeg color tags and Y'CbCr matrix, and the ReadFFmpeg round trip:
 *     - encode a constant color with H.264 (libx264), ProRes 4444 and QuickTime Animation (qtrle, RGB), with the OCIO
 *       output colorspaces rec709 and Rec2020 of test.ocio: the stream keeps the primaries and transfer function of
 *       the OCIO colorspace (ProRes: only the transfer functions of SMPTE RDD 36), its Y'CbCr matrix is BT.2020 with the
 *       BT.2020 primaries, else BT.709 in HD and SMPTE 170M in SD, and RGB (gbr) for RGB codecs; the Y' that FFmpeg
 *       decodes is the one of that matrix; ReadFFmpeg (Auto matrix and range) decodes the color back
 *     - linear OCIO output colorspaces (issue #222): the transfer function is linear, and the primaries are those
 *       that the name gives (BT.709/sRGB, BT.2020, P3-D65; BT.709 for "linear"), or unspecified (ACES), ProRes
 *       included; an unknown colorspace still gets the default primaries and transfer function
 *     - Matroska: the OCIO output colorspace is written in the uk.co.thefoundry.Colorspace metadata, and ReadFFmpeg
 *       uses it as its File Colorspace
 *     - DNxHR HQX, HQ and 444 with Rec2020, and DNxHR HQ in SD: the Y'CbCr matrix is always BT.709 (the one of the
 *       DNxHD frame header that FFmpeg's encoder writes, which FFmpeg's decoder uses), 444 is RGB (gbr)
 *
 *   WriteFFmpeg, output RoD changed during the render:
 *     - from the second frame on, the image is smaller (or larger) than the movie, as when Natron sets the project
 *       format from the first Reader once the render has started: the part of the image in the frame is written,
 *       the rest is black (the image was read as if it had the size of the movie, out of its buffer)
 *
 *   WriteFFmpeg libx265 pixel format (issue #136), with --pixfmt-choice:
 *     - with Alpha unchecked and Bit Depth 10 or 12, the pixel format has no alpha, at least the requested
 *       chroma, and the highest bit depth that libx265 supports up to the requested one
 *
 *   WriteFFmpeg libx265 MP4 with 1 or 2 frames (issue #217):
 *     - libx265 gives the first packets an uninitialized dts: each encode must have all its frames (or fail),
 *       and an error of the muxer in the encoder flush must fail endSequenceRender
 *     - issue #352: the dts of the packets increase and are not after their pts, and WriteFFmpeg does not log the
 *       dts that it replaces as a warning
 *
 *   WriteFFmpeg sets no param in beginSequenceRender (issue #398):
 *     - the codecShortName param names mpeg4 (or v308, if FFmpeg has no v308 encoder), not the Codec param, and no
 *       kOfxActionInstanceChanged comes before the render: beginSequenceRender sets no param, and the movie is mpeg4
 *       (or rawvideo with the v308 tag); no param is set by the render and endSequenceRender either
 *     - v308 at the Codec index of rawvideo: the first kOfxActionInstanceChanged sets codecShortName to rawvideo and
 *       Pref. Pixel Coding to 4:4:4
 *
 *   WriteFFmpeg, the file param names the open file through another path (issues #137, #140):
 *     - ".", "..", "file:", a symbolic link to the directory, another case
 *       on a case-insensitive file system: encoded; another file: an error
 *     - not on MS Windows: a symbolic link in the path of the open file retargeted during the render does not make it
 *       another file; dir/lnk/../file (lnk links elsewhere), lexically dir/file, is another file
 *
 *   WriteOIIO test (issue #79):
 *     - render a JPEG while the host has no source image for the render window
 *       (clipGetImage fails with kOfxStatFailed): a black image must be written
 *     - same, with a source image whose bounds do not intersect the render window:
 *       a black image must be written, and the output image must be black
 *
 *   WriteOIIO, no pending OpenImageIO error (issue #228):
 *     - an instance with no file name, or an extension that OpenImageIO cannot write: after CreateInstance and
 *       GetClipPreferences, OIIO::geterror() must be empty
 *
 *   WriteFFmpeg uncompressed codecs (issue #170):
 *     - write a color pattern (with an alpha ramp if the format has alpha) with v210 and with rawvideo in QuickTime,
 *       NUT, Matroska and AVI, check the codec, tag, pixel format and range that libavformat reads back, and that
 *       ReadFFmpeg decodes the pattern exactly (RGB formats) or within the Y'CbCr conversion tolerance
 *     - same, with values on no grid (float, 10-bit and 16-bit), and with an odd width (63x47): RGB in QuickTime is
 *       written as ARGB, and v210 fails with an error that says it may need an even width (#208)
 *     - a project saved with the v308 or v410 encoder, which FFmpeg 9 removed, writes rawvideo with the same tag
 *
 *   WriteFFmpeg, an odd size with chroma subsampling (issue #208):
 *     - 257x121 with MPEG-4 (4:2:0), DNxHR HQ (4:2:2), libx264 4:4:4 and ProRes 4444, and 259x121 with ProRes 422 HQ:
 *       the stream has that size and pixel format, and ReadFFmpeg decodes every pixel
 *     - ProRes 422 HQ at 257x121 (FFmpeg's encoder writes a green last column at a width of 16n+1): beginSequenceRender
 *       fails with an error that says it (#449)
 *     - libx264 in 4:2:0 (257x121 and 258x121) and 4:2:2 (257x121), which refuses these sizes: beginSequenceRender
 *       fails without writing a file, and the error says that the encoder may need a width and/or a height that is
 *       a multiple of 2 with this pixel format
 *
 *   WriteFFmpeg DNxHR 444 on binary RGB noise (issue #267), with the option --dnxhr444-noise (only this test):
 *     - FFmpeg's dnxhd encoder must not abort (qscale above 255 in its 8-bit mb_qscale): the frames encode, or
 *       fail with "Cannot encode frame"
 *
 *   WriteFFmpeg encoder corrections (issues #389, #330, #269, #255), with the option --encoder-corrections (only this
 *   test):
 *     - libxvid and mjpeg with bf=2 in Codec Options: every frame is written, and a warning says that B-frames are
 *       disabled (libxvid lost the frames it held back, mjpeg failed to open)
 *     - DNxHR 444 on binary noise with qmax=1000: FFmpeg's encoder must not abort, and a warning says qmax is reduced
 *     - DNxHR HQX (10 bits) with mbd=rd: the image is intact, and a warning says mbd=rd is ignored; DNxHR HQ (8 bits):
 *       mbd=rd is applied, without a warning
 *     - a Start Timecode in QuickTime at 12.5, 25, 23.976, 95.904, 119.88 and 25.025 fps (also with
 *       video_track_timescale=200000, MPEG-4 part 2, and MP4): the tmcd track of the movie is read back, and a warning
 *       says at which rate it is written exactly when that is neither the frame rate nor the encoder's (FFmpeg 9.1's
 *       mov muxer writes 12.5 fps at 13 fps, 8.0.4, 8.1.4 and 9.0.3 write 119.88 fps at 120 fps, Natron's patched one
 *       writes 1000999/40000 at 25); a movie longer than the tmcd track's single sample can be (INT_MAX ticks) gets
 *       no timecode track, with a warning, instead of an abort of the muxer
 *
 *   WriteFFmpeg, beginSequenceRender fails after a render (issue #289), with the option --begin-failure (only this test):
 *     - render a movie, then on the same instance with an interlaced input, DNxHD 36 in 720p (1080p only), or Codec
 *       Options that FFmpeg's encoder rejects: beginSequenceRender fails, endSequenceRender must not crash, and the
 *       next render must work
 *
 *   WriteFFmpeg DNxHD/DNxHR Codec Profiles (issue #305), with the option --dnxhd-profiles (only this test):
 *     - each DNxHD profile in 1920x1080 and 1280x720 at 23.976, 24, 25, 29.97, 30, 50, 59.94 and 60 fps (DNxHR profiles,
 *       which do not depend on the frame rate, at 23.976 fps only): the movie is encoded
 *       with the compression ID (CID) of the profile (read from the frame header), or beginSequenceRender fails with a
 *       clear message where the profile does not exist (DNxHD 440x and 36 in 720p)
 *     - each DNxHR profile below 256x120 (FFmpeg's encoder limit, issue #248): beginSequenceRender fails with a message
 *       that gives the limit and the image size; at 256x120 and 257x121, the movie is encoded with the CID of the profile
 *     - 1080i with the Field Order (issue #332), the thin-raster sizes 1440x1080 and 960x720 (issue #314) and DNxHR 444
 *       Y'CbCr (issue #315): the CID, interlacing, size, sample aspect ratio and pixel format, or a clear error; a
 *       resized image keeps its shape: its sample aspect ratio is scaled (issue #514)
 *
 *   WriteFFmpeg Field Order (issue #332), with --field-order; Codec menu FourCCs and Y'CbCr tags (issues #344, #340),
 *   with --generic-tags; the QuickTime sample description (issue #335), with --quicktime; the data rates of the ProRes
 *   profiles (issue #335), with --prores-rates; refusal reasons of WriteFFmpeg and ReadFFmpeg (issue #209), with
 *   --refusal-messages; the alpha follow-ups (issue #149), with --alpha-follow-ups: see tests/README.md
 *
 *   WriteFFmpeg, a frame is not encoded while other threads wait (issue #288), with the option --encode-failure (only
 *   this test):
 *     - frames 2..4 are rendered on other threads, which wait for frame 1; frame 1 is aborted, or rendered to another
 *       file: the waiting renders must fail within 60 s instead of waiting forever, and the next render must work
 *     - with --encode-failure-disk-full (not on MS Windows: exit status 77), frame 1 fails to be written (RLIMIT_FSIZE)
 *
 *   The writers on a full disk, with the option --writer-disk-full (only these tests; not on MS Windows: exit status
 *   77): WritePFM first (issue #294, below), then WriteOIIO (issues #292, #362):
 *     - EXR (also a 2-view multi-part EXR, a tiled EXR and an EXR texture, issue #378), TIFF, DPX, PNG, JPEG and
 *       JPEG 2000 (htj2k256, OpenJPH; skipped without it) files can not grow beyond 16 KB (RLIMIT_FSIZE): the render
 *       must fail with an error
 *       that names the file, the process must survive (OpenImageIO's JPEG writer can exit it, OpenJPH throws), and
 *       must not hang (OpenEXR, tiled), and the same instance must then write a file that OpenImageIO reads back,
 *       without the limit
 *
 *   WriteOIIO, the EXR features of issue #619, with the option --writeoiio-exr-features (only this test):
 *     - Line Order randomY (issue #799): the lineOrder of a tiled EXR and of a texture, increasingY in a scan-line
 *       file, with the pixels of the increasingY file, and the texture's MIP-map levels rounded down
 *     - Tile Size Custom (64x32 tiles in EXR and TIFF), ACES Compliant (the container's header; a texture refused),
 *       Autocrop (EXR, TIFF, the parts of a 2-view EXR, an image of zeros), and the channel names of a 2-view EXR
 *       with a depth layer (Standard Layer Names, Hero View, Truncate Channel Names, First Part Layer)
 *
 *   WriteOIIO, views of different sizes (issue #593), with the option --writeoiio-views-rod (only this test):
 *     - a 2-view EXR, Views "All", view 0 16x8 at (0,0) and view 1 24x12 at (5,-2) (each with a 1-pixel border), Parts
 *       "Split Views,Layers", "Split Views" and "Single Part", with Clip To RoD, and with Format "Input": each part of
 *       a view has the RoD of its view as its data window, a single part the union of the RoDs, every part the same
 *       display window, and each view its pixels
 *     - a 2-view EXR, Views "All": the output of the render of each view is its input view, black where that view
 *       has no input image (also with an RGB output; an RGB input is opaque in an RGBA output, an Alpha input in its
 *       alpha channel), with a depth plane too; an aborted render of view 1 reports no error, one without an output
 *       image fails (issue #742)
 *     - a 2-view EXR, Views "main" (one view selected): the render of view main writes its file (view main only) and
 *       outputs its input, and that of view right outputs the input of view main and has its RoD (Clip To RoD), writes
 *       no file, reports no error, and leaves the file as it is when it is aborted (also with Views "All") (issue #757)
 *     - Clip To RoD is shown in a format that holds a display window, with any format type, also after the format
 *       type or the file changes, and in an instance created with an empty file name, then given an EXR file name
 *
 *   WriteOIIO, the files that OpenImageIO writes by name (issue #362), with the option --writeoiio-files (only this
 *   test):
 *     - a 2-view EXR, with Parts "Split Views" and "Split Views,Layers" (multi-part: OpenImageIO's multi-part EXR
 *       writer ignores the oiio:ioproxy attribute) and "Single Part"; a JPEG 2000 file with the htj2k256 compression
 *       (OpenJPH, which writes the file by name; skipped without OpenJPH), and JPEG 2000 files with Tile Size 64
 *       (issue #378: the writer wrote only their headers), and JPH files (.jph, also with Tile Size 64; issues #732,
 *       #733: only if the configure-time check of OpenImageIO's .jph output passed, else skipped; they must start
 *       with the JPH boxes): each file must be read back, with its views,
 *       and Output Components must be shown (issue #540: the Source clip has its Color plane), and hidden in a case
 *       whose Source clip has no planes
 *     - EXR files with the zstd and lj2k compressions (issue #171): if the file read back does not have that
 *       compression (OpenImageIO < 3.2.1, or its OpenEXR < 3.5, writes zip), the render must end with a persistent
 *       warning that names it; else no warning; a zip render of the same instance then ends without a warning
 *     - tiled files (issue #378): a 2-view EXR (Split Views, Clip To RoD, views at other offsets) and a TIFF file,
 *       100x70 with tiles of 64x64, have the windows and pixels of their scan-line files; an IFF file (whose writer
 *       makes tiles) is written and read back
 *     - Quality is shown when a plug-in edit (a script, in Natron) sets the compression of a TIFF file to JPEG, and
 *       Tile Size is hidden for JPEG 2000 (issue #378)
 *     - a PFM file of more than 64 MiB (issue #476): its rows are in order
 *     - a JPEG XL file (Natron#980; skipped without OpenImageIO's jpegxl plug-in): the Quality param is visible, quality
 *       100 (the default) is lossless, and quality 50 is lossy and smaller
 *     - EXR and TIFF textures (issue #81): the Texture Format param is visible for both (it was EXR-only), the file is
 *       tiled and MIP-mapped, and the Wrap Mode param is written as its "wrapmodes" attribute
 *     - a PNG file in a Display P3 color space with a Color Interop ID (issue #82; skipped without OpenImageIO 3.1 or
 *       a libpng with cICP): the file has the cICP chunk of Display P3, not the sRGB chunk
 *
 *   WriteOIIO's windows and metadata (issue #81), with the option --writeoiio-windows-metadata (only this
 *   test):
 *     - Clip To RoD in DPX, RLA and EXR: the data window is the input RoD and the display window the format (DPX and
 *       RLA, which OpenImageIO writes without tiles, had no window), with the pixels of the frame without Clip To
 *       RoD; a RoD past the format's left and top edges is cropped to x >= 0, y >= 0 in DPX (no negative origin)
 *     - without Clip To RoD, a TIFF file of a format at a negative offset is the whole image at (0,0)
 *     - the PAR of the output format (Format Type Input: the source's, 2 or 1; Project: the project's, 3; Fixed:
 *       PAL's, 1.09) is the PixelAspectRatio of EXR, TIFF and DPX files (none, or 1, for 1), which have the size of
 *       the output RoD in pixels; with Clip To RoD (EXR, DPX), the source's PAR, and the display window is the
 *       format in the source's pixels (PAL from a source of PAR 2: 392x576)
 *     - the Metadata param: typed and guessed attributes in EXR, ImageDescription and Artist in TIFF, the attributes
 *       of a texture; the invalid and refused lines show their error when the param changes and fail the render
 *     - the Metadata param's SMPTE timecode (hh:mm:ss:ff, hh:mm:ss;ff) and keycode in EXR and DPX, read back as
 *       OpenImageIO's TypeTimeCode and TypeKeyCode; a timecode that is not one, a keycode out of OpenEXR's ranges
 *       (which OpenEXR's reader refuses), and the names of the windows and of the texture format are refused
 *
 *   WriteOIIO, the clip preferences of the call that finds the output plane again (issue #536), with the option
 *   --writeoiio-clip-prefs (only this test; a multi-planar host), in the Writer and General contexts:
 *     - Output Components RGB, an RGBA Source clip without planes: getClipPreferences hides Output Components; once the
 *       clip has its Color plane, a single getClipPreferences must show it and the Process R, G and B checkboxes, and
 *       ask for RGB on the Source and Output clips (Writer context: RGB or nothing, issue #538); the PNG file of the
 *       render must have 3 channels
 *     - the output layer menu keeps a selected layer (depth) that the Source clip loses, and the render of an EXR
 *       file then fails with an error that names it, and writes no file; the render succeeds with All Planes, when
 *       the Source clip lists no planes, when depth comes back, and with Color after an RGBA to RGB change
 *     - with the Source clip disconnected and reporting no components (as Natron 2.6 does), the output layer menu
 *       still lists Color (not none), with the Output clip's channels (Color.RGB), or RGBA when the Output clip reports
 *       none either; with Color selected, the output plane is found and getClipComponents asks for the colour plane
 *
 *   WriteOIIO, the Views param hidden by the host for a %V view pattern, with the option --writeoiio-views-hidden
 *   (only this test; a multi-planar host), with 2 views:
 *     - after the host hides Views, the first getClipPreferences (which fills the Views menu), a change of the
 *       project's views and a change of the compression keep it hidden, and each view asks for its own input view; a
 *       new EXR file name shows it (Views All: view 0 asks for every view, view 1 for its own), and a TIFF file name
 *       hides it
 *
 *   The ICC profiles of WriteOIIO and WritePNG (issue #82), with the option --icc-profile (only this test; the OCIO
 *   config tests/icc.ocio in $ICC_TEST_OCIO):
 *     - the profiles generated from sRGB, Rec.709 (BT.1886), Display P3, ACEScg and a look: matrix/TRC profiles (ICC
 *       2.4), and a CLUT one (ICC 4) for the look; through lcms2, a grid of file values gives the colours that
 *       OpenColorIO gives, within a few times the measured Delta E (and the CLUT profile's B2A0 gives the values
 *       inside the cube back); an OCIO 1 config without interchange roles, as Natron's, gives the same through the
 *       fallback (scene_linear is linear Rec.709), with its warning; a data colour space, an unknown one and a config
 *       without interchange and scene_linear roles fail with a message
 *     - WritePNG and WriteOIIO (PNG, JPEG, TIFF, WebP, JPEG XL; skipped without the writer): From OCIO Colour Space
 *       embeds the profile that Save ICC Profile... writes (a PNG file has iCCP and no sRGB chunk, also for a colour
 *       space with the Color Interop ID of sRGB, with OpenColorIO 2.5), From File the file's; None embeds nothing
 *       (JPEG XL files have libjxl's own profile), and writes the same file after a profile (a TIFF file: the same
 *       image, without a profile); the params are disabled for EXR, and for WebP before OpenImageIO 3.0.11
 *     - a sequence of 3 frames generates the profile once, a second render none, another colour space once more; an
 *       alpha output: a profile only in an RGB or RGBA image; a data colour space fails beginSequenceRender; with the
 *       OCIO 1 config, each of two overlapping one-frame sequence renders (as Natron's) ends with the fallback's
 *       warning; not after a sequence that embedded no profile (WriteOIIO, an EXR file after a PNG file), and never
 *       instead of the error of a failed frame (issue #527)
 *     - the version 2.4 profiles have zero header bytes 84-99 (no profile ID, a version 4 field)
 *
 *   A writer of image files removes the partial file of a failed or aborted render (issue #251), with the option
 *   --writer-remove-partial-file (only this test):
 *     - a test writer (a non-ASCII file name) writes part of the file, then fails or the render is aborted: no file
 *       must be left, with no previous file and over a previous file
 *     - WritePNG (not on MS Windows, nor without libpng), the file can not grow beyond 16 KB (RLIMIT_FSIZE, as on a
 *       full disk), with no previous file and over a previous file: the render must fail and leave no file
 *     - a render that fails before the file is written (no R/G/B/A checkbox checked) leaves the previous file as it is
 *     - after each failure, a render with "Overwrite" unchecked must write the whole file
 *
 *   The conversions between Y'CbCr and RGB give exact values (issues #207, #220, #316), with the option --swscale-exact
 *   (only this test):
 *     - ReadFFmpeg, rawvideo and FFV1 written without swscale (4:2:0, 4:2:2, 4:4:4, 8, 10 and 12 bits, video and full range,
 *       alpha, odd widths): the exact R'G'B' of ITU-T H.273 §8.3 in every pixel, the last column included, rounded to
 *       the nearest at 8 bits, and white is 1 at more than 8 bits; an MPEG-4 movie at an odd width: its last column
 *     - WriteFFmpeg, decoded without swscale: 4:2:0 and 4:2:2 chroma is the average of the pixels (red and blue lines
 *       and columns), and the Y'CbCr at 10 and 16 bits is the exact one, rounded to the nearest
 *
 *   WriteFFmpeg, param and clip changes during a render (issue #304), with the option --param-change (only this test):
 *     - between the frames of a render, kOfxActionInstanceChanged on the params and the clip that update the pixel
 *       format info (Codec, Format, the Pref. params, Show Avail., DNxHD Codec Profile, Hap Format, the Source clip),
 *       and kOfxActionSyncPrivateData: each action must succeed, and every frame must be encoded
 *
 *   WriteFFmpeg, the Codec edited during beginSequenceRender (issue #319), with the option --codec-edit-during-begin
 *   (only this test):
 *     - beginSequenceRender on a render thread is stopped where it sends its warning, while the main thread calls
 *       kOfxActionInstanceChanged on the Codec (a user edit); then the frames render, and the file must be complete.
 *       With ThreadSanitizer (ofx_render_test_tsan), WriteFFmpeg must have no data race between the two actions
 *
 *   WritePFM and ReadPFM fail on errors (issues #294, #296):
 *     - with --writer-disk-full (not on MS Windows: exit status 77), before WriteOIIO: WritePFM, the file can not grow
 *       beyond 16 KB (RLIMIT_FSIZE, as on a full disk): the render must fail with an error that names the file, and
 *       the same instance must then write the file without the limit; then, with "Overwrite" unchecked, a file that
 *       exists but can not be read (mode 000) must be left as it is (skipped as root)
 *     - --pfm-read-errors (only this test): ReadPFM, a header with an empty, negative or huge size:
 *       getRegionOfDefinition must fail
 *   The writers with umask 000 (issue #458, DaVinci Resolve), with the option --writer-umask (only this test; not on MS
 *   Windows: exit status 77): the files that WriteOIIO, WritePFM, WritePNG and WriteFFmpeg write are 0644, not
 *   writable by everyone, also over an existing 0666 file; with umask 002 they are 0664; an existing file of mode 0666
 *   that a render keeps ("Overwrite" unchecked) keeps it
 *   WriteFFmpeg selects a pixel format that fits the Pref. Pixel Coding (issue #218), with the option --pixfmt-choice
 *   (only this test):
 *     - FFV1 at 720x576 and 720x480, with each Pref. Pixel Coding (4:2:0, 4:2:2, 4:4:4) and Bit Depth: the
 *       stream has the format of that coding and depth (yuv422p with the defaults, not yuv440p); with Alpha, a format
 *       with alpha and that chroma subsampling (a less subsampled one if FFV1 has no format with alpha of that
 *       subsampling and depth: yuva422p12 for 4:2:0 at 12 bits), or RGB
 *   FFmpeg pixel formats (issue #403), with the same option, first:
 *     - the coding and bit depth of each pixel format come from its descriptor: some formats of each kind by name
 *       (p210, nv24 and y210 included), and every pixel format, except the hardware ones, has a coding and a bit depth
 *     - every encoder of the Codec menu that has a 4:2:2, 4:4:4 or RGB format: never 4:4:0 for a 4:2:2 or 4:4:4
 *       preference
 *   WriteFFmpeg encodes with the encoder selected in the Codec menu (issue #348), with the option --selected-encoder
 *   (only this test):
 *     - for each encoder of the menu that is not the default encoder of its codec ID (avcodec_find_encoder()), e.g.
 *       libx264rgb, libopenh264, libxvid, libopenjpeg: a short movie must be encoded, and only the codec context of
 *       that encoder may log (the default encoder of the codec ID must not be opened); a pair is not checkable unless
 *       the default encoder is in the menu and logs when it is selected (positive control); fails if the menu is
 *       empty, skipped (exit status 77) if no pair is checkable
 *   WriteFFmpeg sets the Format menu from the output filename (issue #382), with the option --format-from-filename
 *   (only this test):
 *     - for each extension that WriteFFmpeg declares, and those of the test's table: the container that the file
 *       is written in (the Format menu entry, or with "guess from filename", the muxer that av_guess_format() guesses)
 *       must be the expected one (the guessed muxer, or a matroska, mpeg, mpegts, mov, mp4, 3gp, 3g2, avi, flv or ogv
 *       menu entry)
 *   WriteFFmpeg, WriteOIIO and ReadFFmpeg pick the colorspaces of the usual names (GenericOCIO::colorspaceNameInConfig())
 *   in the names of Natron 2.6's natron config ($IO_TEST_NATRON_NAMES_OCIO), with the option --usual-colorspaces (only
 *   this test): a video output file and a 16-bit TIFF file get "Rec 709 Curve", an 8-bit file "sRGB D65", a 10-bit
 *   DPX file "Cineon Log Curve", and ReadFFmpeg reads a movie without colorspace metadata as "Rec 709 Curve" and one
 *   whose uk.co.thefoundry.Colorspace metadata is sRGB as "sRGB D65"
 *
 *   ReadFFmpeg, VP9 with alpha in WebM (issue #642), with the option --webm-alpha (only this test; skipped, exit
 *   status 77, without the libvpx-vp9 encoder):
 *     - with the libvpx-vp9 decoder, the alpha of a lossless yuva420p movie, and no persistent warning; without it,
 *       RGB and the persistent warning that the alpha is read as opaque
 *     - an opaque movie with the alpha_mode tag: RGB and that warning
 *
 *   WriteFFmpeg, a Codec menu encoder missing from the FFmpeg build (issue #388), with the option --missing-encoder
 *   (only this test), run with OFX_IO_TEST_HIDE_ENCODERS=prores_ks (see avcodec_find_encoder_by_name(), below):
 *     - the Codec menu must still list the six ProRes entries (the indices of a saved project do not change)
 *     - a writer on the default Codec (index 0, ProRes 4444, with an empty codecShortName, as in an old project) and
 *       one configured for ProRes 422 HQ must fail the render with an error that names prores_ks: they must not
 *       encode with the default encoder of the container
 *     - positive control: an encoder of the menu that is not hidden must render
 *
 *   ReadFFmpeg, the Start Timecode param (issue #206), with the option --readffmpeg-timecode (only this test): the ffmpeg
 *   CLI writes a MOV with a timecode and one without; the param must show the timecode of the file after each
 *   change of the file name (kOfxActionInstanceChanged), empty without one.
 *   ReadFFmpeg, the File Info and Frame Info buttons (issue #520), with the option --readffmpeg-info (only this test):
 *   the ffmpeg CLI writes an interlaced MPEG-2 MOV with a drop-frame timecode, and one without a timecode; each button
 *   must send a message with the properties of the file (codec, pixel format, field order, frame count, Start
 *   Timecode), or of the frame at the time (its file frame, its timecode computed in drop-frame, the GOP timecode side
 *   data, the picture type, the interlaced flags and the decode flags).
 *   ReadFFmpeg, the Apply Film Grain switch and Probe Film Grain, with the option --readffmpeg-film-grain (only this
 *   test; skipped, exit status 77, if the ffmpeg CLI has no libaom-av1 encoder, or if the AV1 decoder does not export
 *   the film grain that the clip's bitstream signals; a failed encode, or clips without the expected grain, fail):
 *   File Info says whether the first frame has film grain and whether it is applied; Probe Film Grain finds the frames
 *   that carry it (also from frame 5 on, and in FLV), and can be cancelled through the progress suite (V2 and V1);
 *   with the switch on, the frame has more high-frequency energy than with it off, and the frame with it off is closer
 *   to the clean clip; two instances on one file keep their own setting; a decoder opened again after a damaged packet
 *   keeps the setting.
 *   ReadFFmpeg, H.274 film grain (issue #706), with the option --readffmpeg-film-grain-h274 (only this test; the cases
 *   of a missing libx264 or libx265 encoder of the ffmpeg CLI are skipped, and the test, exit status 77, without
 *   both): H.264 and HEVC streams with a film grain SEI message that the test adds, with and without a colour
 *   description of its own, and H.264 and HEVC streams with B-frames, H.264 with model 0 and model 1; File Info and
 *   Probe Film Grain say whether FFmpeg's decoder synthesizes the grain, as the frames rendered with Apply Film Grain
 *   on and off show; H.264 with model 1, which FFmpeg cannot synthesize, also from a later picture on, is unchanged
 *   on every frame (issue #748: the FFmpeg versions whose H.264 frame threads output unfilled pictures then decode
 *   with one thread from the first frame with grain on), H.264 grain from a later picture on is applied from there,
 *   and H.264 without grain keeps its frame threads.
 *   ReadFFmpeg, DestroyInstance closes the movie (issue #290), with the option --destroy-closes-file (only this test):
 *     - render a frame, destroy the instance: the movie is no longer open, before Unload; twice, with the movie
 *       rewritten at another size in between: the second instance (maybe at the address of the first one) reads it
 *
 *   ReadFFmpeg, concurrent renders of the views of a movie with one video stream per view (issue #291), with the
 *   option --views-concurrent (only this test; the ffmpeg CLI writes the movie):
 *     - every frame of view 0, then of view 1, rendered on one thread (view 1 must be the negative of view 0), then
 *       both views of each frame and a random order on one thread, then a random order on 8 threads at once: each
 *       render must give the image of its view and frame
 *     - a movie with a yuv420p and a yuv420p10le VP9 stream: the second stream is not a view, view 1 renders the first
 *       stream, which is not uniform (the output pixel formats did not have to match: a heap overflow)
 *
 *   GenericReader and GenericWriter, the (un)premult rule (SupportExt#414), with the option --premult-rule (only this
 *   test; the conversions of swap.ocio, next to $OCIO): the Reference rule, the reference host's, at the edge alphas
 *   -0.5, -0, 0, 1e-40, 1e-9, FLT_EPSILON, 1e-6, 0.5, 1, 1.5, +inf, -inf and NaN, with finite, infinite and NaN
 *   colours: ReadOIIO premultiplies a straight float TIFF, and unpremultiplies, converts and premultiplies a
 *   premultiplied one; a test writer unpremultiplies, premultiplies, and unpremultiplies, converts and
 *   premultiplies; the round trips give back the image at every alpha > 0; WritePNG (16 bits, with libpng) writes
 *   the straight colours of a premultiplied image (NaN as 0).
 *   GenericWriter, a format without alpha (option --writer-no-alpha-premult, only this test): a writer that expects
 *   premultiplied colours gets the input's RGB as it is, converted, with and without a colour conversion, from a
 *   premultiplied or an unpremultiplied input (it used to premultiply an unpremultiplied input at the identity only).
 *
 * Exit status: 0 = all checks passed.
 */
#include "ofx_test_host.h"
#include "GenericWriter.h" // the test writer of #251
#include "ICCProfile.h" // the ICC profiles of #82 (OFX_IO_ICC_GENERATOR)
#include "ofxsFileOpen.h" // fopen_utf8()
#include "PixelFormat.h" // FFmpeg::pixelFormatCoding(), the test of #403
#include "FFmpegFile.h" // the streams that ReadFFmpeg reads as views (#76)
#include "tuttle/ofxReadWrite.h" // kTuttleOfxImageEffectPropSupportedExtensions

#include <OpenImageIO/imageio.h>
#include <OpenImageIO/imagebuf.h> // the test of #82
#include <OpenImageIO/imagebufalgo.h>
#ifdef OFX_IO_USING_OCIO
#include <OpenColorIO/OpenColorABI.h> // OCIO_NAMESPACE, the test of #82
#endif
#ifdef OFX_IO_ICC_GENERATOR
#include <lcms2.h> // the test of the ICC profiles (#82)
#endif

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/dict.h>
#include <libavutil/frame.h>
#include <libavutil/imgutils.h>
#include <libavutil/log.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>
}

#ifdef HAVE_OPENEXR
#include <ImfHeader.h>
#include <ImfInputFile.h>
#include <ImfLineOrder.h>
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <cfloat> // FLT_EPSILON
#include <cinttypes> // PRId64
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <chrono>
#include <csignal>
#include <cstring>
#include <filesystem>
#include <functional>
#include <future>
#include <limits>
#include <mutex>
#include <random>
#include <fstream>
#include <iterator> // std::istreambuf_iterator
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#include <climits> // INT_MAX
#include <optional>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h> // CreateFileW()
#else
#include <dirent.h> // opendir()
#include <dlfcn.h> // dlsym()
#include <stdlib.h> // mkstemps()
#include <sys/resource.h> // setrlimit()
#include <sys/stat.h> // stat()
#include <unistd.h> // close()
#endif

// #388: the encoders named in $OFX_IO_TEST_HIDE_ENCODERS (comma-separated) are missing from this FFmpeg build for
// avcodec_find_encoder_by_name(), which WriteFFmpeg uses to find the encoder of a Codec menu entry. The plug-in sources
// are linked into this program, so they call this definition, not libavcodec's. Without the variable, it is FFmpeg's
// (n8.0 libavcodec/allcodecs.c:1032-1053). av_codec_iterate() still lists the hidden encoders.
// This needs a shared libavcodec: with a static one (libavcodec.a), which also defines this function, ofx_render_test
// fails to link (multiple definition).
extern "C" const AVCodec*
avcodec_find_encoder_by_name(const char* name)
{
    if (!name) return nullptr;
    if (const char* hidden = std::getenv("OFX_IO_TEST_HIDE_ENCODERS")) {
        const std::string list = std::string(",") + hidden + ",";
        if (list.find(std::string(",") + name + ",") != std::string::npos) return nullptr;
    }
    void* it = nullptr;
    const AVCodec* c = nullptr;
    while ((c = av_codec_iterate(&it))) {
        if (av_codec_is_encoder(c) && !std::strcmp(name, c->name)) return c;
    }
    return nullptr;
}

// #209: the decoders named in $OFX_IO_TEST_HIDE_DECODERS (comma-separated) are missing from this FFmpeg build for
// avcodec_find_decoder(), which FFmpegFile uses to find the decoder of a stream (see avcodec_find_encoder_by_name()
// above). It is process-wide: on ELF systems it also replaces the calls of libavformat (e.g. in
// avformat_find_stream_info()), in every mode of this program. Without the variable, it is FFmpeg's: the first decoder
// of the codec ID that is not experimental, or else the first experimental one (find_codec(), FFmpeg n9.0.2
// libavcodec/allcodecs.c:962-981, which returns a later experimental decoder if the first one is experimental too:
// no decoder of FFmpeg 9 makes that differ).
extern "C" const AVCodec*
avcodec_find_decoder(enum AVCodecID id)
{
    const char* hidden = std::getenv("OFX_IO_TEST_HIDE_DECODERS");
    const std::string list = std::string(",") + (hidden ? hidden : "") + ",";
    void* it = nullptr;
    const AVCodec* c = nullptr;
    const AVCodec* experimental = nullptr;
    while ((c = av_codec_iterate(&it))) {
        if ((c->id != id) || !av_codec_is_decoder(c) || (list.find(std::string(",") + c->name + ",") != std::string::npos)) continue;
        if (!(c->capabilities & AV_CODEC_CAP_EXPERIMENTAL)) return c;
        if (!experimental) experimental = c;
    }
    return experimental;
}

// #748: while gRecordH264Opens is set, the thread count and the export_side_data that each H.264 decoder that this
// program opens asks for (see testReadFFmpegFilmGrainH274()), in gH264Opens (recorded by the avcodec_open2() override
// below, so never on Windows: kCanRecordDecoderOpens). While gFailH264ApplyingOneThread is set, an H.264 decoder
// opened with 1 thread that applies the film grain (no AV_CODEC_EXPORT_DATA_FILM_GRAIN) fails to open, with
// AVERROR(ENOMEM). Both only for the opens without an options dictionary, as FFmpegFile's: on ELF systems the
// override also gets libavformat's opens, and avformat_find_stream_info() opens H.264 with 1 thread, without the
// export, always with a dictionary (n8.0.1 libavformat/demux.c:2139-2146, 2608-2622 and 2878)
struct DecoderOpen {
    int threads;
    int exportSideData;
};
static std::atomic<bool> gFailH264ApplyingOneThread { false };
static std::atomic<bool> gRecordH264Opens { false };
static std::mutex gH264OpensMutex;
static std::vector<DecoderOpen> gH264Opens;

#ifndef _WIN32
// #76: the encoders named in $OFX_IO_TEST_FAIL_OPEN_ENCODERS (comma-separated) fail to open with AVERROR(ENODEV), as a
// hardware encoder on a computer without its device (the probe of WriteFFmpeg and the render): the plug-in sources
// call this definition (see avcodec_find_encoder_by_name() above). The other encoders, and all of them without the
// variable, are opened by libavcodec's avcodec_open2(), found with dlsym(RTLD_NEXT). It is process-wide on ELF
// systems: the calls of libavformat (e.g. avformat_find_stream_info(), which opens decoders), of libavfilter (e.g.
// vf_uspp and vf_mcdeint, which open encoders) and of OIIO's FFmpeg reader go through it too (they pass through, but
// for the encoders named in the variable), whereas libavcodec's own calls (e.g. frame_thread_encoder.c) do not: FFmpeg
// links its libraries with -Bsymbolic (configure, n9.0.2). On macOS (two-level namespace) only this program's calls
// do. As the overrides above, it needs a shared libavcodec. Not on Windows, which has no dlsym(): the checks that
// need it are skipped there (kCanFailEncoderOpen).
// #650: with $OFX_IO_TEST_VT_NO_ALPHA set, an encoder that has an alpha_quality option (hevc_videotoolbox) is opened
// with alpha_quality=0, whatever the options and the context say, so that it writes no alpha layer, as the
// paravirtualized HEVC encoder of some macOS CI runners (virtual machines) does with alpha_quality=0.5 (see
// videoToolboxAlphaProbe()): the probe of the test and WriteFFmpeg's render both see it.
extern "C" int
avcodec_open2(AVCodecContext* avctx, const AVCodec* codec, AVDictionary** options)
{
    const AVCodec* c = codec ? codec : (avctx ? avctx->codec : nullptr);
    const bool readerH264Decoder = !options && c && avctx && av_codec_is_decoder(c) && (c->id == AV_CODEC_ID_H264);
    if (gRecordH264Opens && readerH264Decoder) {
        std::lock_guard<std::mutex> lock(gH264OpensMutex);
        gH264Opens.push_back({ avctx->thread_count, avctx->export_side_data });
    }
    if (gFailH264ApplyingOneThread && readerH264Decoder && (avctx->thread_count == 1) && !(avctx->export_side_data & AV_CODEC_EXPORT_DATA_FILM_GRAIN)) {
        return AVERROR(ENOMEM);
    }
    if (const char* failing = std::getenv("OFX_IO_TEST_FAIL_OPEN_ENCODERS")) {
        const std::string list = std::string(",") + failing + ",";
        if (c && av_codec_is_encoder(c) && (list.find(std::string(",") + c->name + ",") != std::string::npos)) return AVERROR(ENODEV);
    }
    if (std::getenv("OFX_IO_TEST_VT_NO_ALPHA") && c && av_codec_is_encoder(c) && avctx && avctx->priv_data
        && av_opt_find(avctx->priv_data, "alpha_quality", nullptr, 0, 0)) {
        if (options) av_dict_set(options, "alpha_quality", nullptr, 0);
        av_opt_set_double(avctx->priv_data, "alpha_quality", 0., 0);
    }
    using OpenFunction = int (*)(AVCodecContext*, const AVCodec*, AVDictionary**);
    static const OpenFunction libavcodecOpen = reinterpret_cast<OpenFunction>(dlsym(RTLD_NEXT, "avcodec_open2"));
    return libavcodecOpen ? libavcodecOpen(avctx, codec, options) : AVERROR(ENOSYS);
}
constexpr bool kCanFailEncoderOpen = true;
constexpr bool kCanRecordDecoderOpens = true;
#else
constexpr bool kCanFailEncoderOpen = false;
constexpr bool kCanRecordDecoderOpens = false;
#endif

namespace {

// expect(cond, what) prints "PASS: what" or "FAIL: what", and counts the failures
struct Expect {
    int& failures;
    void operator()(bool cond, const std::string& what) const
    {
        std::printf("  %s: %s\n", cond ? "PASS" : "FAIL", what.c_str());
        failures += cond ? 0 : 1;
    }
};

// Extra param values for a WriteFFmpeg test.
struct WriterParams {
    std::vector<std::pair<std::string, std::string>> strings;
    std::vector<std::pair<std::string, int>> ints;
    std::vector<std::pair<std::string, double>> doubles; // double params (e.g. "fps")
    double inputPar = 1.;            // the PAR of the source clip
    bool expectBeginFailure = false; // beginSequenceRender must fail (and nothing is rendered)
    std::vector<float> color;        // if it has 3 values, render this constant RGB color for every frame (view 0)
    std::vector<float> frameValues;  // if not empty, the gray level of frame t is frameValues[t - 1] (instead of a ramp)
    bool expectNoFile = false;       // with expectBeginFailure: the output file must not be created
    std::vector<int> views = { 0 };  // the views rendered for each frame, in this order: view 0 is the ramp, the
                                     // others its negative (1 - v)
    int sequenceView = 0;            // the view in beginSequenceRender (kFnOfxImageEffectPropView); -1: none
    // if >= 0: after beginSequenceRender, an interactive beginSequenceRender for this view, which must fail (and
    // not change the view that the movie holds)
    int interactiveBeginView = -1;
    // if not empty: endSequenceRender must fail, with a persistent error that contains this (and the test stops there)
    std::string endErrorText;
    bool abortRenders = false;       // the host aborts every render (gAbort): nothing is encoded, without an error
    // choice params set after the instance is created (which sets e.g. the format from the file
    // extension), as the param and the text of the label of the option
    std::vector<std::pair<std::string, std::string>> choicesAfterCreate;
    // string params set after the instance is created (e.g. the OCIO output colorspace, which the writer sets from
    // the file extension)
    std::vector<std::pair<std::string, std::string>> stringsAfterCreate;
    std::string renderFile;          // if not empty, the "filename" param from the second frame on (#137)
    std::function<void()> beforeSecondFrame; // if set, called before the second frame is rendered (#140)
    // beginSequenceRender, render and endSequenceRender must not set any param (#398: paramSetValue is only allowed
    // in kOfxActionInstanceChanged and interact actions, ofxParam.h)
    bool expectNoParamSetInRender = false;
    bool expectRenderFailure = false; // with renderFile or outputFetchFails: frames 2..N must fail to render
    // with expectRenderFailure: the persistent error after endSequenceRender must contain this
    std::string renderErrorText = "another active render";
    bool outputFetchFails = false;   // from the second frame on, the Output clip is connected and its image can not
                                     // be fetched (an error of GenericWriterPlugin::render(), before encode())
    // if renderW > 0: from the second frame on, the render window and the source image are renderW x renderH,
    // not W x H (the size of the movie, the output RoD at beginSequenceRender), as when Natron changes the
    // project format during the render
    int renderW = 0, renderH = 0;
    // the source image of each frame
    enum class Pattern {
        eGray, // the gray ramp (or color, or frameValues)
        eColor, // colorPattern(), opaque
        eColorAlpha, // colorPattern(), with its alpha ramp
        eBinaryNoise, // binaryNoise()
        eNoisyColor, // noisyColor(), opaque
        eNoisyColorAlpha, // noisyColor(), with noise on the alpha ramp too
        eRedBlueLines, // redBlue() lines
        eRedBlueColumns, // redBlue() columns
    };
    Pattern pattern = Pattern::eGray;
    // the quantization of colorPattern() (see there)
    int patternQuant = 255;
    // the frames may fail to encode (and endSequenceRender may fail), with the error "Cannot encode frame"; if they
    // all encode, the file must be written (#267: what matters is that the encoder does not abort)
    bool allowEncodeFailure = false;
    // the output file is not removed before the render (e.g. to check that a refused render keeps it)
    bool keepOutFile = false;
    // the render must leave no output file: WriteFFmpeg keeps a movie only if it is complete (e.g. not if nothing was
    // rendered, or every frame was aborted)
    bool expectNoMovie = false;
    // if > nFrames: the last frame of the frame range of beginSequenceRender (the render stops at nFrames, so that the
    // movie is incomplete and not kept, with expectNoMovie), e.g. to check what beginEncode() decides for a long movie
    double beginLastFrame = 0.;
};

// The persistent warning of WriteFFmpeg after endSequenceRender (see testWriteFFmpeg()).
std::string gWarningAfterRender;
// The persistent warning of WriteFFmpeg after beginSequenceRender (see testWriteFFmpeg()).
std::string gWarningAfterBegin;

// The color pattern of frame t (issue #170), at column x and row r of the image buffer: smooth ramps (so that 4:2:2
// chroma subsampling only adds a small error), black and white included. Unpremultiplied (alpha < 1 if alpha).
// quant > 0: the values are on the grid k/quant, e.g. 255 (the 8-bit grid, which is also exact in 16 bits:
// k * 257 / 65535, whose two bytes are equal, so that it does not show byte-swapped 16-bit samples) or 65535.
// quant = 0: values that are on no grid (as float images, or 10-bit and 16-bit images, have), in [0.00617, 0.98765].
void colorPattern(int x, int r, int t, int W, int H, bool alpha, float* rgba, int quant = 255)
{
    auto q = [quant](double v) { return quant > 0 ? (float)((double)std::lround(v * quant) / quant) : (float)(0.00617 + 0.98148 * v); };
    rgba[0] = q((double)x / (W - 1));
    rgba[1] = q(1. - (double)r / (H - 1));
    rgba[2] = q(0.2 + 0.5 * (double)(x + r) / (W + H - 2) + 0.05 * t);
    rgba[3] = alpha ? q(1. - 0.75 * (double)x / (W - 1)) : 1.f;
}

// Binary RGB noise (#267): each of R, G and B of each pixel is 0 or 1, from a hash of (x, r, t, channel), so
// that the image is the same on every run. Opaque.
void binaryNoise(int x, int r, int t, float* rgba)
{
    for (int k = 0; k < 3; ++k) {
        uint32_t h = (uint32_t)x * 0x9E3779B1u ^ (uint32_t)r * 0x85EBCA77u ^ (uint32_t)t * 0xC2B2AE3Du ^ (uint32_t)k * 0x27D4EB2Fu;
        h ^= h >> 15;
        h *= 0x2C1B3C6Du;
        h ^= h >> 12;
        h *= 0x297A2D39u;
        h ^= h >> 15;
        rgba[k] = (h & 1u) ? 1.f : 0.f;
    }
    rgba[3] = 1.f;
}

// #335: colorPattern() with uniform noise of +-0.1 on each of R, G and B (and alpha, if alpha), from a hash of
// (x, r, t, channel), so that the image is the same on every run: a picture that an encoder's rate control must
// compress (binary noise can not be compressed: prores_ks then writes the same size in each profile, the size of its
// packet buffer).
void noisyColor(int x, int r, int t, int W, int H, bool alpha, float* rgba)
{
    colorPattern(x, r, t, W, H, alpha, rgba, 0);
    for (int k = 0; k < (alpha ? 4 : 3); ++k) {
        uint32_t h = (uint32_t)x * 0x9E3779B1u ^ (uint32_t)r * 0x85EBCA77u ^ (uint32_t)t * 0xC2B2AE3Du ^ (uint32_t)k * 0x27D4EB2Fu;
        h ^= h >> 15;
        h *= 0x2C1B3C6Du;
        h ^= h >> 12;
        h *= 0x297A2D39u;
        h ^= h >> 15;
        rgba[k] = std::clamp(rgba[k] + 0.2f * ((float)(h & 0xFFFFu) / 65535.f - 0.5f), 0.f, 1.f);
    }
}

// #207: opaque red (R' = 1) and blue (B' = 1) pixels, in alternating lines (red on the even rows of the image buffer)
// or columns (red on the even columns).
void redBlue(int x, int r, bool columns, float* rgba)
{
    const bool red = ((columns ? x : r) % 2) == 0;
    rgba[0] = red ? 1.f : 0.f;
    rgba[1] = 0.f;
    rgba[2] = red ? 0.f : 1.f;
    rgba[3] = 1.f;
}

// The index of the first option of a choice param whose label contains the given text, or -1.
int choiceIndex(Effect& ctx, const char* param, const char* text)
{
    auto it = ctx.params.find(param);
    if (it == ctx.params.end()) return -1;
    auto opt = it->second.props->props.find(kOfxParamPropChoiceOption);
    if (opt == it->second.props->props.end()) return -1;
    for (size_t i = 0; i < opt->second.s.size(); ++i) {
        if (opt->second.s[i].find(text) != std::string::npos) return (int)i;
    }
    return -1;
}

// The number of paramSetValue calls of each param (#398).
std::map<std::string, int> paramSetCounts(const Effect& ctx)
{
    std::map<std::string, int> counts;
    for (const auto& pr : ctx.params) {
        counts[pr.first] = pr.second.nSet;
    }
    return counts;
}

// Whether a param was set since the counts before were taken: prints the params that the actions set.
bool paramsSetSince(const Effect& ctx, const std::map<std::string, int>& before, const char* actions)
{
    bool set = false;
    for (const auto& c : paramSetCounts(ctx)) {
        const auto it = before.find(c.first);
        if ((it == before.end()) || (it->second != c.second)) {
            std::printf("  FAIL: %s set the param %s\n", actions, c.first.c_str());
            set = true;
        }
    }
    return set;
}

// Sets the file param to outFile, and the strings, ints and doubles params of wp, in the params ctx of a writer; 0 if
// they all exist.
int applyParams(Effect& ctx, const std::string& outFile, const WriterParams& wp)
{
    setOverrideString(&ctx, kOfxImageEffectFileParamName, outFile);
    for (const auto& sp : wp.strings) {
        if (!ctx.params.count(sp.first)) { std::printf("  FAIL: no param %s\n", sp.first.c_str()); return 1; }
        setOverrideString(&ctx, sp.first.c_str(), sp.second);
    }
    for (const auto& ip : wp.ints) {
        if (!ctx.params.count(ip.first)) { std::printf("  FAIL: no param %s\n", ip.first.c_str()); return 1; }
        setOverrideInt(&ctx, ip.first.c_str(), ip.second);
    }
    for (const auto& dp : wp.doubles) {
        if (!ctx.params.count(dp.first)) { std::printf("  FAIL: no param %s\n", dp.first.c_str()); return 1; }
        ctx.params[dp.first].hasOv = true;
        ctx.params[dp.first].ov.d = { dp.second };
    }
    return 0;
}

// Unloads the loaded plug-in p, after destroying its instance (once created), when finish() is called or on return.
class LoadedPlugin {
public:
    explicit LoadedPlugin(OfxPlugin* p) : _p(p) {}
    LoadedPlugin(const LoadedPlugin&) = delete;
    LoadedPlugin& operator=(const LoadedPlugin&) = delete;
    ~LoadedPlugin() { finish(); }

    // the instance was created
    void created(Effect* inst) { _inst = inst; }

    void finish()
    {
        if (!_p) return;
        if (_inst) _p->mainEntry(kOfxActionDestroyInstance, EH(*_inst), nullptr, nullptr);
        _p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
        _p = nullptr;
    }

private:
    OfxPlugin* _p;
    Effect* _inst = nullptr;
};

// The file that WriteFFmpeg writes the movie outFile to during a render: its temporary file next to outFile (the stem
// of outFile, ".writing-" and letters, the extension of outFile), which is renamed to outFile at endSequenceRender, or
// outFile if there is none.
std::string movieBeingWritten(const std::string& outFile)
{
    namespace fs = std::filesystem;
    const fs::path out = fs::absolute(fs::path(outFile));
    const std::string prefix = out.stem().string() + ".writing-";
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(out.parent_path(), ec)) {
        const std::string name = e.path().filename().string();
        if ((name.compare(0, prefix.size(), prefix) == 0) && (e.path().extension() == out.extension())) return e.path().string();
    }
    return outFile;
}

// Removes the temporary files of outFile that an earlier run left (e.g. when it crashed or was killed during a render),
// so that the checks of movieBeingWritten() see only the files of this render.
void removeStaleTemporaryFiles(const std::string& outFile)
{
    for (std::string file = movieBeingWritten(outFile); file != outFile; file = movieBeingWritten(outFile)) {
        std::error_code ec;
        if (!std::filesystem::remove(file, ec)) {
            std::printf("  FAIL: cannot remove the stale temporary file %s\n", file.c_str());
            return;
        }
    }
}

// The base WriteFFmpeg round trip that most tests build on: write nFrames of a gray ramp (frame t has the level
// t / (nFrames + 1); view 1 is its negative) through the OFX actions of a sequence render (beginSequenceRender,
// render for each frame and view, endSequenceRender), with the params and the failures that wp asks for; the file
// must not be empty. testReadFFmpeg() reads it back through ReadFFmpeg.
int testWriteFFmpeg(const std::string& outFile, int W, int H, int nFrames, const WriterParams& wp = WriterParams())
{
    OfxPlugin* p = findPlugin("fr.inria.openfx.WriteFFmpeg");
    if (!p) { std::printf("  FAIL: WriteFFmpeg not found\n"); return 1; }
    if (!wp.keepOutFile) std::remove(outFile.c_str());
    removeStaleTemporaryFiles(outFile);

    Effect ctx;
    Effect inst; // (before loaded, which destroys it)
    if (loadAndDescribe(p, ctx, ctx, kOfxImageEffectContextWriter) != 0) { std::printf("  FAIL: load/describe\n"); return 1; }
    LoadedPlugin loaded(p);
    if (applyParams(ctx, outFile, wp)) return 1;

    inst.delegate = &ctx;
    setInstanceProps(inst, W, H, nFrames, kOfxImageEffectContextWriter);
    if (!ok(p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr))) { std::printf("  FAIL: CreateInstance\n"); return 1; }
    loaded.created(&inst);
    for (const auto& cp : wp.choicesAfterCreate) {
        const int i = choiceIndex(ctx, cp.first.c_str(), cp.second.c_str());
        if (i < 0) { std::printf("  FAIL: no option \"%s\" in param %s\n", cp.second.c_str(), cp.first.c_str()); return 1; }
        setOverrideInt(&ctx, cp.first.c_str(), i);
    }
    for (const auto& sp : wp.stringsAfterCreate) {
        setOverrideString(&ctx, sp.first.c_str(), sp.second);
    }

    Clip* src = ctx.clips.count(kOfxImageEffectSimpleSourceClipName) ? ctx.clips[kOfxImageEffectSimpleSourceClipName] : nullptr;
    if (!src) { std::printf("  FAIL: no Source clip\n"); return 1; }
    src->connected = true;
    setupClipImage(src, W, H, kOfxImageComponentRGBA, kOfxBitDepthFloat, true);
    if (wp.inputPar != 1.) {
        pSetDouble(PH(&src->props), kOfxImagePropPixelAspectRatio, 0, wp.inputPar);
        pSetDouble(PH(&src->image), kOfxImagePropPixelAspectRatio, 0, wp.inputPar);
    }
    if (ctx.clips.count(kOfxImageEffectOutputClipName)) {
        Clip* o = ctx.clips[kOfxImageEffectOutputClipName];
        o->connected = false;
        setupClipImage(o, W, H, kOfxImageComponentRGBA, kOfxBitDepthFloat, true);
        pSetInt(PH(&o->props), kOfxImageClipPropConnected, 0, 0);
    }

    { PropSet outArgs; OfxStatus cp = p->mainEntry(kOfxImageEffectActionGetClipPreferences, EH(inst), nullptr, PH(&outArgs)); std::printf("  getClipPreferences = %d\n", cp); }
    const std::map<std::string, int> setBefore = paramSetCounts(ctx); // (#398)

    {
        PropSet a; OfxPropertySetHandle ap = PH(&a);
        double fr[2] = { 1., (wp.beginLastFrame > nFrames) ? wp.beginLastFrame : (double)nFrames }; pSetDoubleN(ap, kOfxImageEffectPropFrameRange, 2, fr);
        pSetDouble(ap, kOfxImageEffectPropFrameStep, 0, 1.);
        pSetInt(ap, kOfxPropIsInteractive, 0, 0);
        double rs[2] = { 1., 1. }; pSetDoubleN(ap, kOfxImageEffectPropRenderScale, 2, rs);
        pSetInt(ap, kOfxImageEffectPropSequentialRenderStatus, 0, 1);
        pSetInt(ap, kOfxImageEffectPropInteractiveRenderStatus, 0, 0);
        if (wp.sequenceView >= 0) {
            pSetInt(ap, kFnOfxImageEffectPropView, 0, wp.sequenceView);
        }
        const bool began = ok(p->mainEntry(kOfxImageEffectActionBeginSequenceRender, EH(inst), PH(&a), nullptr));
        if (wp.expectNoParamSetInRender && paramsSetSince(ctx, setBefore, "beginSequenceRender")) {
            return 1;
        }
        if (wp.expectBeginFailure) {
            loaded.finish();
            if (began) { std::printf("  FAIL: beginSequenceRender succeeded, a failure was expected\n"); return 1; }
            if (wp.expectNoFile) {
                std::FILE* f = std::fopen(outFile.c_str(), "rb");
                if (f) { std::fclose(f); std::printf("  FAIL: the output file was created\n"); return 1; }
            }
            if (movieBeingWritten(outFile) != outFile) { std::printf("  FAIL: a temporary file was left\n"); return 1; }
            std::printf("  PASS (beginSequenceRender failed as expected)\n");
            return 0;
        }
        if (!began) { std::printf("  FAIL: beginSequenceRender\n"); return 1; }
        std::lock_guard<std::mutex> lock(gMessagesMutex);
        gWarningAfterBegin = gPersistentWarning;
    }
    if (wp.interactiveBeginView >= 0) {
        // a host may call beginSequenceRender for an interactive render, even of a single frame
        // (kOfxImageEffectActionBeginSequenceRender in ofxImageEffect.h), during the sequence render
        PropSet a; OfxPropertySetHandle ap = PH(&a);
        double fr[2] = { 1., 1. }; pSetDoubleN(ap, kOfxImageEffectPropFrameRange, 2, fr);
        pSetDouble(ap, kOfxImageEffectPropFrameStep, 0, 1.);
        pSetInt(ap, kOfxPropIsInteractive, 0, 1);
        double rs[2] = { 1., 1. }; pSetDoubleN(ap, kOfxImageEffectPropRenderScale, 2, rs);
        pSetInt(ap, kOfxImageEffectPropSequentialRenderStatus, 0, 0);
        pSetInt(ap, kOfxImageEffectPropInteractiveRenderStatus, 0, 1);
        pSetInt(ap, kFnOfxImageEffectPropView, 0, wp.interactiveBeginView);
        if (ok(p->mainEntry(kOfxImageEffectActionBeginSequenceRender, EH(inst), PH(&a), nullptr))) {
            std::printf("  FAIL: the interactive beginSequenceRender succeeded during a sequence render\n");
            return 1;
        }
        std::printf("  the interactive beginSequenceRender for view %d failed, as expected\n", wp.interactiveBeginView);
    }

    float* fp = reinterpret_cast<float*>(src->buffer.data());
    size_t npix = (size_t)W * H;
    int rw = W, rh = H; // the render window
    int rfail = 0;
    gAbort = wp.abortRenders ? 1 : 0;
    for (int t = 1; t <= nFrames; ++t) {
        if ((t == 2) && wp.beforeSecondFrame) {
            wp.beforeSecondFrame();
        }
        if ((t == 2) && !wp.renderFile.empty()) {
            setOverrideString(&ctx, kOfxImageEffectFileParamName, wp.renderFile);
        }
        if ((t == 2) && wp.outputFetchFails && ctx.clips.count(kOfxImageEffectOutputClipName)) {
            Clip* o = ctx.clips[kOfxImageEffectOutputClipName];
            o->connected = true;
            pSetInt(PH(&o->props), kOfxImageClipPropConnected, 0, 1);
            o->noImage = true;
        }
        if ((t == 2) && (wp.renderW > 0)) {
            rw = wp.renderW;
            rh = wp.renderH;
            setupClipImage(src, rw, rh, kOfxImageComponentRGBA, kOfxBitDepthFloat, true);
            fp = reinterpret_cast<float*>(src->buffer.data());
            npix = (size_t)rw * rh;
        }
        for (int view : wp.views) {
            float v = (float)t / (float)(nFrames + 1); // gray ramp, monotonic in t
            if (!wp.frameValues.empty()) v = wp.frameValues[(size_t)(t - 1) % wp.frameValues.size()];
            if (view != 0) v = 1.f - v;
            using Pattern = WriterParams::Pattern;
            if (wp.pattern == Pattern::eBinaryNoise) {
                for (int r = 0; r < rh; ++r) {
                    for (int x = 0; x < rw; ++x) binaryNoise(x, r, t, &fp[((size_t)r * rw + x) * 4]);
                }
            } else if ((wp.pattern == Pattern::eNoisyColor) || (wp.pattern == Pattern::eNoisyColorAlpha)) {
                for (int r = 0; r < rh; ++r) {
                    for (int x = 0; x < rw; ++x) noisyColor(x, r, t, rw, rh, wp.pattern == Pattern::eNoisyColorAlpha, &fp[((size_t)r * rw + x) * 4]);
                }
            } else if ((wp.pattern == Pattern::eRedBlueLines) || (wp.pattern == Pattern::eRedBlueColumns)) {
                for (int r = 0; r < rh; ++r) {
                    for (int x = 0; x < rw; ++x) redBlue(x, r, wp.pattern == Pattern::eRedBlueColumns, &fp[((size_t)r * rw + x) * 4]);
                }
            } else if (wp.pattern != Pattern::eGray) {
                for (int r = 0; r < rh; ++r) {
                    for (int x = 0; x < rw; ++x) colorPattern(x, r, t, rw, rh, wp.pattern == Pattern::eColorAlpha, &fp[((size_t)r * rw + x) * 4], wp.patternQuant);
                }
            } else {
                const bool colored = (wp.color.size() == 3) && (view == 0);
                for (size_t i = 0; i < npix; ++i) {
                    fp[i * 4 + 0] = colored ? wp.color[0] : v;
                    fp[i * 4 + 1] = colored ? wp.color[1] : v;
                    fp[i * 4 + 2] = colored ? wp.color[2] : v;
                    fp[i * 4 + 3] = 1.f;
                }
            }
            PropSet a = makeRenderInArgs((double)t, rw, rh);
            pSetInt(PH(&a), kFnOfxImageEffectPropView, 0, view);
            OfxStatus st = p->mainEntry(kOfxImageEffectActionRender, EH(inst), PH(&a), nullptr);
            if (!ok(st)) {
                std::printf(wp.allowEncodeFailure ? "  render frame %d view %d = %d (a failure is allowed)\n" : "  FAIL: render frame %d view %d = %d\n", t, view, st);
                ++rfail;
            }
        }
    }
    gAbort = 0;

    {
        PropSet a; OfxPropertySetHandle ap = PH(&a);
        double fr[2] = { 1., (wp.beginLastFrame > nFrames) ? wp.beginLastFrame : (double)nFrames }; pSetDoubleN(ap, kOfxImageEffectPropFrameRange, 2, fr);
        pSetDouble(ap, kOfxImageEffectPropFrameStep, 0, 1.);
        pSetInt(ap, kOfxPropIsInteractive, 0, 0);
        double rs[2] = { 1., 1. }; pSetDoubleN(ap, kOfxImageEffectPropRenderScale, 2, rs);
        pSetInt(ap, kOfxImageEffectPropSequentialRenderStatus, 0, 1);
        pSetInt(ap, kOfxImageEffectPropInteractiveRenderStatus, 0, 0);
        OfxStatus st = p->mainEntry(kOfxImageEffectActionEndSequenceRender, EH(inst), PH(&a), nullptr);
        if (!wp.endErrorText.empty()) {
            const std::string error = persistentError();
            loaded.finish();
            if (ok(st) || rfail || (error.find(wp.endErrorText) == std::string::npos)) {
                std::printf("  FAIL: endSequenceRender = %d, render failures=%d, error \"%s\" (expected a failure, \"%s\")\n", st, rfail, error.c_str(), wp.endErrorText.c_str());
                return 1;
            }
            std::printf("  PASS (endSequenceRender failed as expected: %s)\n", error.c_str());
            return 0;
        }
        if (!ok(st) && !(wp.allowEncodeFailure && rfail)) { std::printf("  FAIL: endSequenceRender = %d\n", st); return 1; }
        if (wp.expectNoParamSetInRender && paramsSetSince(ctx, setBefore, "the render actions")) {
            return 1;
        }
        std::lock_guard<std::mutex> lock(gMessagesMutex);
        gWarningAfterRender = gPersistentWarning;
    }

    loaded.finish();
    const std::string error = persistentError();

    std::FILE* f = std::fopen(outFile.c_str(), "rb");
    long sz = 0;
    if (f) { std::fseek(f, 0, SEEK_END); sz = std::ftell(f); std::fclose(f); }
    std::printf("  encoded %s (%ld bytes), render failures=%d\n", outFile.c_str(), sz, rfail);
    if (movieBeingWritten(outFile) != outFile) { std::printf("  FAIL: a temporary file was left after endSequenceRender\n"); return 1; }
    if (wp.expectRenderFailure) {
        const int expected = (nFrames - 1) * (int)wp.views.size();
        if ((rfail != expected) || (error.find(wp.renderErrorText) == std::string::npos)) {
            std::printf("  FAIL: expected %d render failures, \"%s\" (error: \"%s\")\n", expected, wp.renderErrorText.c_str(), error.c_str());
            return 1;
        }
        std::printf("  PASS (render failed as expected: %s)\n", error.c_str());
        return 0;
    }
    if (wp.allowEncodeFailure && rfail) {
        if (error.find("Cannot encode frame") == std::string::npos) {
            std::printf("  FAIL: %d frames failed to render, without the error \"Cannot encode frame\" (error: \"%s\")\n", rfail, error.c_str());
            return 1;
        }
        std::printf("  PASS (the encoder failed cleanly: %s)\n", error.c_str());
        return 0;
    }
    if (wp.expectNoMovie) {
        if (sz > 0) { std::printf("  FAIL: an incomplete movie was kept\n"); return 1; }
        std::printf("  PASS (no movie, as expected)\n");
        return 0;
    }
    if (rfail || sz <= 0) { std::printf("  FAIL (encode)\n"); return 1; }
    std::printf("  PASS (encode)\n");
    return 0;
}

// Decode the video stream of a file with libavformat/libavcodec: number of frames, and number of I frames.
int probeVideoFrames(const std::string& file, int* nFrames, int* nIFrames)
{
    *nFrames = *nIFrames = 0;
    AVFormatContext* fmt = nullptr;
    if (avformat_open_input(&fmt, file.c_str(), nullptr, nullptr) < 0) { std::printf("  FAIL: cannot open %s\n", file.c_str()); return 1; }
    int ret = 1;
    AVCodecContext* dec = nullptr;
    AVPacket* pkt = av_packet_alloc();
    AVFrame* frame = av_frame_alloc();
    const AVCodec* codec = nullptr;
    int si = -1;
    if (avformat_find_stream_info(fmt, nullptr) >= 0) {
        si = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, &codec, 0);
    }
    if (si >= 0 && codec && (dec = avcodec_alloc_context3(codec)) &&
        avcodec_parameters_to_context(dec, fmt->streams[si]->codecpar) >= 0 &&
        avcodec_open2(dec, codec, nullptr) >= 0) {
        auto drain = [&]() {
            while (avcodec_receive_frame(dec, frame) >= 0) {
                ++*nFrames;
                if (frame->pict_type == AV_PICTURE_TYPE_I) ++*nIFrames;
                av_frame_unref(frame);
            }
        };
        while (av_read_frame(fmt, pkt) >= 0) {
            if (pkt->stream_index == si && avcodec_send_packet(dec, pkt) >= 0) drain();
            av_packet_unref(pkt);
        }
        avcodec_send_packet(dec, nullptr);
        drain();
        ret = 0;
    } else {
        std::printf("  FAIL: cannot decode the video stream of %s\n", file.c_str());
    }
    av_frame_free(&frame);
    av_packet_free(&pkt);
    avcodec_free_context(&dec);
    avformat_close_input(&fmt);
    return ret;
}

// Decode the video stream of a file: its size, the bit depth of the decoded pixel format, and the first component
// (Y', or G for RGB formats) of each decoded frame at the given points (top-down pixel coordinates of the frame).
int probePixels(const std::string& file, const std::vector<std::pair<int, int>>& points, int* width, int* height,
                int* depth, std::vector<std::vector<int>>* values)
{
    *width = *height = *depth = 0;
    values->clear();
    AVFormatContext* fmt = nullptr;
    if (avformat_open_input(&fmt, file.c_str(), nullptr, nullptr) < 0) { std::printf("  FAIL: cannot open %s\n", file.c_str()); return 1; }
    int ret = 1;
    AVCodecContext* dec = nullptr;
    AVPacket* pkt = av_packet_alloc();
    AVFrame* frame = av_frame_alloc();
    const AVCodec* codec = nullptr;
    int si = -1;
    if (avformat_find_stream_info(fmt, nullptr) >= 0) {
        si = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, &codec, 0);
    }
    if (si >= 0 && codec && (dec = avcodec_alloc_context3(codec)) &&
        avcodec_parameters_to_context(dec, fmt->streams[si]->codecpar) >= 0 &&
        avcodec_open2(dec, codec, nullptr) >= 0) {
        auto drain = [&]() {
            while (avcodec_receive_frame(dec, frame) >= 0) {
                const AVPixFmtDescriptor* d = av_pix_fmt_desc_get((AVPixelFormat)frame->format);
                *width = frame->width;
                *height = frame->height;
                *depth = d ? d->comp[0].depth : 0;
                std::vector<int> v;
                for (const auto& pt : points) {
                    const uint8_t* row = frame->data[0] + (ptrdiff_t)pt.second * frame->linesize[0];
                    v.push_back(d && d->comp[0].depth > 8 ? (int)reinterpret_cast<const uint16_t*>(row)[pt.first] : (int)row[pt.first]);
                }
                values->push_back(v);
                av_frame_unref(frame);
            }
        };
        while (av_read_frame(fmt, pkt) >= 0) {
            if (pkt->stream_index == si && avcodec_send_packet(dec, pkt) >= 0) drain();
            av_packet_unref(pkt);
        }
        avcodec_send_packet(dec, nullptr);
        drain();
        ret = 0;
    } else {
        std::printf("  FAIL: cannot decode the video stream of %s\n", file.c_str());
    }
    av_frame_free(&frame);
    av_packet_free(&pkt);
    avcodec_free_context(&dec);
    avformat_close_input(&fmt);
    return ret;
}

// The output RoD changes during the render (Natron sets the project format from the first Reader once the render
// has started): from the second frame on, the image is renderW x renderH, the movie W x H (the RoD at
// beginSequenceRender). WriteFFmpeg read the image as if it were W x H, out of its buffer if it is smaller
// (a crash in NatronRenderer). The part of the image in the frame must be written, the rest of the frame black
// (PR #166).
int testWriteFFmpegRoDChanged(const std::string& outFile, int W, int H, int nFrames, int renderW, int renderH,
                              WriterParams wp = WriterParams())
{
    wp.renderW = renderW;
    wp.renderH = renderH;
    if (testWriteFFmpeg(outFile, W, H, nFrames, wp)) return 1;
    // a point in the image (bottom-left, the frame is top-down) and, if the image is smaller, one out of it (top-right)
    const int inX = (std::min)(W, renderW) / 2, inY = H - 1 - (std::min)(H, renderH) / 2;
    const bool smaller = (renderW < W) && (renderH < H);
    const int outX = (W + renderW) / 2, outY = (H - renderH) / 2;
    std::vector<std::pair<int, int>> points = { { inX, inY } };
    if (smaller) points.push_back({ outX, outY });
    int w = 0, h = 0, depth = 0;
    std::vector<std::vector<int>> v;
    if (probePixels(outFile, points, &w, &h, &depth, &v)) return 1;
    std::printf("  %dx%d, %d frames, %d bit, Y' in the image / out of it:", w, h, (int)v.size(), depth);
    for (const auto& f : v) std::printf(" %d/%d", f[0], smaller ? f[1] : -1);
    std::printf("\n");
    if ((w != W) || (h != H) || ((int)v.size() != nFrames) || (depth < 8)) { std::printf("  FAIL: expected %d frames of %dx%d\n", nFrames, W, H); return 1; }
    // ProRes and MPEG-4 are video range: black is 16 in 8 bit; the gray ramp of the source is above it, and increases
    const int black = 16 << (depth - 8), tolerance = 2 << (depth - 8);
    int failures = 0;
    for (int t = 1; t <= nFrames; ++t) {
        const std::vector<int>& f = v[(size_t)t - 1];
        if ((f[0] <= black + tolerance) || ((t > 1) && (f[0] <= v[(size_t)t - 2][0]))) {
            std::printf("  FAIL: frame %d: the image is not the gray ramp\n", t);
            ++failures;
        }
        if (smaller && (t > 1) && std::abs(f[1] - black) > tolerance) {
            std::printf("  FAIL: frame %d: the frame out of the image is not black\n", t);
            ++failures;
        }
        if (smaller && (t == 1) && std::abs(f[1] - f[0]) > tolerance) {
            std::printf("  FAIL: frame 1: the image covers the whole frame\n");
            ++failures;
        }
    }
    std::remove(outFile.c_str());
    if (failures) return 1;
    std::printf("  PASS\n");
    return 0;
}

// Offset and size of the first top-level QuickTime atom of the given type; offset -1 if not found.
long findTopLevelAtom(const std::string& file, const char* type, uint64_t* atomSize = nullptr)
{
    std::FILE* f = std::fopen(file.c_str(), "rb");
    if (!f) return -1;
    long pos = 0, found = -1;
    unsigned char h[16];
    while (std::fseek(f, pos, SEEK_SET) == 0 && std::fread(h, 1, 8, f) == 8) {
        uint64_t size = ((uint64_t)h[0] << 24) | ((uint64_t)h[1] << 16) | ((uint64_t)h[2] << 8) | h[3];
        if (size == 1) { // 64-bit size
            if (std::fread(h + 8, 1, 8, f) != 8) break;
            size = 0; for (int k = 8; k < 16; ++k) size = (size << 8) | h[k];
        }
        if (!std::memcmp(h + 4, type, 4)) { found = pos; if (atomSize) *atomSize = size; break; }
        if (size < 8) break;
        pos += (long)size;
    }
    std::fclose(f);
    return found;
}

// Whether the top-level moov atom contains the given 4-character code (e.g. the mdta handler of the
// metadata keys written with movflags use_metadata_tags). A byte search is enough for these small files.
bool moovContains(const std::string& file, const char* fourcc)
{
    uint64_t size = 0;
    const long moov = findTopLevelAtom(file, "moov", &size);
    if (moov < 0 || size < 8 || size > (1 << 24)) return false;
    std::vector<char> buf((size_t)size);
    std::FILE* f = std::fopen(file.c_str(), "rb");
    if (!f) return false;
    const bool read = std::fseek(f, moov, SEEK_SET) == 0 && std::fread(buf.data(), 1, buf.size(), f) == buf.size();
    std::fclose(f);
    return read && std::search(buf.begin(), buf.end(), fourcc, fourcc + 4) != buf.end();
}

// Issue #78: read the start timecode of a movie back with libavformat, as ffprobe shows it.
// The mov demuxer exposes the timecode (tmcd) track as a data stream with a "timecode" tag, and
// copies that tag to the video stream it refers to.
int checkTimecode(const std::string& file, const char* expected)
{
    AVFormatContext* fc = nullptr;
    if (avformat_open_input(&fc, file.c_str(), nullptr, nullptr) < 0) { std::printf("  FAIL: cannot open %s\n", file.c_str()); return 1; }
    std::string videoTc = "(none)", tmcdTc = "(none)";
    for (unsigned i = 0; i < fc->nb_streams; ++i) {
        const AVStream* st = fc->streams[i];
        const AVDictionaryEntry* e = av_dict_get(st->metadata, "timecode", nullptr, 0);
        if (st->codecpar->codec_type == AVMEDIA_TYPE_VIDEO && e) videoTc = e->value;
        if (st->codecpar->codec_tag == MKTAG('t', 'm', 'c', 'd') && e) tmcdTc = e->value;
    }
    avformat_close_input(&fc);
    std::printf("  %s: tmcd track timecode %s, video stream timecode %s (expected %s)\n", file.c_str(), tmcdTc.c_str(), videoTc.c_str(), expected);
    if (tmcdTc != expected || videoTc != expected) { std::printf("  FAIL (timecode)\n"); return 1; }
    std::printf("  PASS (timecode)\n");
    return 0;
}

// #255: the rate of the timecode (tmcd) track of a movie, as checkFrameRate() reads it, or 0/1 if it has none
AVRational tmcdTrackRate(const std::string& file)
{
    AVRational tmcd = { 0, 1 };
    AVFormatContext* fc = nullptr;
    if (avformat_open_input(&fc, file.c_str(), nullptr, nullptr) < 0) return tmcd;
    avformat_find_stream_info(fc, nullptr);
    for (unsigned i = 0; i < fc->nb_streams; ++i) {
        const AVStream* st = fc->streams[i];
        if (st->codecpar->codec_tag == MKTAG('t', 'm', 'c', 'd')) tmcd = st->avg_frame_rate.num ? st->avg_frame_rate : av_inv_q(st->time_base);
    }
    avformat_close_input(&fc);
    return tmcd;
}

// Issue #110: the frame rate of the video stream and of the timecode (tmcd) track of a movie, as
// ffprobe shows them (r_frame_rate of the video stream, and the timecode track's frame duration in
// its time base, which is the tmcd sample description's timescale and frame duration).
// If tolerance > 0, the video frame rate must only be within this relative tolerance of num/den (a
// codec whose time base is limited, such as MPEG-4 part 2, has the closest representable rate), and the
// tmcd track must be at num/den (FFmpeg >= 9.1, which derives the tmcd timescale from the timecode rate,
// libavformat/movenc.c: mov_create_timecode_track(), as do 8.0.4, 8.1.4 and 9.0.3 above a video timescale of 100000)
// or at the video frame rate (the earlier releases, and 8.0.4, 8.1.4 and 9.0.3 up to 100000, which copy the video
// track's timescale).
int checkFrameRate(const std::string& file, int num, int den, double tolerance = 0.)
{
    AVFormatContext* fc = nullptr;
    if (avformat_open_input(&fc, file.c_str(), nullptr, nullptr) < 0) { std::printf("  FAIL: cannot open %s\n", file.c_str()); return 1; }
    avformat_find_stream_info(fc, nullptr);
    AVRational video = { 0, 1 }, tmcd = { 0, 1 };
    for (unsigned i = 0; i < fc->nb_streams; ++i) {
        const AVStream* st = fc->streams[i];
        if (st->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) video = st->r_frame_rate;
        // the mov demuxer gives the tmcd track one packet per sample (the frame number of the first
        // frame), whose duration is the whole track: use its avg_frame_rate if set, else the time base
        if (st->codecpar->codec_tag == MKTAG('t', 'm', 'c', 'd')) tmcd = st->avg_frame_rate.num ? st->avg_frame_rate : av_inv_q(st->time_base);
    }
    avformat_close_input(&fc);
    std::printf("  %s: video stream at %d/%d fps, tmcd track at %d/%d (expected %d/%d)\n", file.c_str(), video.num, video.den, tmcd.num, tmcd.den, num, den);
    const AVRational expected = { num, den };
    const bool close = tolerance > 0. && video.den > 0 && std::fabs(av_q2d(video) / av_q2d(expected) - 1.) <= tolerance && (av_cmp_q(tmcd, expected) == 0 || av_cmp_q(tmcd, video) == 0);
    if (!close && (av_cmp_q(video, expected) != 0 || av_cmp_q(tmcd, expected) != 0)) { std::printf("  FAIL (frame rate)\n"); return 1; }
    std::printf("  PASS (frame rate)\n");
    return 0;
}

// Issue #78: write a movie with the given Start Timecode, at the given frame rate (0: the default).
// If expected is null, the timecode is invalid: beginSequenceRender must fail and write nothing.
// Otherwise, the timecode read back from the file must be expected ("(none)" for no timecode).
// base holds the other params (e.g. the codec and the Format Options).
int testStartTimecode(const std::string& outFile, const char* timecode, double fps, const char* expected,
                      const WriterParams& base = WriterParams())
{
    WriterParams wp = base;
    wp.strings.push_back({ "startTimecode", timecode });
    if (fps > 0.) {
        wp.doubles.push_back({ "fps", fps });
    }
    if (!expected) {
        wp.expectBeginFailure = true;
        wp.expectNoFile = true;
        gMessages.clear();
        if (testWriteFFmpeg(outFile, 64, 48, 3, wp)) return 1;
        if (gMessages.find("Start Timecode") == std::string::npos) { std::printf("  FAIL: expected an error about the Start Timecode, got:\n%s", gMessages.c_str()); return 1; }
        return 0;
    }
    if (testWriteFFmpeg(outFile, 64, 48, 3, wp)) return 1;
    return checkTimecode(outFile, expected);
}

// Issue #78: an invalid Start Timecode is reported as soon as it is edited (changedParam), and
// the error is cleared when it is fixed.
int testStartTimecodeChangedParam(const std::string& outFile)
{
    OfxPlugin* p = findPlugin("fr.inria.openfx.WriteFFmpeg");
    if (!p) { std::printf("  FAIL: WriteFFmpeg not found\n"); return 1; }
    Effect ctx;
    if (loadAndDescribe(p, ctx, ctx, kOfxImageEffectContextWriter) != 0) { std::printf("  FAIL: load/describe\n"); return 1; }
    if (!ctx.params.count("startTimecode")) { std::printf("  FAIL: WriteFFmpeg has no \"startTimecode\" param\n"); return 1; }
    setOverrideString(&ctx, kOfxImageEffectFileParamName, outFile);
    Effect inst;
    inst.delegate = &ctx;
    setInstanceProps(inst, 64, 48, 3, kOfxImageEffectContextWriter);
    if (!ok(p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr))) { std::printf("  FAIL: CreateInstance\n"); return 1; }
    int fail = 0;
    const struct { const char* tc; bool valid; } cases[] = { { "01:02:03:99", false }, { "01:02:03:04", true }, { "+1:02:03:04", false }, { "", true } };
    for (const auto& c : cases) {
        setOverrideString(&ctx, "startTimecode", c.tc);
        instanceChanged(p, inst, "startTimecode");
        const bool reported = gPersistentError.find("Start Timecode") != std::string::npos;
        std::printf("  \"%s\": %s\n", c.tc, reported ? "error reported" : "no error");
        if (reported == c.valid) { std::printf("  FAIL (expected %s)\n", c.valid ? "no error" : "an error"); ++fail; }
    }
    p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
    p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
    if (fail) return 1;
    std::printf("  PASS\n");
    return 0;
}

// A frame rate of 0 (the range of the FPS param starts at 0): the minimum bitrate tolerance, bitrate / min(fps, 4),
// was bitrate / 0 = inf, or 0 / 0 = NaN for a bitrate of 0, set as the range of the Bitrate Tolerance param (and
// converted to int when encoding). It is now bitrate / 4 (PR #175).
int testBitrateToleranceFps0()
{
    OfxPlugin* p = findPlugin("fr.inria.openfx.WriteFFmpeg");
    if (!p) { std::printf("  FAIL: WriteFFmpeg not found\n"); return 1; }
    Effect ctx;
    if (loadAndDescribe(p, ctx, ctx, kOfxImageEffectContextWriter) != 0) { std::printf("  FAIL: load/describe\n"); return 1; }
    if (!ctx.params.count("fps") || !ctx.params.count("bitrateMbps") || !ctx.params.count("bitrateToleranceMbps")) {
        std::printf("  FAIL: no fps, bitrateMbps or bitrateToleranceMbps param\n");
        return 1;
    }
    setOverrideString(&ctx, kOfxImageEffectFileParamName, "/tmp/ofx_render_test_fps0.mov");
    ctx.params["fps"].hasOv = true;
    ctx.params["fps"].ov.d = { 0. };
    Effect inst;
    inst.delegate = &ctx;
    setInstanceProps(inst, 64, 48, 3, kOfxImageEffectContextWriter);
    if (!ok(p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr))) { std::printf("  FAIL: CreateInstance\n"); return 1; }
    int fail = 0;
    const struct { double bitrate; double expected; } cases[] = { { 0., 0. }, { 10., 2.5 } };
    for (const auto& c : cases) {
        ctx.params["bitrateMbps"].hasOv = true;
        ctx.params["bitrateMbps"].ov.d = { c.bitrate };
        instanceChanged(p, inst, "fps");
        double vmin = -1.;
        pGetDouble(PH(ctx.params["bitrateToleranceMbps"].props), kOfxParamPropMin, 0, &vmin);
        std::printf("  fps 0, bitrate %g: minimum bitrate tolerance %g (expected %g)\n", c.bitrate, vmin, c.expected);
        if (!(vmin == c.expected)) { std::printf("  FAIL\n"); ++fail; }
    }
    p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
    p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
    if (fail) return 1;
    std::printf("  PASS\n");
    return 0;
}

// Issue #110: with the Format "Default", the format is guessed from the filename param before the first
// render, e.g. ipod or m4v for a .m4v file, where no tmcd track is written: no 255 fps limit.
int testStartTimecodeDefaultFormat(const std::string& outFile, bool expectError)
{
    OfxPlugin* p = findPlugin("fr.inria.openfx.WriteFFmpeg");
    if (!p) { std::printf("  FAIL: WriteFFmpeg not found\n"); return 1; }
    Effect ctx;
    if (loadAndDescribe(p, ctx, ctx, kOfxImageEffectContextWriter) != 0) { std::printf("  FAIL: load/describe\n"); return 1; }
    setOverrideString(&ctx, kOfxImageEffectFileParamName, outFile);
    ctx.params["fps"].hasOv = true;
    ctx.params["fps"].ov.d = { 300. };
    Effect inst;
    inst.delegate = &ctx;
    setInstanceProps(inst, 64, 48, 3, kOfxImageEffectContextWriter);
    if (!ok(p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr))) { std::printf("  FAIL: CreateInstance\n"); return 1; }
    setOverrideString(&ctx, "startTimecode", "01:00:00:00");
    instanceChanged(p, inst, "startTimecode");
    const bool reported = gPersistentError.find("Start Timecode") != std::string::npos;
    std::printf("  %s at 300 fps: \"%s\"\n", outFile.c_str(), gPersistentError.c_str());
    p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
    p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
    if (reported != expectError) { std::printf("  FAIL: expected %s\n", expectError ? "a Start Timecode error" : "no Start Timecode error"); return 1; }
    std::printf("  PASS\n");
    return 0;
}

// Issue #110: the persistent message shows all the errors in the settings (an invalid Start Timecode,
// a codec that the container does not support), whatever param is edited, and only these.
int testSettingsErrorsChangedParam(const std::string& outFile)
{
    OfxPlugin* p = findPlugin("fr.inria.openfx.WriteFFmpeg");
    if (!p) { std::printf("  FAIL: WriteFFmpeg not found\n"); return 1; }
    Effect ctx;
    if (loadAndDescribe(p, ctx, ctx, kOfxImageEffectContextWriter) != 0) { std::printf("  FAIL: load/describe\n"); return 1; }
    const int mp4 = choiceIndex(ctx, "format", "[mp4]");
    const int prores = choiceIndex(ctx, "codec", "apch"); // ProRes 422 HQ: QuickTime only
    const int mpeg4 = choiceIndex(ctx, "codec", "mp4v");  // MPEG-4 part 2: QuickTime and MP4
    if (mp4 < 0 || prores < 0 || mpeg4 < 0) { std::printf("  FAIL: no mp4 format (%d), ProRes (%d) or MPEG-4 (%d) codec\n", mp4, prores, mpeg4); return 1; }
    setOverrideString(&ctx, kOfxImageEffectFileParamName, outFile);
    setOverrideInt(&ctx, "codec", prores);
    ctx.params["fps"].hasOv = true;
    ctx.params["fps"].ov.d = { 300. }; // a tmcd track can not have a timecode above 255 fps
    Effect inst;
    inst.delegate = &ctx;
    setInstanceProps(inst, 64, 48, 3, kOfxImageEffectContextWriter);
    if (!ok(p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr))) { std::printf("  FAIL: CreateInstance\n"); return 1; }
    int fail = 0;
    // edit param, then check which errors the persistent message shows
    auto edit = [&](const char* what, const char* param, bool timecodeError, bool containerError) {
        instanceChanged(p, inst, param);
        const bool tc = gPersistentError.find("Start Timecode") != std::string::npos;
        const bool container = gPersistentError.find("is not supported in container") != std::string::npos;
        std::printf("  %s: \"%s\"\n", what, gPersistentError.c_str());
        if (tc != timecodeError || container != containerError || (gPersistentError.empty() != (!timecodeError && !containerError))) {
            std::printf("  FAIL: expected %s%s%s\n", timecodeError ? "the timecode error" : "", (timecodeError && containerError) ? " and " : "", containerError ? "the container error" : (timecodeError ? "" : "no error"));
            ++fail;
        }
    };
    setOverrideString(&ctx, "startTimecode", "01:00:00:00");
    edit("timecode at 300 fps in mov", "startTimecode", true, false);
    setOverrideInt(&ctx, "format", mp4);
    edit("Format mp4, which does not support ProRes", "format", true, true);
    ctx.params["fps"].ov.d = { 25. };
    edit("timecode fixed (FPS 25), the container error stays", "fps", false, true);
    ctx.params["fps"].ov.d = { 300. };
    edit("FPS 300 again: both errors", "fps", true, true);
    setOverrideInt(&ctx, "codec", mpeg4);
    edit("container fixed (Codec MPEG-4), the timecode error stays", "codec", true, false);
    edit("Pixel Coding edited, the timecode error stays", "prefPixelCoding", true, false);
    setOverrideString(&ctx, "codecOptions", "g=1");
    edit("Codec Options edited (a GenericWriter param), the timecode error stays", "codecOptions", true, false);
    setOverrideString(&ctx, "codecOptions", "g");
    edit("Codec Options syntax error: shown with the timecode error", "codecOptions", true, false);
    if (gPersistentError.find("Syntax error in Codec Options \"g\"") == std::string::npos) { std::printf("  FAIL: expected the Codec Options syntax error\n"); ++fail; }
    setOverrideString(&ctx, "codecOptions", "g=1");
    edit("Codec Options fixed", "codecOptions", true, false);
    if (gPersistentError.find("Syntax error") != std::string::npos) { std::printf("  FAIL: unexpected syntax error\n"); ++fail; }
    setOverrideString(&ctx, "formatOptions", "write_tmcd=0");
    edit("Format Options write_tmcd=0: no tmcd track, no error", "formatOptions", false, false);
    setOverrideString(&ctx, "formatOptions", "");
    edit("Format Options cleared: the timecode error is back", "formatOptions", true, false);
    setOverrideString(&ctx, "startTimecode", "");
    edit("timecode cleared: no error", "startTimecode", false, false);
    p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
    p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
    if (fail) return 1;
    std::printf("  PASS\n");
    return 0;
}

// Issue #71: the Codec Options and Format Options params of WriteFFmpeg.
int testWriteFFmpegOptions(const std::string& outFile, int W, int H, int nFrames)
{
    int failures = 0;
    int n = 0, nI = 0;
    // MPEG-4 part 2 uses P frames; Keyframe Interval = 5 gives two I frames in 10 frames.
    WriterParams base;
    base.strings = { { "codecShortName", "mpeg4" } };
    base.ints = { { "gopSize", 5 } };
    base.frameValues = { 0.5f }; // with the ramp, each frame is a scene change, which gives an I frame

    auto expect = [&](bool cond, const char* what) {
        if (!cond) { std::printf("  FAIL: %s\n", what); ++failures; }
    };
    // faststart: moov must precede mdat; mdta: the metadata is written as mdta keys (use_metadata_tags)
    auto checkAtoms = [&](bool faststart, bool mdta) {
        const long moov = findTopLevelAtom(outFile, "moov"), mdat = findTopLevelAtom(outFile, "mdat");
        const bool hasMdta = moovContains(outFile, "mdta");
        std::printf("  moov at %ld, mdat at %ld, mdta in moov: %s\n", moov, mdat, hasMdta ? "yes" : "no");
        expect(moov >= 0 && mdat >= 0, "no moov or mdat atom");
        expect(faststart ? moov < mdat : mdat < moov, faststart ? "moov must precede mdat (faststart)" : "mdat must precede moov (no faststart)");
        expect(hasMdta == mdta, mdta ? "no mdta keys (use_metadata_tags)" : "unexpected mdta keys");
    };
    // encode with the given options; returns false if the encode or decode failed
    auto encode = [&](const char* codecOptions, const char* formatOptions, bool fastStartParam = false) {
        WriterParams wp = base;
        if (fastStartParam) wp.ints.push_back({ "fastStart", 1 });
        if (codecOptions) wp.strings.push_back({ "codecOptions", codecOptions });
        if (formatOptions) wp.strings.push_back({ "formatOptions", formatOptions });
        gMessages.clear();
        if (testWriteFFmpeg(outFile, W, H, nFrames, wp) || probeVideoFrames(outFile, &n, &nI)) return false;
        std::printf("  decoded %d frames, %d I frames\n", n, nI);
        return true;
    };
    // the render must fail in beginSequenceRender, with an error that mentions label
    auto expectFailure = [&](const char* codecOptions, const char* formatOptions, const char* label) {
        WriterParams wp = base;
        if (codecOptions) wp.strings.push_back({ "codecOptions", codecOptions });
        if (formatOptions) wp.strings.push_back({ "formatOptions", formatOptions });
        wp.expectBeginFailure = true;
        gMessages.clear();
        if (testWriteFFmpeg(outFile, W, H, nFrames, wp)) ++failures;
        if (gMessages.find(kOfxMessageError) == std::string::npos || gMessages.find(label) == std::string::npos) {
            std::printf("  FAIL: expected an error about %s, got:\n%s", label, gMessages.c_str());
            ++failures;
        }
    };

    std::printf("  -- reference: mpeg4, Keyframe Interval = 5, no options\n");
    if (!encode(nullptr, nullptr)) return 1;
    expect(n == nFrames && nI < n, "expected P frames");
    checkAtoms(/*faststart=*/false, /*mdta=*/false);

    std::printf("  -- Codec Options \"g=1\" (overrides Keyframe Interval), Format Options \"movflags=+faststart\"\n");
    if (!encode("g=1", "movflags=+faststart")) return 1;
    expect(n == nFrames && nI == n, "expected all I frames");
    checkAtoms(/*faststart=*/true, /*mdta=*/false);
    expect(gMessages.find("not applied") == std::string::npos, "unexpected warning");

    // The plug-in movflags are write_colr+faststart when Fast Start is checked. (write_colr cannot be
    // checked: FFmpeg 8 writes a colr atom in MP4 whenever the color properties are known.)
    std::printf("  -- Fast Start checked, \"movflags=+use_metadata_tags\" is appended to the plug-in movflags\n");
    if (!encode(nullptr, "movflags=+use_metadata_tags", /*fastStartParam=*/true)) return 1;
    checkAtoms(/*faststart=*/true, /*mdta=*/true);

    std::printf("  -- Fast Start checked, \"movflags=use_metadata_tags\" replaces the plug-in movflags\n");
    if (!encode(nullptr, "movflags=use_metadata_tags", /*fastStartParam=*/true)) return 1;
    checkAtoms(/*faststart=*/false, /*mdta=*/true);

    std::printf("  -- several options, spaces as separators, and unknown keys\n");
    if (!encode(" g=1  bogus_codec_key=3 ", "bogus_format_key=4")) return 1;
    expect(n == nFrames && nI == n, "expected all I frames");
    if (gMessages.find(kOfxMessageWarning) == std::string::npos ||
        gMessages.find("not applied by the mpeg4 encoder: bogus_codec_key=3") == std::string::npos ||
        gMessages.find("not applied by the mp4 muxer: bogus_format_key=4") == std::string::npos) {
        std::printf("  FAIL: expected a warning about bogus_codec_key and bogus_format_key, got:\n%s", gMessages.c_str());
        ++failures;
    }

    std::printf("  -- a backslash is literal in single quotes, an '=' may end a value\n");
    if (!encode("bogus_path='C:\\' g=1 bogus_eq=a=", nullptr)) return 1;
    expect(n == nFrames && nI == n, "expected all I frames (g=1 must not be swallowed)");
    if (gMessages.find("bogus_path=C:\\") == std::string::npos || gMessages.find("bogus_eq=a=") == std::string::npos) {
        std::printf("  FAIL: expected a warning about bogus_path=C:\\ and bogus_eq=a=, got:\n%s", gMessages.c_str());
        ++failures;
    }

    // issue #109: as in av_get_token(), whitespace around '=' is ignored, where it is not ambiguous
    std::printf("  -- spaces around '=', a quoted value with '=' after a space\n");
    if (!encode("g = 1 bogus_sp= 'x=y:z'", "bogus_fmt =3")) return 1;
    expect(n == nFrames && nI == n, "expected all I frames (g = 1)");
    if (gMessages.find("not applied by the mpeg4 encoder: bogus_sp=x=y:z\n") == std::string::npos ||
        gMessages.find("not applied by the mp4 muxer: bogus_fmt=3\n") == std::string::npos) {
        std::printf("  FAIL: expected a warning about bogus_sp=x=y:z and bogus_fmt=3, got:\n%s", gMessages.c_str());
        ++failures;
    }

    std::printf("  -- a leftover relative movflags is reported with the user value\n");
    {
        WriterParams wp = base;
        wp.strings.push_back({ "formatOptions", "movflags=+faststart" });
        // the avi muxer has no movflags option: the warning must not show "write_colr+faststart"
        const std::string aviFile = outFile + ".avi";
        gMessages.clear();
        if (testWriteFFmpeg(aviFile, W, H, nFrames, wp)) return 1;
        std::remove(aviFile.c_str());
        if (gMessages.find("not applied by the avi muxer: movflags=+faststart\n") == std::string::npos) {
            std::printf("  FAIL: expected a warning about movflags=+faststart, got:\n%s", gMessages.c_str());
            ++failures;
        }
    }

    std::printf("  -- syntax errors\n");
    expectFailure("g", nullptr, "Syntax error in Codec Options");
    // an empty value must not swallow the next pair (tune="preset=slow")
    expectFailure("bogus_empty= g=1", nullptr, "missing value after \"bogus_empty=\"");
    expectFailure("g=1 bogus_empty=", nullptr, "missing value after \"bogus_empty=\"");
    expectFailure(nullptr, "x264-params=\"keyint=1:bframes=0\"", "double quotes");
    // issue #109: a key without '=' must not be glued to the next pair ("tune:preset" = "slow")
    expectFailure("tune preset=slow", nullptr, "missing '=' after the key \"tune\" at character 1, found \"preset=slow\" at character 6");
    expectFailure(nullptr, "movflags +faststart", "Syntax error in Format Options");
    // no unquoted ':' or whitespace in a key (the key would be "g:" or "bogus_a:")
    expectFailure("g:=1", nullptr, "missing '=' after the key \"g\" at character 1, found ':' at character 2");
    expectFailure("bogus_a :=1", nullptr, "missing '=' after the key \"bogus_a\" at character 1, found ':' at character 9");
    // a '=' after a complete pair is not part of its value ({g: "1=2"} or {bogus_a: "1=2"})
    expectFailure("g=1 =2", nullptr, "missing key before '=' at character 5");
    expectFailure("bogus_a=1 =2", nullptr, "missing key before '=' at character 11");
    // an unterminated single quote must not take the rest of the string
    expectFailure("bogus_q='x g=1", nullptr, "unterminated single quote at character 9");
    // issue #127: the ffmpeg command line gets a hint
    expectFailure("-preset slow", nullptr, "write \"preset=slow\", not \"-preset slow\"");
    expectFailure("preset slow", nullptr, "write \"preset=slow\", not \"preset slow\"");
    expectFailure("g=1 -bf", nullptr, "write \"bf=value\", not \"-bf\"");
    // issue #127: positions count characters, not the bytes of UTF-8 (U+00E9 is 2 bytes)
    expectFailure("bogus_\xC3\xA9=1 g", nullptr, "missing '=' after the key \"g\" at character 11,");
    // issue #127: empty quoted values and keys
    expectFailure("g=''", nullptr, "missing value after \"g=\" at character 1");
    expectFailure("bogus_a= '' g=1", nullptr, "missing value after \"bogus_a=\" at character 1");
    expectFailure("''=x", nullptr, "missing key before '=' at character 3");
    expectFailure("'bogus=a'=''", nullptr, "missing value after \"'bogus=a'=\" at character 1");
    // issue #127: a double quote is reported, whatever error it causes later
    expectFailure(nullptr, "x264-params= \"keyint=1:bframes=0\"", "double quote at character 14: double quotes are not supported");
    expectFailure("bogus_a \"b\"=1", nullptr, "double quote at character 9: double quotes are not supported");
    std::printf("  -- invalid values: avcodec_open2 and avformat_init_output fail\n");
    expectFailure("g=abc", nullptr, "Could not open video codec");
    expectFailure(nullptr, "write_tmcd=abc", "Unable to initialize output");

    std::printf(failures ? "  FAIL (codec/format options)\n" : "  PASS (codec/format options)\n");
    return failures;
}

// Regression test for issue #90 with a writer that uses the start index: an Alpha-only source with only
// the A checkbox checked, written by WriteFFmpeg (which can't write alpha, so the channel is padded to RGB).
// render() passed packingMapping[0] = 3 as the start index, and WriteFFmpeg asserts that it is 0.
int testWriteFFmpegAlphaSource(const std::string& outFile, int W, int H, int nFrames)
{
    OfxPlugin* p = findPlugin("fr.inria.openfx.WriteFFmpeg");
    if (!p) { std::printf("  FAIL: WriteFFmpeg not found\n"); return 1; }
    std::remove(outFile.c_str());

    Effect ctx;
    if (loadAndDescribe(p, ctx, ctx, kOfxImageEffectContextWriter) != 0) { std::printf("  FAIL: load/describe\n"); return 1; }

    setOverrideString(&ctx, kOfxImageEffectFileParamName, outFile);

    Effect inst;
    inst.delegate = &ctx;
    setInstanceProps(inst, W, H, nFrames, kOfxImageEffectContextWriter);
    if (!ok(p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr))) { std::printf("  FAIL: CreateInstance\n"); return 1; }
    {
        const char* const boxes[4] = { kNatronOfxParamProcessR, kNatronOfxParamProcessG, kNatronOfxParamProcessB, kNatronOfxParamProcessA };
        for (int k = 0; k < 4; ++k) {
            auto it = ctx.params.find(boxes[k]);
            if (it != ctx.params.end()) {
                pSetInt(PH(it->second.props), kOfxParamPropSecret, 0, 0);
                it->second.hasOv = true;
                it->second.ov.i = { k == 3 ? 1 : 0 };
            }
        }
    }

    Clip* src = ctx.clips.count(kOfxImageEffectSimpleSourceClipName) ? ctx.clips[kOfxImageEffectSimpleSourceClipName] : nullptr;
    if (!src) { std::printf("  FAIL: no Source clip\n"); return 1; }
    src->connected = true;
    setupClipImage(src, W, H, kOfxImageComponentAlpha, kOfxBitDepthFloat, true);
    pSetString(PH(&src->props), kOfxImageEffectPropComponents, 0, kOfxImageComponentAlpha);
    pSetString(PH(&src->props), kOfxImageClipPropUnmappedComponents, 0, kOfxImageComponentAlpha);
    if (ctx.clips.count(kOfxImageEffectOutputClipName)) {
        Clip* o = ctx.clips[kOfxImageEffectOutputClipName];
        o->connected = false;
        setupClipImage(o, W, H, kOfxImageComponentRGBA, kOfxBitDepthFloat, true);
        pSetInt(PH(&o->props), kOfxImageClipPropConnected, 0, 0);
    }

    { PropSet outArgs; OfxStatus cp = p->mainEntry(kOfxImageEffectActionGetClipPreferences, EH(inst), nullptr, PH(&outArgs)); std::printf("  getClipPreferences = %d\n", cp); }

    {
        PropSet a; OfxPropertySetHandle ap = PH(&a);
        double fr[2] = { 1., (double)nFrames }; pSetDoubleN(ap, kOfxImageEffectPropFrameRange, 2, fr);
        pSetDouble(ap, kOfxImageEffectPropFrameStep, 0, 1.);
        pSetInt(ap, kOfxPropIsInteractive, 0, 0);
        double rs[2] = { 1., 1. }; pSetDoubleN(ap, kOfxImageEffectPropRenderScale, 2, rs);
        pSetInt(ap, kOfxImageEffectPropSequentialRenderStatus, 0, 1);
        pSetInt(ap, kOfxImageEffectPropInteractiveRenderStatus, 0, 0);
        pSetInt(ap, kFnOfxImageEffectPropView, 0, 0);
        if (!ok(p->mainEntry(kOfxImageEffectActionBeginSequenceRender, EH(inst), PH(&a), nullptr))) { std::printf("  FAIL: beginSequenceRender\n"); return 1; }
    }

    float* fp = reinterpret_cast<float*>(src->buffer.data());
    const size_t npix = (size_t)W * H;
    int rfail = 0;
    for (int t = 1; t <= nFrames; ++t) {
        const float v = (float)t / (float)(nFrames + 1); // gray ramp, monotonic in t
        for (size_t i = 0; i < npix; ++i) { fp[i] = v; }
        PropSet a = makeRenderInArgs((double)t, W, H);
        OfxStatus st = p->mainEntry(kOfxImageEffectActionRender, EH(inst), PH(&a), nullptr);
        if (!ok(st)) { std::printf("  FAIL: render frame %d = %d\n", t, st); ++rfail; }
    }

    {
        PropSet a; OfxPropertySetHandle ap = PH(&a);
        double fr[2] = { 1., (double)nFrames }; pSetDoubleN(ap, kOfxImageEffectPropFrameRange, 2, fr);
        pSetDouble(ap, kOfxImageEffectPropFrameStep, 0, 1.);
        pSetInt(ap, kOfxPropIsInteractive, 0, 0);
        double rs[2] = { 1., 1. }; pSetDoubleN(ap, kOfxImageEffectPropRenderScale, 2, rs);
        pSetInt(ap, kOfxImageEffectPropSequentialRenderStatus, 0, 1);
        pSetInt(ap, kOfxImageEffectPropInteractiveRenderStatus, 0, 0);
        OfxStatus st = p->mainEntry(kOfxImageEffectActionEndSequenceRender, EH(inst), PH(&a), nullptr);
        if (!ok(st)) { std::printf("  FAIL: endSequenceRender = %d\n", st); return 1; }
    }

    p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
    p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);

    std::FILE* f = std::fopen(outFile.c_str(), "rb");
    long sz = 0;
    if (f) { std::fseek(f, 0, SEEK_END); sz = std::ftell(f); std::fclose(f); }
    std::printf("  encoded %s (%ld bytes), render failures=%d\n", outFile.c_str(), sz, rfail);
    if (rfail || sz <= 0) { std::printf("  FAIL (encode)\n"); return 1; }
    std::printf("  PASS (encode)\n");
    return 0;
}

// The base ReadFFmpeg check: read every frame of a movie that testWriteFFmpeg() wrote, through the OFX actions, and
// compare it with the ramp. negative: the movie must be the negative of the ramp (view 1 of testWriteFFmpeg()),
// 1 - t / (nFrames + 1)
int testReadFFmpeg(const std::string& inFile, int W, int H, int nFrames, bool negative = false)
{
    OfxPlugin* p = findPlugin("fr.inria.openfx.ReadFFmpeg");
    if (!p) { std::printf("  FAIL: ReadFFmpeg not found\n"); return 1; }

    Effect ctx;
    if (loadAndDescribe(p, ctx, ctx, kOfxImageEffectContextReader) != 0) { std::printf("  FAIL: load/describe\n"); return 1; }

    setOverrideString(&ctx, kOfxImageEffectFileParamName, inFile);

    Effect inst;
    inst.delegate = &ctx;
    setInstanceProps(inst, W, H, nFrames, kOfxImageEffectContextReader);
    if (!ok(p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr))) { std::printf("  FAIL: CreateInstance\n"); return 1; }

    // Notify the plugin that the filename changed, so it runs guessParamsFromFilename and
    // initializes its frame-range / starting-time params (otherwise getSequenceTime maps
    // time 1 -> frame 0, which is out of the 1-based decode range).
    instanceChanged(p, inst, kOfxImageEffectFileParamName);

    Clip* out = ctx.clips.count(kOfxImageEffectOutputClipName) ? ctx.clips[kOfxImageEffectOutputClipName] : nullptr;
    if (!out) { std::printf("  FAIL: no Output clip\n"); return 1; }
    out->connected = true;
    const int outComps = 3; // reader's getClipPreferences requests RGB for opaque video
    setupClipImage(out, W, H, kOfxImageComponentRGB, kOfxBitDepthFloat, true);

    { PropSet outArgs; OfxStatus cp = p->mainEntry(kOfxImageEffectActionGetClipPreferences, EH(inst), nullptr, PH(&outArgs)); if (!ok(cp)) { std::printf("  FAIL: getClipPreferences = %d\n", cp); return 1; } }
    float* fp = reinterpret_cast<float*>(out->buffer.data());
    const size_t npix = (size_t)W * H;
    double prev = -1.0;
    int vfail = 0, rfail = 0;
    for (int t = 1; t <= nFrames; ++t) {
        for (size_t i = 0; i < out->buffer.size() / 4; ++i) fp[i] = 0.5f; // sentinel
        {
            PropSet a; pSetDouble(PH(&a), kOfxPropTime, 0, (double)t);
            double rs[2] = { 1., 1. }; pSetDoubleN(PH(&a), kOfxImageEffectPropRenderScale, 2, rs);
            pSetInt(PH(&a), kFnOfxImageEffectPropView, 0, 0);
            PropSet o; OfxStatus rst = p->mainEntry(kOfxImageEffectActionGetRegionOfDefinition, EH(inst), PH(&a), PH(&o));
            double rod[4] = { -1, -1, -1, -1 }; pGetDoubleN(PH(&o), kOfxImageEffectPropRegionOfDefinition, 4, rod);
            if (t == 1 && (!ok(rst) || rod[2] != W || rod[3] != H)) {
                std::printf("  FAIL: getRegionOfDefinition=%d rod=[%.0f %.0f %.0f %.0f] (expected 0 0 %d %d)\n", rst, rod[0], rod[1], rod[2], rod[3], W, H);
                ++rfail;
            }
        }
        PropSet a = makeRenderInArgs((double)t, W, H);
        OfxStatus st = p->mainEntry(kOfxImageEffectActionRender, EH(inst), PH(&a), nullptr);
        if (!ok(st)) { std::printf("  FAIL: read render frame %d = %d\n", t, st); ++rfail; continue; }
        double sum = 0;
        for (size_t i = 0; i < npix; ++i) sum += fp[i * outComps + 0];
        double mean = sum / (double)npix;
        const double ramp = (double)t / (double)(nFrames + 1);
        const double expected = negative ? 1. - ramp : ramp;
        std::printf("  frame %d decoded mean(R)=%.4f (expected ~%.4f)\n", t, mean, expected);
        // The decoded gray level must both ramp up (down if negative) and match the encoded source value
        // (N/(N+1)) within tolerance, so a monotonic-but-wrong transform can't pass.
        const bool monotonic = (prev < 0.) || (negative ? (mean < prev) : (mean > prev));
        if (!monotonic || std::fabs(mean - expected) > 0.02) ++vfail;
        prev = mean;
    }

    // Render windows narrower than the frame (#163), at frame 1, at render scale 1 and 1/2: the pixels of the whole
    // frame in the window, nothing written out of it (the rest of the image keeps a sentinel value, compared on its
    // bits). At scale 1/2, GenericReader decodes into its buffer, of the size of the window, which used to fail ("The
    // host provided an image of wrong size").
    int wfail = 0;
    for (double scale : { 1., 0.5 }) {
        const int OW = (int)(W * scale), OH = (int)(H * scale); // the output image, at the render scale
        setupClipImage(out, OW, OH, kOfxImageComponentRGB, kOfxBitDepthFloat, true);
        double rs[2] = { scale, scale };
        pSetDoubleN(PH(&out->image), kOfxImageEffectPropRenderScale, 2, rs);
        // the clip's RoD is in canonical coordinates (independent of the render scale)
        double clipRod[4] = { 0., 0., (double)W, (double)H };
        pSetDoubleN(PH(&out->props), kOfxImageEffectPropRegionOfDefinition, 4, clipRod);
        float* op = reinterpret_cast<float*>(out->buffer.data());
        const uint32_t sentinelBits = 0xc49a5a5au;
        const size_t nValues = out->buffer.size() / sizeof(float);
        std::vector<float> ref;
        const OfxRectI wins[] = { { 0, 0, OW, OH }, { OW / 2, 0, OW / 2 + 3, OH }, { 0, OH / 2, OW, OH / 2 + 2 }, { OW / 4, OH / 4, OW / 2, OH / 2 }, { OW - 1, OH - 1, OW, OH } };
        for (const OfxRectI& w : wins) {
            for (size_t i = 0; i < nValues; ++i) std::memcpy(op + i, &sentinelBits, sizeof(sentinelBits));
            PropSet a = makeRenderInArgs(1., OW, OH);
            int win[4] = { w.x1, w.y1, w.x2, w.y2 };
            pSetIntN(PH(&a), kOfxImageEffectPropRenderWindow, 4, win);
            pSetDoubleN(PH(&a), kOfxImageEffectPropRenderScale, 2, rs);
            msgClear(nullptr);
            OfxStatus st = p->mainEntry(kOfxImageEffectActionRender, EH(inst), PH(&a), nullptr);
            if (!ok(st)) { std::printf("  FAIL: scale %g, render window %d,%d,%d,%d = %d %s\n", scale, w.x1, w.y1, w.x2, w.y2, st, gPersistentError.c_str()); ++wfail; continue; }
            if (ref.empty()) { ref.assign(op, op + nValues); continue; }
            int bad = 0;
            for (int y = 0; y < OH; ++y) {
                for (int x = 0; x < OW; ++x) {
                    const bool in = x >= w.x1 && x < w.x2 && y >= w.y1 && y < w.y2;
                    for (int c = 0; c < outComps; ++c) {
                        const size_t i = ((size_t)y * OW + x) * outComps + c;
                        bad += in ? (std::memcmp(op + i, &ref[i], sizeof(float)) != 0) : (std::memcmp(op + i, &sentinelBits, sizeof(float)) != 0);
                    }
                }
            }
            if (bad) { std::printf("  FAIL: scale %g, render window %d,%d,%d,%d: %d wrong values\n", scale, w.x1, w.y1, w.x2, w.y2, bad); ++wfail; }
        }
    }
    if (!wfail) std::printf("  PASS: render windows narrower than the frame, at scale 1 and 1/2\n");

    p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
    p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);

    if (rfail || vfail || wfail) { std::printf("  FAIL (decode: renderFails=%d monotonicViolations=%d windowFails=%d)\n", rfail, vfail, wfail); return 1; }
    std::printf("  PASS (decode round-trip)\n");
    return 0;
}

// Regression test for https://github.com/NatronGitHub/openfx-io/issues/134:
// ReadFFmpeg read GenericReader's "onMissingFrame" choice with an old numbering, so with the
// default (Error) a frame that is not in the movie returned kOfxStatOK and left the image
// unwritten, and Black did the same. The frame range is extended to [0, nFrames+3], and
// frames 0 (before the first frame of the movie) and nFrames+3 (after the last one) are
// rendered with each option:
// - Hold previous, Load next, Load nearest: the nearest frame of the movie (FFmpegFile can
//   only clamp to the first or last frame) is rendered,
// - Error: the render fails with a persistent error message,
// - Black: the render succeeds and the image is transparent black (0,0,0,0), as for a missing
//   file in an image sequence (with RGBA output, the alpha of the opaque movie is not set to 1).
// With truncated (the movie file is truncated, so that its last frame can not be decoded),
// frame 1 and frame nFrames, which are inside of the movie, are rendered instead: frame 1 must
// be decoded, and frame nFrames must fail with a persistent error message whatever the option
// (a frame that is in the movie but fails to decode is not a missing frame).
// The output image is filled with NaN before each render, and no NaN may remain on success.
// With halfScale, the frames are rendered at render scale 0.5: GenericReader::render() decodes into a
// temporary full-resolution buffer and downscales it (the Black option must also give transparent black there).
int testReadFFmpegMissingFrame(const std::string& inFile, int W, int H, int nFrames, bool rgba, bool truncated = false, bool halfScale = false)
{
    OfxPlugin* p = findPlugin("fr.inria.openfx.ReadFFmpeg");
    if (!p) { std::printf("  FAIL: ReadFFmpeg not found\n"); return 1; }

    Effect ctx;
    if (loadAndDescribe(p, ctx, ctx, kOfxImageEffectContextReader) != 0) { std::printf("  FAIL: load/describe\n"); return 1; }
    const int optPrevious = choiceIndex(ctx, "onMissingFrame", "previous");
    const int optNext = choiceIndex(ctx, "onMissingFrame", "next");
    const int optNearest = choiceIndex(ctx, "onMissingFrame", "nearest");
    const int optError = choiceIndex(ctx, "onMissingFrame", "Error");
    const int optBlack = choiceIndex(ctx, "onMissingFrame", "Black");
    const int optRGBA = choiceIndex(ctx, "outputComponents", "RGBA");
    if (optPrevious < 0 || optNext < 0 || optNearest < 0 || optError < 0 || optBlack < 0 || optRGBA < 0) {
        std::printf("  FAIL: onMissingFrame or outputComponents options not found (%d %d %d %d %d %d)\n", optPrevious, optNext, optNearest, optError, optBlack, optRGBA);
        return 1;
    }

    setOverrideString(&ctx, kOfxImageEffectFileParamName, inFile);

    Effect inst;
    inst.delegate = &ctx;
    setInstanceProps(inst, W, H, nFrames, kOfxImageEffectContextReader);
    if (!ok(p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr))) { std::printf("  FAIL: CreateInstance\n"); return 1; }
    instanceChanged(p, inst, kOfxImageEffectFileParamName);
    // read frames outside of the movie (the first frame of a movie is 1), at the same time
    setOverrideInt(&ctx, "firstFrame", 0);
    setOverrideInt(&ctx, "lastFrame", nFrames + 3);
    setOverrideInt(&ctx, "timeOffset", 0);
    if (rgba) {
        setOverrideInt(&ctx, "outputComponents", optRGBA);
    }

    Clip* out = ctx.clips.count(kOfxImageEffectOutputClipName) ? ctx.clips[kOfxImageEffectOutputClipName] : nullptr;
    if (!out) { std::printf("  FAIL: no Output clip\n"); return 1; }
    out->connected = true;
    const int outComps = rgba ? 4 : 3;
    const int OW = halfScale ? W / 2 : W, OH = halfScale ? H / 2 : H; // the output image, at the render scale
    const double scale = halfScale ? 0.5 : 1.;
    setupClipImage(out, OW, OH, rgba ? kOfxImageComponentRGBA : kOfxImageComponentRGB, kOfxBitDepthFloat, true);
    // the clip's RoD is in canonical coordinates (independent of the render scale)
    double clipRod[4] = { 0., 0., (double)W, (double)H };
    pSetDoubleN(PH(&out->props), kOfxImageEffectPropRegionOfDefinition, 4, clipRod);
    { PropSet outArgs; OfxStatus cp = p->mainEntry(kOfxImageEffectActionGetClipPreferences, EH(inst), nullptr, PH(&outArgs)); if (!ok(cp)) { std::printf("  FAIL: getClipPreferences = %d\n", cp); return 1; } }
    float* fp = reinterpret_cast<float*>(out->buffer.data());
    const size_t npix = (size_t)OW * OH;
    const size_t nval = npix * outComps;

    const struct { const char* name; int option; } options[] = {
        { "Hold previous", optPrevious }, { "Load next", optNext }, { "Load nearest", optNearest },
        { "Error", optError }, { "Black", optBlack },
    };
    const std::vector<int> frames = truncated ? std::vector<int>{ 1, nFrames } : std::vector<int>{ 0, nFrames + 3 };
    int fails = 0;
    for (const auto& o : options) {
        setOverrideInt(&ctx, "onMissingFrame", o.option);
        for (int t : frames) {
            fillUnwritten(fp, nval);
            msgClear(nullptr);
            PropSet a = makeRenderInArgs((double)t, OW, OH);
            double rs[2] = { scale, scale };
            pSetDoubleN(PH(&a), kOfxImageEffectPropRenderScale, 2, rs);
            pSetDoubleN(PH(&out->image), kOfxImageEffectPropRenderScale, 2, rs);
            OfxStatus st = p->mainEntry(kOfxImageEffectActionRender, EH(inst), PH(&a), nullptr);
            size_t nNaN = 0;
            double sum = 0, alphaMin = 1e30, alphaMax = -1e30;
            for (size_t i = 0; i < npix; ++i) {
                for (int c = 0; c < outComps; ++c) {
                    const float v = fp[i * outComps + c];
                    if (isUnwritten(&fp[i * outComps + c])) {
                        ++nNaN;
                    } else if (c < 3) {
                        sum += v;
                    } else {
                        alphaMin = (std::min)(alphaMin, (double)v);
                        alphaMax = (std::max)(alphaMax, (double)v);
                    }
                }
            }
            const double mean = (nNaN == nval) ? 0. : sum / (double)(npix * 3);
            std::printf("  %s, frame %d: status=%d NaN=%zu mean(RGB)=%.4f", o.name, t, st, nNaN, mean);
            if (rgba) std::printf(" alpha=[%g, %g]", alphaMin, alphaMax);
            std::printf(" error=\"%s\"\n", gPersistentError.c_str());
            // the frame that is rendered: -1 if the render must fail, 0 if black, else the frame of the movie
            int expectedFrame;
            if (truncated) {
                expectedFrame = (t == 1) ? 1 : -1;
            } else if (o.option == optError) {
                expectedFrame = -1;
            } else if (o.option == optBlack) {
                expectedFrame = 0;
            } else {
                expectedFrame = (t <= 0) ? 1 : nFrames; // the nearest frame
            }
            if (expectedFrame < 0) {
                if (st != kOfxStatFailed || gPersistentError.empty()) { std::printf("  FAIL: expected kOfxStatFailed and an error message\n"); ++fails; }
                continue;
            }
            if (st != kOfxStatOK) { std::printf("  FAIL: expected kOfxStatOK\n"); ++fails; continue; }
            if (nNaN) { std::printf("  FAIL: %zu of %zu values were not written\n", nNaN, nval); ++fails; continue; }
            // frame f is gray f/(N+1)
            const double expected = (double)expectedFrame / (double)(nFrames + 1);
            if (std::fabs(mean - expected) > 0.02) { std::printf("  FAIL: mean %.4f, expected ~%.4f\n", mean, expected); ++fails; }
            // black is transparent, a frame of the (opaque) movie has alpha 1
            const double expectedAlpha = (expectedFrame == 0) ? 0. : 1.;
            if (rgba && (alphaMin != expectedAlpha || alphaMax != expectedAlpha)) { std::printf("  FAIL: alpha must be %g\n", expectedAlpha); ++fails; }
        }
    }

    p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
    p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
    msgClear(nullptr);

    if (fails) { std::printf("  FAIL (%d)\n", fails); return 1; }
    std::printf("  PASS\n");
    return 0;
}

// Writes a copy of the movie inFile (with the moov atom before the mdat atom) to outFile, truncated in the middle
// of its mdat atom: its last frames are listed in the moov atom, but can not be decoded.
int truncateMovie(const std::string& inFile, const std::string& outFile)
{
    const long moov = findTopLevelAtom(inFile, "moov"), mdat = findTopLevelAtom(inFile, "mdat");
    if (moov < 0 || mdat < 0 || moov > mdat) { std::printf("  FAIL: %s: expected a moov atom before the mdat atom (moov at %ld, mdat at %ld)\n", inFile.c_str(), moov, mdat); return 1; }
    FILE* f = std::fopen(inFile.c_str(), "rb");
    if (!f) { std::printf("  FAIL: cannot open %s\n", inFile.c_str()); return 1; }
    std::vector<char> data;
    char buf[65536];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) data.insert(data.end(), buf, buf + n);
    std::fclose(f);
    const size_t size = (size_t)mdat + ((data.size() - (size_t)mdat) / 2); // keep half of the mdat atom
    FILE* g = std::fopen(outFile.c_str(), "wb");
    if (!g || std::fwrite(data.data(), 1, size, g) != size) { std::printf("  FAIL: cannot write %s\n", outFile.c_str()); if (g) std::fclose(g); return 1; }
    std::fclose(g);
    std::printf("  truncated %s (%zu bytes, mdat at %ld) to %zu bytes: %s\n", inFile.c_str(), data.size(), mdat, size, outFile.c_str());
    return 0;
}

// The pixels of the image file, all its channels, as T (e.g. float or unsigned char); empty, after a FAIL line, if it
// can not be read. spec: the spec of the file, if it can be opened.
template <class T>
std::vector<T> readPixelsOIIO(const std::string& file, OIIO::ImageSpec* spec = nullptr)
{
    auto in = OIIO::ImageInput::open(file);
    if (!in) { std::printf("  FAIL: cannot read back %s: %s\n", file.c_str(), OIIO::geterror().c_str()); return {}; }
    const OIIO::ImageSpec& s = in->spec();
    if (spec) *spec = s;
    std::vector<T> pix((size_t)s.width * s.height * s.nchannels);
    if (!in->read_image(0, 0, 0, s.nchannels, OIIO::TypeDescFromC<T>::value(), pix.data())) {
        std::printf("  FAIL: cannot read back %s: %s\n", file.c_str(), in->geterror().c_str());
        return {};
    }
    return pix;
}

// Regression test for https://github.com/NatronGitHub/openfx-io/issues/79:
// WriteOIIO segfaulted in OIIO's contiguize() when writing a JPEG whose render window
// (the output format) does not intersect the input RoD (e.g. Crop outside of the format).
// The host then fails clipGetImage with kOfxStatFailed, and the OFX spec says the plugin
// "should continue operation, but assume the image was black and transparent".
// GenericWriter used to call encode() with a NULL pixel pointer and an uninitialized rowBytes.
// Expected: render succeeds and writes a black W x H image.
// With channelCheckboxes, the R/G/B/A "process" checkboxes are visible as in Natron, so
// GenericWriter packs the channels (doAnyPacking); otherwise they are hidden.
// overlappingRoD: the input RoD intersects the render window (e.g. a time outside of the input's frame range,
// or a gap in a timeline, with the project's RoD): per the spec, a black image is written too.
// outputConnected: the output image must be filled with black too.
// aborted: the host is aborting the render: nothing is written (the previous file is kept).
int testWriteOIIONoInputImage(const std::string& outFile, int W, int H, bool channelCheckboxes,
                              bool overlappingRoD = false, bool outputConnected = false, bool aborted = false)
{
    OfxPlugin* p = findPlugin("fr.inria.openfx.WriteOIIO");
    if (!p) { std::printf("  FAIL: WriteOIIO not found\n"); return 1; }
    std::remove(outFile.c_str());

    Effect ctx;
    if (loadAndDescribe(p, ctx, ctx, kOfxImageEffectContextWriter) != 0) { std::printf("  FAIL: load/describe\n"); return 1; }
    setOverrideString(&ctx, kOfxImageEffectFileParamName, outFile);

    Effect inst;
    inst.delegate = &ctx;
    setInstanceProps(inst, W, H, 1, kOfxImageEffectContextWriter);
    if (!ok(p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr))) { std::printf("  FAIL: CreateInstance\n"); return 1; }
    for (const char* name : { kNatronOfxParamProcessR, kNatronOfxParamProcessG, kNatronOfxParamProcessB, kNatronOfxParamProcessA }) {
        auto it = ctx.params.find(name);
        if (it != ctx.params.end()) {
            pSetInt(PH(it->second.props), kOfxParamPropSecret, 0, channelCheckboxes ? 0 : 1);
        }
    }

    Clip* src = ctx.clips.count(kOfxImageEffectSimpleSourceClipName) ? ctx.clips[kOfxImageEffectSimpleSourceClipName] : nullptr;
    if (!src) { std::printf("  FAIL: no Source clip\n"); return 1; }
    src->connected = true;
    setupClipImage(src, W, H, kOfxImageComponentRGBA, kOfxBitDepthFloat, true);
    // Input RoD entirely to the right of the render window, as in the issue's project
    // (format 720x1280, Crop RoD 727,19 -> 1450,1277): the host has no image to give.
    double rod[4] = { W + 7., 19., 2. * W + 10., H - 3. };
    if (overlappingRoD) {
        rod[0] = W / 2.; // overlaps the right half of the render window
    }
    pSetDoubleN(PH(&src->props), kOfxImageEffectPropRegionOfDefinition, 4, rod);
    src->noImage = true;
    Clip* o = ctx.clips.count(kOfxImageEffectOutputClipName) ? ctx.clips[kOfxImageEffectOutputClipName] : nullptr;
    if (o) {
        o->connected = outputConnected;
        setupClipImage(o, W, H, kOfxImageComponentRGBA, kOfxBitDepthFloat, true);
        std::fill((float*)o->buffer.data(), (float*)o->buffer.data() + (size_t)W * H * 4, 0.25f);
    }
    if (aborted) {
        // a file from a previous render, which must not be replaced by a black image
        std::FILE* f = std::fopen(outFile.c_str(), "wb");
        if (f) { std::fputs("previous", f); std::fclose(f); }
    }

    { PropSet outArgs; p->mainEntry(kOfxImageEffectActionGetClipPreferences, EH(inst), nullptr, PH(&outArgs)); }

    PropSet a = makeRenderInArgs(1., W, H);
    gAbort = aborted ? 1 : 0;
    OfxStatus st = p->mainEntry(kOfxImageEffectActionRender, EH(inst), PH(&a), nullptr);
    gAbort = 0;

    p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
    p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);

    if (aborted) {
        std::FILE* f = std::fopen(outFile.c_str(), "rb");
        char buf[16] = { 0 };
        const bool kept = f && std::fread(buf, 1, 8, f) == 8 && std::strncmp(buf, "previous", 8) == 0;
        if (f) std::fclose(f);
        std::printf("  render = %d, previous file %s\n", st, kept ? "kept" : "REPLACED");
        if (!kept) { std::printf("  FAIL (expected the previous file kept)\n"); return 1; }
        std::printf("  PASS\n");
        return 0;
    }
    if (!ok(st)) { std::printf("  FAIL: render = %d\n", st); return 1; }
    if (o && outputConnected) {
        float outMax = 0.f;
        for (size_t i = 0; i < (size_t)W * H * 4; ++i) outMax = std::max(outMax, ((const float*)o->buffer.data())[i]);
        std::printf("  output image max value %g\n", outMax);
        if (outMax != 0.f) { std::printf("  FAIL (expected a black output image)\n"); return 1; }
    }

    OIIO::ImageSpec spec;
    const std::vector<unsigned char> pix = readPixelsOIIO<unsigned char>(outFile, &spec);
    if (pix.empty()) return 1;
    int maxv = 0;
    for (unsigned char v : pix) maxv = std::max(maxv, (int)v);
    std::printf("  wrote %s: %dx%d, %d channels, max value %d\n", outFile.c_str(), spec.width, spec.height, spec.nchannels, maxv);
    if (spec.width != W || spec.height != H || maxv > 2) { std::printf("  FAIL (expected a black %dx%d image)\n", W, H); return 1; }
    std::printf("  PASS\n");
    return 0;
}

// Issue #228: a failed ImageOutput::create() leaves an error in OpenImageIO, which it prints at exit if it is never
// retrieved ("OpenImageIO exited with a pending error message that was never retrieved via OIIO::geterror()").
// WriteOIIO called create() with the file name at instance creation and in getClipPreferences, also when it is empty
// (no file yet) or has an extension that OpenImageIO cannot write. Expected: no pending error after these actions.
int testWriteOIIONoPendingError(const std::string& filename)
{
    OfxPlugin* p = findPlugin("fr.inria.openfx.WriteOIIO");
    if (!p) { std::printf("  FAIL: WriteOIIO not found\n"); return 1; }
    (void)OIIO::geterror(); // start with no pending error

    Effect ctx;
    if (loadAndDescribe(p, ctx, ctx, kOfxImageEffectContextWriter) != 0) { std::printf("  FAIL: load/describe\n"); return 1; }
    setOverrideString(&ctx, kOfxImageEffectFileParamName, filename);
    Effect inst;
    inst.delegate = &ctx;
    setInstanceProps(inst, 64, 64, 1, kOfxImageEffectContextWriter);
    if (!ok(p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr))) { std::printf("  FAIL: CreateInstance\n"); return 1; }
    { PropSet outArgs; p->mainEntry(kOfxImageEffectActionGetClipPreferences, EH(inst), nullptr, PH(&outArgs)); }
    p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
    p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);

    const std::string pending = OIIO::geterror();
    std::printf("  file \"%s\": OpenImageIO pending error \"%s\"\n", filename.c_str(), pending.c_str());
    if (!pending.empty()) { std::printf("  FAIL (expected none)\n"); return 1; }
    std::printf("  PASS\n");
    return 0;
}

// Regression test for issue #90: the R/G/B/A checkboxes select a subset of the source channels.
// After fetchPlaneConvertAndCopy() the buffer always starts at component 0, but render()
// passed packingMapping[0] as the start index, and a contiguous selection with as many
// channels as the source (e.g. G,B,A of an RGB source) was not packed at all, so the writer
// read past the end of each pixel. checked[] are the R/G/B/A checkbox values, expected[] the
// expected 8-bit values of the written channels.
int testWriteOIIOChannelSelection(const std::string& outFile, int W, int H, const char* srcComps,
                                  const float srcVals[4], const bool checked[4],
                                  int expectedNChannels, const int expected[4])
{
    OfxPlugin* p = findPlugin("fr.inria.openfx.WriteOIIO");
    if (!p) { std::printf("  FAIL: WriteOIIO not found\n"); return 1; }
    std::remove(outFile.c_str());

    Effect ctx;
    if (loadAndDescribe(p, ctx, ctx, kOfxImageEffectContextWriter) != 0) { std::printf("  FAIL: load/describe\n"); return 1; }
    setOverrideString(&ctx, kOfxImageEffectFileParamName, outFile);

    Effect inst;
    inst.delegate = &ctx;
    setInstanceProps(inst, W, H, 1, kOfxImageEffectContextWriter);
    if (!ok(p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr))) { std::printf("  FAIL: CreateInstance\n"); return 1; }
    const char* const boxes[4] = { kNatronOfxParamProcessR, kNatronOfxParamProcessG, kNatronOfxParamProcessB, kNatronOfxParamProcessA };
    for (int k = 0; k < 4; ++k) {
        auto it = ctx.params.find(boxes[k]);
        if (it != ctx.params.end()) {
            pSetInt(PH(it->second.props), kOfxParamPropSecret, 0, 0);
            it->second.hasOv = true;
            it->second.ov.i = { checked[k] ? 1 : 0 };
        }
    }

    Clip* src = ctx.clips.count(kOfxImageEffectSimpleSourceClipName) ? ctx.clips[kOfxImageEffectSimpleSourceClipName] : nullptr;
    if (!src) { std::printf("  FAIL: no Source clip\n"); return 1; }
    src->connected = true;
    setupClipImage(src, W, H, srcComps, kOfxBitDepthFloat, true);
    const int nc = (!std::strcmp(srcComps, kOfxImageComponentRGBA)) ? 4 : (!std::strcmp(srcComps, kOfxImageComponentAlpha) ? 1 : 3);
    float* sp = (float*)src->buffer.data();
    for (size_t i = 0; i < (size_t)W * H; ++i) for (int c = 0; c < nc; ++c) sp[i * nc + c] = srcVals[c];
    pSetString(PH(&src->props), kOfxImageEffectPropComponents, 0, srcComps);
    pSetString(PH(&src->props), kOfxImageClipPropUnmappedComponents, 0, srcComps);
    if (ctx.clips.count(kOfxImageEffectOutputClipName)) {
        ctx.clips[kOfxImageEffectOutputClipName]->connected = false;
    }

    { PropSet outArgs; p->mainEntry(kOfxImageEffectActionGetClipPreferences, EH(inst), nullptr, PH(&outArgs)); }

    PropSet a = makeRenderInArgs(1., W, H);
    OfxStatus st = p->mainEntry(kOfxImageEffectActionRender, EH(inst), PH(&a), nullptr);

    p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
    p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);

    if (!ok(st)) { std::printf("  FAIL: render = %d\n", st); return 1; }

    OIIO::ImageSpec spec;
    const std::vector<unsigned char> pix = readPixelsOIIO<unsigned char>(outFile, &spec);
    if (pix.empty()) return 1;
    int fail = (spec.width != W || spec.height != H || spec.nchannels != expectedNChannels) ? 1 : 0;
    int maxErr = 0;
    for (size_t i = 0; !fail && i < pix.size(); ++i) {
        maxErr = std::max(maxErr, std::abs((int)pix[i] - expected[i % spec.nchannels]));
    }
    std::printf("  wrote %s: %dx%d, %d channels, first pixel", outFile.c_str(), spec.width, spec.height, spec.nchannels);
    for (int c = 0; c < spec.nchannels && !pix.empty(); ++c) std::printf(" %d", (int)pix[c]);
    std::printf(", max error %d\n", maxErr);
    if (fail || maxErr > 1) { std::printf("  FAIL (expected %d channels:", expectedNChannels); for (int c = 0; c < expectedNChannels; ++c) std::printf(" %d", expected[c]); std::printf(")\n"); return 1; }
    std::printf("  PASS\n");
    return 0;
}

// Second regression test for issue #79: the host returns a valid source image, but its
// bounds do not intersect the render window. GenericWriter returned early from
// fetchPlaneConvertAndCopy(): the output image was not filled, and the channel packing was
// skipped, so encode() got a buffer with fewer components than the channels to write.
// Here the source is RGB and the four R/G/B/A checkboxes are visible and checked, so 4
// channels are written from a 3-component buffer (a heap overflow, caught by ASan). PNG
// is used because it writes all 4 channels (the JPEG writer only reads 3 of them).
// Expected: a black W x H image (alpha is opaque, since the RGB source is opaque), and a
// black output image over the render window.
// outputMissing: the host gives no output image: the render fails, and nothing is written (the previous file is
// kept). aborted: same, while the host is aborting the render (no error, nothing written).
// sourceBounds (with aborted or outputMissing only): the source image is disjoint from the render window (above), or
// overlaps it (the copy and conversion path of fetchPlaneConvertAndCopy()), or is the render window (the path that
// uses the input image as it is). An aborted render failed with "Output image could not be fetched" in those two
// (#742).
enum class SourceBounds { eDisjoint, eOverlapping, eRenderWindow };
int testWriteOIIODisjointInputImage(const std::string& outFile, int W, int H, bool aborted = false, bool outputMissing = false,
                                    SourceBounds sourceBounds = SourceBounds::eDisjoint)
{
    assert((sourceBounds == SourceBounds::eDisjoint) || aborted || outputMissing);
    OfxPlugin* p = findPlugin("fr.inria.openfx.WriteOIIO");
    if (!p) { std::printf("  FAIL: WriteOIIO not found\n"); return 1; }
    std::remove(outFile.c_str());

    Effect ctx;
    if (loadAndDescribe(p, ctx, ctx, kOfxImageEffectContextWriter) != 0) { std::printf("  FAIL: load/describe\n"); return 1; }
    setOverrideString(&ctx, kOfxImageEffectFileParamName, outFile);

    Effect inst;
    inst.delegate = &ctx;
    setInstanceProps(inst, W, H, 1, kOfxImageEffectContextWriter);
    if (!ok(p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr))) { std::printf("  FAIL: CreateInstance\n"); return 1; }
    for (const char* name : { kNatronOfxParamProcessR, kNatronOfxParamProcessG, kNatronOfxParamProcessB, kNatronOfxParamProcessA }) {
        auto it = ctx.params.find(name);
        if (it != ctx.params.end()) {
            pSetInt(PH(it->second.props), kOfxParamPropSecret, 0, 0);
        }
    }

    Clip* src = ctx.clips.count(kOfxImageEffectSimpleSourceClipName) ? ctx.clips[kOfxImageEffectSimpleSourceClipName] : nullptr;
    if (!src) { std::printf("  FAIL: no Source clip\n"); return 1; }
    src->connected = true;
    // A gray RGB source image whose bounds are entirely to the right of the render window (or see sourceBounds).
    const bool whole = (sourceBounds == SourceBounds::eRenderWindow);
    const int sw = whole ? W : W / 2, sh = whole ? H : H / 2;
    setupClipImage(src, sw, sh, kOfxImageComponentRGB, kOfxBitDepthFloat, true);
    std::fill((float*)src->buffer.data(), (float*)src->buffer.data() + (size_t)sw * sh * 3, 0.5f);
    const int sx = (sourceBounds == SourceBounds::eDisjoint) ? W + 7 : (whole ? 0 : W / 4);
    const int sy = (sourceBounds == SourceBounds::eDisjoint) ? 19 : (whole ? 0 : H / 4);
    const int sb[4] = { sx, sy, sx + sw, sy + sh };
    pSetIntN(PH(&src->image), kOfxImagePropBounds, 4, sb);
    pSetIntN(PH(&src->image), kOfxImagePropRegionOfDefinition, 4, sb);
    const double rod[4] = { (double)sb[0], (double)sb[1], (double)sb[2], (double)sb[3] };
    pSetDoubleN(PH(&src->props), kOfxImageEffectPropRegionOfDefinition, 4, rod);

    Clip* o = ctx.clips.count(kOfxImageEffectOutputClipName) ? ctx.clips[kOfxImageEffectOutputClipName] : nullptr;
    if (!o) { std::printf("  FAIL: no Output clip\n"); return 1; }
    o->connected = true;
    setupClipImage(o, W, H, kOfxImageComponentRGB, kOfxBitDepthFloat, true);
    std::fill((float*)o->buffer.data(), (float*)o->buffer.data() + (size_t)W * H * 3, 0.25f);
    if (aborted || outputMissing) {
        o->noImage = true; // e.g. as Natron does for an aborted render
        std::FILE* f = std::fopen(outFile.c_str(), "wb");
        if (f) { std::fputs("previous", f); std::fclose(f); }
    }

    { PropSet outArgs; p->mainEntry(kOfxImageEffectActionGetClipPreferences, EH(inst), nullptr, PH(&outArgs)); }

    PropSet a = makeRenderInArgs(1., W, H);
    msgClear(nullptr);
    gAbort = aborted ? 1 : 0;
    OfxStatus st = p->mainEntry(kOfxImageEffectActionRender, EH(inst), PH(&a), nullptr);
    gAbort = 0;
    const std::string error = persistentError();

    p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
    p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);

    if (aborted || outputMissing) {
        std::FILE* f = std::fopen(outFile.c_str(), "rb");
        char buf[16] = { 0 };
        const bool kept = f && std::fread(buf, 1, 8, f) == 8 && std::strncmp(buf, "previous", 8) == 0;
        if (f) std::fclose(f);
        std::printf("  render = %d, previous file %s, error \"%s\"\n", st, kept ? "kept" : "REPLACED", error.c_str());
        if (!kept) { std::printf("  FAIL (expected the previous file kept)\n"); return 1; }
        if (!aborted && ok(st)) { std::printf("  FAIL (expected a failed render: no output image)\n"); return 1; }
        if (aborted && (!ok(st) || !error.empty())) { std::printf("  FAIL (expected no error: the render was aborted)\n"); return 1; }
        std::printf("  PASS\n");
        return 0;
    }

    if (!ok(st)) { std::printf("  FAIL: render = %d\n", st); return 1; }

    int fail = 0;
    float outMax = 0.f;
    for (size_t i = 0; i < (size_t)W * H * 3; ++i) outMax = std::max(outMax, ((const float*)o->buffer.data())[i]);
    std::printf("  output image max value %g\n", outMax);
    if (outMax != 0.f) { std::printf("  FAIL (expected a black output image)\n"); ++fail; }

    OIIO::ImageSpec spec;
    const std::vector<unsigned char> pix = readPixelsOIIO<unsigned char>(outFile, &spec);
    if (pix.empty()) return 1;
    int maxv = 0;
    for (size_t i = 0; i < pix.size(); ++i) if ((int)(i % spec.nchannels) < 3) maxv = std::max(maxv, (int)pix[i]);
    std::printf("  wrote %s: %dx%d, %d channels, max RGB value %d\n", outFile.c_str(), spec.width, spec.height, spec.nchannels, maxv);
    if (spec.width != W || spec.height != H || spec.nchannels != 4 || maxv > 2) { std::printf("  FAIL (expected a black %dx%d RGBA image)\n", W, H); ++fail; }
    if (fail) return 1;
    std::printf("  PASS\n");
    return 0;
}

// Issue #135: the properties of the video stream of a movie, as ffprobe -show_streams shows them (after
// avformat_find_stream_info, which fills bits_per_raw_sample and pix_fmt from the decoder), and the first
// component (Y', or G for RGB formats) at the center of each decoded frame, in the decoded pixel format.
struct StreamInfo {
    std::string codec = "none", pixFmt = "none", tag;
    int bitsPerRawSample = 0;
    int width = 0, height = 0; // of the stream (codecpar)
    AVColorSpace space = AVCOL_SPC_UNSPECIFIED;
    AVColorRange range = AVCOL_RANGE_UNSPECIFIED; // after avformat_find_stream_info(), which may get it from the decoder
    AVColorRange containerRange = AVCOL_RANGE_UNSPECIFIED; // the one that the container stores
    AVColorPrimaries primaries = AVCOL_PRI_UNSPECIFIED;
    AVColorTransferCharacteristic trc = AVCOL_TRC_UNSPECIFIED;
    AVFieldOrder fieldOrder = AV_FIELD_UNKNOWN; // (#332)
    AVRational sar = { 0, 1 }; // of the stream, or else of the codec
    std::map<std::string, std::string> metadata; // of the stream
    std::map<std::string, std::string> formatMetadata; // of the file
    int containerDepth = 0; // the bits_per_coded_sample that the demuxer read (the depth of a QuickTime sample description)
    std::vector<uint8_t> firstPacket; // the bytes of the first video packet (e.g. the DNxHD frame header)
    bool decodedInterlaced = false; // a decoded frame has AV_FRAME_FLAG_INTERLACED (the decoder read coded fields)
    std::vector<int> center; // per decoded frame
};

// Issue #217: libx265 into MP4 with 1 or 2 frames, fewer than its B-frame delay (2 by default). libx265 then gives
// the first packets an uninitialized dts (x265 source/encoder/encoder.cpp: m_bframeDelayTime is only set when frame
// number m_bframeDelay is received), which the mov muxer rejects in the flush ("pts/dts pair unsupported", then
// "Cannot write frame"), and WriteFFmpeg ignored the error of the flush: endSequenceRender succeeded and the file
// had no frame (257 bytes). As the dts is uninitialized memory, this happened in 5 to 10 runs out of 40 (when run
// first, on macOS): each size is encoded 20 times. Each file must succeed and have all its frames.
// Issue #352: WriteFFmpeg replaces that dts, and logged the garbage value as a warning ("invalid dts
// -4756802377372372607 for pts 0") at each such render. It is only logged at the verbose level: no "invalid dts" at
// AV_LOG_WARNING or above, and the dts of the packets in the file increase and are not after their pts.
std::atomic<int> gInvalidDtsWarnings(0);

void countInvalidDtsWarnings(void* avcl, int level, const char* fmt, va_list vl)
{
    if ((level <= AV_LOG_WARNING) && fmt && std::strstr(fmt, "invalid dts")) {
        ++gInvalidDtsWarnings;
    }
    av_log_default_callback(avcl, level, fmt, vl);
}

// The dts of the video packets of file increase, and none is after its pts (or unset). Returns the number of failures.
int checkPacketDts(const std::string& file)
{
    AVFormatContext* fc = nullptr;
    if (avformat_open_input(&fc, file.c_str(), nullptr, nullptr) < 0) { std::printf("  FAIL: cannot open %s\n", file.c_str()); return 1; }
    int failures = 0;
    const int si = av_find_best_stream(fc, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    AVPacket* pkt = av_packet_alloc();
    int64_t last = AV_NOPTS_VALUE;
    while ((si >= 0) && pkt && (av_read_frame(fc, pkt) >= 0)) {
        if (pkt->stream_index == si) {
            if ((pkt->dts == AV_NOPTS_VALUE) || ((pkt->pts != AV_NOPTS_VALUE) && (pkt->dts > pkt->pts)) || ((last != AV_NOPTS_VALUE) && (pkt->dts <= last))) {
                std::printf("  FAIL: packet dts %" PRId64 ", pts %" PRId64 " after dts %" PRId64 "\n", (int64_t)pkt->dts, (int64_t)pkt->pts, (int64_t)last);
                ++failures;
            }
            last = pkt->dts;
        }
        av_packet_unref(pkt);
    }
    av_packet_free(&pkt);
    avformat_close_input(&fc);
    return failures;
}

// Issue #217: libx265 left the dts of the packets of a movie of 1 or 2 frames uninitialized, and WriteFFmpeg wrote
// them (a garbage dts, a mux error or a broken file); WriteFFmpeg now replaces them (3f79048c, PR #245). Issue #352:
// it does not log the garbage value as an "invalid dts" warning. Run 20 times each, first, while the heap is fresh.
int testWriteFFmpegX265FewFrames(const std::string& outFile)
{
    if (!avcodec_find_encoder_by_name("libx265")) { std::printf("  SKIP: no libx265 encoder\n"); return 0; }
    int failures = 0;
    gInvalidDtsWarnings = 0;
    av_log_set_callback(countInvalidDtsWarnings);
    for (int nFrames = 1; nFrames <= 2; ++nFrames) {
        for (int run = 0; run < 20; ++run) {
            WriterParams wp;
            wp.strings = { { "codecShortName", "libx265" } };
            int f = testWriteFFmpeg(outFile, 128, 96, nFrames, wp);
            int n = 0, nI = 0;
            if (!f) f = probeVideoFrames(outFile, &n, &nI);
            if (!f && (n != nFrames)) { std::printf("  FAIL: decoded %d frames, expected %d\n", n, nFrames); f = 1; }
            if (!f) f = checkPacketDts(outFile);
            failures += f;
        }
    }
    av_log_set_callback(av_log_default_callback);
    if (gInvalidDtsWarnings) {
        std::printf("  FAIL: %d \"invalid dts\" warnings: the dts that libx265 leaves uninitialized must not be a warning (issue #352)\n", (int)gInvalidDtsWarnings);
        ++failures;
    }
    std::remove(outFile.c_str());
    if (failures) std::printf("  FAIL (libx265 with 1 or 2 frames, %d failures)\n", failures);
    else std::printf("  PASS (libx265 with 1 or 2 frames)\n");
    return failures;
}

int probeStream(const std::string& file, StreamInfo* info)
{
    *info = StreamInfo();
    AVFormatContext* fmt = nullptr;
    if (avformat_open_input(&fmt, file.c_str(), nullptr, nullptr) < 0) { std::printf("  FAIL: cannot open %s\n", file.c_str()); return 1; }
    int ret = 1;
    AVCodecContext* dec = nullptr;
    AVPacket* pkt = av_packet_alloc();
    AVFrame* frame = av_frame_alloc();
    const AVCodec* codec = nullptr;
    int si = -1;
    for (unsigned i = 0; i < fmt->nb_streams; ++i) {
        if (fmt->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) {
            info->containerRange = fmt->streams[i]->codecpar->color_range;
            info->containerDepth = fmt->streams[i]->codecpar->bits_per_coded_sample;
            break;
        }
    }
    for (const AVDictionaryEntry* e = av_dict_iterate(fmt->metadata, nullptr); e; e = av_dict_iterate(fmt->metadata, e)) {
        info->formatMetadata[e->key] = e->value;
    }
    if (avformat_find_stream_info(fmt, nullptr) >= 0) {
        si = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, &codec, 0);
    }
    if (si >= 0) {
        const AVCodecParameters* par = fmt->streams[si]->codecpar;
        info->codec = avcodec_get_name(par->codec_id);
        const char* name = av_get_pix_fmt_name((AVPixelFormat)par->format);
        info->pixFmt = name ? name : "none";
        char tag[AV_FOURCC_MAX_STRING_SIZE] = { 0 };
        info->tag = av_fourcc_make_string(tag, par->codec_tag);
        info->bitsPerRawSample = par->bits_per_raw_sample;
        info->width = par->width;
        info->height = par->height;
        info->space = par->color_space;
        info->range = par->color_range;
        info->primaries = par->color_primaries;
        info->trc = par->color_trc;
        info->fieldOrder = par->field_order;
        const AVStream* st = fmt->streams[si];
        info->sar = (st->sample_aspect_ratio.num > 0) ? st->sample_aspect_ratio : par->sample_aspect_ratio;
        for (const AVDictionaryEntry* e = av_dict_iterate(st->metadata, nullptr); e; e = av_dict_iterate(st->metadata, e)) {
            info->metadata[e->key] = e->value;
        }
    }
    if (si >= 0 && codec && (dec = avcodec_alloc_context3(codec)) &&
        avcodec_parameters_to_context(dec, fmt->streams[si]->codecpar) >= 0 &&
        avcodec_open2(dec, codec, nullptr) >= 0) {
        auto drain = [&]() {
            while (avcodec_receive_frame(dec, frame) >= 0) {
                const AVPixFmtDescriptor* d = av_pix_fmt_desc_get((AVPixelFormat)frame->format);
                const int x = frame->width / 2, y = frame->height / 2;
                const uint8_t* row = frame->data[0] + (ptrdiff_t)y * frame->linesize[0];
                info->center.push_back(d && d->comp[0].depth > 8 ? (int)reinterpret_cast<const uint16_t*>(row)[x] : (int)row[x]);
                info->decodedInterlaced = info->decodedInterlaced || (frame->flags & AV_FRAME_FLAG_INTERLACED);
                av_frame_unref(frame);
            }
        };
        while (av_read_frame(fmt, pkt) >= 0) {
            if ((pkt->stream_index == si) && info->firstPacket.empty()) info->firstPacket.assign(pkt->data, pkt->data + pkt->size);
            if (pkt->stream_index == si && avcodec_send_packet(dec, pkt) >= 0) drain();
            av_packet_unref(pkt);
        }
        avcodec_send_packet(dec, nullptr);
        drain();
        ret = 0;
    } else {
        std::printf("  FAIL: cannot decode the video stream of %s\n", file.c_str());
    }
    av_frame_free(&frame);
    av_packet_free(&pkt);
    avcodec_free_context(&dec);
    avformat_close_input(&fmt);
    const char* sp = av_color_space_name(info->space);
    const char* rg = av_color_range_name(info->range);
    const char* pr = av_color_primaries_name(info->primaries);
    const char* tr = av_color_transfer_name(info->trc);
    std::printf("  %s: codec %s (%s), pix_fmt %s, bits_per_raw_sample %d, color_space %s, color_range %s, color_primaries %s, color_transfer %s, center",
                file.c_str(), info->codec.c_str(), info->tag.c_str(), info->pixFmt.c_str(), info->bitsPerRawSample,
                sp ? sp : "?", rg ? rg : "?", pr ? pr : "?", tr ? tr : "?");
    for (int c : info->center) std::printf(" %d", c);
    std::printf("\n");
    return ret;
}

// Issue #135: the color codes of the first ProRes frame header (SMPTE RDD 36): the frame header follows the
// 'icpf' frame identifier; its color_primaries, transfer_characteristic and matrix_coefficients bytes are at
// offsets 14-16 (after the header size, version, creator, width, height, flags and a reserved byte).
// Returns false if there is no ProRes frame.
bool proResFrameHeaderColors(const std::string& file, int* primaries, int* trc, int* matrix)
{
    std::FILE* f = std::fopen(file.c_str(), "rb");
    if (!f) return false;
    std::vector<char> buf;
    char chunk[65536];
    size_t n;
    while ((n = std::fread(chunk, 1, sizeof(chunk), f)) > 0) buf.insert(buf.end(), chunk, chunk + n);
    std::fclose(f);
    const char id[4] = { 'i', 'c', 'p', 'f' };
    auto it = std::search(buf.begin(), buf.end(), id, id + 4);
    if (it == buf.end() || buf.end() - it < 4 + 17) return false;
    const unsigned char* h = reinterpret_cast<const unsigned char*>(&*(it + 4));
    *primaries = h[14];
    *trc = h[15];
    *matrix = h[16];
    return true;
}

// Expected stream properties for testWriteFFmpegColor(); an empty string or a negative value is not checked.
struct ExpectedStream {
    std::string tag, pixFmt;
    int bitsPerRawSample = -1;
    int space = -1, range = -1, primaries = -1, trc = -1;
    bool rangeNotFull = false; // the range must not be full (it may be unspecified or limited)
    bool proResHeader = false; // the ProRes frame header has the same primaries, transfer and matrix
    std::vector<int> center;   // the first component at the center of each decoded frame, +-tolerance
    int tolerance = 0;
};

// Issue #135: encode a black frame then a white frame, and check the stream properties and the decoded levels.
int testWriteFFmpegColor(const std::string& outFile, int W, int H, WriterParams wp, const ExpectedStream& e)
{
    wp.frameValues = { 0.f, 1.f };
    if (testWriteFFmpeg(outFile, W, H, 2, wp)) return 1;
    StreamInfo s;
    if (probeStream(outFile, &s)) return 1;
    int failures = 0;
    auto expect = [&](bool cond, const std::string& what) {
        if (!cond) { std::printf("  FAIL: %s\n", what.c_str()); ++failures; }
    };
    if (!e.tag.empty()) expect(s.tag == e.tag, "the codec tag must be " + e.tag);
    if (!e.pixFmt.empty()) expect(s.pixFmt == e.pixFmt, "pix_fmt must be " + e.pixFmt);
    if (e.bitsPerRawSample >= 0) expect(s.bitsPerRawSample == e.bitsPerRawSample, "bits_per_raw_sample must be " + std::to_string(e.bitsPerRawSample));
    if (e.space >= 0) expect(s.space == e.space, std::string("color_space must be ") + av_color_space_name((AVColorSpace)e.space));
    if (e.range >= 0) expect(s.range == e.range, std::string("color_range must be ") + av_color_range_name((AVColorRange)e.range));
    if (e.rangeNotFull) expect(s.range != AVCOL_RANGE_JPEG, "color_range must not be pc (full range)");
    if (e.proResHeader) {
        int pr = -1, tr = -1, mx = -1;
        const bool found = proResFrameHeaderColors(outFile, &pr, &tr, &mx);
        std::printf("  ProRes frame header: color_primaries %d, transfer_characteristic %d, matrix_coefficients %d\n", pr, tr, mx);
        expect(found && pr == e.primaries && tr == e.trc && mx == e.space,
              "the ProRes frame header must have color_primaries " + std::to_string(e.primaries) + ", transfer_characteristic "
                  + std::to_string(e.trc) + " and matrix_coefficients " + std::to_string(e.space));
    }
    if (e.primaries >= 0) expect(s.primaries == e.primaries, std::string("color_primaries must be ") + av_color_primaries_name((AVColorPrimaries)e.primaries));
    if (e.trc >= 0) expect(s.trc == e.trc, std::string("color_transfer must be ") + av_color_transfer_name((AVColorTransferCharacteristic)e.trc));
    if (!e.center.empty()) {
        bool levels = s.center.size() == e.center.size();
        for (size_t i = 0; levels && i < e.center.size(); ++i) levels = std::abs(s.center[i] - e.center[i]) <= e.tolerance;
        std::string what = "the decoded black and white levels must be";
        for (int c : e.center) what += " " + std::to_string(c);
        expect(levels, what);
    }
    std::printf(failures ? "  FAIL (color)\n" : "  PASS (color)\n");
    return failures;
}

// Decode frame 1 of a movie with ReadFFmpeg (default params: Auto Y'CbCr matrix and range): the mean of each
// component, and the File Colorspace that ReadFFmpeg guessed (its ocioInputSpace param).
int readFFmpegMeanRGB(const std::string& inFile, int W, int H, double rgb[3], std::string* fileColorspace)
{
    OfxPlugin* p = findPlugin("fr.inria.openfx.ReadFFmpeg");
    if (!p) { std::printf("  FAIL: ReadFFmpeg not found\n"); return 1; }
    Effect ctx;
    if (loadAndDescribe(p, ctx, ctx, kOfxImageEffectContextReader) != 0) { std::printf("  FAIL: load/describe\n"); return 1; }
    setOverrideString(&ctx, kOfxImageEffectFileParamName, inFile);
    Effect inst;
    inst.delegate = &ctx;
    setInstanceProps(inst, W, H, 1, kOfxImageEffectContextReader);
    if (!ok(p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr))) { std::printf("  FAIL: CreateInstance\n"); return 1; }
    instanceChanged(p, inst, kOfxImageEffectFileParamName);
    if (fileColorspace) {
        auto it = ctx.params.find("ocioInputSpace");
        *fileColorspace = (it != ctx.params.end() && it->second.hasOv && !it->second.ov.s.empty()) ? it->second.ov.s[0] : std::string();
    }
    Clip* out = ctx.clips.count(kOfxImageEffectOutputClipName) ? ctx.clips[kOfxImageEffectOutputClipName] : nullptr;
    if (!out) { std::printf("  FAIL: no Output clip\n"); return 1; }
    out->connected = true;
    setupClipImage(out, W, H, kOfxImageComponentRGB, kOfxBitDepthFloat, true);
    { PropSet outArgs; OfxStatus cp = p->mainEntry(kOfxImageEffectActionGetClipPreferences, EH(inst), nullptr, PH(&outArgs)); if (!ok(cp)) { std::printf("  FAIL: getClipPreferences = %d\n", cp); return 1; } }
    PropSet a = makeRenderInArgs(1., W, H);
    OfxStatus st = p->mainEntry(kOfxImageEffectActionRender, EH(inst), PH(&a), nullptr);
    const float* fp = reinterpret_cast<const float*>(out->buffer.data());
    const size_t npix = (size_t)W * H;
    for (int c = 0; c < 3; ++c) {
        double sum = 0.;
        for (size_t i = 0; i < npix; ++i) sum += fp[i * 3 + c];
        rgb[c] = sum / (double)npix;
    }
    p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
    p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
    if (!ok(st)) { std::printf("  FAIL: ReadFFmpeg render = %d\n", st); return 1; }
    return 0;
}

// The color metadata of the format of a movie (as ffprobe -show_format shows it), or an empty string.
std::string formatColorspaceMetadata(const std::string& file)
{
    AVFormatContext* fmt = nullptr;
    if (avformat_open_input(&fmt, file.c_str(), nullptr, nullptr) < 0) return std::string();
    const AVDictionaryEntry* t = av_dict_get(fmt->metadata, "uk.co.thefoundry.Colorspace", nullptr, 0);
    std::string v = (t && t->value) ? t->value : "";
    avformat_close_input(&fmt);
    return v;
}

// Encode a constant color, check the color tags of the stream and the Y' it decodes to (computed from the Y'CbCr
// matrix of ITU-T H.273: Y' = Kr R + (1 - Kr - Kb) G + Kb B, in video range), and decode it back with ReadFFmpeg.
struct ColorRoundTrip {
    const char* label;
    const char* codec;    // codecShortName
    const char* ext;
    const char* ocioOut;  // OCIO output colorspace of the writer
    int W, H;
    int space, primaries, trc; // expected tags (-1: not checked)
    bool proResHeader;    // the ProRes frame header must have the same tags
    double kr, kb;        // the matrix of the decoded Y' (kr < 0: RGB, not checked)
    int bits;             // the bit depth of the decoded Y'
    const char* fileColorspace; // if not null, the File Colorspace that ReadFFmpeg must guess
    int dnxhdProfile = -1; // if >= 0, the DNxHDCodecProfile (written with the Video Range)
};

// PR #210: WriteFFmpeg tags the movie with the primaries and transfer of the OCIO output colorspace, the Y'CbCr
// matrix it converted with, and the range; ReadFFmpeg (File Colorspace Auto) reads them back. The rows from #222
// (PR #422) add the cases that their comments cite.
int testWriteFFmpegColorRoundTrip(const std::string& outFile, const ColorRoundTrip& c)
{
    const float color[3] = { 0.8f, 0.3f, 0.1f };
    WriterParams wp;
    wp.strings = { { "codecShortName", c.codec } };
    wp.stringsAfterCreate = { { "ocioOutputSpace", c.ocioOut } };
    if (c.dnxhdProfile >= 0) {
        wp.ints = { { "DNxHDCodecProfile", c.dnxhdProfile }, { "DNxHDEncodeVideoRange", 1 } };
    }
    wp.color.assign(color, color + 3);
    const std::string file = outFile + c.ext;
    if (testWriteFFmpeg(file, c.W, c.H, 2, wp)) return 1;
    int failures = 0;
    auto expect = [&](bool cond, const std::string& what) {
        if (!cond) { std::printf("  FAIL: %s\n", what.c_str()); ++failures; }
    };
    StreamInfo s;
    if (probeStream(file, &s)) return 1;
    if (c.space >= 0) expect(s.space == c.space, std::string("color_space must be ") + av_color_space_name((AVColorSpace)c.space));
    if (c.primaries >= 0) expect(s.primaries == c.primaries, std::string("color_primaries must be ") + av_color_primaries_name((AVColorPrimaries)c.primaries));
    if (c.trc >= 0) expect(s.trc == c.trc, std::string("color_transfer must be ") + av_color_transfer_name((AVColorTransferCharacteristic)c.trc));
    if (c.proResHeader) {
        int pr = -1, tr = -1, mx = -1;
        const bool found = proResFrameHeaderColors(file, &pr, &tr, &mx);
        std::printf("  ProRes frame header: color_primaries %d, transfer_characteristic %d, matrix_coefficients %d\n", pr, tr, mx);
        expect(found && pr == c.primaries && tr == c.trc && mx == c.space, "the ProRes frame header must have the tags of the stream");
    }
    if (c.kr >= 0.) {
        const double y = c.kr * color[0] + (1. - c.kr - c.kb) * color[1] + c.kb * color[2];
        const int expected = (int)std::lround((16. + 219. * y) * (double)(1 << (c.bits - 8)));
        const int tolerance = 1 << (c.bits - 8);
        std::printf("  decoded Y' %d, expected %d +-%d (Kr %.4f, Kb %.4f)\n", s.center.empty() ? -1 : s.center[0], expected, tolerance, c.kr, c.kb);
        expect(!s.center.empty() && std::abs(s.center[0] - expected) <= tolerance, "the decoded Y' must be the one of the Y'CbCr matrix");
    }
    double rgb[3] = { -1., -1., -1. };
    std::string fileColorspace;
    if (readFFmpegMeanRGB(file, c.W, c.H, rgb, &fileColorspace)) return failures + 1;
    std::printf("  ReadFFmpeg: mean RGB %.4f %.4f %.4f (encoded %.4f %.4f %.4f), File Colorspace \"%s\", metadata \"%s\"\n", rgb[0], rgb[1], rgb[2],
                color[0], color[1], color[2], fileColorspace.c_str(), formatColorspaceMetadata(file).c_str());
    for (int i = 0; i < 3; ++i) expect(std::fabs(rgb[i] - color[i]) <= 0.01, "ReadFFmpeg must decode the encoded color");
    if (c.fileColorspace) {
        expect(formatColorspaceMetadata(file) == c.fileColorspace, std::string("the uk.co.thefoundry.Colorspace metadata must be ") + c.fileColorspace);
        expect(fileColorspace == c.fileColorspace, std::string("the File Colorspace of ReadFFmpeg must be ") + c.fileColorspace);
    }
    std::printf(failures ? "  FAIL (color round trip)\n" : "  PASS (color round trip)\n");
    return failures;
}

// Issue #135: FFmpeg's dnxhd encoder writes the DNxHR HQX and 444 profiles in 10 bit (yuv422p10, and
// yuv444p10 or gbrp10), so their option labels and hints must not say 12 bit.
int testDNxHDProfileHints()
{
    OfxPlugin* p = findPlugin("fr.inria.openfx.WriteFFmpeg");
    if (!p) { std::printf("  FAIL: WriteFFmpeg not found\n"); return 1; }
    Effect ctx;
    if (loadAndDescribe(p, ctx, ctx, kOfxImageEffectContextWriter) != 0) { std::printf("  FAIL: load/describe\n"); return 1; }
    int failures = 0;
    auto it = ctx.params.find("DNxHDCodecProfile");
    if (it == ctx.params.end()) {
        std::printf("  FAIL: no param DNxHDCodecProfile\n");
        ++failures;
    } else {
        int found = 0;
        for (const auto& prop : it->second.props->props) {
            if (prop.first != kOfxParamPropChoiceOption && prop.first != kOfxParamPropChoiceLabelOption && prop.first != kOfxParamPropHint) continue;
            for (const std::string& v : prop.second.s) {
                if (v.find("DNxHR 4:4:4") != std::string::npos || v.find("DNxHR High Quality (1") != std::string::npos) {
                    std::printf("  %s: %s\n", prop.first.c_str(), v.c_str());
                    ++found;
                }
                if (v.find("12 bit") != std::string::npos || v.find("12-bit") != std::string::npos) {
                    std::printf("  FAIL: %s says 12 bit: %s\n", prop.first.c_str(), v.c_str());
                    ++failures;
                }
            }
        }
        if (found < 2) { std::printf("  FAIL: the hints of DNxHR 444 and HQX were not found\n"); ++failures; }
    }
    p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
    std::printf(failures ? "  FAIL (DNxHR hints)\n" : "  PASS (DNxHR hints)\n");
    return failures;
}

// Issue #136: libx265 with Alpha unchecked must never get a pixel format with alpha (yuva420p, which an 8-bit-only
// libx265 offers, fails with "Loaded libx265 does not support alpha layer encoding"). If the encoder has no format
// with the requested chroma and bit depth (e.g. MacPorts' x265 on arm64 is 8-bit only), the closest one is the
// format with the requested chroma (or more) and the highest bit depth.
// With Alpha checked, the encode must succeed: if libx265 lists yuva420p but can not open it (a libx265 without
// alpha support), alpha is dropped, with a warning in the persistent message.
int decodeFrames(const std::string& file, const std::function<void(const AVFrame*, int)>& check); // (below)
int testWriteFFmpegX265(const std::string& outFile, int W, int H, int prefCoding, int prefDepthIndex, bool alpha = false)
{
    static const int depths[] = { 8, 10, 12, 16 };
    static const int log2ChromaW[] = { 1, 1, 0 }; // YUV420, YUV422, YUV444
    static const int log2ChromaH[] = { 1, 0, 0 };
    const AVCodec* enc = avcodec_find_encoder_by_name("libx265");
    if (!enc) { std::printf("  SKIP: no libx265 encoder\n"); return 0; }
    // the expected bit depth: the highest one up to the requested one, among the Y'CbCr formats without alpha
    // that have at least the requested chroma resolution
    const AVPixelFormat* pixFmts = nullptr;
    const void* configs = nullptr;
    int nConfigs = 0;
    if (avcodec_get_supported_config(nullptr, enc, AV_CODEC_CONFIG_PIX_FORMAT, 0, &configs, &nConfigs) >= 0 && nConfigs > 0) {
        pixFmts = static_cast<const AVPixelFormat*>(configs); // terminated by AV_PIX_FMT_NONE
    }
    if (!pixFmts) { std::printf("  FAIL: no pixel formats for libx265\n"); return 1; }
    int expectedDepth = 0;
    bool listsAlpha = false; // libx265 lists a format with alpha and at least the requested chroma
    std::string formats;
    for (const AVPixelFormat* p = pixFmts; *p != AV_PIX_FMT_NONE; ++p) {
        const AVPixelFormat f = *p;
        const AVPixFmtDescriptor* d = av_pix_fmt_desc_get(f);
        formats += std::string(" ") + av_get_pix_fmt_name(f);
        if (d && (d->flags & AV_PIX_FMT_FLAG_ALPHA) && d->log2_chroma_w <= log2ChromaW[prefCoding] && d->log2_chroma_h <= log2ChromaH[prefCoding]) listsAlpha = true;
        if (!d || (d->flags & (AV_PIX_FMT_FLAG_ALPHA | AV_PIX_FMT_FLAG_RGB)) || d->nb_components < 3) continue;
        if (d->log2_chroma_w <= log2ChromaW[prefCoding] && d->log2_chroma_h <= log2ChromaH[prefCoding]) {
            expectedDepth = std::max(expectedDepth, std::min((int)d->comp[0].depth, depths[prefDepthIndex]));
        }
    }
    std::printf("  libx265 pixel formats:%s; expected bit depth %d\n", formats.c_str(), expectedDepth);

    WriterParams wp;
    wp.strings = { { "codecShortName", "libx265" } };
    wp.ints = { { "prefPixelCoding", prefCoding }, { "prefBitDepth", prefDepthIndex }, { "enableAlpha", alpha ? 1 : 0 } };
    gMessages.clear();
    if (testWriteFFmpeg(outFile, W, H, 3, wp)) {
        std::printf("  messages:\n%s", gMessages.c_str());
        return 1;
    }
    StreamInfo s;
    if (probeStream(outFile, &s)) return 1;
    int failures = 0;
    const AVPixFmtDescriptor* d = av_pix_fmt_desc_get(av_get_pix_fmt(s.pixFmt.c_str()));
    if (!d) { std::printf("  FAIL: unknown pix_fmt %s\n", s.pixFmt.c_str()); return 1; }
    if (alpha) {
        // the file was written; if alpha was dropped although libx265 lists a format with alpha, a warning says so.
        // Whether it was written is told by the decoded frames: the stream's pixel format is that of the base layer,
        // without the alpha layer (see FFmpegFile::decoderPixelFormat())
        bool written = false;
        decodeFrames(outFile, [&](const AVFrame* frame, int) {
            const AVPixFmtDescriptor* fd = av_pix_fmt_desc_get((AVPixelFormat)frame->format);
            written = written || (fd && (fd->flags & AV_PIX_FMT_FLAG_ALPHA));
        });
        // (#650: or the encoder opened with it but writes no alpha layer)
        const bool warned = (gMessages.find("can not write alpha") != std::string::npos) || (gMessages.find("writes no alpha layer") != std::string::npos);
        std::printf("  alpha %s, warning: %s\n", written ? "written" : "dropped", warned ? "yes" : "no");
        if (!written && listsAlpha && !warned) { std::printf("  FAIL: alpha was dropped without a warning:\n%s", gMessages.c_str()); ++failures; }
        if (written && warned) { std::printf("  FAIL: alpha was written, but a warning says that it was dropped\n"); ++failures; }
        std::printf(failures ? "  FAIL (libx265 with alpha)\n" : "  PASS (libx265 with alpha)\n");
        return failures;
    }
    if (d->flags & AV_PIX_FMT_FLAG_ALPHA) { std::printf("  FAIL: pix_fmt %s has alpha, Alpha is unchecked\n", s.pixFmt.c_str()); ++failures; }
    if (d->log2_chroma_w > log2ChromaW[prefCoding] || d->log2_chroma_h > log2ChromaH[prefCoding]) { std::printf("  FAIL: pix_fmt %s has less chroma than requested\n", s.pixFmt.c_str()); ++failures; }
    if ((int)d->comp[0].depth != expectedDepth) { std::printf("  FAIL: pix_fmt %s is not %d-bit\n", s.pixFmt.c_str(), expectedDepth); ++failures; }
    std::printf(failures ? "  FAIL (libx265 pixel format)\n" : "  PASS (libx265 pixel format)\n");
    return failures;
}

// The libx265 cases of #136 (above), in --pixfmt-choice: the pixel format that WriteFFmpeg chooses for libx265, with
// Alpha unchecked (Bit Depth 10 or 12: never a format with alpha, even with an 8-bit-only libx265) and checked
// (YUV420: the encode must succeed, even if libx265 lists yuva420p but was built without alpha support: then alpha is
// dropped, with a warning)
int testWriteFFmpegX265Formats(const std::string& outFile)
{
    const int W = 128, H = 128;
    int failures = 0;
    const struct { const char* label; int coding; int depth; } cases[] = {
        { "YUV422, 10 bit", 1, 1 }, { "YUV422, 12 bit", 1, 2 }, { "YUV420, 10 bit", 0, 1 }, { "YUV444, 10 bit", 2, 1 },
    };
    for (const auto& c : cases) {
        std::printf("==== WriteFFmpeg libx265 %s, no alpha: closest pixel format without alpha (issue #136) ====\n", c.label);
        failures += testWriteFFmpegX265(outFile + ".i136.mp4", W, H, c.coding, c.depth);
    }
    for (int depth = 0; depth < 3; ++depth) {
        std::printf("==== WriteFFmpeg libx265 YUV420, %d bit, alpha: encodes (issue #136) ====\n", depth == 0 ? 8 : (depth == 1 ? 10 : 12));
        failures += testWriteFFmpegX265(outFile + ".i136.mp4", W, H, 0, depth, /*alpha=*/true);
    }
    std::remove((outFile + ".i136.mp4").c_str());
    return failures;
}

// Issue #170: an uncompressed codec, written with the given settings, and read back.
struct UncompressedCase {
    const char* label;
    const char* ext;          // the file extension, which gives the container
    const char* codec;        // the codecShortName param (as in a saved project)
    int prefCoding;           // Pref. Pixel Coding: 0 YUV420, 1 YUV422, 2 YUV444, 3 RGB
    int prefDepth;            // Pref. Bit Depth: 0 8, 1 10, 2 12, 3 16
    bool alpha;               // Alpha checked, and the pattern has an alpha ramp
    const char* expectCodec;  // the codec that libavformat reads
    const char* expectTag;    // the codec tag, as av_fourcc_make_string() prints it
    const char* expectPixFmt; // the pixel format
    double tolerance;         // the largest difference of R, G, B, A with the pattern (ReadFFmpeg output)
    const char* expectMessage = nullptr; // a message that the plug-in must send (e.g. the codec was replaced)
    // a text that the persistent warning must contain after the render (e.g. the codec was replaced)
    const char* expectWarningAfterRender = nullptr;
    int quant = 255;          // the quantization of colorPattern(): 255 (the 8-bit grid), or 0 (values on no grid)
    int W = 64, H = 48;       // the size of the images
    bool expectBeginFailure = false; // beginSequenceRender must fail, with the error expectMessage, and write no file
};

int testUncompressed(const std::string& outFile, const UncompressedCase& c)
{
    const int N = 3;
    const int W = c.W, H = c.H;
    WriterParams wp;
    wp.strings = { { "codecShortName", c.codec } };
    wp.ints = { { "prefPixelCoding", c.prefCoding }, { "prefBitDepth", c.prefDepth }, { "enableAlpha", c.alpha ? 1 : 0 },
                { "inputPremult", 2 } }; // unpremultiplied: the pattern is written as is
    wp.pattern = c.alpha ? WriterParams::Pattern::eColorAlpha : WriterParams::Pattern::eColor;
    wp.patternQuant = c.quant;
    wp.expectBeginFailure = c.expectBeginFailure;
    wp.expectNoFile = c.expectBeginFailure;
    gMessages.clear();
    gWarningAfterRender.clear();
    if (testWriteFFmpeg(outFile, W, H, N, wp)) {
        std::printf("  messages:\n%s", gMessages.c_str());
        return 1;
    }
    int failures = 0;
    if (c.expectMessage && (gMessages.find(c.expectMessage) == std::string::npos)) {
        std::printf("  FAIL: no message \"%s\" in:\n%s", c.expectMessage, gMessages.c_str());
        ++failures;
    }
    if (c.expectBeginFailure) {
        std::printf(failures ? "  FAIL (%s)\n" : "  PASS (%s)\n", c.label);
        return failures;
    }
    if (c.expectWarningAfterRender && (gWarningAfterRender.find(c.expectWarningAfterRender) == std::string::npos)) {
        std::printf("  FAIL: the persistent warning after the render is \"%s\", it does not contain \"%s\"\n", gWarningAfterRender.c_str(),
                    c.expectWarningAfterRender);
        ++failures;
    }
    StreamInfo s;
    if (probeStream(outFile, &s)) return 1;
    if (s.codec != c.expectCodec) { std::printf("  FAIL: codec %s, expected %s\n", s.codec.c_str(), c.expectCodec); ++failures; }
    if (s.tag != c.expectTag) { std::printf("  FAIL: codec tag \"%s\", expected \"%s\"\n", s.tag.c_str(), c.expectTag); ++failures; }
    if (s.pixFmt != c.expectPixFmt) { std::printf("  FAIL: pix_fmt %s, expected %s\n", s.pixFmt.c_str(), c.expectPixFmt); ++failures; }
    if ((int)s.center.size() != N) { std::printf("  FAIL: %d frames decoded, expected %d\n", (int)s.center.size(), N); ++failures; }
    const AVPixFmtDescriptor* d = av_pix_fmt_desc_get(av_get_pix_fmt(s.pixFmt.c_str()));
    const bool yuv = d && !(d->flags & AV_PIX_FMT_FLAG_RGB) && d->nb_components >= 3;
    // the file has alpha (e.g. ARGB for RGB in QuickTime with an odd width): ReadFFmpeg gives RGBA, whose alpha must
    // be the pattern's (1 if the pattern is opaque)
    const bool readAlpha = c.alpha || (d && (d->flags & AV_PIX_FMT_FLAG_ALPHA));
    // (of these containers, only Matroska stores the range: the QuickTime 'colr' nclc atom has none, and NUT and AVI
    // have no color tags)
    if (yuv && (s.range != AVCOL_RANGE_MPEG) && (std::string(c.ext) == "mkv")) {
        std::printf("  FAIL: Y'CbCr is not tagged video range\n");
        ++failures;
    }
    // the matrix that the writer converts with (BT.601 in SD), in the 'colr' atom or the Matroska Colour element:
    // setColorTags() tags every Y'CbCr stream (#210), the v308, v408 and v410 encoders of FFmpeg < 9 included
    if (yuv && (s.space != AVCOL_SPC_SMPTE170M) && ((std::string(c.ext) == "mkv") || (std::string(c.ext) == "mov"))) {
        std::printf("  FAIL: Y'CbCr is not tagged with the BT.601 (SMPTE 170M) matrix\n");
        ++failures;
    }

    // ReadFFmpeg: RGBA output if the file has alpha, with no premultiplication
    OfxPlugin* p = findPlugin("fr.inria.openfx.ReadFFmpeg");
    if (!p) { std::printf("  FAIL: ReadFFmpeg not found\n"); return 1; }
    Effect ctx;
    if (loadAndDescribe(p, ctx, ctx, kOfxImageEffectContextReader) != 0) { std::printf("  FAIL: load/describe\n"); return 1; }
    const int optRGBA = choiceIndex(ctx, "outputComponents", "RGBA");
    if (optRGBA < 0) { std::printf("  FAIL: no RGBA option in outputComponents\n"); return 1; }
    setOverrideString(&ctx, kOfxImageEffectFileParamName, outFile);
    Effect inst;
    inst.delegate = &ctx;
    setInstanceProps(inst, W, H, N, kOfxImageEffectContextReader);
    if (!ok(p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr))) { std::printf("  FAIL: CreateInstance\n"); return 1; }
    instanceChanged(p, inst, kOfxImageEffectFileParamName);
    if (readAlpha) {
        setOverrideInt(&ctx, "outputComponents", optRGBA);
        setOverrideInt(&ctx, "filePremult", 2); // unpremultiplied
        setOverrideInt(&ctx, "outputPremult", 2);
    }
    Clip* out = ctx.clips.count(kOfxImageEffectOutputClipName) ? ctx.clips[kOfxImageEffectOutputClipName] : nullptr;
    if (!out) { std::printf("  FAIL: no Output clip\n"); return 1; }
    out->connected = true;
    const int outComps = readAlpha ? 4 : 3;
    setupClipImage(out, W, H, readAlpha ? kOfxImageComponentRGBA : kOfxImageComponentRGB, kOfxBitDepthFloat, true);
    { PropSet outArgs; OfxStatus cp = p->mainEntry(kOfxImageEffectActionGetClipPreferences, EH(inst), nullptr, PH(&outArgs)); if (!ok(cp)) { std::printf("  FAIL: getClipPreferences = %d\n", cp); return 1; } }
    float* fp = reinterpret_cast<float*>(out->buffer.data());
    double maxErr[4] = { 0., 0., 0., 0. };
    int worst[4][2] = { { 0, 0 }, { 0, 0 }, { 0, 0 }, { 0, 0 } };
    for (int t = 1; t <= N; ++t) {
        for (size_t i = 0; i < out->buffer.size() / sizeof(float); ++i) fp[i] = -1.f; // sentinel
        PropSet a = makeRenderInArgs((double)t, W, H);
        OfxStatus st = p->mainEntry(kOfxImageEffectActionRender, EH(inst), PH(&a), nullptr);
        if (!ok(st)) { std::printf("  FAIL: read render frame %d = %d\n", t, st); ++failures; continue; }
        double frameErr = 0.;
        for (int r = 0; r < H; ++r) {
            for (int x = 0; x < W; ++x) {
                float e[4];
                colorPattern(x, r, t, W, H, c.alpha, e, c.quant);
                const float* v = &fp[((size_t)r * W + x) * outComps];
                for (int k = 0; k < outComps; ++k) {
                    const double err = std::fabs((double)v[k] - (double)e[k]);
                    if (!(err <= maxErr[k])) { maxErr[k] = err; worst[k][0] = x; worst[k][1] = r; } // (NaN is the largest)
                    if (!(err <= frameErr)) frameErr = err;
                }
            }
        }
        std::printf("  frame %d: largest difference (x 255) %.3f\n", t, frameErr * 255);
    }
    p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
    p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
    std::printf("  ReadFFmpeg: largest difference with the pattern (x 255): R %.3f at (%d,%d), G %.3f at (%d,%d), B %.3f at (%d,%d)",
                maxErr[0] * 255, worst[0][0], worst[0][1], maxErr[1] * 255, worst[1][0], worst[1][1], maxErr[2] * 255, worst[2][0], worst[2][1]);
    if (readAlpha) std::printf(", A %.3f at (%d,%d)", maxErr[3] * 255, worst[3][0], worst[3][1]);
    std::printf(" (tolerance %.3f)\n", c.tolerance * 255);
    for (int k = 0; k < outComps; ++k) {
        if (!(maxErr[k] <= c.tolerance)) { std::printf("  FAIL: component %d differs by %g\n", k, maxErr[k]); ++failures; }
    }
    std::remove(outFile.c_str());
    std::printf(failures ? "  FAIL (%s)\n" : "  PASS (%s)\n", c.label);
    return failures;
}

// A Fixed output format whose PAR is 0 (the range of the PAR param starts at 0): the PAR is invalid, and is
// replaced by 1. Before, the RoD had a width of 0 (the format was multiplied by the PAR), and beginSequenceRender
// divided by the PAR (0/0 = NaN, converted to int) (PR #174).
int testWriterFormatPar0()
{
    OfxPlugin* p = findPlugin("fr.inria.openfx.WriteFFmpeg");
    if (!p) { std::printf("  FAIL: WriteFFmpeg not found\n"); return 1; }
    Effect ctx;
    if (loadAndDescribe(p, ctx, ctx, kOfxImageEffectContextWriter) != 0) { std::printf("  FAIL: load/describe\n"); return 1; }
    if (!ctx.params.count("formatType") || !ctx.params.count(kNatronParamFormatSize) || !ctx.params.count(kNatronParamFormatPar)) {
        std::printf("  FAIL: no formatType, %s or %s param\n", kNatronParamFormatSize, kNatronParamFormatPar);
        return 1;
    }
    setOverrideString(&ctx, kOfxImageEffectFileParamName, "/tmp/ofx_render_test_par0.mov");
    setOverrideInt(&ctx, "formatType", 2); // Fixed
    if (ctx.params.count("clipToRoD")) setOverrideInt(&ctx, "clipToRoD", 0);
    ctx.params[kNatronParamFormatSize].hasOv = true;
    ctx.params[kNatronParamFormatSize].ov.i = { 64, 48 };
    ctx.params[kNatronParamFormatPar].hasOv = true;
    ctx.params[kNatronParamFormatPar].ov.d = { 0. };
    Effect inst;
    inst.delegate = &ctx;
    setInstanceProps(inst, 128, 128, 3, kOfxImageEffectContextWriter);
    if (!ok(p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr))) { std::printf("  FAIL: CreateInstance\n"); return 1; }
    PropSet a; OfxPropertySetHandle ap = PH(&a);
    pSetDouble(ap, kOfxPropTime, 0, 1.);
    double rs[2] = { 1., 1. }; pSetDoubleN(ap, kOfxImageEffectPropRenderScale, 2, rs);
    PropSet o;
    OfxStatus st = p->mainEntry(kOfxImageEffectActionGetRegionOfDefinition, EH(inst), PH(&a), PH(&o));
    double rod[4] = { -1., -1., -1., -1. };
    pGetDoubleN(PH(&o), kOfxImageEffectPropRegionOfDefinition, 4, rod);
    std::printf("  status=%d RoD=%g,%g,%g,%g\n", st, rod[0], rod[1], rod[2], rod[3]);
    p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
    p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
    if (!ok(st) || rod[0] != 0. || rod[1] != 0. || rod[2] != 64. || rod[3] != 48.) {
        std::printf("  FAIL: expected the RoD 0,0,64,48 (the PAR of 0 is replaced by 1)\n");
        return 1;
    }
    std::printf("  PASS\n");
    return 0;
}

// #398: beginSequenceRender (which may be called on a render thread) must not set the params, even if the Codec param
// does not name the codec of the codecShortName param (a host that sets the params after kOfxActionCreateInstance and
// calls no kOfxActionInstanceChanged before the render, e.g. a command-line renderer): it encodes with the codec
// that codecShortName names (mpeg4, while the Codec param is ProRes 4444), or the rawvideo that replaces a missing
// encoder (a project saved with v308, if this FFmpeg has no v308 encoder: rawvideo, with the v308 tag in QuickTime).
int testWriteFFmpegCodecNotSetInBegin(const std::string& outFile, int W, int H, int nFrames)
{
    int failures = 0;
    struct Case {
        const char* label;
        const char* codecShortName;
        const char* codec; // that the stream must have
        const char* tag;   // if not null, that the stream must have
    };
    std::vector<Case> cases = { { "codecShortName mpeg4, Codec ProRes 4444", "mpeg4", "mpeg4", nullptr } };
    if (!avcodec_find_encoder_by_name("v308")) {
        cases.push_back({ "codecShortName v308 (missing encoder), Codec ProRes 4444", "v308", "rawvideo", "v308" });
    } else {
        std::printf("  SKIP: codecShortName v308: this FFmpeg has a v308 encoder (FFmpeg 9 removed it)\n");
    }
    for (const Case& c : cases) {
        WriterParams wp;
        wp.stringsAfterCreate = { { "codecShortName", c.codecShortName } };
        wp.expectNoParamSetInRender = true;
        std::printf("  -- %s\n", c.label);
        if (testWriteFFmpeg(outFile, W, H, nFrames, wp)) {
            ++failures;
            continue;
        }
        StreamInfo info;
        if (probeStream(outFile, &info)) {
            ++failures;
            continue;
        }
        if ((info.codec != c.codec) || (c.tag && (info.tag != c.tag))) {
            std::printf("  FAIL: codec %s, tag %s; expected %s, %s\n", info.codec.c_str(), info.tag.c_str(), c.codec, c.tag ? c.tag : "any");
            ++failures;
        }
    }
    std::remove(outFile.c_str());
    std::printf(failures ? "  FAIL (params set in beginSequenceRender)\n" : "  PASS (no param set in beginSequenceRender)\n");
    return failures;
}

// #398: a project saved with the missing v308 encoder, whose Codec index is already the one of rawvideo (e.g. saved
// by a build whose menu has rawvideo at that index). The first main thread action (kOfxActionInstanceChanged) must
// replace the codec (codecShortName rawvideo, Pref. Pixel Coding 4:4:4), as for any other index: else the
// replacement would stay pending, and the Pref. params that the user edits would have no effect.
int testWriteFFmpegMissingCodecAtRawvideoIndex(const std::string& outFile)
{
    if (avcodec_find_encoder_by_name("v308")) {
        std::printf("  SKIP: this FFmpeg has a v308 encoder (FFmpeg 9 removed it)\n");
        return 0;
    }
    OfxPlugin* p = findPlugin("fr.inria.openfx.WriteFFmpeg");
    if (!p) { std::printf("  FAIL: WriteFFmpeg not found\n"); return 1; }
    Effect ctx;
    if (loadAndDescribe(p, ctx, ctx, kOfxImageEffectContextWriter) != 0) { std::printf("  FAIL: load/describe\n"); return 1; }
    setOverrideString(&ctx, kOfxImageEffectFileParamName, outFile);
    Effect inst;
    inst.delegate = &ctx;
    setInstanceProps(inst, 64, 48, 3, kOfxImageEffectContextWriter);
    if (!ok(p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr))) { std::printf("  FAIL: CreateInstance\n"); return 1; }
    int failures = 0;
    const int rawvideo = choiceIndex(ctx, "codec", "Uncompressed RGB or Y'CbCr");
    if (rawvideo < 0) {
        std::printf("  FAIL: no rawvideo in the Codec menu\n");
        ++failures;
    } else {
        // the params of the project, set after kOfxActionCreateInstance (which checks the codec)
        setOverrideInt(&ctx, "codec", rawvideo);
        setOverrideString(&ctx, "codecShortName", "v308");
        setOverrideInt(&ctx, "prefPixelCoding", 0); // 4:2:0
        instanceChanged(p, inst, "prefBitDepth");
        const ParamRec& shortName = ctx.params["codecShortName"];
        const ParamRec& coding = ctx.params["prefPixelCoding"];
        const std::string name = shortName.ov.s.empty() ? std::string() : shortName.ov.s[0];
        const int c = coding.ov.i.empty() ? -1 : coding.ov.i[0];
        std::printf("  after kOfxActionInstanceChanged: codecShortName %s, prefPixelCoding %d\n", name.c_str(), c);
        if ((name != "rawvideo") || (c != 2)) {
            std::printf("  FAIL: expected codecShortName rawvideo and prefPixelCoding 2 (YUV444): the replacement of v308 was not set\n");
            ++failures;
        }
    }
    p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
    p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
    std::printf(failures ? "  FAIL (v308 at the rawvideo index)\n" : "  PASS (v308 at the rawvideo index: replaced on the main thread)\n");
    return failures;
}

// #137: the file param at a frame may name the open file through another path (a symbolic link, as /tmp
// and /private/tmp on macOS, "." components, a "file:" url, or another case on Windows): it is encoded.
// Another file is still an error.
int testWriteFFmpegSameFile(const std::string& outFile, int W, int H, int nFrames)
{
    namespace fs = std::filesystem;
    const fs::path out = fs::absolute(fs::path(outFile));
    const std::string dir = out.parent_path().string();
    const std::string base = out.filename().string();
    int failures = 0;
    std::vector<std::pair<std::string, std::string>> aliases; // (description, path of outFile)
    aliases.push_back({ "\".\" component", dir + "/./" + base });
    aliases.push_back({ "\"..\" component", dir + "/../" + out.parent_path().filename().string() + "/" + base });
    aliases.push_back({ "\"file:\" url", "file:" + out.string() });
#ifdef _WIN32
    {
        std::string upper = out.string();
        for (char& c : upper) c = (char)std::toupper((unsigned char)c);
        aliases.push_back({ "other case", upper });
    }
#else
    // a symbolic link to the directory, as /tmp -> /private/tmp on macOS
    const std::string link = out.string() + ".lnk";
    std::error_code ec;
    fs::remove(link, ec);
    fs::create_directory_symlink(".", link, ec);
    if (ec) { std::printf("  FAIL: symlink %s: %s\n", link.c_str(), ec.message().c_str()); return 1; }
    aliases.push_back({ "symbolic link to the directory", link + "/" + base });
    if (fs::is_symlink("/tmp", ec) && (fs::canonical("/tmp", ec) == fs::path("/private/tmp"))) {
        // macOS: the file is written through /tmp, and rendered through /private/tmp, and vice versa.
        // A unique name, since several test runs may share the machine.
        char tmpTemplate[] = "/tmp/ofx_render_test_i137_XXXXXX.mov";
        const int tmpFd = mkstemps(tmpTemplate, 4);
        if (tmpFd < 0) {
            std::printf("  FAIL: mkstemps %s: %s\n", tmpTemplate, std::strerror(errno));
            fs::remove(link, ec);
            return 1;
        }
        close(tmpFd);
        const std::string tmp = tmpTemplate;
        WriterParams wp;
        wp.renderFile = "/private" + tmp;
        std::printf("  -- %s, then %s\n", tmp.c_str(), wp.renderFile.c_str());
        failures += testWriteFFmpeg(tmp, W, H, nFrames, wp) || testReadFFmpeg(tmp, W, H, nFrames);
        wp.renderFile = tmp;
        std::printf("  -- %s, then %s\n", ("/private" + tmp).c_str(), tmp.c_str());
        failures += testWriteFFmpeg("/private" + tmp, W, H, nFrames, wp) || testReadFFmpeg(tmp, W, H, nFrames);
        std::remove(tmp.c_str());
    }
#endif
    for (const auto& a : aliases) {
        WriterParams wp;
        wp.renderFile = a.second;
        std::printf("  -- %s: %s\n", a.first.c_str(), a.second.c_str());
        failures += testWriteFFmpeg(outFile, W, H, nFrames, wp) || testReadFFmpeg(outFile, W, H, nFrames);
    }
    // (#140 also had a hard link to the open file, made during the render: WriteFFmpeg now writes the movie to a
    // temporary file, which is renamed to the file at endSequenceRender, so the file does not exist during the render.)
#ifndef _WIN32
    // #140: another case of the file name on a case-insensitive file system (macOS, by default): the same file
    {
        const std::string probe = out.string() + ".caseprobe";
        std::string probeUpper = probe;
        for (size_t i = probe.size() - std::strlen("caseprobe"); i < probe.size(); ++i) probeUpper[i] = (char)std::toupper((unsigned char)probe[i]);
        std::FILE* f = std::fopen(probe.c_str(), "wb");
        if (f) std::fclose(f);
        std::error_code ec2;
        const bool caseInsensitive = fs::exists(probeUpper, ec2);
        fs::remove(probe, ec2);
        if (caseInsensitive) {
            std::string upper = base;
            for (char& c : upper) c = (char)std::toupper((unsigned char)c);
            WriterParams wp;
            wp.renderFile = dir + "/" + upper;
            std::printf("  -- other case, on a case-insensitive file system: %s\n", wp.renderFile.c_str());
            failures += testWriteFFmpeg(outFile, W, H, nFrames, wp) || testReadFFmpeg(outFile, W, H, nFrames);
        }
    }
#endif
    {
        WriterParams wp;
        wp.renderFile = out.string() + ".other.mov";
        wp.expectRenderFailure = true;
        std::printf("  -- another file: %s\n", wp.renderFile.c_str());
        failures += testWriteFFmpeg(outFile, W, H, nFrames, wp);
        std::remove(wp.renderFile.c_str());
    }
#ifndef _WIN32
    fs::remove(link, ec);
    // #140: a symbolic link in the path of the open file is retargeted during the render: the frames rendered through
    // the directory where the file is (the target of the link at beginSequenceRender) are still the same file
    {
        const fs::path d1 = out.string() + ".d1", d2 = out.string() + ".d2", dirLink = out.string() + ".dlnk";
        fs::remove_all(d1, ec);
        fs::remove_all(d2, ec);
        fs::remove(dirLink, ec);
        fs::create_directory(d1, ec);
        fs::create_directory(d2, ec);
        fs::create_directory_symlink(d1, dirLink, ec);
        if (ec) { std::printf("  FAIL: symlink %s: %s\n", dirLink.string().c_str(), ec.message().c_str()); return 1; }
        {
            // testWriteFFmpeg() checks that the file that it was given (in d2 after the render) is not empty: another
            // file there; testReadFFmpeg() then reads the movie in d1
            std::FILE* f = std::fopen((d2 / base).string().c_str(), "wb");
            if (f) {
                std::fputs("not the movie", f);
                std::fclose(f);
            }
        }
        WriterParams wp;
        wp.renderFile = (d1 / base).string();
        wp.beforeSecondFrame = [&]() {
            std::error_code e;
            fs::remove(dirLink, e);
            fs::create_directory_symlink(d2, dirLink, e);
        };
        std::printf("  -- %s, the link retargeted to %s after the first frame, then %s\n", (dirLink / base).string().c_str(), d2.string().c_str(), wp.renderFile.c_str());
        failures += testWriteFFmpeg((dirLink / base).string(), W, H, nFrames, wp) || testReadFFmpeg(wp.renderFile, W, H, nFrames);
        fs::remove(dirLink, ec);
        fs::remove_all(d1, ec);
        fs::remove_all(d2, ec);
    }
    // #140: dir/lnk/../file, where lnk is a link to a directory elsewhere, is lexically dir/file, but it is another file
    {
        const fs::path other = out.string() + ".d3", sub = other / "sub", subLink = out.string() + ".sublnk";
        fs::remove_all(other, ec);
        fs::remove(subLink, ec);
        fs::create_directories(sub, ec);
        fs::create_directory_symlink(sub, subLink, ec);
        if (ec) { std::printf("  FAIL: symlink %s: %s\n", subLink.string().c_str(), ec.message().c_str()); return 1; }
        WriterParams wp;
        wp.renderFile = subLink.string() + "/../" + base;
        wp.expectRenderFailure = true;
        std::printf("  -- another file, lexically the same: %s\n", wp.renderFile.c_str());
        failures += testWriteFFmpeg(outFile, W, H, nFrames, wp);
        fs::remove(subLink, ec);
        fs::remove_all(other, ec);
    }
#endif
    std::remove(outFile.c_str());
    return failures ? 1 : 0;
}

// #267: FFmpeg's dnxhd encoder stores the qscale of each macroblock in a uint8_t (libavcodec/dnxhdenc.h:101), and its
// default qmax is 1024: on binary RGB noise in DNxHR 444, rate control picks a qscale above 255, which wraps, and
// libavcodec aborts (put_bits.h assertion), which kills the host (this test). WriteFFmpeg limits qmax to 256: the
// frames must encode, or fail with "Cannot encode frame". Run by itself (--dnxhr444-noise), so that an abort only
// fails this test.
int testDNxHR444Noise(const std::string& outFile)
{
    std::printf("==== WriteFFmpeg DNxHR 444, binary RGB noise: no abort in FFmpeg's encoder (issue #267) ====\n");
    WriterParams wp;
    wp.strings = { { "codecShortName", "dnxhd" } };
    wp.ints = { { "DNxHDCodecProfile", 0 } }; // DNxHR 444
    // relies on WriteFFmpeg writing DNxHR 444 as gbrp10: in yuv444p10, this noise only needs a qscale of about 35
    wp.pattern = WriterParams::Pattern::eBinaryNoise;
    wp.allowEncodeFailure = true;
    const int failures = testWriteFFmpeg(outFile, 256, 120, 2, wp); // 256x120: the smallest DNxHR size
    std::remove(outFile.c_str());
    return failures;
}

// Gives the R/G/B/A checkboxes whose kOfxParamPropSecret the plug-in did not set the default of the spec, 0 (visible:
// ofxParam.h, kOfxParamPropSecret, "Default - 0"). The test host fails when a plug-in reads an unset property.
void setDefaultCheckboxesSecret(Effect& ctx)
{
    for (const char* name : { kNatronOfxParamProcessR, kNatronOfxParamProcessG, kNatronOfxParamProcessB, kNatronOfxParamProcessA }) {
        auto it = ctx.params.find(name);
        if ((it != ctx.params.end()) && !it->second.props->props.count(kOfxParamPropSecret)) {
            pSetInt(PH(it->second.props), kOfxParamPropSecret, 0, 0);
        }
    }
}

// A writer instance (WriteFFmpeg by default) that the tests of #288, #289, #292, #294 and #251 render several times, as
// Natron renders a Write node: beginSequenceRender, the frames (maybe on several threads), endSequenceRender. The
// source image is a constant mid-gray, written once, so that concurrent renders only read it.
class WriterSession {
public:
    WriterSession() = default;
    WriterSession(const WriterSession&) = delete;
    WriterSession& operator=(const WriterSession&) = delete;
    ~WriterSession()
    {
        if (_created) {
            _p->mainEntry(kOfxActionDestroyInstance, EH(_inst), nullptr, nullptr);
        }
        if (_p) {
            _p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
        }
    }

    // The instance (Writer context) of the plug-in pluginId, with the params of wp (strings, ints and doubles only); 0
    // if it was created.
    int create(const std::string& outFile, int W, int H, int nFrames, const WriterParams& wp,
               const char* pluginId = "fr.inria.openfx.WriteFFmpeg")
    {
        _W = W;
        _H = H;
        OfxPlugin* p = findPlugin(pluginId);
        if (!p) { std::printf("  FAIL: %s not found\n", pluginId); return 1; }
        if (loadAndDescribe(p, _ctx, _ctx, kOfxImageEffectContextWriter) != 0) { std::printf("  FAIL: load/describe\n"); return 1; }
        _p = p;
        if (applyParams(_ctx, outFile, wp)) return 1;
        _inst.delegate = &_ctx;
        setInstanceProps(_inst, W, H, nFrames, kOfxImageEffectContextWriter);
        if (!ok(p->mainEntry(kOfxActionCreateInstance, EH(_inst), nullptr, nullptr))) { std::printf("  FAIL: CreateInstance\n"); return 1; }
        _created = true;
        setDefaultCheckboxesSecret(_ctx);
        _src = _ctx.clips.count(kOfxImageEffectSimpleSourceClipName) ? _ctx.clips[kOfxImageEffectSimpleSourceClipName] : nullptr;
        if (!_src) { std::printf("  FAIL: no Source clip\n"); return 1; }
        _src->connected = true;
        setupClipImage(_src, W, H, kOfxImageComponentRGBA, kOfxBitDepthFloat, true);
        // (a clip instance property that every host sets, which GenericWriter's changedClip() reads, #548)
        pSetDouble(PH(&_src->props), kOfxImageEffectPropFrameRate, 0, 24.);
        std::fill(reinterpret_cast<float*>(_src->buffer.data()), reinterpret_cast<float*>(_src->buffer.data()) + (size_t)W * H * 4, 0.5f);
        if (_ctx.clips.count(kOfxImageEffectOutputClipName)) {
            Clip* o = _ctx.clips[kOfxImageEffectOutputClipName];
            o->connected = false;
            setupClipImage(o, W, H, kOfxImageComponentRGBA, kOfxBitDepthFloat, true);
            pSetInt(PH(&o->props), kOfxImageClipPropConnected, 0, 0);
        }
        (void)clipPreferences(); // (its status is not checked, as before)
        return 0;
    }

    // kOfxImageEffectActionGetClipPreferences, as a host calls it after a change of the clips
    OfxStatus clipPreferences()
    {
        PropSet outArgs;
        return _p->mainEntry(kOfxImageEffectActionGetClipPreferences, EH(_inst), nullptr, PH(&outArgs));
    }

    void setFps(double fps)
    {
        _ctx.params["fps"].hasOv = true;
        _ctx.params["fps"].ov.d = { fps };
    }

    void setInt(const char* name, int value) { setOverrideInt(&_ctx, name, value); }

    void setString(const char* name, const std::string& value) { setOverrideString(&_ctx, name, value); }

    void setFilename(const std::string& file) { setOverrideString(&_ctx, kOfxImageEffectFileParamName, file); }

    // the params (and clips) of the instance
    Effect& context() { return _ctx; }

    // Sets the choice param name to the option whose label is label; false if there is no such option.
    bool setChoice(const char* name, const char* label)
    {
        const int i = choiceIndex(_ctx, name, label);
        if (i < 0) { std::printf("  FAIL: no option \"%s\" in param %s\n", label, name); return false; }
        setOverrideInt(&_ctx, name, i);
        return true;
    }

    // the RGBA float pixels of the source image (W x H)
    float* sourcePixels() { return reinterpret_cast<float*>(_src->buffer.data()); }

    // kOfxActionInstanceChanged on the param or clip name (a user edit), as the host calls it on its main thread
    OfxStatus instanceChanged(const char* type, const char* name, const char* reason = kOfxChangeUserEdited) { return ::instanceChanged(_p, _inst, name, reason, type); }

    // kOfxActionSyncPrivateData, as the host calls it before it saves the project
    OfxStatus syncPrivateData() { return _p->mainEntry(kOfxActionSyncPrivateData, EH(_inst), nullptr, nullptr); }

    // the field order of the source clip, e.g. kOfxImageFieldLower for an interlaced input
    void setSourceFieldOrder(const char* fieldOrder) { pSetString(PH(&_src->props), kOfxImageClipPropFieldOrder, 0, fieldOrder); }

    // the pixel aspect ratio of the source clip and of its image
    void setSourcePar(double par)
    {
        pSetDouble(PH(&_src->props), kOfxImagePropPixelAspectRatio, 0, par);
        pSetDouble(PH(&_src->image), kOfxImagePropPixelAspectRatio, 0, par);
    }

    // the source clip, e.g. to change its premultiplication or frame rate before instanceChanged(kOfxTypeClip, ...)
    Clip& source() { return *_src; }
    // the output clip (not connected unless a test connects it), or nullptr
    Clip* output() { return _ctx.clips.count(kOfxImageEffectOutputClipName) ? _ctx.clips[kOfxImageEffectOutputClipName] : nullptr; }

    // kOfxPropIsInteractive in the next begin() and end() (default 0)
    void setInteractive(bool interactive) { _interactive = interactive; }

    // the next end()s without kOfxImageEffectPropFrameRange and kOfxImageEffectPropFrameStep (default: with them)
    void setEndWithoutFrameRange(bool without) { _endWithoutFrameRange = without; }

    OfxStatus begin(int nFrames, double renderScale = 1.) { return sequenceAction(kOfxImageEffectActionBeginSequenceRender, 1., nFrames, 1., renderScale); }
    OfxStatus end(int nFrames, double renderScale = 1.) { return sequenceAction(kOfxImageEffectActionEndSequenceRender, 1., nFrames, 1., renderScale); }
    // the same with the host's frame range and frame step
    OfxStatus begin(double first, double last, double step) { return sequenceAction(kOfxImageEffectActionBeginSequenceRender, first, last, step); }
    OfxStatus end(double first, double last, double step) { return sequenceAction(kOfxImageEffectActionEndSequenceRender, first, last, step); }

    // the project size, offset and pixel aspect ratio (kOfxImageEffectPropProjectSize, ...), in canonical coordinates
    void setProject(const OfxPointD& size, const OfxPointD& offset, double par)
    {
        OfxPropertySetHandle ep = PH(&_inst.props);
        const double sz[2] = { size.x, size.y };
        const double off[2] = { offset.x, offset.y };
        pSetDoubleN(ep, kOfxImageEffectPropProjectSize, 2, sz);
        pSetDoubleN(ep, kOfxImageEffectPropProjectExtent, 2, sz);
        pSetDoubleN(ep, kOfxImageEffectPropProjectOffset, 2, off);
        pSetDouble(ep, kOfxImageEffectPropProjectPixelAspectRatio, 0, par);
    }

    // May be called concurrently. renderScale: if not 0, the render scale (else makeRenderInArgs()'s)
    OfxStatus render(double t, double renderScale = 0.)
    {
        PropSet a = makeRenderInArgs(t, _W, _H);
        if (renderScale != 0.) {
            double rs[2] = { renderScale, renderScale };
            pSetDoubleN(PH(&a), kOfxImageEffectPropRenderScale, 2, rs);
        }
        return _p->mainEntry(kOfxImageEffectActionRender, EH(_inst), PH(&a), nullptr);
    }

    // the render at time t of the render window win (e.g. the output RoD, which is the input RoD of a writer with Clip
    // To RoD, as Natron asks it), for the view; planes: the planes to render (kOfxImageEffectPropRenderPlanes), if
    // not the colour plane
    OfxStatus render(double t, const OfxRectI& win, int view = 0, const std::vector<std::string>& planes = {})
    {
        PropSet a = makeRenderInArgs(t, _W, _H);
        for (int i = 0; i < (int)planes.size(); ++i) {
            pSetString(PH(&a), kOfxImageEffectPropRenderPlanes, i, planes[i].c_str());
        }
        const int w[4] = { win.x1, win.y1, win.x2, win.y2 };
        pSetIntN(PH(&a), kOfxImageEffectPropRenderWindow, 4, w);
        pSetInt(PH(&a), kFnOfxImageEffectPropView, 0, view);
        return _p->mainEntry(kOfxImageEffectActionRender, EH(_inst), PH(&a), nullptr);
    }

    // kOfxImageEffectActionGetRegionOfDefinition at time 1, the given render scale, and the view; rod: if not null, the
    // RoD
    OfxStatus regionOfDefinition(double renderScale, OfxRectD* rod = nullptr, int view = 0)
    {
        PropSet a;
        pSetDouble(PH(&a), kOfxPropTime, 0, 1.);
        double rs[2] = { renderScale, renderScale };
        pSetDoubleN(PH(&a), kOfxImageEffectPropRenderScale, 2, rs);
        pSetInt(PH(&a), kFnOfxImageEffectPropView, 0, view);
        PropSet o;
        const OfxStatus st = _p->mainEntry(kOfxImageEffectActionGetRegionOfDefinition, EH(_inst), PH(&a), PH(&o));
        if (rod) {
            const auto& v = o.props[kOfxImageEffectPropRegionOfDefinition].d;
            *rod = (v.size() == 4) ? OfxRectD { v[0], v[1], v[2], v[3] } : OfxRectD { 0., 0., 0., 0. };
        }
        return st;
    }

    // the isIdentity action at time 1, view 0, over a window of the image at that render scale
    OfxStatus isIdentity(double renderScale)
    {
        PropSet a;
        pSetDouble(PH(&a), kOfxPropTime, 0, 1.);
        double rs[2] = { renderScale, renderScale };
        pSetDoubleN(PH(&a), kOfxImageEffectPropRenderScale, 2, rs);
        pSetString(PH(&a), kOfxImageEffectPropFieldToRender, 0, kOfxImageFieldNone);
        int win[4] = { 0, 0, 2, 1 };
        pSetIntN(PH(&a), kOfxImageEffectPropRenderWindow, 4, win);
        pSetInt(PH(&a), kFnOfxImageEffectPropView, 0, 0);
        PropSet o;
        return _p->mainEntry(kOfxImageEffectActionIsIdentity, EH(_inst), PH(&a), PH(&o));
    }

    // begin, render each frame in order, end: 0 if all succeeded
    int renderAll(int nFrames)
    {
        OfxStatus st = begin(nFrames);
        if (!ok(st)) { std::printf("  FAIL: beginSequenceRender = %d (error: \"%s\")\n", st, persistentError().c_str()); return 1; }
        int failures = 0;
        for (int t = 1; t <= nFrames; ++t) {
            st = render(t);
            if (!ok(st)) { std::printf("  FAIL: render frame %d = %d (error: \"%s\")\n", t, st, persistentError().c_str()); ++failures; }
        }
        st = end(nFrames);
        if (!ok(st)) { std::printf("  FAIL: endSequenceRender = %d (error: \"%s\")\n", st, persistentError().c_str()); ++failures; }
        return failures ? 1 : 0;
    }

private:
    OfxStatus sequenceAction(const char* action, double first, double last, double step, double renderScale = 1.)
    {
        PropSet a;
        OfxPropertySetHandle ap = PH(&a);
        if (!_endWithoutFrameRange || std::strcmp(action, kOfxImageEffectActionEndSequenceRender)) {
            double fr[2] = { first, last };
            pSetDoubleN(ap, kOfxImageEffectPropFrameRange, 2, fr);
            pSetDouble(ap, kOfxImageEffectPropFrameStep, 0, step);
        }
        pSetInt(ap, kOfxPropIsInteractive, 0, _interactive ? 1 : 0);
        double rs[2] = { renderScale, renderScale };
        pSetDoubleN(ap, kOfxImageEffectPropRenderScale, 2, rs);
        pSetInt(ap, kOfxImageEffectPropSequentialRenderStatus, 0, 1);
        pSetInt(ap, kOfxImageEffectPropInteractiveRenderStatus, 0, 0);
        pSetInt(ap, kFnOfxImageEffectPropView, 0, 0);
        return _p->mainEntry(action, EH(_inst), ap, nullptr);
    }

    OfxPlugin* _p = nullptr;
    Effect _ctx;
    Effect _inst;
    Clip* _src = nullptr;
    int _W = 0;
    int _H = 0;
    bool _created = false;
    bool _interactive = false;
    bool _endWithoutFrameRange = false;
};

// #289: render a movie, then on the same instance a beginSequenceRender that fails in the settings of the video
// stream (setFailure(true)), then endSequenceRender, which Natron 2.5 called after a failed beginSequenceRender: it used to
// write the trailer of a file whose header was never written (av_write_trailer() with a NULL AVIOContext), which
// crashed. Then a render with setFailure(false) must work again (not "Another render is currently active").
int testWriteFFmpegBeginFailure(const std::string& outFile, int W, int H, const WriterParams& wp,
                                const std::function<void(WriterSession&, bool)>& setFailure, const char* expectedError)
{
    const int N = 2;
    std::remove(outFile.c_str());
    WriterSession s;
    if (s.create(outFile, W, H, N, wp)) return 1;
    int failures = 0;
    int nFrames = 0, nIFrames = 0;
    setFailure(s, false);
    if (s.renderAll(N) || probeVideoFrames(outFile, &nFrames, &nIFrames) || (nFrames != N)) {
        std::printf("  FAIL: the first render (%d frames written)\n", nFrames);
        return 1;
    }
    setFailure(s, true);
    OfxStatus st = s.begin(N);
    const std::string error = persistentError();
    if (ok(st) || (error.find(expectedError) == std::string::npos)) {
        std::printf("  FAIL: beginSequenceRender = %d, expected a failure with \"%s\" (error: \"%s\")\n", st, expectedError, error.c_str());
        ++failures;
    }
    st = s.end(N); // crashed in av_write_trailer() (#289)
    std::printf("  failed beginSequenceRender (\"%s\"), then endSequenceRender = %d: no crash\n", error.c_str(), st);
    setFailure(s, false);
    nFrames = 0;
    if (s.renderAll(N) || probeVideoFrames(outFile, &nFrames, &nIFrames) || (nFrames != N)) {
        std::printf("  FAIL: the render after the failed one (%d frames written)\n", nFrames);
        ++failures;
    }
    std::remove(outFile.c_str());
    if (!failures) std::printf("  PASS\n");
    return failures;
}

int testWriteFFmpegBeginFailures(const std::string& outFile)
{
    int failures = 0;
    std::printf("==== WriteFFmpeg, render, then interlaced input: beginSequenceRender fails, endSequenceRender does not crash (issue #289) ====\n");
    failures += testWriteFFmpegBeginFailure(outFile + ".i289-interlaced.mov", 128, 128, WriterParams(),
                                            [](WriterSession& s, bool fail) { s.setSourceFieldOrder(fail ? kOfxImageFieldLower : kOfxImageFieldNone); },
                                            "The input is interlaced, and the Field Order is Progressive");
    std::printf("==== WriteFFmpeg DNxHD 720p, render in 220x at 60 fps, then 36 (1080p only) at 25 fps: beginSequenceRender fails, endSequenceRender does not crash (issue #289) ====\n");
    WriterParams dnxhd;
    dnxhd.strings = { { "codecShortName", "dnxhd" } };
    // DNxHD 220x (CID 1250 in 720p), then DNxHD 36 (CID 1253 is 1920x1080 only, #305)
    failures += testWriteFFmpegBeginFailure(outFile + ".i289-dnxhd.mov", 1280, 720, dnxhd,
                                            [](WriterSession& s, bool fail) {
                                                s.setInt("DNxHDCodecProfile", fail ? 9 : 6);
                                                s.setFps(fail ? 25. : 60.);
                                            },
                                            "is only available in 1920x1080");
    // the failure is in avcodec_open2(), after the format context and the stream were allocated, which the cleanup of
    // beginSequenceRender frees
    std::printf("==== WriteFFmpeg DNxHD 720p, render in 220x at 60 fps, then with the Codec Options nitris_compat=2 (out of range): beginSequenceRender fails in avcodec_open2(), endSequenceRender does not crash (issue #289) ====\n");
    failures += testWriteFFmpegBeginFailure(outFile + ".i289-dnxhd.mov", 1280, 720, dnxhd,
                                            [](WriterSession& s, bool fail) {
                                                s.setInt("DNxHDCodecProfile", 6);
                                                s.setFps(60.);
                                                s.setString("codecOptions", fail ? "nitris_compat=2" : "");
                                            },
                                            "Could not open video codec");
    return failures;
}

// The compression ID (CID) of the first video packet of a DNxHD/DNxHR movie: the 4 bytes at offset 0x28 of its frame
// header (SMPTE ST 2019-1:2016, Table 8 and section 7.2.4), or -1.
int dnxhdCid(const std::string& file)
{
    AVFormatContext* fmt = nullptr;
    if (avformat_open_input(&fmt, file.c_str(), nullptr, nullptr) < 0) return -1;
    int cid = -1;
    const int si = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    AVPacket* pkt = av_packet_alloc();
    while ((si >= 0) && pkt && (av_read_frame(fmt, pkt) >= 0)) {
        const bool found = (pkt->stream_index == si);
        if (found && (pkt->size >= 0x2c)) {
            const uint8_t* d = pkt->data + 0x28;
            cid = (int)(((uint32_t)d[0] << 24) | ((uint32_t)d[1] << 16) | ((uint32_t)d[2] << 8) | (uint32_t)d[3]);
        }
        av_packet_unref(pkt);
        if (found) break;
    }
    av_packet_free(&pkt);
    avformat_close_input(&fmt);
    return cid;
}

// #305: each DNxHD Codec Profile of WriteFFmpeg, in 1920x1080 and 1280x720 at the usual frame rates: the movie is
// encoded with the CID of the profile (SMPTE ST 2019-1:2016, Tables C.1 and C.2), or, where the profile does not exist
// (DNxHD 440x and 36 are 1080p only), beginSequenceRender fails with a message that says so. FFmpeg's dnxhd encoder
// only uses the bitrate that WriteFFmpeg sets to choose the CID (ff_dnxhd_find_cid() in libavcodec/dnxhddata.c), and
// avcodec_open2() fails if no CID of the size and bit depth has that bitrate (DNxHD 36 in 720p, before #305).
struct DNxHDProfileCase {
    const char* name;
    int profile; // the index of the option of DNxHDCodecProfile
    int cid1080; // the expected CID in 1920x1080
    int cid720;  // the expected CID in 1280x720, 0 if beginSequenceRender must fail
};
const DNxHDProfileCase kDNxHDProfileCases[] = {
    { "DNxHR 444", 0, 1270, 1270 },
    { "DNxHR HQX", 1, 1271, 1271 },
    { "DNxHR HQ", 2, 1272, 1272 },
    { "DNxHR SQ", 3, 1273, 1273 },
    { "DNxHR LB", 4, 1274, 1274 },
    { "DNxHD 440x", 5, 1235, 0 },
    { "DNxHD 220x", 6, 1235, 1250 },
    { "DNxHD 220", 7, 1238, 1251 },
    { "DNxHD 145", 8, 1237, 1252 },
    { "DNxHD 36", 9, 1253, 0 },
    { "DNxHR 444 Y'CbCr", 10, 1270, 1270 }, // #315
};

// DNxHR (CIDs 1270 to 1274) is resolution-independent and does not depend on the frame rate
bool isDNxHR(const DNxHDProfileCase& c)
{
    return c.cid1080 >= 1270;
}

int testDNxHDProfiles(const std::string& outFile)
{
    const double fpsList[] = { 23.976, 24., 25., 29.97, 30., 50., 59.94, 60. };
    const char* const rejected = "is only available in 1920x1080";
    const std::string file = outFile + ".i305.mov";
    const int N = 1;
    int failures = 0;
    int nCases = 0;
    for (const DNxHDProfileCase& c : kDNxHDProfileCases) {
        for (const bool is720p : { false, true }) {
            const int W = is720p ? 1280 : 1920;
            const int H = is720p ? 720 : 1080;
            const int expectedCid = is720p ? c.cid720 : c.cid1080;
            for (const double fps : fpsList) {
                if (isDNxHR(c) && (fps != fpsList[0])) continue;
                ++nCases;
                std::remove(file.c_str());
                WriterParams wp;
                wp.strings = { { "codecShortName", "dnxhd" } };
                wp.ints = { { "DNxHDCodecProfile", c.profile } };
                wp.doubles = { { "fps", fps } };
                WriterSession s;
                if (s.create(file, W, H, N, wp)) {
                    std::printf("  FAIL: %s %dx%d at %g fps: the instance\n", c.name, W, H, fps);
                    ++failures;
                    continue;
                }
                if (expectedCid == 0) {
                    const OfxStatus st = s.begin(N);
                    const std::string error = persistentError();
                    s.end(N);
                    if (ok(st) || (error.find(rejected) == std::string::npos)) {
                        std::printf("  FAIL: %s %dx%d at %g fps: beginSequenceRender = %d, expected a failure with \"%s\" (error: \"%s\")\n",
                                    c.name, W, H, fps, st, rejected, error.c_str());
                        ++failures;
                    } else {
                        std::printf("  %s %dx%d at %g fps: rejected (\"%s\")\n", c.name, W, H, fps, error.c_str());
                    }
                    continue;
                }
                if (s.renderAll(N)) {
                    std::printf("  FAIL: %s %dx%d at %g fps: the encode failed (expected CID %d)\n", c.name, W, H, fps, expectedCid);
                    ++failures;
                    continue;
                }
                const int cid = dnxhdCid(file);
                if (cid != expectedCid) {
                    std::printf("  FAIL: %s %dx%d at %g fps: CID %d, expected %d\n", c.name, W, H, fps, cid, expectedCid);
                    ++failures;
                } else {
                    std::printf("  %s %dx%d at %g fps: CID %d\n", c.name, W, H, fps, cid);
                }
            }
        }
    }
    std::remove(file.c_str());
    std::printf("  %d cases, %d failures\n", nCases, failures);
    if (!failures) std::printf("  PASS\n");
    return failures;
}

// #248: FFmpeg's dnxhd encoder refuses images smaller than 256x120 (libavcodec/dnxhdenc.c:406-410 at n9.1), which
// WriteFFmpeg sends unchanged with the DNxHR profiles: beginSequenceRender must fail with a message that gives the
// limit and the image size (it was "Could not open video codec: Invalid argument"), and 256x120 and 257x121 (there is
// no alignment constraint) must encode with the CID of the profile.
int testDNxHRMinSize(const std::string& outFile)
{
    struct Size {
        int W;
        int H;
        bool encodes;
    };
    const Size sizes[] = { { 128, 96, false }, { 255, 120, false }, { 256, 119, false }, { 256, 120, true }, { 257, 121, true } };
    const char* const rejected = "at least 256x120";
    const std::string file = outFile + ".i248.mov";
    const int N = 1;
    int failures = 0;
    for (const DNxHDProfileCase& c : kDNxHDProfileCases) {
        if (!isDNxHR(c)) continue;
        for (const Size& sz : sizes) {
            std::remove(file.c_str());
            WriterParams wp;
            wp.strings = { { "codecShortName", "dnxhd" } };
            wp.ints = { { "DNxHDCodecProfile", c.profile } };
            WriterSession s;
            if (s.create(file, sz.W, sz.H, N, wp)) {
                std::printf("  FAIL: %s %dx%d: the instance\n", c.name, sz.W, sz.H);
                ++failures;
                continue;
            }
            if (!sz.encodes) {
                const OfxStatus st = s.begin(N);
                const std::string error = persistentError();
                s.end(N);
                const std::string size = std::to_string(sz.W) + "x" + std::to_string(sz.H);
                if (ok(st) || (error.find(rejected) == std::string::npos) || (error.find(size) == std::string::npos)) {
                    std::printf("  FAIL: %s %s: beginSequenceRender = %d, expected a failure with \"%s\" and \"%s\" (error: \"%s\")\n",
                                c.name, size.c_str(), st, rejected, size.c_str(), error.c_str());
                    ++failures;
                } else {
                    std::printf("  %s %s: rejected (\"%s\")\n", c.name, size.c_str(), error.c_str());
                }
                continue;
            }
            const int cid = s.renderAll(N) ? -1 : dnxhdCid(file);
            if (cid != c.cid1080) {
                std::printf("  FAIL: %s %dx%d: CID %d, expected %d\n", c.name, sz.W, sz.H, cid, c.cid1080);
                ++failures;
            } else {
                std::printf("  %s %dx%d: CID %d\n", c.name, sz.W, sz.H, cid);
            }
        }
    }
    std::remove(file.c_str());
    if (!failures) std::printf("  PASS\n");
    return failures;
}

// #288: frame 1 is never encoded while other render threads wait in encode() for their turn: they must be woken up
// and fail, instead of waiting forever (which deadlocked Natron, which waits for its render threads before
// endSequenceRender). Frames 2..4 are rendered on other threads, which wait for frame 1; then inject() makes frame 1
// fail (or not reach encode()), afterFrame1() runs once frame 1 returned, and afterWaiting() once the other threads
// returned (or the test exits after 60 s). The next render of the same instance must then work.
int testWriteFFmpegEncodeFailure(const std::string& outFile, const char* label, const std::function<void(WriterSession&)>& inject,
                                 const std::function<void(WriterSession&)>& afterFrame1, const std::function<void(WriterSession&)>& afterWaiting,
                                 bool frame1Fails, const WriterParams& wp = WriterParams())
{
    std::printf("==== WriteFFmpeg, %s while other threads wait for their turn: they fail, no deadlock (issue #288) ====\n", label);
    const int N = 4;
    const int timeoutSeconds = 60;
    std::remove(outFile.c_str());
    removeStaleTemporaryFiles(outFile);
    int failures = 0;
    {
        WriterSession s;
        if (s.create(outFile, 128, 128, N, wp)) return 1;
        OfxStatus st = s.begin(N);
        if (!ok(st)) { std::printf("  FAIL: beginSequenceRender = %d\n", st); return 1; }

        // Frames 2..N wait in encode() for frame 1.
        std::vector<std::future<OfxStatus>> waiting;
        for (int t = 2; t <= N; ++t) {
            waiting.push_back(std::async(std::launch::async, [&s, t]() { return s.render(t); }));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(500));

        inject(s);
        const OfxStatus st1 = s.render(1);
        afterFrame1(s);
        std::printf("  render frame 1 = %d (error: \"%s\")\n", st1, persistentError().c_str());
        if (frame1Fails && ok(st1)) { std::printf("  FAIL: frame 1 was rendered: the failure injection did not work\n"); ++failures; }

        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(timeoutSeconds);
        for (size_t i = 0; i < waiting.size(); ++i) {
            if (waiting[i].wait_until(deadline) != std::future_status::ready) {
                // the waiting threads can not be joined: exit now
                std::printf("  FAIL: the render of frame %d still waits after %d s: deadlock (issue #288)\n", (int)i + 2, timeoutSeconds);
                std::printf("FAIL\n");
                std::_Exit(1);
            }
            const OfxStatus sti = waiting[i].get();
            std::printf("  render frame %d = %d\n", (int)i + 2, sti);
            if (ok(sti)) { std::printf("  FAIL: frame %d was rendered after frame 1 failed\n", (int)i + 2); ++failures; }
        }
        afterWaiting(s);
        st = s.end(N);
        std::printf("  endSequenceRender = %d\n", st);

        // the next render of the same instance works
        int nFrames = 0, nIFrames = 0;
        if (s.renderAll(N) || probeVideoFrames(outFile, &nFrames, &nIFrames) || (nFrames != N)) {
            std::printf("  FAIL: the render after the failed one (%d frames written)\n", nFrames);
            ++failures;
        }
    }
    std::remove(outFile.c_str());
    if (!failures) std::printf("  PASS\n");
    return failures;
}

// #288, on every system: frame 1 is aborted (GenericWriterPlugin::render() returns before encode(), as when the user
// cancels a render in Natron: abort() stays true for all the render threads), or frame 1 fails one of the checks of
// encode() (here, it is rendered to another file).
int testWriteFFmpegEncodeFailures(const std::string& outFile)
{
    auto nothing = [](WriterSession&) {};
    int failures = 0;
    failures += testWriteFFmpegEncodeFailure(outFile, "frame 1 is aborted", [](WriterSession&) { gAbort = 1; }, nothing,
                                             [](WriterSession&) { gAbort = 0; }, false);
    failures += testWriteFFmpegEncodeFailure(outFile, "frame 1 is rendered to another file",
                                             [&outFile](WriterSession& s) { s.setFilename(outFile + ".other.mov"); },
                                             [&outFile](WriterSession& s) { s.setFilename(outFile); }, nothing, true);
    std::remove((outFile + ".other.mov").c_str());
    return failures;
}

#ifdef _WIN32
// The tests of a full disk (RLIMIT_FSIZE) are skipped on MS Windows: exit status 77
[[noreturn]] void skipWithoutRlimitFsize()
{
    std::printf("SKIP: no RLIMIT_FSIZE on MS Windows\n");
    std::exit(77);
}
#endif

// #288, POSIX only: frame 1 fails to be written because the file can not grow, as on a full disk. The failure is
// injected with RLIMIT_FSIZE, so that the real write error path (avio, the muxer, writeToFile()) fails, without a test
// hook in the plug-in; flush_packets=1 makes the muxer write each packet to the file when it is muxed. Exits with 77
// (skipped) on MS Windows, which has no RLIMIT_FSIZE.
int testWriteFFmpegEncodeFailureDiskFull(const std::string& outFile)
{
#ifdef _WIN32
    (void)outFile;
    skipWithoutRlimitFsize();
#else
    // a write beyond RLIMIT_FSIZE fails with EFBIG, instead of killing the process with SIGXFSZ
    std::signal(SIGXFSZ, SIG_IGN);
    struct rlimit oldLimit;
    ::getrlimit(RLIMIT_FSIZE, &oldLimit);
    WriterParams wp;
    wp.strings = { { "formatOptions", "flush_packets=1" } };
    return testWriteFFmpegEncodeFailure(outFile, "frame 1 fails to be written (the disk is full)",
                                        [&outFile, &oldLimit](WriterSession&) {
                                            struct stat sb;
                                            const std::string file = movieBeingWritten(outFile);
                                            if (::stat(file.c_str(), &sb) != 0) { std::printf("  FAIL: no file %s\n", file.c_str()); std::_Exit(1); }
                                            struct rlimit limit = oldLimit;
                                            limit.rlim_cur = (rlim_t)sb.st_size; // the file can not grow any more
                                            ::setrlimit(RLIMIT_FSIZE, &limit);
                                        },
                                        [&oldLimit](WriterSession&) { ::setrlimit(RLIMIT_FSIZE, &oldLimit); },
                                        [](WriterSession&) {}, true, wp);
#endif
}

// The source image of s: uniform noise (seed seed), which no codec compresses into a few KB
void fillNoise(WriterSession& s, int W, int H, unsigned seed)
{
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> dist(0.f, 1.f);
    float* pix = s.sourcePixels();
    for (size_t i = 0; i < (size_t)W * H * 4; ++i) pix[i] = dist(rng);
}

#ifndef _WIN32
// For a test, limits the size of the files that the process writes (RLIMIT_FSIZE), as on a full disk, and ignores
// SIGXFSZ, so that a write beyond the limit fails with EFBIG instead of killing the process. The destructor restores
// both and removes the file, on every path (C++ Core Guidelines R.1, C.21).
class FileSizeLimit {
public:
    explicit FileSizeLimit(const std::string& file)
        : _remove { file }
        , _oldHandler(std::signal(SIGXFSZ, SIG_IGN))
    {
        _ok = (::getrlimit(RLIMIT_FSIZE, &_old) == 0);
        if (!_ok) std::printf("  FAIL: getrlimit: %s\n", std::strerror(errno));
    }
    FileSizeLimit(const FileSizeLimit&) = delete;
    FileSizeLimit& operator=(const FileSizeLimit&) = delete;
    ~FileSizeLimit()
    {
        (void)restore();
        if (_oldHandler != SIG_ERR) std::signal(SIGXFSZ, _oldHandler);
        // (then _remove removes the file)
    }

    // true if the files can not grow beyond maxSize bytes
    bool limit(rlim_t maxSize)
    {
        std::fflush(nullptr); // write the buffered output (e.g. stdout redirected to a file) while it still can grow
        return setCurrent(maxSize);
    }
    // true if the limit is the original one
    bool restore()
    {
        const bool restored = setCurrent(_old.rlim_cur);
        // clear the error state that a write beyond the limit left on stdout and stderr
        std::clearerr(stdout);
        std::clearerr(stderr);
        return restored;
    }

private:
    bool setCurrent(rlim_t cur)
    {
        if (!_ok) return false;
        struct rlimit l = _old;
        l.rlim_cur = cur;
        if (::setrlimit(RLIMIT_FSIZE, &l) != 0) {
            std::printf("  FAIL: setrlimit: %s\n", std::strerror(errno));
            return false;
        }
        return true;
    }

    ScopedRemove _remove;
    void (*_oldHandler)(int);
    struct rlimit _old = {};
    bool _ok = false;
};

// The status of the render of frame 1 by s, with the file size limited to maxSize bytes (as on a full disk); nothing
// if the limit could not be set or restored
std::optional<OfxStatus> renderWithFileSizeLimit(WriterSession& s, FileSizeLimit& fileSizeLimit, rlim_t maxSize)
{
    if (!fileSizeLimit.limit(maxSize)) return std::nullopt;
    const OfxStatus st = s.render(1);
    if (!fileSizeLimit.restore()) return std::nullopt;
    return st;
}
#endif

#ifndef _WIN32
// #362: the file that WriteOIIO writes with the file size limit, and the limit to restore, for onExitDuringRender()
const char* gFileWithLimit = nullptr;
struct rlimit gNoFileSizeLimit = {};

// atexit() handler: on a write error, OpenImageIO 3.1's JPEG writer, when it writes through a "file" proxy, exits the
// process (libjpeg's default error_exit()). exit() does not run the destructor of FileSizeLimit, so the limit is
// restored here (or this message could not be written to a log larger than the limit), and the file is removed.
void onExitDuringRender()
{
    if (!gFileWithLimit) {
        return;
    }
    (void)::setrlimit(RLIMIT_FSIZE, &gNoFileSizeLimit);
    std::clearerr(stdout);
    std::printf("  FAIL: the process exited while WriteOIIO wrote %s to a full disk\n", gFileWithLimit);
    std::fflush(stdout);
    std::remove(gFileWithLimit);
    std::_Exit(3);
}
#endif

// Reads file with OpenImageIO: true if it has one subimage per element of nChannels, of W x H pixels and with that
// number of channels, which can all be read. If views is not empty, these are the views of the file: the "view" of
// each subimage (a multi-part EXR), or the "multiView" of the only subimage (a single-part EXR).
bool readBackOIIO(const std::string& file, int W, int H, const std::vector<int>& nChannels,
                  const std::vector<std::string>& views = {})
{
    auto in = OIIO::ImageInput::open(file);
    if (!in) { std::printf("  FAIL: cannot read back %s: %s\n", file.c_str(), OIIO::geterror().c_str()); return false; }
    int n = 0;
    bool good = true;
    std::vector<std::string> fileViews;
    for (; in->seek_subimage(n, 0); ++n) {
        const OIIO::ImageSpec& spec = in->spec();
        std::vector<unsigned char> buf((size_t)spec.image_bytes(true));
        const bool read = in->read_image(n, 0, 0, spec.nchannels, OIIO::TypeDesc::UINT8, buf.data());
        const std::string view = spec.get_string_attribute("view");
        std::printf("  read back subimage %d: %dx%d, %d channels, view \"%s\", %s\n", n, spec.width, spec.height, spec.nchannels, view.c_str(), read ? "ok" : in->geterror().c_str());
        good = good && read && (spec.width == W) && (spec.height == H) && (n < (int)nChannels.size()) && (spec.nchannels == nChannels[n]);
        if (const OIIO::ParamValue* mv = spec.find_attribute("multiView")) {
            for (int i = 0; i < mv->nvalues() * (int)mv->type().basevalues(); ++i) fileViews.push_back(mv->get_string_indexed(i));
        } else if (!view.empty()) {
            fileViews.push_back(view);
        }
    }
    (void)in->geterror(); // seek_subimage() past the last one sets an error
    if (n != (int)nChannels.size()) { std::printf("  FAIL: %d subimages instead of %d\n", n, (int)nChannels.size()); return false; }
    if (!good) { std::printf("  FAIL: %s can not be read back, or its size or channels are wrong\n", file.c_str()); return false; }
    if (!views.empty() && (fileViews != views)) { std::printf("  FAIL: the views of the file are not those of the project\n"); return false; }
    return true;
}

bool hasOpenJPH();

// #292, #362, #378, POSIX only: WriteOIIO, the file can not grow beyond a few KB (RLIMIT_FSIZE, as on a full disk), so
// that a write fails, after open() succeeded: the render must fail with an error that names the file, and the process
// must survive (and not hang: a tiled EXR file, and an EXR texture, #605). OpenImageIO
// 3.1 does not report the PNG write errors, and exits the process on JPEG write errors (when its JPEG writer writes
// through a "file" proxy). Each format is then written without the limit, and read back, to check that the failure
// came from the limit. GenericWriter removes the partial file (#251). Exits with 77 (skipped) on MS Windows, which has
// no RLIMIT_FSIZE.
int testWriteOIIODiskFull(const std::string& outFile)
{
#ifdef _WIN32
    (void)outFile;
    skipWithoutRlimitFsize();
#else
    const int W = 512, H = 512;
    const rlim_t kMaxFileSize = 16384; // more than any header, much less than any of these files
    int failures = 0;
    if (::getrlimit(RLIMIT_FSIZE, &gNoFileSizeLimit) != 0) { std::printf("  FAIL: getrlimit: %s\n", std::strerror(errno)); return 1; }
    std::atexit(onExitDuringRender);
    // a Natron-like host (the last test of its run), for the Parts and Views params of WriteOIIO
    setMultiPlanarHost();
    struct Case {
        const char* label;
        const char* ext;
        int nViews;                // the views of the project (all written)
        std::vector<int> nChannels; // the channels of each subimage of the file
        int tileSize = 0;           // the index of the Tile Size option (0: Scan-Line Based)
        const char* compression = nullptr; // the label of the Compression option (nullptr: the default)
        const char* textureFormat = nullptr; // the label of the Texture Format option (nullptr: None)
    };
    const Case cases[] = {
        { "exr", "exr", 1, { 4 } },
        // #605: an EXR texture, which make_texture() writes with the loop that went on after a failed row of tiles
        // (it hung)
        { "EXR texture (Plain Texture)", "exr", 1, { 4 }, 0, nullptr, "Plain Texture" },
        // #378: tiles of 64x64; OpenEXR waited forever for the tile buffer of the failed write when OpenImageIO wrote
        // the next row of tiles
        { "tiled EXR (Tile Size 64)", "exr", 1, { 4 }, 1 },
        // #378: OpenJPH, which writes the file by name, throws on a write error (skipped without OpenJPH)
        { "JPEG 2000, compression htj2k256 (OpenJPH)", "jp2", 1, { 4 }, 0, "htj2k256" },
        // multi-part, through the proxy: OpenEXR writes the offset tables when the file is closed, after seeking back
        { "2-view EXR, Parts Split Views", "exr", 2, { 4, 4 } },
        { "tif", "tif", 1, { 4 } },
        { "dpx", "dpx", 1, { 4 } },
        { "png", "png", 1, { 4 } },
        { "jpg", "jpg", 1, { 3 } }, // JPEG has no alpha
    };
    for (const Case& c : cases) {
        const char* ext = c.ext;
        const std::string file = outFile + "." + ext;
        std::printf("==== WriteOIIO %s, the disk is full after %d bytes (issues #292, #362, #378) ====\n", c.label, (int)kMaxFileSize);
        if (c.compression && !std::strncmp(c.compression, "htj2k", 5) && !hasOpenJPH()) {
            std::printf("  SKIP: OpenImageIO was built without OpenJPH\n");
            continue;
        }
        std::remove(file.c_str());
        FileSizeLimit fileSizeLimit(file);
        const ViewCountGuard viewCount(c.nViews);
        WriterParams wp;
        if (c.nViews > 1) wp.ints.emplace_back("partSplitting", 1); // Split Views
        if (c.tileSize) wp.ints.emplace_back("tileSize", c.tileSize);
        WriterSession s;
        if (s.create(file, W, H, 1, wp, "fr.inria.openfx.WriteOIIO") || (c.compression && !s.setChoice("compression", c.compression))
            || (c.textureFormat && !s.setChoice("textureFormat", c.textureFormat))) {
            ++failures;
            continue;
        }
        fillNoise(s, W, H, 292);

        OfxStatus st = s.begin(1);
        if (!ok(st)) { std::printf("  FAIL: beginSequenceRender = %d\n", st); ++failures; continue; }
        gFileWithLimit = file.c_str();
        const std::optional<OfxStatus> limited = renderWithFileSizeLimit(s, fileSizeLimit, kMaxFileSize);
        gFileWithLimit = nullptr;
        if (!limited) { ++failures; continue; }
        st = *limited;
        const std::string error = persistentError();
        std::printf("  render = %d (error: \"%s\"), file size %ld\n", st, error.c_str(), fileSize(file));
        if (ok(st)) { std::printf("  FAIL: the render succeeded, the file is truncated\n"); ++failures; }
        else if (error.find(file) == std::string::npos) { std::printf("  FAIL: the error does not name the file\n"); ++failures; }
        s.end(1);

        // without the limit, the same instance writes the file
        if (s.renderAll(1)) { std::printf("  FAIL: the render without the limit\n"); ++failures; }
        else if (!readBackOIIO(file, W, H, c.nChannels, (c.nViews > 1) ? std::vector<std::string> { "main", "right" } : std::vector<std::string> {})) { ++failures; }
    }
    if (!failures) std::printf("  PASS\n");
    return failures;
#endif
}

// true if OpenImageIO was built with OpenJPH (its "build:dependencies" attribute, e.g. "..., openjph 0.33.0, ...")
bool hasOpenJPH()
{
    std::string libs = OIIO::get_string_attribute("build:dependencies");
    std::transform(libs.begin(), libs.end(), libs.begin(), [](unsigned char ch) { return (char)std::tolower(ch); });
    return libs.find("openjph") != std::string::npos;
}

// true if the file starts with the boxes of a JPH file: the 12-byte JPEG 2000 signature box, then a File Type box
// (ISO/IEC 15444-1 Annex I, I.5.1 and I.5.2, which ISO/IEC 15444-15 uses for the JPH file format: LBox, TBox "ftyp",
// BR, MinV, CL[n], so LBox is 16 + 4n with n >= 1, within the file) whose brand BR is "jph " (ISO/IEC 15444-15)
// (#733: OpenImageIO 3.2.3 wrote a raw codestream). The same test as cmake/oiio_jph_output_check.cpp.
bool isJphFile(const std::string& file)
{
    static const unsigned char sig[12] = { 0, 0, 0, 12, 'j', 'P', ' ', ' ', 0x0d, 0x0a, 0x87, 0x0a };
    std::error_code ec;
    const auto size = std::filesystem::file_size(file, ec);
    unsigned char b[24] = {};
    std::ifstream f(file, std::ios::binary);
    if (ec || !f.read(reinterpret_cast<char*>(b), sizeof(b)) || std::memcmp(b, sig, 12) != 0) {
        return false;
    }
    const uint32_t lbox = (uint32_t(b[12]) << 24) | (uint32_t(b[13]) << 16) | (uint32_t(b[14]) << 8) | uint32_t(b[15]);
    return !std::memcmp(b + 16, "ftyp", 4) && lbox >= 20 && (lbox - 16) % 4 == 0 && 12 + uintmax_t(lbox) <= size
        && !std::memcmp(b + 20, "jph ", 4);
}

// #362: WriteOIIO, files that OpenImageIO writes by name although the plug-in gives it a proxy: a 2-view EXR in
// several parts (OpenImageIO 3.1's multi-part EXR writer ignores the oiio:ioproxy attribute), and a JPEG 2000 file
// with the htj2k256 compression (OpenJPH, which ignores the proxy). Each file must be written and read back, with its
// views.
int testWriteOIIOFiles(const std::string& outFile)
{
    const int W = 64, H = 48;
    int failures = 0;
    int skipped = 0;
    // a Natron-like host (this test runs by itself): WriteOIIO has the Parts and Views params if the host supports
    // dynamic choices and is multi-planar
    setMultiPlanarHost();
    struct Case {
        const char* label;
        const char* ext;
        const char* compression; // the label of the Compression option (nullptr: the default)
        int parts;       // the index of the Parts option (-1: the default)
        int nViews;      // the views of the project
        std::vector<int> nChannels; // the channels of each subimage of the file
        bool noPlanes = false; // the Source clip has no planes (#540): Output Components stays hidden
        int tileSize = 0; // the index of the Tile Size option (0: Scan-Line Based)
    };
    // Parts: 0 "Single Part", 1 "Split Views", 2 "Split Views,Layers" (the default); the views: "All" (the default)
    const Case cases[] = {
        { "EXR, 2 views, Split Views,Layers (multi-part)", "exr", nullptr, -1, 2, { 4, 4 } },
        // a multi-planar host that gives no planes (#540): the hidden path still writes the file
        { "EXR, 2 views, Split Views,Layers (multi-part), a Source clip without planes", "exr", nullptr, -1, 2, { 4, 4 }, true },
        { "EXR, 2 views, Split Views (multi-part)", "exr", nullptr, 1, 2, { 4, 4 } },
        { "EXR, 2 views, Single Part", "exr", nullptr, 0, 2, { 8 } }, // RGBA and right.RGBA
        // OpenImageIO's JPEG 2000 writer uses OpenJPH for a "htj2k..." compression (jpeg2000output.cpp:224-226)
        { "JPEG 2000, compression htj2k256 (OpenJPH)", "jp2", "htj2k256", -1, 1, { 4 } },
        // #378: the JPEG 2000 writer says it supports tiles, and wrote only the headers of a tiled file (Tile Size,
        // hidden for JPEG 2000, may have been set in an older project)
        { "JPEG 2000, Tile Size 64", "jp2", nullptr, -1, 1, { 4 }, false, 1 },
        { "JPEG 2000, compression htj2k256 (OpenJPH), Tile Size 64", "jp2", "htj2k256", -1, 1, { 4 }, false, 1 },
        // #732, #733: a JPH file (HTJ2K, ISO/IEC 15444-15), offered only if the configure-time check of OpenImageIO's
        // .jph output passed (OFX_IO_OIIO_JPH_OUTPUT_OK); the file must start with the JPH boxes
        { "JPH (.jph) (issues #732, #733)", "jph", nullptr, -1, 1, { 4 } },
        { "JPH (.jph), Tile Size 64 (issues #732, #733)", "jph", nullptr, -1, 1, { 4 }, false, 1 },
        // #378: the IFF writer of OpenImageIO 3.1 makes 64x64 tiles whatever the spec says, and can't write scan
        // lines: WriteOIIO writes the tiles of the opened file
        { "IFF, Scan-Line Based", "iff", nullptr, -1, 1, { 4 } },
    };
    for (const Case& c : cases) {
        const std::string file = outFile + "." + c.ext;
        std::printf(std::strstr(c.label, "(issue") ? "==== WriteOIIO %s ====\n" : "==== WriteOIIO %s (issue #362) ====\n", c.label);
        if (c.compression && !std::strncmp(c.compression, "htj2k", 5) && !hasOpenJPH()) {
            std::printf("  SKIP: OpenImageIO was built without OpenJPH\n");
            ++skipped;
            continue;
        }
        const bool jph = !std::strcmp(c.ext, "jph");
#ifndef OFX_IO_OIIO_JPH_OUTPUT_OK
        if (jph) {
            std::printf("  SKIP: OpenImageIO failed the configure-time check of its .jph output (WriteOIIO does not offer .jph)\n");
            ++skipped;
            continue;
        }
#endif
        std::remove(file.c_str());
        WriterParams wp;
        if (c.parts >= 0) wp.ints.emplace_back("partSplitting", c.parts);
        if (c.tileSize) wp.ints.emplace_back("tileSize", c.tileSize);
        const ViewCountGuard viewCount(c.nViews);
        WriterSession s;
        if (s.create(file, W, H, 1, wp, "fr.inria.openfx.WriteOIIO") || (c.compression && !s.setChoice("compression", c.compression))) { ++failures; }
        else if (c.noPlanes && ((s.source().props.props.erase(kFnOfxImageEffectPropComponentsPresent) != 1) || !ok(s.clipPreferences()))) { std::printf("  FAIL: the Source clip had no Color plane to remove (setupClipImage()), or getClipPreferences failed\n"); ++failures; }
        else if (s.renderAll(1)) { std::printf("  FAIL: the render: \"%s\"\n", persistentError().c_str()); ++failures; }
        else if (!readBackOIIO(file, W, H, c.nChannels, (c.nViews > 1) ? std::vector<std::string> { "main", "right" } : std::vector<std::string> {})) { ++failures; }
        else if (jph && !isJphFile(file)) { std::printf("  FAIL: not a JPH file (no JPEG 2000 signature box, or no valid File Type box with the \"jph \" brand)\n"); ++failures; }
        else {
            // #540: the Source clip has its Color plane (setupClipImage()), as in Natron: the output plane is found,
            // and Output Components is shown (these renders went through the hidden path); without planes, it is hidden
            int secret = 1;
            const auto it = s.context().params.find("outputComponents");
            const bool hidden = (it == s.context().params.end()) || (pGetInt(PH(it->second.props), kOfxParamPropSecret, 0, &secret) != kOfxStatOK) || secret;
            if (hidden != c.noPlanes) {
                std::printf("  FAIL: Output Components is %s (expected %s)\n", hidden ? "hidden" : "shown", c.noPlanes ? "hidden" : "shown");
                ++failures;
            }
        }
        std::remove(file.c_str());
    }
    if (!failures && skipped) std::printf("  PASS (%d case skipped)\n", skipped);
    else if (!failures) std::printf("  PASS\n");
    return failures;
}

// WriteOIIO's params that depend on the file and the compression: Quality is shown when the compression of a TIFF file
// changes to JPEG, also when a script sets it (a plug-in edit in Natron: it was refreshed only on a user edit),
// Tile Size is hidden for JPEG 2000 (#378: its writer does not write the tiles) and shown for EXR, and LJ2K Quality is
// shown only for an EXR file with the lj2k compression.
int testWriteOIIOParamVisibility(const std::string& outFile)
{
    std::printf("==== WriteOIIO, Quality after a compression change by a script, Tile Size for JPEG 2000 (issue #378), LJ2K Quality ====\n");
    int failures = 0;
    const Expect expect { failures };
    auto shown = [](WriterSession& s, const char* name) {
        int secret = 1;
        const auto it = s.context().params.find(name);
        return (it != s.context().params.end()) && (pGetInt(PH(it->second.props), kOfxParamPropSecret, 0, &secret) == kOfxStatOK) && !secret;
    };
    {
        WriterSession s;
        if (s.create(outFile + ".tif", 8, 8, 1, WriterParams(), "fr.inria.openfx.WriteOIIO")) return 1;
        expect(!shown(s, "quality"), "TIFF, the default compression: Quality is hidden");
        if (!s.setChoice("compression", "jpeg")) return failures + 1;
        expect(ok(s.instanceChanged(kOfxTypeParameter, "compression", kOfxChangePluginEdited)) && shown(s, "quality"),
               "TIFF, the compression set to JPEG by a plug-in edit: Quality is shown");
        expect(shown(s, "tileSize"), "TIFF: Tile Size is shown");
        s.setFilename(outFile + ".jp2");
        expect(ok(s.instanceChanged(kOfxTypeParameter, kOfxImageEffectFileParamName)) && !shown(s, "tileSize"), "JPEG 2000: Tile Size is hidden");
    }
    {
        WriterSession s;
        if (s.create(outFile + ".exr", 8, 8, 1, WriterParams(), "fr.inria.openfx.WriteOIIO")) return failures + 1;
        expect(!shown(s, "lj2kQuality"), "EXR, the default compression: LJ2K Quality is hidden");
        if (!s.setChoice("compression", "lj2k")) return failures + 1;
        expect(ok(s.instanceChanged(kOfxTypeParameter, "compression", kOfxChangePluginEdited)) && shown(s, "lj2kQuality")
                   && !shown(s, "zstdCompressionLevel") && !shown(s, "dwaCompressionLevel"),
               "EXR, the compression set to lj2k: LJ2K Quality is shown, and not the other levels");
        s.setFilename(outFile + ".tif");
        expect(ok(s.instanceChanged(kOfxTypeParameter, kOfxImageEffectFileParamName)) && !shown(s, "lj2kQuality"),
               "TIFF, the compression lj2k: LJ2K Quality is hidden");
        s.setFilename(outFile + ".exr");
        expect(ok(s.instanceChanged(kOfxTypeParameter, kOfxImageEffectFileParamName)) && shown(s, "lj2kQuality"),
               "EXR again: LJ2K Quality is shown");
        if (!s.setChoice("compression", "zstd")) return failures + 1;
        expect(ok(s.instanceChanged(kOfxTypeParameter, "compression", kOfxChangePluginEdited)) && !shown(s, "lj2kQuality")
                   && shown(s, "zstdCompressionLevel"),
               "EXR, the compression set to zstd: LJ2K Quality is hidden, ZSTD Compression Level is shown");
        // (JPEG is a TIFF compression: OpenEXR has none, and the render appends no quality to the compression)
        if (!s.setChoice("compression", "jpeg")) return failures + 1;
        expect(ok(s.instanceChanged(kOfxTypeParameter, "compression", kOfxChangePluginEdited)) && !shown(s, "quality"),
               "EXR, the compression set to jpeg: Quality is hidden");
    }
    if (!failures) std::printf("  PASS\n");
    return failures;
}

// #378: WriteOIIO writes the rows of tiles itself (writeTileRows()). A tiled file must have the same windows and pixels
// as the scan-line file of the same render: a 2-view EXR with Split Views (two parts), each view 100x70 at another
// offset, with Clip To RoD in a 128x96 project, and a TIFF file of 100x70 (Format Input: its RoD at (3,-4) is
// written at (0,0)), with tiles of 64x64 (partial tiles at the right and bottom edges). The pixels are a gradient,
// different in each view.
int testWriteOIIOTiledPixels(const std::string& outFile)
{
    std::printf("==== WriteOIIO, tiled EXR (2 views, Split Views) and TIFF: the windows and pixels of the scan-line files (issue #378) ====\n");
    setMultiPlanarHost();
    struct View {
        OfxRectI rod;
        float seed;
    };
    const View views[2] = { { { 3, -4, 103, 66 }, 0.f }, { { 20, 10, 120, 80 }, 0.5f } };
    auto setupView = [](Clip* c, const View& v) {
        const int w = v.rod.x2 - v.rod.x1, h = v.rod.y2 - v.rod.y1;
        setupClipImage(c, w, h, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
        float* px = reinterpret_cast<float*>(c->buffer.data());
        for (int j = 0; j < h; ++j) {
            for (int i = 0; i < w; ++i) {
                float* p = px + ((size_t)j * w + i) * 4;
                p[0] = v.seed + i / 128.f;
                p[1] = v.seed + j / 128.f;
                p[2] = (float)((i * 7 + j * 13) % 64) / 64.f;
                p[3] = 1.f;
            }
        }
        const int bounds[4] = { v.rod.x1, v.rod.y1, v.rod.x2, v.rod.y2 };
        pSetIntN(PH(&c->image), kOfxImagePropBounds, 4, bounds);
        pSetIntN(PH(&c->image), kOfxImagePropRegionOfDefinition, 4, bounds);
        const double rod[4] = { (double)v.rod.x1, (double)v.rod.y1, (double)v.rod.x2, (double)v.rod.y2 };
        pSetDoubleN(PH(&c->props), kOfxImageEffectPropRegionOfDefinition, 4, rod);
    };
    struct Subimage {
        OIIO::ImageSpec spec;
        std::vector<float> pixels;
    };
    // the subimages of file, or nothing if it can't be read
    auto readAll = [](const std::string& file) {
        std::vector<Subimage> subs;
        auto in = OIIO::ImageInput::open(file);
        if (!in) return subs;
        for (int n = 0; in->seek_subimage(n, 0); ++n) {
            Subimage sub { in->spec(), {} };
            sub.pixels.resize((size_t)sub.spec.width * sub.spec.height * sub.spec.nchannels);
            if (!in->read_image(n, 0, 0, sub.spec.nchannels, OIIO::TypeDesc::FLOAT, sub.pixels.data())) return std::vector<Subimage>();
            subs.push_back(std::move(sub));
        }
        (void)in->geterror();
        return subs;
    };
    struct Case {
        const char* label;
        const char* ext;
        int nViews;
    };
    const Case cases[] = { { "EXR, 2 views, Split Views, Clip To RoD", "exr", 2 }, { "TIFF, Format Input", "tif", 1 } };
    int failures = 0;
    for (const Case& c : cases) {
        const ViewCountGuard viewCount(c.nViews);
        std::vector<Subimage> files[2]; // scan-line, tiled
        bool rendered = true;
        for (int tiled = 0; rendered && (tiled < 2); ++tiled) {
            const std::string file = outFile + ".i378tiles." + c.ext;
            const ScopedRemove removeFile { file };
            Clip view1; // (declared before the session, which points to it)
            view1.name = kOfxImageEffectSimpleSourceClipName;
            view1.connected = true;
            setupView(&view1, views[1]);
            WriterParams wp;
            if (c.nViews > 1) wp.ints.emplace_back("partSplitting", 1); // Split Views
            if (tiled) wp.ints.emplace_back("tileSize", 1); // 64
            WriterSession s;
            if (s.create(file, 128, 96, 1, wp, "fr.inria.openfx.WriteOIIO")) { rendered = false; break; }
            s.setProject(OfxPointD { 128., 96. }, OfxPointD { 0., 0. }, 1.);
            s.setInt("formatType", (c.nViews > 1) ? 1 : 0); // Project Format, Input Format
            if (c.nViews > 1) s.setInt("clipToRoD", 1);
            setupView(&s.source(), views[0]);
            if (c.nViews > 1) s.source().views[1] = &view1;
            (void)s.clipPreferences();
            const OfxStatus st = s.begin(1);
            OfxStatus r = ok(st) ? s.render(1., views[0].rod, 0) : st;
            if ((c.nViews > 1) && ok(r)) r = s.render(1., views[1].rod, 1);
            const OfxStatus est = ok(st) ? s.end(1) : st;
            if (!ok(r) || !ok(est)) { std::printf("  FAIL: %s, %s: the render: \"%s\"\n", c.label, tiled ? "tiled" : "scan-line", persistentError().c_str()); rendered = false; break; }
            files[tiled] = readAll(file);
        }
        if (!rendered) { ++failures; continue; }
        const std::vector<Subimage>& scan = files[0];
        const std::vector<Subimage>& tiles = files[1];
        bool same = !scan.empty() && (scan.size() == tiles.size()) && (scan.size() == (size_t)c.nViews);
        for (size_t n = 0; same && (n < scan.size()); ++n) {
            const OIIO::ImageSpec& a = scan[n].spec;
            const OIIO::ImageSpec& b = tiles[n].spec;
            std::printf("  %s: subimage %zu: %dx%d at (%d,%d), display %dx%d at (%d,%d); tiled: tiles %dx%d, %s pixels\n", c.label, n,
                        b.width, b.height, b.x, b.y, b.full_width, b.full_height, b.full_x, b.full_y, b.tile_width, b.tile_height,
                        (scan[n].pixels == tiles[n].pixels) ? "the same" : "other");
            same = (a.tile_width == 0) && (b.tile_width == 64) && (b.tile_height == 64) && (a.width == b.width) && (a.height == b.height)
                && (a.x == b.x) && (a.y == b.y) && (a.full_x == b.full_x) && (a.full_y == b.full_y) && (a.full_width == b.full_width)
                && (a.full_height == b.full_height) && (a.width == 100) && (a.height == 70) && (scan[n].pixels == tiles[n].pixels);
        }
        if (!same) { std::printf("  FAIL: %s: the tiled file is not the scan-line file in tiles\n", c.label); ++failures; }
    }
    if (!failures) std::printf("  PASS\n");
    return failures;
}

// #171: WriteOIIO, an EXR file with the zstd or lj2k (lossy HTJ2K) compression. OpenImageIO writes zip instead, without
// an error, if it or its OpenEXR does not support it: the render must then end with a persistent warning that names
// the compression, and without it if the file has that compression. The compression of the file, read back, tells
// which case it is, with any OpenImageIO. The next sequence render of the same instance, with the zip compression, must
// end without the warning.
int testWriteOIIOEXRZipFallback(const std::string& outFile, const std::string& codec)
{
    const int W = 64, H = 48;
    const std::string file = outFile + ".i171." + codec + ".exr";
    std::printf("==== WriteOIIO EXR, compression %s: a warning if the file is not %s (issue #171) ====\n", codec.c_str(), codec.c_str());
    const int ver = OIIO::openimageio_version();
    std::printf("  OpenImageIO %d.%d.%d, libraries: %s\n", ver / 10000, (ver / 100) % 100, ver % 100,
                std::string(OIIO::get_string_attribute("library_list")).c_str());
    std::remove(file.c_str());
    {
        std::lock_guard<std::mutex> lock(gMessagesMutex);
        gPersistentWarning.clear();
    }
    WriterSession s;
    if (s.create(file, W, H, 1, WriterParams(), "fr.inria.openfx.WriteOIIO") || !s.setChoice("compression", codec.c_str())) return 1;
    if (s.renderAll(1)) return 1;
    std::string warning;
    {
        std::lock_guard<std::mutex> lock(gMessagesMutex);
        warning = gPersistentWarning;
    }
    std::string compression;
    {
        auto in = OIIO::ImageInput::open(file);
        if (!in) { std::printf("  FAIL: cannot read back %s: %s\n", file.c_str(), OIIO::geterror().c_str()); return 1; }
        compression = in->spec().get_string_attribute("compression");
    }
    std::remove(file.c_str());
    const bool isCodec = !compression.compare(0, codec.size(), codec); // (OpenImageIO may append ":<level>")
    std::printf("  file compression \"%s\", persistent warning \"%s\"\n", compression.c_str(), warning.c_str());
    if (!isCodec && (warning.find("The " + codec + " compression") == std::string::npos)) {
        std::printf("  FAIL: the file is not %s, and there is no warning that names it\n", codec.c_str());
        return 1;
    }
    if (isCodec && !warning.empty()) {
        std::printf("  FAIL: the file is %s, but there is a warning\n", codec.c_str());
        return 1;
    }

    // the next sequence render of the same instance, with the zip compression: no warning
    {
        std::lock_guard<std::mutex> lock(gMessagesMutex);
        gPersistentWarning.clear();
    }
    if (!s.setChoice("compression", "zip") || s.renderAll(1)) return 1;
    std::remove(file.c_str());
    {
        std::lock_guard<std::mutex> lock(gMessagesMutex);
        warning = gPersistentWarning;
    }
    std::printf("  then compression zip: persistent warning \"%s\"\n", warning.c_str());
    if (!warning.empty()) {
        std::printf("  FAIL: the zip render of the same instance has a warning\n");
        return 1;
    }
    std::printf("  PASS\n");
    return 0;
}

// WriteOIIO, JPEG XL (Natron#980): the Quality param is visible for a .jxl file, the default (100) writes a lossless
// file (the same pixels as a TIFF file, also 16 bits), and quality 50 a smaller lossy file. OpenImageIO 3.0.12 and
// 3.1.7 compute the JPEG XL distance from the quality as libjxl does (OpenImageIO #4933): before, the distance was
// 1/quality, and the lossy file is not always smaller. Skipped if OpenImageIO has no jpegxl plug-in.
int testWriteOIIOJpegXL(const std::string& outFile)
{
    const int W = 64, H = 48;
    std::printf("==== WriteOIIO JPEG XL: Quality, 100 is lossless (Natron#980) ====\n");
    const std::string formatList = OIIO::get_string_attribute("format_list");
    if (("," + formatList + ",").find(",jpegxl,") == std::string::npos) {
        std::printf("  SKIPPED: OpenImageIO has no jpegxl plug-in (format_list \"%s\")\n", formatList.c_str());
        return 0;
    }
    const std::string file = outFile + ".jxl";
    const std::string tif = outFile + ".jxl.tif";
    const ScopedRemove removeFiles { file, tif };
    std::remove(file.c_str());
    std::remove(tif.c_str());
    std::vector<float> ref;
    {
        WriterSession s;
        if (s.create(tif, W, H, 1, WriterParams(), "fr.inria.openfx.WriteOIIO")) return 1;
        fillNoise(s, W, H, 980);
        if (s.renderAll(1)) return 1;
        ref = readPixelsOIIO<float>(tif);
        if (ref.empty()) return 1;
    }
    WriterSession s;
    if (s.create(file, W, H, 1, WriterParams(), "fr.inria.openfx.WriteOIIO")) return 1;
    fillNoise(s, W, H, 980);
    {
        const Effect& ctx = s.context();
        const auto it = ctx.params.find("quality");
        int secret = 1;
        if ((it == ctx.params.end()) || (pGetInt(PH(it->second.props), kOfxParamPropSecret, 0, &secret) != kOfxStatOK) || secret) {
            std::printf("  FAIL: the Quality param is not visible for a .jxl file\n");
            return 1;
        }
    }
    if (s.renderAll(1)) return 1;
    const long losslessSize = fileSize(file);
    const std::vector<float> lossless = readPixelsOIIO<float>(file);
    std::remove(file.c_str());
    s.setInt("quality", 50);
    if (s.renderAll(1)) return 1;
    const long lossySize = fileSize(file);
    const std::vector<float> lossy = readPixelsOIIO<float>(file);
    std::printf("  quality 100: %ld bytes, %s the TIFF file; quality 50: %ld bytes, %s\n", losslessSize,
                (lossless == ref) ? "the same pixels as" : "not the same pixels as", lossySize, (lossy == ref) ? "lossless" : "lossy");
    int failures = 0;
    if (lossless != ref) { std::printf("  FAIL: quality 100 is not lossless\n"); ++failures; }
    if (lossy.empty() || (lossy.size() != ref.size()) || (lossy == ref)) { std::printf("  FAIL: quality 50 is not lossy\n"); ++failures; }
    const int ver = OIIO::openimageio_version();
    const bool libjxlDistance = (ver >= 30107) || ((ver >= 30012) && (ver < 30100)); // OpenImageIO #4933
    if (libjxlDistance && (lossySize >= losslessSize)) { std::printf("  FAIL: quality 50 is not smaller than quality 100\n"); ++failures; }
    if (!failures) std::printf(libjxlDistance ? "  PASS\n" : "  PASS (OpenImageIO < 3.0.12 or 3.1.7: the size is not checked)\n");
    return failures;
}

// true if the param name of the instance of s is secret (or missing)
bool paramIsSecret(WriterSession& s, const char* name)
{
    const Effect& ctx = s.context();
    const auto it = ctx.params.find(name);
    int secret = 1;
    return (it == ctx.params.end()) || (pGetInt(PH(it->second.props), kOfxParamPropSecret, 0, &secret) != kOfxStatOK) || secret;
}

// true if the param name of the instance of s is enabled
static bool paramIsEnabled(WriterSession& s, const char* name)
{
    const Effect& ctx = s.context();
    const auto it = ctx.params.find(name);
    int enabled = 0;
    return (it != ctx.params.end()) && (pGetInt(PH(it->second.props), kOfxParamPropEnabled, 0, &enabled) == kOfxStatOK) && enabled;
}

// #619: WriteOIIO's EXR features of the reference host's Write node. Each part is checked in the header of the file,
// read back with OpenImageIO:
// - Tile Size Custom: tiles of Tile Width x Tile Height, not square (64x32), in EXR and TIFF, at most the image size
//   rounded up to a multiple of 16, or for a power of two the smallest power of two that is at least the image size
//   and 16, so that a single-channel dwaa EXR stays dwaa (#682); tiles of 64, larger than the image, are kept, in
//   each format that writes tiles;
// - Line Order randomY (#799): the lineOrder of a tiled EXR and of a texture, increasingY in a scan-line file, with
//   the pixels and levels of the increasingY file; the texture's MIP-map levels are rounded down;
// - ACES Compliant (OpenImageIO 3.1.7 and later, else hidden): a scan-line file of half floats without compression,
//   whatever Bit Depth, Compression, Tile Size and Parts say, with acesImageContainerFlag 1 and the AP0 chromaticities;
//   ACEScg pixels converted to ACES2065-1 whatever Output Colorspace says (disabled), and a config without ACES2065-1
//   refused; 2 views with Hero View right (R..., left.R..., multiView right, left), the default hero view refused; a
//   texture is refused; the param is hidden for PNG;
// - Autocrop: the data window of the pixels that are not 0 (EXR, TIFF, and each part of a 2-view EXR with Split
//   Views,Layers, whose parts are written once they all have their pixels), the display window kept; an image of
//   zeros is its bottom-left pixel; hidden for PNG;
// - the channel names of a 2-view (left, right) EXR with the colour layer and a depth layer: view.layer.channel, or
//   layer.view.channel with Standard Layer Names; Hero View right (no view name, first in multiView); Truncate Channel
//   Names (31 bytes, and the names that become the same are refused); First Part Layer depth with Split Views,Layers,
//   and rgba with a third layer (the others in alphanumeric order); where Hero View, Standard Layer Names and First
//   Part Layer are shown;
// - a layer that the second view lacks (#680), with each Parts option: black in its part or channels, the other
//   layers in theirs; a layer that the rendered view lacks is black in the writer's output; a layer that the second
//   view has with other channels fails the render.
int testWriteOIIOEXRFeatures(const std::string& outFile)
{
    std::printf("==== WriteOIIO: custom tiles, ACES container, autocrop, EXR channel names (issue #619) ====\n");
    setMultiPlanarHost();
    const int W = 64, H = 48;
    int failures = 0;
    auto check = [&](bool cond, const std::string& what) {
        std::printf("  %s: %s\n", cond ? "ok" : "FAIL", what.c_str());
        if (!cond) ++failures;
    };
    // one frame of s (view 0, the image of the Source clip), or of planes in views; the error if it failed
    auto render = [W, H](WriterSession& s, const std::vector<std::string>& planes = {}, int nViews = 1) {
        OfxStatus st = s.begin(1);
        for (int v = 0; ok(st) && (v < nViews); ++v) {
            st = planes.empty() ? s.render(1.) : s.render(1., OfxRectI { 0, 0, W, H }, v, planes);
        }
        const OfxStatus est = s.end(1);
        return (ok(st) && ok(est)) ? std::string() : ("failed: \"" + persistentError() + "\"");
    };
    auto rect = [](Clip* c, int w, int h, int nComps, const OfxRectI& box, float value) {
        float* px = reinterpret_cast<float*>(c->buffer.data());
        std::fill(px, px + (size_t)w * h * nComps, 0.f);
        for (int y = box.y1; y < box.y2; ++y) {
            for (int x = box.x1; x < box.x2; ++x) {
                for (int k = 0; k < nComps; ++k) px[((size_t)y * w + x) * nComps + k] = value;
            }
        }
    };

    // Tile Size Custom
    for (const char* ext : { "exr", "tif" }) {
        const std::string file = outFile + ".i619tiles." + ext;
        const ScopedRemove removeFile { file };
        WriterSession s;
        if (s.create(file, W, H, 1, WriterParams(), "fr.inria.openfx.WriteOIIO")) { ++failures; continue; }
        if (!s.setChoice("tileSize", "Custom")) { ++failures; continue; }
        s.instanceChanged(kOfxTypeParameter, "tileSize");
        check(!paramIsSecret(s, "tileWidth") && !paramIsSecret(s, "tileHeight"), std::string(ext) + ": Tile Width and Tile Height are shown for Custom");
        s.setInt("tileWidth", 64);
        s.setInt("tileHeight", 32);
        const std::string error = render(s);
        auto in = error.empty() ? OIIO::ImageInput::open(file) : nullptr;
        check(in && (in->spec().tile_width == 64) && (in->spec().tile_height == 32),
              std::string(ext) + ": tiles of 64x32 " + (in ? ("(the file: " + std::to_string(in->spec().tile_width) + "x" + std::to_string(in->spec().tile_height) + ")") : error));
    }

    // Line Order randomY (#799): the lineOrder of a tiled EXR file and of a texture, increasingY in a scan-line file
    // (OpenImageIO 3.2.3 exroutput.cpp:1357-1368), with the pixels of the increasingY file; a texture has MIP-map
    // levels rounded down (64x48, 32x24, ..., 2x1, 1x1; maketexture.cpp:726-734 and :854-857)
    {
        struct Written {
            std::string error; // empty if the file was written and read back
            std::string lineOrder; // the lineOrder of its header
            std::vector<OfxPointI> levels; // the size of each MIP level
            std::vector<float> pixels; // the RGBA pixels of level 0
        };
        // writes the file with the options lineOrder, tileSize and (if texture) Plain Texture, and reads it back
        auto write = [&](const char* lineOrder, const char* tileSize, bool texture) {
            Written w;
            const std::string file = outFile + ".i799lineorder.exr";
            const ScopedRemove removeFile { file };
            WriterSession s;
            if (s.create(file, W, H, 1, WriterParams(), "fr.inria.openfx.WriteOIIO")) {
                w.error = "the instance was not created";
                return w;
            }
            if (paramIsSecret(s, "lineOrder")) {
                w.error = "Line Order is hidden";
                return w;
            }
            if (!s.setChoice("lineOrder", lineOrder) || !s.setChoice("tileSize", tileSize) || (texture && !s.setChoice("textureFormat", "Plain Texture"))) {
                w.error = "an option is missing";
                return w;
            }
            float* src = s.sourcePixels();
            for (int i = 0; i < W * H * 4; ++i) src[i] = (float)(i % 97) / 97.f;
            w.error = render(s);
            auto in = w.error.empty() ? OIIO::ImageInput::open(file) : nullptr;
            if (!in) {
                w.error += " " + OIIO::geterror();
                return w;
            }
            // (the lineOrder of the file's header, read with OpenEXR where the test has it: OpenImageIO's EXR readers
            // don't report it in every version; 3.2.3 does, exrinput.cpp:692-703 and exrinput_c.cpp:833-841, but
            // 2.5.19 skips it, exrinput.cpp:131, exrinput_c.cpp:279 and :732)
#ifdef HAVE_OPENEXR
            try {
                const Imf::InputFile exr(file.c_str());
                switch (exr.header().lineOrder()) {
                case Imf::INCREASING_Y: w.lineOrder = "increasingY"; break;
                case Imf::DECREASING_Y: w.lineOrder = "decreasingY"; break;
                case Imf::RANDOM_Y: w.lineOrder = "randomY"; break;
                default: w.lineOrder = "unknown"; break;
                }
            } catch (const std::exception& e) {
                w.error = std::string("OpenEXR can't read the header: ") + e.what();
                return w;
            }
#else
            w.lineOrder = in->spec().get_string_attribute("openexr:lineOrder"); // (empty if OpenImageIO doesn't report it)
#endif
            w.pixels.resize((size_t)W * H * 4);
            if ((in->spec().width != W) || (in->spec().height != H) || !in->read_image(0, 0, 0, 4, OIIO::TypeDesc::FLOAT, w.pixels.data())) {
                w.error = "level 0 is not a " + std::to_string(W) + "x" + std::to_string(H) + " RGBA image " + in->geterror();
            }
            for (int level = 0; in->seek_subimage(0, level); ++level) {
                w.levels.push_back(OfxPointI { in->spec().width, in->spec().height });
            }
            return w;
        };
        auto levelsString = [](const std::vector<OfxPointI>& levels) {
            std::string s;
            for (const OfxPointI& l : levels) s += (s.empty() ? "" : " ") + std::to_string(l.x) + "x" + std::to_string(l.y);
            return s;
        };
        struct LineOrderCase {
            const char* label;
            const char* tileSize; // the Tile Size option
            bool texture; // Texture Format Plain Texture
            const char* lineOrder; // the expected openexr:lineOrder of the randomY file
        };
        for (const LineOrderCase& c : { LineOrderCase { "tiled", "64", false, "randomY" }, LineOrderCase { "scan-line", "Scan-Line Based", false, "increasingY" },
                                        LineOrderCase { "texture", "64", true, "randomY" } }) {
            const std::string what = std::string("Line Order randomY, ") + c.label;
            const Written ref = write("increasingY", c.tileSize, c.texture);
            const Written w = write("randomY", c.tileSize, c.texture);
            if (!ref.error.empty() || !w.error.empty()) {
                check(false, what + ": written and read back (increasingY: \"" + ref.error + "\", randomY: \"" + w.error + "\")");
                continue;
            }
            if (w.lineOrder.empty()) {
                // (without OpenEXR, and an OpenImageIO whose reader doesn't report it)
                std::printf("  SKIP: %s: lineOrder not checked: OpenImageIO doesn't report it, and the test has no OpenEXR\n", what.c_str());
            } else {
                check(w.lineOrder == c.lineOrder, what + ": lineOrder " + c.lineOrder + " (the file: " + w.lineOrder + ")");
            }
            check(w.pixels == ref.pixels, what + ": the pixels of the increasingY file");
            check(levelsString(w.levels) == levelsString(ref.levels), what + ": the levels of the increasingY file");
            if (c.texture) {
                std::vector<OfxPointI> expected;
                for (int x = W, y = H;; x = std::max(1, x / 2), y = std::max(1, y / 2)) {
                    expected.push_back(OfxPointI { x, y });
                    if ((x == 1) && (y == 1)) break;
                }
                check(levelsString(w.levels) == levelsString(expected),
                      what + ": MIP-map levels rounded down, " + levelsString(expected) + " (the file: " + levelsString(w.levels) + ")");
            } else {
                check(w.levels.size() == 1, what + ": a single level (the file: " + levelsString(w.levels) + ")");
            }
        }
    }

    // Tile Size Custom larger than the image (#682): at most the image size rounded up to a multiple of 16 (a 40x24
    // image: 48x32 tiles for 1000x500), a smaller tile width kept (32 of the 40 columns), and a power of two at most
    // the smallest power of two that is at least the image size and 16 (64x32 for 1024x1024)
    for (const char* ext : { "exr", "tif" }) {
        const int w = 40, h = 24;
        for (const auto& t : { std::array<int, 4> { 1000, 500, 48, 32 }, std::array<int, 4> { 32, INT_MAX, 32, 32 },
                               std::array<int, 4> { 1024, 1024, 64, 32 } }) {
            const std::string file = outFile + ".i682tiles." + ext;
            const ScopedRemove removeFile { file };
            WriterSession s;
            if (s.create(file, w, h, 1, WriterParams(), "fr.inria.openfx.WriteOIIO")) { ++failures; continue; }
            if (!s.setChoice("tileSize", "Custom")) { ++failures; continue; }
            s.instanceChanged(kOfxTypeParameter, "tileSize");
            s.setInt("tileWidth", t[0]);
            s.setInt("tileHeight", t[1]);
            const std::string error = render(s);
            auto in = error.empty() ? OIIO::ImageInput::open(file) : nullptr;
            check(in && (in->spec().tile_width == t[2]) && (in->spec().tile_height == t[3]),
                  std::string(ext) + ": a 40x24 image, Custom tiles of " + std::to_string(t[0]) + "x" + std::to_string(t[1]) + " written as "
                      + std::to_string(t[2]) + "x" + std::to_string(t[3]) + " "
                      + (in ? ("(the file: " + std::to_string(in->spec().tile_width) + "x" + std::to_string(in->spec().tile_height) + ")")
                            : (error + " " + OIIO::geterror())));
        }
    }
    // a single-channel dwaa EXR keeps its compression with Custom 1024x1024 tiles on a 40x24 image (#682: OpenImageIO
    // writes it as zip if a tile size is not a power of two, OpenImageIO 3.2.3 exroutput.cpp:1045-1052)
    {
        const int w = 40, h = 24;
        const std::string file = outFile + ".i682dwaa.exr";
        const ScopedRemove removeFile { file };
        WriterSession s;
        // the instance, with an Alpha Source clip written as Alpha, its A checkbox only (one channel), dwaa and Custom
        // tiles; false if it failed
        auto setUp = [&]() {
            if (s.create(file, w, h, 1, WriterParams(), "fr.inria.openfx.WriteOIIO")) {
                return false;
            }
            setupClipImage(&s.source(), w, h, kOfxImageComponentAlpha, kOfxBitDepthFloat, false);
            (void)s.clipPreferences();
            for (const char* name : { kNatronOfxParamProcessR, kNatronOfxParamProcessG, kNatronOfxParamProcessB }) {
                s.setInt(name, 0);
            }
            s.setInt(kNatronOfxParamProcessA, 1);
            return s.setChoice("outputComponents", "Alpha") && s.setChoice("compression", "dwaa") && s.setChoice("tileSize", "Custom");
        };
        if (setUp()) {
            s.instanceChanged(kOfxTypeParameter, "outputComponents");
            s.instanceChanged(kOfxTypeParameter, "compression");
            s.instanceChanged(kOfxTypeParameter, "tileSize");
            s.setInt("tileWidth", 1024);
            s.setInt("tileHeight", 1024);
            const std::string error = render(s);
            auto in = error.empty() ? OIIO::ImageInput::open(file) : nullptr;
            const std::string compression = in ? std::string(in->spec().get_string_attribute("compression")) : std::string();
            check(in && (in->spec().nchannels == 1) && (in->spec().tile_width == 64) && (in->spec().tile_height == 32)
                      && (compression.compare(0, 4, "dwaa") == 0),
                  "exr: a single-channel dwaa image with Custom tiles of 1024x1024 written as 64x32 dwaa "
                      + (in ? ("(the file: " + std::to_string(in->spec().nchannels) + " channel(s), " + std::to_string(in->spec().tile_width) + "x"
                               + std::to_string(in->spec().tile_height) + ", " + compression + ")")
                            : (error + " " + OIIO::geterror())));
        } else {
            ++failures;
        }
    }

    // tiles larger than a narrow image (40x24, tiles of 64): not shrunk to the image, which gave TIFF tiles of 40x24,
    // that libtiff refuses (not multiples of 16), in each format that WriteOIIO writes with tiles
    for (const char* ext : { "exr", "tif", "iff" }) {
        const int w = 40, h = 24;
        const std::string file = outFile + ".i619narrow." + ext;
        const ScopedRemove removeFile { file };
        WriterSession s;
        if (s.create(file, w, h, 1, WriterParams(), "fr.inria.openfx.WriteOIIO")) { ++failures; continue; }
        if (!s.setChoice("tileSize", "64")) { ++failures; continue; }
        s.instanceChanged(kOfxTypeParameter, "tileSize");
        OfxStatus st = s.begin(1);
        st = ok(st) ? s.render(1.) : st;
        const OfxStatus est = s.end(1);
        auto in = (ok(st) && ok(est)) ? OIIO::ImageInput::open(file) : nullptr;
        check(in && (in->spec().width == w) && (in->spec().height == h),
              std::string(ext) + ": a 40x24 image with tiles of 64 "
                  + (in ? ("(the file: tiles " + std::to_string(in->spec().tile_width) + "x" + std::to_string(in->spec().tile_height) + ")")
                        : ("failed: \"" + persistentError() + "\" " + OIIO::geterror())));
    }

    // ACES Compliant
    {
        const std::string file = outFile + ".i619aces.exr";
        const ScopedRemove removeFile { file };
        WriterSession s;
        if (!s.create(file, W, H, 1, WriterParams(), "fr.inria.openfx.WriteOIIO")) {
            if (OIIO::openimageio_version() < 30107) {
                check(paramIsSecret(s, "acesCompliant"), "ACES Compliant is hidden with OpenImageIO < 3.1.7");
            } else if (!paramIsSecret(s, "acesCompliant") && s.setChoice("compression", "zip") && s.setChoice("bitDepth", "32f")
                       && s.setChoice("tileSize", "64")) {
                s.setInt("acesCompliant", 1);
                s.instanceChanged(kOfxTypeParameter, "acesCompliant");
                check(paramIsSecret(s, "compression") && paramIsSecret(s, "bitDepth") && paramIsSecret(s, "tileSize") && paramIsSecret(s, "quality"),
                      "ACES Compliant hides Compression, Bit Depth, Tile Size and Quality");
                std::string error = render(s);
                // (in the scope of the if: closed before the render below, since Windows refuses to remove an open file)
                if (auto in = error.empty() ? OIIO::ImageInput::open(file) : nullptr; !in) {
                    check(false, "ACES: the file " + error);
                } else {
                    const OIIO::ImageSpec& spec = in->spec();
                    float chroma[8] = { 0.f };
                    const bool hasChroma = spec.getattribute("chromaticities", OIIO::TypeDesc(OIIO::TypeDesc::FLOAT, 8), chroma);
                    const float ap0[8] = { 0.7347f, 0.2653f, 0.f, 1.f, 0.0001f, -0.077f, 0.32168f, 0.33767f };
                    check(spec.get_int_attribute("acesImageContainerFlag") == 1, "ACES: acesImageContainerFlag 1");
                    check(hasChroma && std::equal(chroma, chroma + 8, ap0), "ACES: the AP0 chromaticities");
                    check(spec.get_string_attribute("compression") == "none", "ACES: no compression (got " + std::string(spec.get_string_attribute("compression")) + ")");
                    check(spec.format == OIIO::TypeDesc::HALF, "ACES: half floats (got " + std::string(spec.format.c_str()) + ")");
                    check(spec.tile_width == 0, "ACES: scan-line based");
                    check(!in->seek_subimage(1, 0), "ACES: a single part");
                }
                // a texture is refused
                if (s.setChoice("textureFormat", "Plain Texture")) {
                    error = render(s);
                    check(!error.empty() && (error.find("ACES") != std::string::npos), "ACES: a texture is refused (" + error + ")");
                    // (the render is refused before the existing file is removed)
                    auto old = OIIO::ImageInput::open(file);
                    check(old && (old->spec().get_int_attribute("acesImageContainerFlag") == 1), "ACES: a refused texture leaves the existing file");
                }
            } else {
                check(false, "ACES Compliant is shown for EXR, and Compression, Bit Depth and Tile Size have their options");
            }
            s.setFilename(outFile + ".i619aces.png");
            s.instanceChanged(kOfxTypeParameter, kOfxImageEffectFileParamName);
            check(paramIsSecret(s, "acesCompliant") && paramIsSecret(s, "autocrop"), "PNG: ACES Compliant and Autocrop are hidden");
        } else {
            ++failures;
        }
    }

    // ACES Compliant converts to ACES2065-1 (OCIO configs written here): ACEScg (AP1) pixels are written as AP0, with
    // ACEScg as Output Colorspace, which is disabled; Parts Split Views,Layers still gives one part; a config without
    // ACES2065-1 fails the render
    if (OIIO::openimageio_version() >= 30107) {
        const std::string acesConfig = outFile + ".i619aces.ocio";
        const std::string noAcesConfig = outFile + ".i619noaces.ocio";
        const ScopedRemove removeConfigs { acesConfig, noAcesConfig };
        // AP1 to AP0 (ACES TB-2014-004, the ACEScg to ACES2065-1 matrix)
        const double ap1ToAp0[3][3] = { { 0.6954522414, 0.1406786965, 0.1638690622 },
                                        { 0.0447945634, 0.8596711185, 0.0955343182 },
                                        { -0.0055258826, 0.0040252103, 1.0015006723 } };
        char matrix[512];
        std::snprintf(matrix, sizeof(matrix), "[%.10f, %.10f, %.10f, 0, %.10f, %.10f, %.10f, 0, %.10f, %.10f, %.10f, 0, 0, 0, 0, 1]", ap1ToAp0[0][0],
                      ap1ToAp0[0][1], ap1ToAp0[0][2], ap1ToAp0[1][0], ap1ToAp0[1][1], ap1ToAp0[1][2], ap1ToAp0[2][0], ap1ToAp0[2][1], ap1ToAp0[2][2]);
        const std::string common = "ocio_profile_version: 2.5\n"
                                   "roles: {default: raw, scene_linear: ACEScg, data: raw, color_picking: raw, color_timing: raw,"
                                   " compositing_log: raw, matte_paint: raw, texture_paint: raw}\n"
                                   "displays:\n  none:\n    - !<View> {name: Raw, colorspace: raw}\n"
                                   "colorspaces:\n"
                                   "  - !<ColorSpace> {name: raw, isdata: true}\n";
        const std::string configs[2] = {
            // (the reference space is ACES2065-1, found by its Color Interop ID)
            common + "  - !<ColorSpace> {name: ACES2065-1, interop_id: lin_ap0_scene}\n"
                     "  - !<ColorSpace> {name: ACEScg, to_scene_reference: !<MatrixTransform> {matrix: " + matrix + "}}\n",
            common + "  - !<ColorSpace> {name: ACEScg}\n",
        };
        bool written = true;
        for (int i = 0; i < 2; ++i) {
            std::FILE* f = std::fopen((i ? noAcesConfig : acesConfig).c_str(), "w");
            written = written && f && (std::fputs(configs[i].c_str(), f) >= 0);
            written = f && (std::fclose(f) == 0) && written;
        }
        check(written, "ACES: the OCIO configs are written");
        const float rgb[3] = { 0.5f, 0.25f, 0.125f };
        for (const bool hasACES : { true, false }) {
            const std::string file = outFile + ".i619aces-ocio.exr";
            const ScopedRemove removeFile { file };
            WriterParams wp;
            wp.strings = { { "ocioConfigFile", hasACES ? acesConfig : noAcesConfig } }; // (loaded when the instance is created)
            wp.ints.emplace_back("partSplitting", 2);
            WriterSession s;
            if (s.create(file, W, H, 1, wp, "fr.inria.openfx.WriteOIIO")) { ++failures; continue; }
            s.setString("ocioInputSpace", "ACEScg");
            s.setString("ocioOutputSpace", "ACEScg");
            float* px = reinterpret_cast<float*>(s.source().buffer.data());
            for (int i = 0; i < W * H; ++i) {
                std::copy(rgb, rgb + 3, px + 4 * i);
                px[4 * i + 3] = 1.f;
            }
            s.setInt("acesCompliant", 1);
            s.instanceChanged(kOfxTypeParameter, "acesCompliant");
            check(!paramIsEnabled(s, "ocioOutputSpace") && !paramIsEnabled(s, "ocioOutputSpaceIndex"), "ACES: Output Colorspace is disabled");
            check(paramIsSecret(s, "partSplitting"), "ACES: Parts is hidden");
            const std::string error = render(s);
            if (!hasACES) {
                check(!error.empty() && (error.find("ACES2065-1") != std::string::npos), "ACES, a config without ACES2065-1: the render fails (" + error + ")");
                s.setInt("acesCompliant", 0);
                s.instanceChanged(kOfxTypeParameter, "acesCompliant");
                check(paramIsEnabled(s, "ocioOutputSpace") || paramIsEnabled(s, "ocioOutputSpaceIndex"), "Output Colorspace is enabled without ACES Compliant");
                continue;
            }
            auto in = error.empty() ? OIIO::ImageInput::open(file) : nullptr;
            if (!in) { check(false, "ACES, ACEScg: the file " + error); continue; }
            check(!in->seek_subimage(1, 0) && in->seek_subimage(0, 0), "ACES, Parts Split Views,Layers: a single part");
            std::vector<float> got((size_t)W * H * 4);
            const bool read = in->read_image(0, 0, 0, 4, OIIO::TypeDesc::FLOAT, got.data());
            float expected[3];
            for (int r = 0; r < 3; ++r) expected[r] = (float)(ap1ToAp0[r][0] * rgb[0] + ap1ToAp0[r][1] * rgb[1] + ap1ToAp0[r][2] * rgb[2]);
            bool same = read;
            for (int c = 0; same && (c < 3); ++c) same = std::fabs(got[c] - expected[c]) <= 2e-3f * expected[c]; // (half floats)
            char what[256];
            std::snprintf(what, sizeof(what), "ACES, ACEScg (%g, %g, %g): written as ACES2065-1 (%g, %g, %g), expected (%g, %g, %g)", rgb[0], rgb[1], rgb[2],
                          got[0], got[1], got[2], expected[0], expected[1], expected[2]);
            check(same, what);
        }
    }

    // Autocrop: the RGBA image is 0 but in box
    const OfxRectI box = { 10, 5, 20, 15 };
    for (const char* ext : { "exr", "tif" }) {
        for (const bool zeros : { false, true }) {
            const std::string file = outFile + ".i619autocrop." + ext;
            const ScopedRemove removeFile { file };
            WriterSession s;
            if (s.create(file, W, H, 1, WriterParams(), "fr.inria.openfx.WriteOIIO")) { ++failures; continue; }
            s.setInt("autocrop", 1);
            rect(&s.source(), W, H, 4, zeros ? OfxRectI { 0, 0, 0, 0 } : box, 1.f);
            const std::string error = render(s);
            auto in = error.empty() ? OIIO::ImageInput::open(file) : nullptr;
            if (!in) { check(false, std::string(ext) + ": autocrop: the file " + error); continue; }
            const OIIO::ImageSpec& spec = in->spec();
            // (y down in the file: the rows of the box from the top)
            const OfxRectI expected = zeros ? OfxRectI { 0, H - 1, 1, H } : OfxRectI { box.x1, H - box.y2, box.x2, H - box.y1 };
            char what[256];
            std::snprintf(what, sizeof(what), "%s, %s: autocrop: data window %dx%d at (%d,%d), expected %dx%d at (%d,%d)", ext,
                          zeros ? "zeros" : "a box", spec.width, spec.height, spec.x, spec.y, expected.x2 - expected.x1,
                          expected.y2 - expected.y1, expected.x1, expected.y1);
            check((spec.x == expected.x1) && (spec.y == expected.y1) && (spec.width == expected.x2 - expected.x1) && (spec.height == expected.y2 - expected.y1), what);
            if (std::strcmp(ext, "exr") == 0) {
                check((spec.full_x == 0) && (spec.full_y == 0) && (spec.full_width == W) && (spec.full_height == H), "exr: autocrop: the display window is the format");
            }
            if (!zeros) {
                std::vector<float> px((size_t)spec.width * spec.height * spec.nchannels);
                check(in->read_image(0, 0, 0, spec.nchannels, OIIO::TypeDesc::FLOAT, px.data())
                          && std::all_of(px.begin(), px.end(), [](float v) { return v == 1.f; }),
                      std::string(ext) + ": autocrop: the pixels of the box");
            }
        }
    }

    // the views and layers: left and right, the colour layer (RGBA) and depth (Z)
    const std::vector<std::string> oldViewNames = gViewNames;
    gViewNames = { "left", "right" };
    const ViewCountGuard viewCount(2);
    const std::string depthPlane = std::string(kNatronOfxImageComponentsPlaneName) + "depth" + kNatronOfxImageComponentsPlaneLabel + "depth"
        + kNatronOfxImageComponentsPlaneChannel + "Z";
    const std::string longPlane = std::string(kNatronOfxImageComponentsPlaneName) + "averyveryverylonglayername_xyz" + kNatronOfxImageComponentsPlaneLabel
        + "averyveryverylonglayername_xyz" + kNatronOfxImageComponentsPlaneChannel + "channelnameislongtoo";
    // the images of view 1, and of the depth plane of each view (declared before the sessions, which point to them)
    Clip view1, depth[2];
    view1.name = kOfxImageEffectSimpleSourceClipName;
    view1.connected = true;
    setupClipImage(&view1, W, H, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
    for (Clip& d : depth) {
        d.name = kOfxImageEffectSimpleSourceClipName;
        d.connected = true;
        setupClipImage(&d, W, H, kOfxImageComponentAlpha, kOfxBitDepthFloat, false);
    }
    struct NamesCase {
        const char* label;
        int parts; // the index of the Parts option: 0 "Single Part", 1 "Split Views", 2 "Split Views,Layers"
        const char* param; // a param set, or nullptr
        const char* value; // its value (a choice: the label of an option; a bool: "1"; else a string)
        bool longLayer; // the second layer is longPlane, not depthPlane
        // the channels of each part, and the view of each part ("" for none); or the error
        std::vector<std::vector<std::string>> channels;
        std::vector<std::string> partViews;
        std::vector<std::string> multiView;
        const char* error;
    };
    const NamesCase cases[] = {
        { "Single Part (view.layer.channel)", 0, nullptr, nullptr, false,
          { { "R", "G", "B", "A", "depth.Z", "right.R", "right.G", "right.B", "right.A", "right.depth.Z" } }, { "" }, { "left", "right" }, nullptr },
        { "Single Part, Standard Layer Names", 0, "standardLayerNames", "1", false,
          { { "R", "G", "B", "A", "depth.Z", "right.R", "right.G", "right.B", "right.A", "depth.right.Z" } }, { "" }, { "left", "right" }, nullptr },
        { "Single Part, Hero View right", 0, "heroView", "right", false,
          { { "left.R", "left.G", "left.B", "left.A", "left.depth.Z", "R", "G", "B", "A", "depth.Z" } }, { "" }, { "right", "left" }, nullptr },
        { "Single Part, Truncate Channel Names", 0, "truncateChannelNames", "1", true,
          { { "R", "G", "B", "A", "averyveryverylonglayername_xyz.", "right.R", "right.G", "right.B", "right.A", "right.averyveryverylonglayernam" } }, { "" },
          { "left", "right" }, nullptr },
        { "Split Views,Layers (the usual order)", 2, nullptr, nullptr, false, { { "R", "G", "B", "A" }, { "depth.Z" }, { "R", "G", "B", "A" }, { "depth.Z" } },
          { "left", "left", "right", "right" }, {}, nullptr },
        { "Split Views,Layers, First Part Layer depth", 2, "firstPart", "depth", false, { { "depth.Z" }, { "depth.Z" }, { "R", "G", "B", "A" }, { "R", "G", "B", "A" } },
          { "left", "right", "left", "right" }, {}, nullptr },
        { "Split Views,Layers, First Part Layer missing", 2, "firstPart", "missing", false, {}, {}, {}, "the layer missing is not written" },
    };
    for (const NamesCase& c : cases) {
        const std::string file = outFile + ".i619names.exr";
        const ScopedRemove removeFile { file };
        const std::string& layerPlane = c.longLayer ? longPlane : depthPlane;
        WriterParams wp;
        wp.ints.emplace_back("partSplitting", c.parts);
        WriterSession s;
        if (s.create(file, W, H, 1, wp, "fr.inria.openfx.WriteOIIO")) { ++failures; continue; }
        setupClipImage(&s.source(), W, H, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
        s.source().views[1] = &view1;
        for (int v = 0; v < 2; ++v) {
            Clip& d = depth[v];
            for (PropSet* p : { &d.image, &d.props }) pSetString(PH(p), kOfxImageEffectPropComponents, 0, layerPlane.c_str());
            (v ? view1 : s.source()).planes = { { layerPlane, &d } };
        }
        (void)s.clipPreferences();
        if (c.param) {
            if (!std::strcmp(c.param, "heroView")) {
                if (!s.setChoice(c.param, c.value)) { ++failures; continue; }
            } else if (!std::strcmp(c.value, "1")) {
                s.setInt(c.param, 1);
            } else {
                s.setString(c.param, c.value);
            }
            if (paramIsSecret(s, c.param)) { check(false, std::string(c.label) + ": " + c.param + " is shown"); continue; }
        }
        const std::string error = render(s, { kFnOfxImagePlaneColour, layerPlane }, 2);
        if (c.error) {
            check(!error.empty() && (error.find(c.error) != std::string::npos), std::string(c.label) + ": the render fails (" + error + ")");
            continue;
        }
        auto in = error.empty() ? OIIO::ImageInput::open(file) : nullptr;
        if (!in) { check(false, std::string(c.label) + ": the file " + error); continue; }
        std::vector<std::vector<std::string>> channels;
        std::vector<std::string> partViews;
        std::vector<std::string> multiView;
        for (int n = 0; in->seek_subimage(n, 0); ++n) {
            // (OpenImageIO's EXR reader gives the channels of a part in OpenEXR's order, sorted, with R, G, B, A
            // first: the order is not checked in a single part)
            channels.push_back(in->spec().channelnames);
            if (c.parts == 0) std::sort(channels.back().begin(), channels.back().end());
            partViews.push_back(in->spec().get_string_attribute("view"));
            if (n == 0) {
                const OIIO::ParamValue* mv = in->spec().find_attribute("multiView");
                for (int i = 0; mv && (i < mv->nvalues() * (int)mv->type().numelements()); ++i) multiView.push_back(mv->get<OIIO::ustring>(i).string());
            }
        }
        std::string got;
        for (size_t n = 0; n < channels.size(); ++n) {
            got += (n ? " | " : "") + partViews[n] + ":";
            for (const std::string& ch : channels[n]) got += " " + ch;
        }
        std::vector<std::vector<std::string>> expected = c.channels;
        if (c.parts == 0) std::sort(expected[0].begin(), expected[0].end());
        for (size_t i = 0; i < multiView.size(); ++i) got += (i ? "," : ", multiView ") + multiView[i];
        check((channels == expected) && (partViews == c.partViews) && (multiView == c.multiView), std::string(c.label) + ": " + got);
    }
    // #680: a plane that the second view lacks (the host gives no image of it) is black in its part, or in its
    // channels, with Parts Split Views,Layers, Split Views and Single Part, and the other planes keep their parts and
    // channels. With Split Views,Layers, the plane after it was written into its part (a 1-channel depth into the
    // 4-channel part of the colour), and the last part was not written.
    {
        // the values of the colour and depth planes of each view: left 0.25 and 0.75, right 0.5 and 1
        const auto fill = [W, H](Clip& c, int nComps, float value) {
            float* px = reinterpret_cast<float*>(c.buffer.data());
            std::fill(px, px + (size_t)W * H * nComps, value);
        };
        for (int parts : { 2, 1, 0 }) {
            for (bool colourMissing : { false, true }) {
                const std::string label = std::string(parts == 2 ? "Split Views,Layers" : (parts == 1 ? "Split Views" : "Single Part")) + ", the right view without its "
                    + (colourMissing ? "colour" : "depth") + " layer";
                const std::string file = outFile + ".i680.exr";
                const ScopedRemove removeFile { file };
                WriterParams wp;
                wp.ints.emplace_back("partSplitting", parts);
                WriterSession s;
                if (s.create(file, W, H, 1, wp, "fr.inria.openfx.WriteOIIO")) { ++failures; continue; }
                setupClipImage(&s.source(), W, H, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
                setupClipImage(&view1, W, H, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
                fill(s.source(), 4, 0.25f);
                fill(view1, 4, 0.5f);
                s.source().views[1] = &view1;
                for (int v = 0; v < 2; ++v) {
                    Clip& d = depth[v];
                    setupClipImage(&d, W, H, kOfxImageComponentAlpha, kOfxBitDepthFloat, false);
                    for (PropSet* p : { &d.image, &d.props }) pSetString(PH(p), kOfxImageEffectPropComponents, 0, depthPlane.c_str());
                    fill(d, 1, v ? 1.f : 0.75f);
                }
                s.source().planes = { { depthPlane, &depth[0] } };
                if (colourMissing) {
                    view1.planes = { { depthPlane, &depth[1] }, { kFnOfxImagePlaneColour, nullptr } };
                } else {
                    view1.planes = { { depthPlane, nullptr } };
                }
                (void)s.clipPreferences();
                const std::string error = render(s, { kFnOfxImagePlaneColour, depthPlane }, 2);
                auto in = error.empty() ? OIIO::ImageInput::open(file) : nullptr;
                if (!in) { check(false, label + ": the file " + error); continue; }
                // every channel of every part: its name (with the part's view, if any) and whether all its pixels
                // have the value of its view and layer (0 for the missing layer of the right view)
                std::string got;
                bool values = true;
                int nParts = 0;
                for (; in->seek_subimage(nParts, 0); ++nParts) {
                    const OIIO::ImageSpec spec = in->spec();
                    const std::string partView = spec.get_string_attribute("view");
                    std::vector<float> px((size_t)spec.width * spec.height * spec.nchannels);
                    if (!in->read_image(nParts, 0, 0, spec.nchannels, OIIO::TypeDesc::FLOAT, px.data())) { values = false; continue; }
                    got += (nParts ? " | " : "") + partView + ":";
                    for (int ch = 0; ch < spec.nchannels; ++ch) {
                        const std::string& name = spec.channelnames[ch];
                        got += " " + name;
                        const bool right = (partView == "right") || (name.compare(0, 6, "right.") == 0);
                        const bool isDepth = (name.find("depth.") != std::string::npos);
                        const bool missing = right && (isDepth != colourMissing);
                        const float v = missing ? 0.f : (isDepth ? (right ? 1.f : 0.75f) : (right ? 0.5f : 0.25f));
                        for (size_t i = ch; i < px.size(); i += spec.nchannels) {
                            if (px[i] != v) {
                                if (values) std::printf("  %s: part %d channel %s: %g, expected %g\n", label.c_str(), nParts, name.c_str(), px[i], v);
                                values = false;
                                break;
                            }
                        }
                    }
                }
                const char* expected = (parts == 2) ? "left: R G B A | left: depth.Z | right: R G B A | right: depth.Z"
                                                    : (parts == 1 ? "left: R G B A depth.Z | right: R G B A depth.Z"
                                                                  : ": R G B A depth.Z right.R right.G right.B right.A right.depth.Z");
                check(got == expected, label + ": the parts and channels (" + got + ")");
                check(values, label + ": the pixels of each layer, 0 for the missing one");
            }
        }
        // the output (the writer passes its input through) of the view that it renders: a layer that this view lacks
        // is black, as in the single-layer path, and the other is its input. (With Views "All", the render of view 0
        // writes every view: here, the left view lacks its depth layer; the render of the right view outputs its own
        // layers, #742.) With Split Views,Layers.
        {
            const std::string file = outFile + ".i680out.exr";
            const ScopedRemove removeFile { file };
            WriterParams wp;
            wp.ints.emplace_back("partSplitting", 2);
            Clip outDepth, outRight, outRightDepth; // (declared before the session, which points to them)
            WriterSession s;
            if (!s.create(file, W, H, 1, wp, "fr.inria.openfx.WriteOIIO") && s.output()) {
                setupClipImage(&s.source(), W, H, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
                setupClipImage(&view1, W, H, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
                fill(s.source(), 4, 0.25f);
                fill(view1, 4, 0.5f);
                s.source().views[1] = &view1;
                setupClipImage(&depth[1], W, H, kOfxImageComponentAlpha, kOfxBitDepthFloat, false);
                for (PropSet* p : { &depth[1].image, &depth[1].props }) pSetString(PH(p), kOfxImageEffectPropComponents, 0, depthPlane.c_str());
                fill(depth[1], 1, 1.f);
                s.source().planes = { { depthPlane, nullptr } };
                view1.planes = { { depthPlane, &depth[1] } };
                Clip& out = *s.output();
                out.connected = true;
                setupClipImage(&out, W, H, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
                fill(out, 4, 9.f); // (unwritten)
                outDepth.name = out.name;
                outDepth.connected = true;
                setupClipImage(&outDepth, W, H, kOfxImageComponentAlpha, kOfxBitDepthFloat, false);
                for (PropSet* p : { &outDepth.image, &outDepth.props }) pSetString(PH(p), kOfxImageEffectPropComponents, 0, depthPlane.c_str());
                fill(outDepth, 1, 9.f);
                out.planes = { { depthPlane, &outDepth } };
                outRight.name = outRightDepth.name = out.name;
                outRight.connected = outRightDepth.connected = true;
                setupClipImage(&outRight, W, H, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
                fill(outRight, 4, 9.f);
                setupClipImage(&outRightDepth, W, H, kOfxImageComponentAlpha, kOfxBitDepthFloat, false);
                for (PropSet* p : { &outRightDepth.image, &outRightDepth.props }) pSetString(PH(p), kOfxImageEffectPropComponents, 0, depthPlane.c_str());
                fill(outRightDepth, 1, 9.f);
                outRight.planes = { { depthPlane, &outRightDepth } };
                out.views[1] = &outRight;
                (void)s.clipPreferences();
                const std::string error = render(s, { kFnOfxImagePlaneColour, depthPlane }, 2);
                const float* colour = reinterpret_cast<const float*>(out.buffer.data());
                const float* black = reinterpret_cast<const float*>(outDepth.buffer.data());
                const float* rightColour = reinterpret_cast<const float*>(outRight.buffer.data());
                const float* rightDepth = reinterpret_cast<const float*>(outRightDepth.buffer.data());
                check(error.empty(), "Split Views,Layers, the left view without its depth layer: the render " + (error.empty() ? std::string("succeeds") : error));
                check(std::all_of(colour, colour + (size_t)W * H * 4, [](float v) { return v == 0.25f; }),
                      "the output of the left view's colour layer is its input (" + std::to_string(colour[0]) + ", expected 0.25)");
                check(std::all_of(black, black + (size_t)W * H, [](float v) { return v == 0.f; }),
                      "the output of the left view's missing depth layer is black (" + std::to_string(black[0]) + ")");
                check(std::all_of(rightColour, rightColour + (size_t)W * H * 4, [](float v) { return v == 0.5f; })
                          && std::all_of(rightDepth, rightDepth + (size_t)W * H, [](float v) { return v == 1.f; }),
                      "the outputs of the right view's layers are its inputs (" + std::to_string(rightColour[0]) + " and " + std::to_string(rightDepth[0])
                          + ", expected 0.5 and 1)");
                out.connected = false;
                setupClipImage(&out, W, H, kOfxImageComponentRGBA, kOfxBitDepthFloat, true);
                out.planes.clear();
                out.views.clear();
            } else {
                ++failures;
            }
        }
        // a layer that the right view has with other channels than the left one (RGB, not RGBA): the render fails,
        // with each Parts option (the parts and channels were declared from the left view)
        for (int parts : { 2, 1, 0 }) {
            const std::string file = outFile + ".i680comps.exr";
            const ScopedRemove removeFile { file };
            WriterParams wp;
            wp.ints.emplace_back("partSplitting", parts);
            WriterSession s;
            if (s.create(file, W, H, 1, wp, "fr.inria.openfx.WriteOIIO")) { ++failures; continue; }
            setupClipImage(&s.source(), W, H, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
            setupClipImage(&view1, W, H, kOfxImageComponentRGB, kOfxBitDepthFloat, false);
            s.source().views[1] = &view1;
            for (int v = 0; v < 2; ++v) {
                Clip& d = depth[v];
                setupClipImage(&d, W, H, kOfxImageComponentAlpha, kOfxBitDepthFloat, false);
                for (PropSet* p : { &d.image, &d.props }) pSetString(PH(p), kOfxImageEffectPropComponents, 0, depthPlane.c_str());
            }
            s.source().planes = { { depthPlane, &depth[0] } };
            view1.planes = { { depthPlane, &depth[1] } };
            (void)s.clipPreferences();
            const std::string error = render(s, { kFnOfxImagePlaneColour, depthPlane }, 2);
            check(error.find("of the view right has 3 channels, and 4 in the view left") != std::string::npos, "Parts " + std::to_string(parts) + ", the right view's colour layer RGB, the left one RGBA: the render fails (" + error + ")");
        }
        view1.planes.clear();
        // (the next tests use an RGBA right view)
        setupClipImage(&view1, W, H, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
    }
    {
        // two channels that become the same name
        const std::string file = outFile + ".i619names.exr";
        const ScopedRemove removeFile { file };
        // (a layer of 30 bytes: its channels are all "abcdefghijklmnopqrstuvwxyz0123.")
        std::string twin = std::string(kNatronOfxImageComponentsPlaneName) + "abcdefghijklmnopqrstuvwxyz0123" + kNatronOfxImageComponentsPlaneLabel
            + "abcdefghijklmnopqrstuvwxyz0123";
        for (const char* ch : { "X1", "X2", "X3", "X4" }) twin += std::string(kNatronOfxImageComponentsPlaneChannel) + ch;
        WriterParams wp;
        wp.ints.emplace_back("partSplitting", 0);
        WriterSession s;
        if (!s.create(file, W, H, 1, wp, "fr.inria.openfx.WriteOIIO")) {
            Clip uv;
            uv.name = kOfxImageEffectSimpleSourceClipName;
            uv.connected = true;
            setupClipImage(&uv, W, H, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
            for (PropSet* p : { &uv.image, &uv.props }) pSetString(PH(p), kOfxImageEffectPropComponents, 0, twin.c_str());
            s.source().planes = { { twin, &uv } };
            s.setInt("truncateChannelNames", 1);
            const ViewCountGuard oneView(1);
            const std::string error = render(s, { kFnOfxImagePlaneColour, twin }, 1);
            check(error.find("two channels would be named") != std::string::npos, "Truncate Channel Names: names that become the same are refused (" + error + ")");
        } else {
            ++failures;
        }
    }
    {
        // Hero View, Standard Layer Names and First Part Layer are shown where they apply
        const ViewCountGuard twoViews(2); // (the case above had one view)
        for (int parts = 0; parts < 3; ++parts) {
            for (const char* ext : { "exr", "tif" }) {
                const std::string file = outFile + ".i619shown." + ext;
                WriterParams wp;
                wp.ints.emplace_back("partSplitting", parts);
                WriterSession s;
                if (s.create(file, W, H, 1, wp, "fr.inria.openfx.WriteOIIO")) { ++failures; continue; }
                const bool exr = !std::strcmp(ext, "exr");
                const bool views = exr && (parts == 0);
                const bool firstPart = (parts == 2) && !paramIsSecret(s, "partSplitting");
                check((paramIsSecret(s, "heroView") == !views) && (paramIsSecret(s, "standardLayerNames") == !views) && (paramIsSecret(s, "firstPart") == !firstPart),
                      std::string(ext) + ", Parts " + std::to_string(parts) + ": Hero View and Standard Layer Names " + (views ? "shown" : "hidden")
                          + ", First Part Layer " + (firstPart ? "shown" : "hidden"));
                if (exr && (parts == 0)) {
                    s.setChoice("partSplitting", "Split Views,Layers");
                    s.instanceChanged(kOfxTypeParameter, "partSplitting");
                    check(paramIsSecret(s, "heroView") && !paramIsSecret(s, "firstPart"), "exr: Split Views,Layers hides Hero View and shows First Part Layer");
                }
            }
        }
    }
    if (OIIO::openimageio_version() >= 30107) {
        // a stereo ACES container: the views right (no prefix) and left (left.R...), with Hero View right; the default
        // hero view, left, is refused
        const ViewCountGuard twoViews(2);
        for (const bool heroRight : { true, false }) {
            const std::string file = outFile + ".i619aces-stereo.exr";
            const ScopedRemove removeFile { file };
            WriterSession s;
            if (s.create(file, W, H, 1, WriterParams(), "fr.inria.openfx.WriteOIIO")) { ++failures; continue; }
            setupClipImage(&s.source(), W, H, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
            s.source().views[1] = &view1;
            s.source().planes.clear();
            view1.planes.clear();
            (void)s.clipPreferences();
            s.setInt("acesCompliant", 1);
            s.instanceChanged(kOfxTypeParameter, "acesCompliant");
            if (heroRight && !s.setChoice("heroView", "right")) { ++failures; continue; }
            const char* const oldContents = "an existing file";
            if (!heroRight) {
                std::ofstream(file, std::ios::binary) << oldContents;
            }
            const std::string error = render(s, { kFnOfxImagePlaneColour }, 2);
            if (!heroRight) {
                check(!error.empty() && (error.find("set Hero View to right") != std::string::npos), "ACES, 2 views, Hero View First View (left): refused (" + error + ")");
                std::ifstream old(file, std::ios::binary);
                const std::string contents((std::istreambuf_iterator<char>(old)), std::istreambuf_iterator<char>());
                check(contents == oldContents, "ACES, 2 views, Hero View First View (left): the refused render leaves the existing file");
                continue;
            }
            auto in = error.empty() ? OIIO::ImageInput::open(file) : nullptr;
            if (!in) { check(false, "ACES, 2 views, Hero View right: the file " + error); continue; }
            std::vector<std::string> channels = in->spec().channelnames;
            std::sort(channels.begin(), channels.end());
            const std::vector<std::string> expected = { "A", "B", "G", "R", "left.A", "left.B", "left.G", "left.R" };
            std::vector<std::string> multiView;
            const OIIO::ParamValue* mv = in->spec().find_attribute("multiView");
            for (int i = 0; mv && (i < mv->nvalues() * (int)mv->type().numelements()); ++i) multiView.push_back(mv->get<OIIO::ustring>(i).string());
            std::string got;
            for (const std::string& ch : channels) got += " " + ch;
            check((channels == expected) && (multiView == std::vector<std::string> { "right", "left" }) && (in->spec().get_int_attribute("acesImageContainerFlag") == 1),
                  "ACES, 2 views, Hero View right: the channels" + got + " and multiView right, left");
        }
    }
    {
        // First Part Layer rgba with the layers rgba, depth and albedo (in that order): the others come in
        // alphanumeric order, albedo then depth (the parts of a layer in the order of the views)
        const std::string file = outFile + ".i619firstpart.exr";
        const ScopedRemove removeFile { file };
        const ViewCountGuard twoViews(2);
        const std::string albedoPlane = std::string(kNatronOfxImageComponentsPlaneName) + "albedo" + kNatronOfxImageComponentsPlaneLabel + "albedo"
            + kNatronOfxImageComponentsPlaneChannel + "Y";
        Clip albedo[2];
        WriterParams wp;
        wp.ints.emplace_back("partSplitting", 2);
        WriterSession s;
        if (!s.create(file, W, H, 1, wp, "fr.inria.openfx.WriteOIIO")) {
            setupClipImage(&s.source(), W, H, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
            s.source().views[1] = &view1;
            for (int v = 0; v < 2; ++v) {
                for (Clip* c : { &depth[v], &albedo[v] }) {
                    c->name = kOfxImageEffectSimpleSourceClipName;
                    c->connected = true;
                    setupClipImage(c, W, H, kOfxImageComponentAlpha, kOfxBitDepthFloat, false);
                }
                for (PropSet* p : { &depth[v].image, &depth[v].props }) pSetString(PH(p), kOfxImageEffectPropComponents, 0, depthPlane.c_str());
                for (PropSet* p : { &albedo[v].image, &albedo[v].props }) pSetString(PH(p), kOfxImageEffectPropComponents, 0, albedoPlane.c_str());
                (v ? view1 : s.source()).planes = { { depthPlane, &depth[v] }, { albedoPlane, &albedo[v] } };
            }
            (void)s.clipPreferences();
            s.setString("firstPart", "rgba");
            const std::string error = render(s, { kFnOfxImagePlaneColour, depthPlane, albedoPlane }, 2);
            auto in = error.empty() ? OIIO::ImageInput::open(file) : nullptr;
            std::string got;
            for (int n = 0; in && in->seek_subimage(n, 0); ++n) got += (n ? " | " : "") + std::string(in->spec().get_string_attribute("view")) + ":" + in->spec().channelnames[0];
            check(got == "left:R | right:R | left:albedo.Y | right:albedo.Y | left:depth.Z | right:depth.Z", "First Part Layer rgba, then albedo and depth: " + (in ? got : error));
        } else {
            ++failures;
        }
    }
    {
        // Autocrop, Split Views,Layers: the colour layer is 0.5 everywhere, the depth of view v is 0 but in a box
        const std::string file = outFile + ".i619autocrop-parts.exr";
        const ScopedRemove removeFile { file };
        const OfxRectI boxes[2] = { { 10, 5, 20, 15 }, { 30, 20, 34, 40 } };
        const ViewCountGuard twoViews(2); // (the case above had one view)
        WriterParams wp;
        wp.ints.emplace_back("partSplitting", 2);
        WriterSession s;
        if (!s.create(file, W, H, 1, wp, "fr.inria.openfx.WriteOIIO")) {
            setupClipImage(&s.source(), W, H, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
            rect(&s.source(), W, H, 4, OfxRectI { 0, 0, W, H }, 0.5f);
            rect(&view1, W, H, 4, OfxRectI { 0, 0, W, H }, 0.5f);
            s.source().views[1] = &view1;
            for (int v = 0; v < 2; ++v) {
                Clip& d = depth[v];
                setupClipImage(&d, W, H, kOfxImageComponentAlpha, kOfxBitDepthFloat, false);
                rect(&d, W, H, 1, boxes[v], 2.f);
                for (PropSet* p : { &d.image, &d.props }) pSetString(PH(p), kOfxImageEffectPropComponents, 0, depthPlane.c_str());
                (v ? view1 : s.source()).planes = { { depthPlane, &d } };
            }
            (void)s.clipPreferences();
            s.setInt("autocrop", 1);
            const std::string error = render(s, { kFnOfxImagePlaneColour, depthPlane }, 2);
            auto in = error.empty() ? OIIO::ImageInput::open(file) : nullptr;
            if (!in) {
                check(false, "Autocrop, Split Views,Layers: the file " + error);
            } else {
                // the parts: left RGBA, left depth, right RGBA, right depth
                const OfxRectI expected[4] = { { 0, 0, W, H }, { boxes[0].x1, H - boxes[0].y2, boxes[0].x2, H - boxes[0].y1 }, { 0, 0, W, H },
                                               { boxes[1].x1, H - boxes[1].y2, boxes[1].x2, H - boxes[1].y1 } };
                int n = 0;
                for (; n < 4; ++n) {
                    const OIIO::ImageSpec spec = in->spec(n, 0); // (a copy: read_image() changes the subimage)
                    if (spec.nchannels == 0) break;
                    const OfxRectI& e = expected[n];
                    std::vector<float> px((size_t)spec.width * spec.height * spec.nchannels);
                    const bool read = in->read_image(n, 0, 0, spec.nchannels, OIIO::TypeDesc::FLOAT, px.data());
                    const float value = (n % 2) ? 2.f : 0.5f;
                    char what[256];
                    std::snprintf(what, sizeof(what), "Autocrop, Split Views,Layers: part %d: data window %dx%d at (%d,%d), display %dx%d", n, spec.width,
                                  spec.height, spec.x, spec.y, spec.full_width, spec.full_height);
                    check((spec.x == e.x1) && (spec.y == e.y1) && (spec.width == e.x2 - e.x1) && (spec.height == e.y2 - e.y1) && (spec.full_width == W)
                              && (spec.full_height == H) && read && std::all_of(px.begin(), px.end(), [value](float v) { return v == value; }),
                          what);
                }
                check(n == 4, "Autocrop, Split Views,Layers: 4 parts");
            }
        } else {
            ++failures;
        }
    }
    gViewNames = oldViewNames;
    if (!failures) std::printf("  PASS\n");
    return failures;
}

// #593: GenericWriter shows Clip To RoD in a file format that holds a display window (WriteOIIO: EXR, not PNG), with
// any format type, as Natron 2.5.0 did once the file name was set: also when the instance is created, and after the
// user changes the format type or the file. The instance creation showed it only with the project format.
int testWriterClipToRoDVisibility(const std::string& outFile)
{
    std::printf("==== WriteOIIO: Clip To RoD is shown in a format with a display window, with any Format Type (issue #593) ====\n");
    const std::string exr = outFile + ".i593vis.exr", exr2 = outFile + ".i593vis2.exr", png = outFile + ".i593vis.png";
    const ScopedRemove removeFiles { exr, exr2, png };
    int failures = 0;
    const Expect expect { failures };
    {
        WriterSession s;
        if (s.create(exr, 32, 16, 1, WriterParams(), "fr.inria.openfx.WriteOIIO")) return 1;
        expect(!paramIsSecret(s, "clipToRoD"), "EXR, Project Format (the default): shown");
        s.setInt("formatType", 0); // Input Format
        expect(ok(s.instanceChanged(kOfxTypeParameter, "formatType")) && !paramIsSecret(s, "clipToRoD"), "EXR, Format Type changed to Input Format: shown");
        s.setFilename(exr2);
        expect(ok(s.instanceChanged(kOfxTypeParameter, kOfxImageEffectFileParamName)) && !paramIsSecret(s, "clipToRoD"), "EXR, Input Format, the file changed: shown");
        s.setInt("formatType", 2); // Fixed Format
        expect(ok(s.instanceChanged(kOfxTypeParameter, "formatType")) && !paramIsSecret(s, "clipToRoD"), "EXR, Format Type changed to Fixed Format: shown");
        s.setFilename(png);
        expect(ok(s.instanceChanged(kOfxTypeParameter, kOfxImageEffectFileParamName)) && paramIsSecret(s, "clipToRoD"), "PNG (no display window), Fixed Format: hidden");
        s.setInt("formatType", 1); // Project Format
        expect(ok(s.instanceChanged(kOfxTypeParameter, "formatType")) && paramIsSecret(s, "clipToRoD"), "PNG, Format Type changed to Project Format: hidden");
    }
    {
        // a node created with an empty file name (as in Natron), then given an EXR file name
        WriterSession s;
        if (s.create(std::string(), 32, 16, 1, WriterParams(), "fr.inria.openfx.WriteOIIO")) return failures + 1;
        expect(paramIsSecret(s, "clipToRoD"), "empty file name: hidden");
        s.setFilename(exr);
        expect(ok(s.instanceChanged(kOfxTypeParameter, kOfxImageEffectFileParamName)) && !paramIsSecret(s, "clipToRoD"), "empty file name, then an EXR file: shown");
    }
    return failures;
}

// #593: WriteOIIO, an EXR file of two views of different sizes and origins, with Views "All" (the default): view 0 is
// 16x8 at (0,0) and view 1 24x12 at (5,-2), each with a black, transparent 1-pixel border (as a Crop gives in Natron),
// so their RoDs are (-1,-1)-(17,9) and (4,-3)-(30,11), and neither contains the other. The render of view 0 writes both
// views, and each view has its own RoD, which the plane suite V2 gives for each view ("get the rod on the given clip at
// the given time for the given view", nuke/fnOfxExtensions.h). With Clip To RoD and the project format (32x16):
// - with a part per view (Parts "Split Views,Layers" and "Split Views"), each part has the RoD of its view as its data
//   window;
// - with "Single Part", the part has the union of the RoDs, and each view is black out of its own.
// GenericWriter wrote every view in the window of view 0, and view 1 was cropped. With Format "Input" and without Clip
// To RoD, in a host without the clip format, such as this one, the format of each view is its own RoD: the parts keep
// their own data windows, but share one display window, the union (OpenEXR refuses the parts of a multi-part file whose
// display windows differ).
int testWriteOIIOViewsRoD(const std::string& outFile)
{
    std::printf("==== WriteOIIO EXR, Views All: each view has its own RoD (issue #593) ====\n");
    setMultiPlanarHost();
    const ViewCountGuard viewCount(2);
    struct View {
        int x, y, w, h; // the image in the border (the RoD is one pixel larger on each side)
        float value;    // its R, G and B
        OfxRectI rod() const { return OfxRectI { x - 1, y - 1, x + w + 1, y + h + 1 }; }
        bool inImage(int px, int py) const { return (px >= x) && (px < x + w) && (py >= y) && (py < y + h); }
    };
    const View views[2] = { { 0, 0, 16, 8, 0.25f }, { 5, -2, 24, 12, 0.75f } };
    const OfxRectI unionRoD = { -1, -3, 30, 11 };
    const OfxRectI project = { 0, 0, 32, 16 }; // the project format
    // the image and RoD of view v in clip c
    auto setupView = [](Clip* c, const View& v) {
        const OfxRectI r = v.rod();
        const int w = r.x2 - r.x1, h = r.y2 - r.y1;
        setupClipImage(c, w, h, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
        float* px = reinterpret_cast<float*>(c->buffer.data());
        for (int j = 0; j < h; ++j) {
            for (int i = 0; i < w; ++i) {
                const bool in = v.inImage(r.x1 + i, r.y1 + j);
                float* p = px + ((size_t)j * w + i) * 4;
                p[0] = p[1] = p[2] = in ? v.value : 0.f;
                p[3] = in ? 1.f : 0.f;
            }
        }
        const int bounds[4] = { r.x1, r.y1, r.x2, r.y2 };
        pSetIntN(PH(&c->image), kOfxImagePropBounds, 4, bounds);
        pSetIntN(PH(&c->image), kOfxImagePropRegionOfDefinition, 4, bounds);
        const double rod[4] = { (double)r.x1, (double)r.y1, (double)r.x2, (double)r.y2 };
        pSetDoubleN(PH(&c->props), kOfxImageEffectPropRegionOfDefinition, 4, rod);
    };
    struct Case {
        const char* label;
        int parts;        // the index of the Parts option: 0 "Single Part", 1 "Split Views", 2 "Split Views,Layers"
        bool inputFormat; // Format "Input" without Clip To RoD, else "Project Format" with Clip To RoD
    };
    const Case cases[] = {
        { "Split Views,Layers, Clip To RoD", 2, false },
        { "Split Views, Clip To RoD", 1, false },
        { "Single Part, Clip To RoD", 0, false },
        { "Split Views, Format Input", 1, true },
        { "Single Part, Format Input", 0, true },
    };
    int failures = 0;
    for (const Case& c : cases) {
        const std::string file = outFile + ".i593.exr";
        const ScopedRemove removeFile { file };
        Clip view1; // the image and RoD of view 1 (declared before the session, which points to it)
        view1.name = kOfxImageEffectSimpleSourceClipName;
        view1.connected = true;
        setupView(&view1, views[1]);
        WriterParams wp;
        wp.ints.emplace_back("partSplitting", c.parts);
        WriterSession s;
        if (s.create(file, project.x2, project.y2, 1, wp, "fr.inria.openfx.WriteOIIO")) { ++failures; continue; }
        s.setProject(OfxPointD { (double)project.x2, (double)project.y2 }, OfxPointD { 0., 0. }, 1.);
        if (paramIsSecret(s, "clipToRoD")) { std::printf("  FAIL: %s: the Clip To RoD param is not visible\n", c.label); ++failures; continue; }
        s.setInt("formatType", c.inputFormat ? 0 : 1); // Input Format, Project Format
        s.setInt("clipToRoD", c.inputFormat ? 0 : 1);
        setupView(&s.source(), views[0]);
        s.source().views[1] = &view1;
        (void)s.clipPreferences();
        // as Natron renders: each view in its own RoD, view 0 first (it writes the file), then view 1 (nothing to do)
        const OfxStatus st = s.begin(1);
        const OfxStatus r0 = ok(st) ? s.render(1., views[0].rod(), 0) : st;
        const OfxStatus r1 = ok(r0) ? s.render(1., views[1].rod(), 1) : r0;
        const OfxStatus est = ok(st) ? s.end(1) : st;
        if (!ok(r0) || !ok(r1) || !ok(est)) { std::printf("  FAIL: %s: the render: \"%s\"\n", c.label, persistentError().c_str()); ++failures; continue; }

        auto in = OIIO::ImageInput::open(file);
        if (!in) { std::printf("  FAIL: %s: cannot read back %s: %s\n", c.label, file.c_str(), OIIO::geterror().c_str()); ++failures; continue; }
        const OfxRectI& display = c.inputFormat ? unionRoD : project;
        // the parts of the file: in each, the views (channels 4k to 4k+3) and its data window
        struct Part {
            std::vector<int> views;
            OfxRectI window;
        };
        const std::vector<Part> parts = c.parts ? std::vector<Part> { { { 0 }, views[0].rod() }, { { 1 }, views[1].rod() } }
                                                : std::vector<Part> { { { 0, 1 }, unionRoD } };
        int n = 0;
        for (; in->seek_subimage(n, 0); ++n) {
            if (n >= (int)parts.size()) continue;
            const OIIO::ImageSpec& spec = in->spec();
            const OfxRectI& w = parts[n].window;
            // the data window, y down in the display window (WriteOIIOPlugin::setPartWindows())
            const int x1 = w.x1, y1 = display.y1 + display.y2 - w.y2;
            const std::string view = spec.get_string_attribute("view");
            std::printf("  %s: subimage %d, view \"%s\": data window %dx%d at (%d,%d), display window %dx%d at (%d,%d), %d channels\n", c.label, n,
                        view.c_str(), spec.width, spec.height, spec.x, spec.y, spec.full_width, spec.full_height,
                        spec.full_x, spec.full_y, spec.nchannels);
            if ((spec.width != w.x2 - w.x1) || (spec.height != w.y2 - w.y1) || (spec.x != x1) || (spec.y != y1)
                || (spec.full_x != display.x1) || (spec.full_y != display.y1) || (spec.full_width != display.x2 - display.x1)
                || (spec.full_height != display.y2 - display.y1) || (spec.nchannels != 4 * (int)parts[n].views.size())) {
                std::printf("  FAIL: %s: subimage %d: expected the data window %dx%d at (%d,%d), the display window %dx%d at (%d,%d), and %d channels\n",
                            c.label, n, w.x2 - w.x1, w.y2 - w.y1, x1, y1, display.x2 - display.x1, display.y2 - display.y1, display.x1, display.y1,
                            4 * (int)parts[n].views.size());
                ++failures;
                continue;
            }
            std::vector<float> px((size_t)spec.width * spec.height * spec.nchannels);
            if (!in->read_image(n, 0, 0, spec.nchannels, OIIO::TypeDesc::FLOAT, px.data())) {
                std::printf("  FAIL: %s: subimage %d can not be read: %s\n", c.label, n, in->geterror().c_str());
                ++failures;
                continue;
            }
            // each view of the part: R is one value (not 0) in the image of the view, and 0 everywhere else (its
            // border, and out of its RoD)
            for (std::size_t k = 0; k < parts[n].views.size(); ++k) {
                const View& v = views[parts[n].views[k]];
                int wrong = 0;
                float value = -1.f;
                for (int j = 0; j < spec.height; ++j) {
                    for (int i = 0; i < spec.width; ++i) {
                        const int ox = spec.x + i, oy = display.y1 + display.y2 - 1 - (spec.y + j); // (OFX, y up)
                        const float r = px[((size_t)j * spec.width + i) * spec.nchannels + 4 * k];
                        if (!v.inImage(ox, oy)) {
                            wrong += (r != 0.f) ? 1 : 0;
                        } else if (value < 0.f) {
                            value = r;
                            wrong += (r == 0.f) ? 1 : 0;
                        } else {
                            wrong += (r != value) ? 1 : 0;
                        }
                    }
                }
                if (wrong || (value <= 0.f)) {
                    std::printf("  FAIL: %s: subimage %d, view %d: %d pixels differ from one value in its %dx%d image at (%d,%d) and 0 elsewhere\n",
                                c.label, n, parts[n].views[k], wrong, v.w, v.h, v.x, v.y);
                    ++failures;
                }
            }
        }
        (void)in->geterror(); // seek_subimage() past the last one sets an error
        if (n != (int)parts.size()) { std::printf("  FAIL: %s: %d subimages instead of %d\n", c.label, n, (int)parts.size()); ++failures; }
    }
    if (!failures) std::printf("  PASS\n");
    return failures;
}

// #742: WriteOIIO, an EXR file of two views, with Views "All" (the default): the render of view 0 writes both views,
// and the render of each view outputs its own input view (the writer passes its input through), black where that view
// has no input image. The render of view 1 returned at once, and its output image was left unwritten (here 9). Cases
// of view 1 (W x H, RGBA, unless said otherwise):
// - an input image, and no input image (black output);
// - an input image smaller than the render window and an RGB output (other channel counts): black around it; an RGB
//   input image in an RGBA output: opaque in the input image (as a host converts RGB to RGBA); an Alpha input image in
//   an RGBA output: in its alpha channel, RGB black;
// - an input image of other components than the output image (#758, the table of conversions below), also in the
//   render of view 0, whose input image is the render window with packed rows (it was refused there);
// - the colour and a depth plane: each output plane is its input plane;
// - the render aborted: no error (the render returns after fetching the input image, before the output image is
//   fetched; it also passes without the fix, where the render returned at once); the output image can not be fetched
//   without an abort: the render fails.
int testWriteOIIOViewsAllOutput(const std::string& outFile)
{
    std::printf("==== WriteOIIO EXR, Views All: the output of each view is its input view (issue #742) ====\n");
    setMultiPlanarHost();
    const ViewCountGuard viewCount(2);
    const int W = 8, H = 4;
    const OfxRectI win = { 0, 0, W, H };
    const OfxRectI inside = { 2, 1, 6, 3 }; // the input image of view 1 in the "smaller" case
    const std::string depthPlane = std::string(kNatronOfxImageComponentsPlaneName) + "depth" + kNatronOfxImageComponentsPlaneLabel + "depth"
        + kNatronOfxImageComponentsPlaneChannel + "Z";
    const auto fill = [](Clip& c, float value) {
        float* px = reinterpret_cast<float*>(c.buffer.data());
        std::fill(px, px + c.buffer.size() / sizeof(float), value);
    };
    const auto setDepth = [&](Clip* c) {
        setupClipImage(c, W, H, kOfxImageComponentAlpha, kOfxBitDepthFloat, false);
        for (PropSet* p : { &c->image, &c->props }) pSetString(PH(p), kOfxImageEffectPropComponents, 0, depthPlane.c_str());
    };
    // the output image c of W x H pixels of nComps channels, as a string: "ok" if each channel k of each pixel (x, y)
    // is expected(x, y, k), else the first value that differs
    const auto outputIs = [W, H](const Clip& c, int nComps, const std::function<float(int, int, int)>& expected) {
        const float* px = reinterpret_cast<const float*>(c.buffer.data());
        for (int y = 0; y < H; ++y) {
            for (int x = 0; x < W; ++x) {
                for (int k = 0; k < nComps; ++k) {
                    const float got = px[((size_t)y * W + x) * nComps + k];
                    if (got != expected(x, y, k)) return std::to_string(got) + " at (" + std::to_string(x) + "," + std::to_string(y) + ") channel " + std::to_string(k);
                }
            }
        }
        return std::string("ok");
    };
    // the same, with the value v where in(x, y), elsewhere 0, in every channel
    const auto output = [&outputIs](const Clip& c, int nComps, float v, const std::function<bool(int, int)>& in) {
        return outputIs(c, nComps, [&](int x, int y, int) { return in(x, y) ? v : 0.f; });
    };
    const auto everywhere = [](int, int) { return true; };
    const auto inInside = [&inside](int x, int y) { return (x >= inside.x1) && (x < inside.x2) && (y >= inside.y1) && (y < inside.y2); };
    enum class Case { eImage, eNoImage, eSmallerRGB, eSmallerRGBInRGBA, eAlphaInRGBA, eConversion, eConversionView0, eDepth, eAborted, eNoOutput };
    // #758: the input image of view 1 (its channels 0.125, 0.25, 0.375, 0.5, or the alpha 0.5) in an output image of
    // other components: alpha goes to alpha and colour (or XY) to colour, as Natron converts them
    // (Engine/ImageConvert.cpp on RB-2.6); they were mapped by position
    struct Conversion { const char* in; const char* inLabel; const char* out; const char* outLabel; std::vector<float> expected; };
    const Conversion conversions[] = {
        { kOfxImageComponentRGBA, "RGBA", kOfxImageComponentAlpha, "Alpha", { 0.5f } }, // was R
        { kOfxImageComponentRGB, "RGB", kOfxImageComponentAlpha, "Alpha", { 0.f } }, // was R
        { kNatronOfxImageComponentXY, "XY", kOfxImageComponentAlpha, "Alpha", { 0.f } }, // was X
        { kOfxImageComponentAlpha, "Alpha", kOfxImageComponentRGB, "RGB", { 0.f, 0.f, 0.f } }, // was (A, 0, 0)
        { kOfxImageComponentAlpha, "Alpha", kNatronOfxImageComponentXY, "XY", { 0.f, 0.f } }, // was (A, 0)
        { kNatronOfxImageComponentXY, "XY", kOfxImageComponentRGBA, "RGBA", { 0.125f, 0.25f, 0.f, 1.f } }, // alpha was 0
        { kNatronOfxImageComponentXY, "XY", kOfxImageComponentRGB, "RGB", { 0.125f, 0.25f, 0.f } },
        { kOfxImageComponentRGB, "RGB", kNatronOfxImageComponentXY, "XY", { 0.125f, 0.25f } },
        { kOfxImageComponentRGBA, "RGBA", kOfxImageComponentRGB, "RGB", { 0.125f, 0.25f, 0.375f } },
        { kOfxImageComponentRGBA, "RGBA", kNatronOfxImageComponentXY, "XY", { 0.125f, 0.25f } },
    };
    struct CaseDesc { Case kind; std::string label; const Conversion* conversion; };
    std::vector<CaseDesc> cases = {
        { Case::eImage, "view 1 with an input image", nullptr },
        { Case::eNoImage, "view 1 without an input image", nullptr },
        { Case::eSmallerRGB, "view 1 with an input image smaller than the render window, RGB output", nullptr },
        { Case::eSmallerRGBInRGBA, "view 1 with an RGB input image smaller than the render window, RGBA output", nullptr },
        { Case::eAlphaInRGBA, "view 1 with an Alpha input image, RGBA output", nullptr },
        { Case::eDepth, "the colour and depth planes", nullptr },
        { Case::eAborted, "view 1 aborted", nullptr },
        { Case::eNoOutput, "view 1 without an output image", nullptr },
    };
    for (const Conversion& conv : conversions) {
        cases.push_back({ Case::eConversion, std::string("view 1 with an ") + conv.inLabel + " input image, " + conv.outLabel + " output", &conv });
    }
    // the same in the render of view 0, whose input image is the render window with packed rows, which the writer
    // encodes as it is: its output was refused ("OFX Host gave image with wrong components")
    for (const Conversion* conv : { &conversions[0], &conversions[8] }) {
        cases.push_back({ Case::eConversionView0, std::string("view 0 with an ") + conv->inLabel + " input image as the render window, " + conv->outLabel + " output", conv });
    }
    int failures = 0;
    const Expect expect { failures };
    for (const auto& c : cases) {
        const std::string& label = c.label;
        const std::string file = outFile + ".i742.exr";
        const ScopedRemove removeFile { file };
        // the images of view 1 and of the depth planes (declared before the session, which points to them)
        Clip in1, out1, inDepth[2], outDepth[2];
        WriterSession s;
        if (s.create(file, W, H, 1, WriterParams(), "fr.inria.openfx.WriteOIIO") || !s.output()) { ++failures; continue; }
        Clip& out0 = *s.output();
        in1.name = s.source().name;
        out1.name = out0.name;
        in1.connected = out0.connected = out1.connected = true;
        for (Clip* clip : { &s.source(), &in1, &out0, &out1 }) {
            setupClipImage(clip, W, H, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
        }
        if ((c.kind == Case::eSmallerRGB) || (c.kind == Case::eSmallerRGBInRGBA)) {
            setupClipImage(&in1, inside.x2 - inside.x1, inside.y2 - inside.y1, (c.kind == Case::eSmallerRGB) ? kOfxImageComponentRGBA : kOfxImageComponentRGB,
                           kOfxBitDepthFloat, false);
            const int bounds[4] = { inside.x1, inside.y1, inside.x2, inside.y2 };
            pSetIntN(PH(&in1.image), kOfxImagePropBounds, 4, bounds);
            pSetIntN(PH(&in1.image), kOfxImagePropRegionOfDefinition, 4, bounds);
            const double rod[4] = { (double)inside.x1, (double)inside.y1, (double)inside.x2, (double)inside.y2 };
            pSetDoubleN(PH(&in1.props), kOfxImageEffectPropRegionOfDefinition, 4, rod);
            if (c.kind == Case::eSmallerRGB) {
                setupClipImage(&out1, W, H, kOfxImageComponentRGB, kOfxBitDepthFloat, false);
            }
        } else if (c.kind == Case::eAlphaInRGBA) {
            setupClipImage(&in1, W, H, kOfxImageComponentAlpha, kOfxBitDepthFloat, false);
        } else if (c.kind == Case::eConversion) {
            setupClipImage(&in1, W, H, c.conversion->in, kOfxBitDepthFloat, false);
            setupClipImage(&out1, W, H, c.conversion->out, kOfxBitDepthFloat, false);
        } else if (c.kind == Case::eConversionView0) {
            setupClipImage(&out0, W, H, c.conversion->out, kOfxBitDepthFloat, false);
        }
        in1.noImage = (c.kind == Case::eNoImage);
        out1.noImage = (c.kind == Case::eNoOutput);
        fill(s.source(), 0.25f);
        fill(in1, 0.75f);
        if ((c.kind == Case::eConversion) || (c.kind == Case::eConversionView0)) {
            Clip& in = (c.kind == Case::eConversion) ? in1 : s.source();
            const int n = componentCount(c.conversion->in);
            float* px = reinterpret_cast<float*>(in.buffer.data());
            for (std::size_t i = 0; i < in.buffer.size() / sizeof(float); ++i) {
                px[i] = (n == 1) ? 0.5f : 0.125f * (float)(i % n + 1);
            }
        }
        s.source().views[1] = &in1;
        fill(out0, 9.f); // (unwritten)
        fill(out1, 9.f);
        out0.views[1] = &out1;
        std::vector<std::string> planes;
        if (c.kind == Case::eDepth) {
            for (int v = 0; v < 2; ++v) {
                for (Clip* d : { &inDepth[v], &outDepth[v] }) {
                    d->name = (d == &inDepth[v]) ? in1.name : out1.name;
                    d->connected = true;
                    setDepth(d);
                }
                fill(inDepth[v], v ? 1.f : 0.5f);
                fill(outDepth[v], 9.f);
            }
            s.source().planes = { { depthPlane, &inDepth[0] } };
            in1.planes = { { depthPlane, &inDepth[1] } };
            out0.planes = { { depthPlane, &outDepth[0] } };
            out1.planes = { { depthPlane, &outDepth[1] } };
            planes = { kFnOfxImagePlaneColour, depthPlane };
        }
        (void)s.clipPreferences();
        // as Natron renders: view 0 first (it writes the file), then view 1
        msgClear(nullptr);
        const OfxStatus st = s.begin(1);
        const OfxStatus r0 = ok(st) ? s.render(1., win, 0, planes) : st;
        const std::string error0 = persistentError();
        gAbort = (c.kind == Case::eAborted) ? 1 : 0;
        const OfxStatus r1 = ok(r0) ? s.render(1., win, 1, planes) : r0;
        gAbort = 0;
        const std::string error1 = persistentError();
        const OfxStatus est = ok(st) ? s.end(1) : st;
        expect(ok(st) && ok(r0) && ok(est), label + ": the render of view 0 succeeds (\"" + error0 + "\")");
        if (c.kind == Case::eConversionView0) {
            // the file holds the input of view 0 as it is (its first 4 channels): only the output is converted
            auto in = OIIO::ImageInput::open(file);
            std::vector<float> px;
            if (in) {
                const OIIO::ImageSpec& spec = in->spec();
                px.resize((size_t)spec.width * spec.height * spec.nchannels);
                if ((spec.nchannels < 4) || !in->read_image(0, 0, 0, spec.nchannels, OIIO::TypeDesc::FLOAT, px.data())) {
                    px.clear();
                }
                for (std::size_t i = 0; i < px.size(); ++i) {
                    const int k = (int)(i % spec.nchannels);
                    if ((k < 4) && (px[i] != 0.125f * (float)(k + 1))) {
                        px.clear();
                        break;
                    }
                }
            }
            expect(!px.empty(), label + ": the file holds the input of view 0 (" + (in ? in->geterror() : OIIO::geterror()) + ")");
            const std::vector<float>& e = c.conversion->expected;
            const auto expected = [&e](int, int, int k) { return e[k]; };
            expect(outputIs(out0, (int)e.size(), expected) == "ok", label + ": the output of view 0 is its input converted (" + outputIs(out0, (int)e.size(), expected) + ")");
        } else {
            expect(output(out0, 4, 0.25f, everywhere) == "ok", label + ": the output of view 0 is its input (" + output(out0, 4, 0.25f, everywhere) + ", expected 0.25)");
        }
        switch (c.kind) {
        case Case::eImage:
        case Case::eNoImage:
        case Case::eConversionView0:
        case Case::eDepth: {
            const float v1 = (c.kind == Case::eNoImage) ? 0.f : 0.75f;
            expect(ok(r1), label + ": the render of view 1 succeeds (\"" + error1 + "\")");
            expect(output(out1, 4, v1, everywhere) == "ok",
                   label + ": the output of view 1 is its input (" + output(out1, 4, v1, everywhere) + ", expected " + std::to_string(v1) + ")");
            if (c.kind == Case::eDepth) {
                for (int v = 0; v < 2; ++v) {
                    const float d = v ? 1.f : 0.5f;
                    expect(output(outDepth[v], 1, d, everywhere) == "ok", label + ": the depth output of view " + std::to_string(v) + " is its input ("
                               + output(outDepth[v], 1, d, everywhere) + ", expected " + std::to_string(d) + ")");
                }
            }
            break;
        }
        case Case::eSmallerRGB:
            expect(ok(r1), label + ": the render of view 1 succeeds (\"" + error1 + "\")");
            expect(output(out1, 3, 0.75f, inInside) == "ok", label + ": the output of view 1 is its input, black around it (" + output(out1, 3, 0.75f, inInside) + ")");
            break;
        case Case::eSmallerRGBInRGBA: {
            const auto expected = [&](int x, int y, int k) { return inInside(x, y) ? ((k == 3) ? 1.f : 0.75f) : 0.f; };
            expect(ok(r1), label + ": the render of view 1 succeeds (\"" + error1 + "\")");
            expect(outputIs(out1, 4, expected) == "ok", label + ": the output of view 1 is its input, opaque, black around it (" + outputIs(out1, 4, expected) + ")");
            break;
        }
        case Case::eAlphaInRGBA: {
            const auto expected = [](int, int, int k) { return (k == 3) ? 0.75f : 0.f; };
            expect(ok(r1), label + ": the render of view 1 succeeds (\"" + error1 + "\")");
            expect(outputIs(out1, 4, expected) == "ok", label + ": the output of view 1 has its input in alpha, RGB black (" + outputIs(out1, 4, expected) + ")");
            break;
        }
        case Case::eConversion: {
            const std::vector<float>& e = c.conversion->expected;
            const auto expected = [&e](int, int, int k) { return e[k]; };
            expect(ok(r1), label + ": the render of view 1 succeeds (\"" + error1 + "\")");
            expect(outputIs(out1, (int)e.size(), expected) == "ok", label + ": the output of view 1 is its input converted (" + outputIs(out1, (int)e.size(), expected) + ")");
            break;
        }
        case Case::eAborted:
            expect(ok(r1) && error1.empty(), label + ": the render of view 1 returns without an error (" + std::to_string(r1) + ", \"" + error1 + "\")");
            break;
        case Case::eNoOutput:
            expect(!ok(r1) && (error1.find("Output image could not be fetched") != std::string::npos),
                   label + ": the render of view 1 fails (" + std::to_string(r1) + ", \"" + error1 + "\")");
            break;
        }
    }
    if (!failures) std::printf("  PASS\n");
    return failures;
}

// #757: WriteOIIO, an EXR file of two views ("main" and "right"), with Views "main" (one view selected): as in the
// reference host (measured black-box: the right view of a Write whose views select the left one shows the left image
// and has its bounding box, without an error, and executing the Write for both views writes only the left file), the
// render of the selected view writes its file and outputs its input, and the render of the other view outputs the
// selected view's input, writes no file and reports no error. The render of the other view failed with "Inconsistent
// view to render requested". Cases (the input views have different colours):
// - the selected view rendered, then the other one (as a host renders both views): the file holds view main only (one
//   subimage), and the render of view right leaves it as it is;
// - the other view only: no file;
// - Clip To RoD, with an input RoD per view: the RoD of view right is that of view main (it was its own);
// - the render of the other view aborted while the file is written again (as by a render of view main at the same
//   time), with Views "main" and "All" (#742): the render, which writes no file, leaves the file as it is (it removed
//   it, taking it for its own partial file).
int testWriteOIIOSingleViewOutput(const std::string& outFile)
{
    std::printf("==== WriteOIIO EXR, one view selected: the other view outputs the selected view and writes nothing (issue #757) ====\n");
    setMultiPlanarHost();
    const ViewCountGuard viewCount(2);
    const int W = 8, H = 4;
    const OfxRectI win = { 0, 0, W, H };
    const OfxRectI inside = { 2, 1, 6, 3 }; // the input RoD of view main in the Clip To RoD case
    const float value0 = 0.25f, value1 = 0.75f; // the input views
    const auto fill = [](Clip& c, float value) {
        float* px = reinterpret_cast<float*>(c.buffer.data());
        std::fill(px, px + c.buffer.size() / sizeof(float), value);
    };
    // the first value of the output image c that is not value, as a string, or "ok"
    const auto outputIs = [](const Clip& c, float value) {
        const float* px = reinterpret_cast<const float*>(c.buffer.data());
        const float* end = px + c.buffer.size() / sizeof(float);
        const float* it = std::find_if(px, end, [value](float v) { return v != value; });
        return (it == end) ? std::string("ok") : std::to_string(*it) + " at index " + std::to_string(it - px);
    };
    const auto bytes = [](const std::string& file) {
        std::ifstream f(file, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    };
    const auto rodString = [](const OfxRectD& r) {
        return "(" + std::to_string((int)r.x1) + "," + std::to_string((int)r.y1) + ")-(" + std::to_string((int)r.x2) + "," + std::to_string((int)r.y2) + ")";
    };
    enum class Case { eSelectedThenOther, eOtherOnly, eRoD, eAbortedOther, eAbortedOtherAll };
    const std::pair<Case, const char*> cases[] = {
        { Case::eSelectedThenOther, "views main, then right" },
        { Case::eOtherOnly, "view right only" },
        { Case::eRoD, "Clip To RoD, a RoD per view" },
        { Case::eAbortedOther, "view right aborted while the file is written again" },
        { Case::eAbortedOtherAll, "Views All, view right aborted while the file is written again" },
    };
    int failures = 0;
    const Expect expect { failures };
    for (const auto& c : cases) {
        const std::string label = c.second;
        const std::string file = outFile + ".i757.exr";
        const ScopedRemove removeFile { file };
        std::remove(file.c_str());
        Clip in1, out1; // the images of view 1 (declared before the session, which points to them)
        WriterSession s;
        if (s.create(file, W, H, 1, WriterParams(), "fr.inria.openfx.WriteOIIO") || !s.output()) { ++failures; continue; }
        Clip& out0 = *s.output();
        in1.name = s.source().name;
        out1.name = out0.name;
        in1.connected = out0.connected = out1.connected = true;
        for (Clip* clip : { &s.source(), &in1, &out0, &out1 }) {
            setupClipImage(clip, W, H, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
        }
        fill(s.source(), value0);
        fill(in1, value1);
        s.source().views[1] = &in1;
        fill(out0, 9.f); // (unwritten)
        fill(out1, 9.f);
        out0.views[1] = &out1;
        (void)s.clipPreferences(); // (fills the Views menu)
        if (!s.setChoice("viewsSelector", (c.first == Case::eAbortedOtherAll) ? "All" : "main")) { ++failures; continue; }
        if (c.first == Case::eRoD) {
            s.setInt("clipToRoD", 1);
            const double rod0[4] = { (double)inside.x1, (double)inside.y1, (double)inside.x2, (double)inside.y2 };
            pSetDoubleN(PH(&s.source().props), kOfxImageEffectPropRegionOfDefinition, 4, rod0);
            const double rod1[4] = { 0., 0., (double)W, (double)H };
            pSetDoubleN(PH(&in1.props), kOfxImageEffectPropRegionOfDefinition, 4, rod1);
            for (int view = 0; view < 2; ++view) {
                OfxRectD rod {};
                const OfxStatus st = s.regionOfDefinition(1., &rod, view);
                expect(ok(st) && (rod.x1 == inside.x1) && (rod.y1 == inside.y1) && (rod.x2 == inside.x2) && (rod.y2 == inside.y2),
                       label + ": the RoD of view " + (view ? "right" : "main") + " is the input RoD of view main (" + rodString(rod) + ", expected "
                           + rodString(OfxRectD { rod0[0], rod0[1], rod0[2], rod0[3] }) + ")");
            }
            continue;
        }
        msgClear(nullptr);
        const OfxStatus st = s.begin(1);
        expect(ok(st), label + ": beginSequenceRender succeeds (\"" + persistentError() + "\")");
        if (c.first != Case::eOtherOnly) {
            const OfxStatus r0 = ok(st) ? s.render(1., win, 0) : st;
            const std::string error0 = persistentError();
            expect(ok(r0), label + ": the render of view main succeeds (\"" + error0 + "\")");
            expect(outputIs(out0, value0) == "ok", label + ": the output of view main is its input (" + outputIs(out0, value0) + ")");
        }
        const bool aborted = (c.first == Case::eAbortedOther) || (c.first == Case::eAbortedOtherAll);
        const std::string rewritten = "the file written again during the render of view right";
        if (aborted) {
            gOnAbortQuery = [&]() { std::ofstream(file, std::ios::binary | std::ios::trunc) << rewritten; };
            gAbort = 1;
        }
        const std::string before = bytes(file);
        msgClear(nullptr);
        const OfxStatus r1 = ok(st) ? s.render(1., win, 1) : st;
        gAbort = 0;
        gOnAbortQuery = nullptr;
        const std::string error1 = persistentError();
        expect(ok(r1) && error1.empty(), label + ": the render of view right succeeds, without an error (" + std::to_string(r1) + ", \"" + error1 + "\")");
        if (!aborted) {
            expect(outputIs(out1, value0) == "ok",
                   label + ": the output of view right is the input of view main (" + outputIs(out1, value0) + ", expected " + std::to_string(value0) + ")");
        }
        const OfxStatus est = ok(st) ? s.end(1) : st;
        expect(ok(est), label + ": endSequenceRender succeeds");
        switch (c.first) {
        case Case::eSelectedThenOther: {
            expect(!before.empty() && (bytes(file) == before), label + ": the render of view right leaves the file as it is");
            auto in = OIIO::ImageInput::open(file);
            const OIIO::ImageSpec spec = in ? in->spec() : OIIO::ImageSpec();
            const bool oneSubimage = in && !in->seek_subimage(1, 0);
            (void)OIIO::geterror();
            if (in) {
                (void)in->geterror(); // (seek_subimage() past the last one sets an error)
                in->close();
            }
            const std::vector<float> pix = in ? readPixelsOIIO<float>(file) : std::vector<float>();
            const bool selected = !pix.empty() && std::all_of(pix.begin(), pix.end(), [value0](float v) { return v == value0; });
            expect(oneSubimage && (spec.nchannels == 4) && selected,
                   label + ": the file holds view main only (" + (in ? std::to_string(spec.nchannels) + " channels, " + (oneSubimage ? "one subimage" : "several subimages") : std::string("no file")) + ")");
            break;
        }
        case Case::eOtherOnly:
            expect(!std::ifstream(file).good(), label + ": no file is written");
            break;
        case Case::eAbortedOther:
        case Case::eAbortedOtherAll: {
            const bool kept = (bytes(file) == rewritten);
            expect(kept, label + ": the render of view right leaves the file as it is (" + (kept ? "kept" : std::ifstream(file).good() ? "changed" : "removed") + ")");
            break;
        }
        case Case::eRoD:
            break;
        }
    }
    if (!failures) std::printf("  PASS\n");
    return failures;
}

// #81: WriteOIIO's Texture Format in every format that OpenImageIO writes tiled and MIP-mapped (ImageOutput::supports()
// "tiles", and "mipmap" or "multiimage"), not only EXR: the param is visible for a TIFF file, which is then written as a tiled,
// MIP-mapped texture (it was hidden, and the file written as a plain image); and the Wrap Mode param, visible once a
// Texture Format is chosen, written as the "wrapmodes" attribute of the texture (the default, black, is what
// OpenImageIO's make_texture() wrote before the param). Each texture is written over an existing file.
int testWriteOIIOTextures(const std::string& outFile)
{
    const int W = 64, H = 48;
    std::printf("==== WriteOIIO textures: EXR and TIFF, Wrap Mode (issue #81) ====\n");
    struct Case {
        const char* ext;
        const char* wrapMode; // the label of the Wrap Mode option (nullptr: the default)
        const char* wrapmodes; // the expected attribute
    };
    const Case cases[] = {
        { "exr", nullptr, "black,black" },
        { "exr", "Clamp", "clamp,clamp" },
        { "tif", "Periodic", "periodic,periodic" },
        { "tif", "Mirror", "mirror,mirror" },
    };
    int failures = 0;
    for (const Case& c : cases) {
        const std::string file = outFile + ".i81." + c.ext;
        const std::string label = std::string(c.ext) + ", Wrap Mode " + (c.wrapMode ? c.wrapMode : "(default)");
        // (an existing file, which the texture replaces: make_texture() renames its temporary file over it)
        std::ofstream(file, std::ios::binary) << "an existing file";
        WriterSession s;
        if (s.create(file, W, H, 1, WriterParams(), "fr.inria.openfx.WriteOIIO")) { ++failures; continue; }
        if (paramIsSecret(s, "textureFormat")) { std::printf("  FAIL: %s: the Texture Format param is not visible\n", label.c_str()); ++failures; continue; }
        if (!paramIsSecret(s, "wrapMode")) { std::printf("  FAIL: %s: the Wrap Mode param is visible without a Texture Format\n", label.c_str()); ++failures; }
        if (!s.setChoice("textureFormat", "Plain Texture")) { ++failures; continue; }
        s.instanceChanged(kOfxTypeParameter, "textureFormat");
        if (paramIsSecret(s, "wrapMode")) { std::printf("  FAIL: %s: the Wrap Mode param is not visible with a Texture Format\n", label.c_str()); ++failures; continue; }
        if (c.wrapMode && !s.setChoice("wrapMode", c.wrapMode)) { ++failures; continue; }
        if (s.renderAll(1)) { std::printf("  FAIL: %s: the render: \"%s\"\n", label.c_str(), persistentError().c_str()); ++failures; continue; }
        auto in = OIIO::ImageInput::open(file);
        if (!in) { std::printf("  FAIL: %s: cannot read back %s: %s\n", label.c_str(), file.c_str(), OIIO::geterror().c_str()); ++failures; continue; }
        const OIIO::ImageSpec spec = in->spec();
        const std::string wrapmodes = spec.get_string_attribute("wrapmodes");
        const bool mipmapped = in->seek_subimage(0, 1); // (a second MIP level)
        (void)in->geterror();
        in->close();
        std::remove(file.c_str());
        std::printf("  %s: tiles %dx%d, %s, wrapmodes \"%s\"\n", label.c_str(), spec.tile_width, spec.tile_height,
                    mipmapped ? "MIP-mapped" : "not MIP-mapped", wrapmodes.c_str());
        if ((spec.tile_width <= 0) || !mipmapped || (wrapmodes != c.wrapmodes)) {
            std::printf("  FAIL: %s: expected a tiled, MIP-mapped texture with wrapmodes \"%s\"\n", label.c_str(), c.wrapmodes);
            ++failures;
        }
    }
    if (!failures) std::printf("  PASS\n");
    return failures;
}

// #81: WriteOIIO, Clip To RoD in the formats that hold a display window (ImageOutput::supports("displaywindow")): the
// file has the input RoD as its data window and the format as its display window. In the formats that OpenImageIO
// writes without tiles (DPX, RLA), WriteOIIO set the windows only for the tiled formats, and wrote the RoD as a
// whole image at (0,0). A RoD that extends left of and above the format: a format that holds negative origins (RLA,
// EXR) has the whole RoD; one that doesn't (DPX) has it cropped to x >= 0 and y >= 0, at the same position (shifting
// the windows instead would move the image, since DPX stores no display window origin). The pixels of the data window
// in the format must be those of the same frame written without Clip To RoD.
int testWriteOIIOClipToRoDWindows(const std::string& outFile)
{
    const int W = 48, H = 32;
    std::printf("==== WriteOIIO Clip To RoD: data and display windows in DPX, RLA and EXR (issue #81) ====\n");
    struct Case {
        const char* ext;
        OfxRectI rod; // the input RoD (OFX coordinates: y up)
    };
    const Case cases[] = {
        { "dpx", { 8, 4, 40, 28 } },
        { "rla", { 8, 4, 40, 28 } },
        { "exr", { 8, 4, 40, 28 } },
        { "dpx", { -6, 4, 40, 36 } }, // (6 columns left of the format, 4 rows above it)
        { "rla", { -6, 4, 40, 36 } },
        { "exr", { -6, 4, 40, 36 } },
    };
    int failures = 0;
    for (const Case& c : cases) {
        const OfxRectI& rod = c.rod;
        std::unique_ptr<OIIO::ImageOutput> output(OIIO::ImageOutput::create(c.ext));
        const bool negativeOrigin = output && output->supports("negativeorigin");
        output.reset();
        (void)OIIO::geterror();
        // the expected data window (y down), the RoD cropped to x >= 0 and y >= 0 without negative origins
        int x1 = rod.x1, y1 = H - rod.y2;
        const int x2 = rod.x2, y2 = H - rod.y1;
        if (!negativeOrigin) {
            x1 = (std::max)(0, x1);
            y1 = (std::max)(0, y1);
        }
        char label[64];
        std::snprintf(label, sizeof(label), "%s, RoD (%d,%d)-(%d,%d)", c.ext, rod.x1, rod.y1, rod.x2, rod.y2);
        std::vector<float> images[2];
        OIIO::ImageSpec specs[2];
        bool written = true;
        for (int clip = 0; clip < 2; ++clip) {
            const std::string file = outFile + ".i81win" + std::to_string(clip) + "." + c.ext;
            const ScopedRemove removeFile { file };
            WriterSession s;
            if (s.create(file, W, H, 1, WriterParams(), "fr.inria.openfx.WriteOIIO")) { written = false; break; }
            if (paramIsSecret(s, "clipToRoD")) { std::printf("  FAIL: %s: the Clip To RoD param is not visible\n", label); written = false; break; }
            s.setInt("clipToRoD", clip);
            float* px = s.sourcePixels();
            for (int y = 0; y < H; ++y) {
                for (int x = 0; x < W; ++x) {
                    float* p = px + ((size_t)y * W + x) * 4;
                    p[0] = (x + 0.5f) / W;
                    p[1] = (y + 0.5f) / H;
                    p[2] = 0.25f;
                    p[3] = 1.f;
                }
            }
            const double r[4] = { (double)rod.x1, (double)rod.y1, (double)rod.x2, (double)rod.y2 };
            pSetDoubleN(PH(&s.source().props), kOfxImageEffectPropRegionOfDefinition, 4, r);
            // (the render window is the output RoD: the input RoD with Clip To RoD, else the format)
            const OfxRectI window = clip ? rod : OfxRectI { 0, 0, W, H };
            const OfxStatus st = s.begin(1);
            const OfxStatus rst = ok(st) ? s.render(1., window) : st;
            const OfxStatus est = ok(st) ? s.end(1) : st;
            if (!ok(rst) || !ok(est)) { std::printf("  FAIL: %s, Clip To RoD %d: the render: \"%s\"\n", label, clip, persistentError().c_str()); written = false; break; }
            images[clip] = readPixelsOIIO<float>(file, &specs[clip]);
            if (images[clip].empty()) { written = false; break; }
        }
        if (!written) { ++failures; continue; }
        const OIIO::ImageSpec& full = specs[0];
        const OIIO::ImageSpec& spec = specs[1];
        std::printf("  %s: data window %dx%d at (%d,%d), display window %dx%d at (%d,%d)\n", label, spec.width, spec.height, spec.x, spec.y,
                    spec.full_width, spec.full_height, spec.full_x, spec.full_y);
        if ((spec.x != x1) || (spec.y != y1) || (spec.width != x2 - x1) || (spec.height != y2 - y1)
            || (spec.full_x != 0) || (spec.full_y != 0) || (spec.full_width != W) || (spec.full_height != H)) {
            std::printf("  FAIL: %s: expected the data window %dx%d at (%d,%d) and the display window %dx%d at (0,0)\n", label,
                        x2 - x1, y2 - y1, x1, y1, W, H);
            ++failures;
            continue;
        }
        if ((full.x != 0) || (full.y != 0) || (full.width != W) || (full.height != H) || (full.nchannels != spec.nchannels)) {
            std::printf("  FAIL: %s: without Clip To RoD, expected a %dx%d image at (0,0) with %d channels\n", label, W, H, spec.nchannels);
            ++failures;
            continue;
        }
        const int nc = spec.nchannels;
        int differences = 0;
        for (int j = 0; j < spec.height; ++j) {
            for (int i = 0; i < spec.width; ++i) {
                const int x = spec.x + i, y = spec.y + j; // (in the image without Clip To RoD)
                if ((x < 0) || (y < 0) || (x >= W) || (y >= H)) continue; // (out of the format)
                for (int k = 0; k < nc; ++k) {
                    const float a = images[1][((size_t)j * spec.width + i) * nc + k];
                    const float b = images[0][((size_t)y * W + x) * nc + k];
                    differences += (a != b) ? 1 : 0;
                }
            }
        }
        if (differences) { std::printf("  FAIL: %s: %d values of the data window differ from the image without Clip To RoD\n", label, differences); ++failures; }
    }
    if (!failures) std::printf("  PASS\n");
    return failures;
}

// #81: WriteOIIO without Clip To RoD, an output format at a negative offset (the project's here), in a format that
// holds no negative origin (TIFF): both windows move to 0, and the file is the whole image, as with the format at
// (0,0). (Only with Clip To RoD, where the display window is the format at (0,0), is the data window cropped.)
int testWriteOIIONegativeFormatOffset(const std::string& outFile)
{
    const int W = 48, H = 32;
    std::printf("==== WriteOIIO TIFF, a project format at a negative offset, without Clip To RoD (issue #81) ====\n");
    std::vector<float> images[2];
    OIIO::ImageSpec specs[2];
    const OfxRectI formats[2] = { { 0, 0, W, H }, { -6, -10, W - 6, H - 10 } };
    for (int k = 0; k < 2; ++k) {
        const OfxRectI& f = formats[k];
        const std::string file = outFile + ".i81offset" + std::to_string(k) + ".tif";
        const ScopedRemove removeFile { file };
        WriterSession s;
        if (s.create(file, W, H, 1, WriterParams(), "fr.inria.openfx.WriteOIIO")) return 1;
        s.setProject(OfxPointD { (double)W, (double)H }, OfxPointD { (double)f.x1, (double)f.y1 }, 1.);
        float* px = s.sourcePixels();
        for (int y = 0; y < H; ++y) {
            for (int x = 0; x < W; ++x) {
                float* p = px + ((size_t)y * W + x) * 4;
                p[0] = (x + 0.5f) / W;
                p[1] = (y + 0.5f) / H;
                p[2] = 0.25f;
                p[3] = 1.f;
            }
        }
        // the source image and its RoD are the format (the same pixels, at the offset)
        const int b[4] = { f.x1, f.y1, f.x2, f.y2 };
        pSetIntN(PH(&s.source().image), kOfxImagePropBounds, 4, b);
        pSetIntN(PH(&s.source().image), kOfxImagePropRegionOfDefinition, 4, b);
        const double r[4] = { (double)f.x1, (double)f.y1, (double)f.x2, (double)f.y2 };
        pSetDoubleN(PH(&s.source().props), kOfxImageEffectPropRegionOfDefinition, 4, r);
        const OfxStatus st = s.begin(1);
        const OfxStatus rst = ok(st) ? s.render(1., f) : st;
        const OfxStatus est = ok(st) ? s.end(1) : st;
        if (!ok(rst) || !ok(est)) { std::printf("  FAIL: format offset (%d,%d): the render: \"%s\"\n", f.x1, f.y1, persistentError().c_str()); return 1; }
        images[k] = readPixelsOIIO<float>(file, &specs[k]);
        if (images[k].empty()) return 1;
        const OIIO::ImageSpec& spec = specs[k];
        std::printf("  format offset (%d,%d): data window %dx%d at (%d,%d), display window %dx%d at (%d,%d)\n", f.x1, f.y1, spec.width,
                    spec.height, spec.x, spec.y, spec.full_width, spec.full_height, spec.full_x, spec.full_y);
        if ((spec.x != 0) || (spec.y != 0) || (spec.width != W) || (spec.height != H) || (spec.full_x != 0) || (spec.full_y != 0)
            || (spec.full_width != W) || (spec.full_height != H)) {
            std::printf("  FAIL: expected a %dx%d image at (0,0)\n", W, H);
            return 1;
        }
    }
    if (images[0] != images[1]) { std::printf("  FAIL: the pixels differ from those of the format at (0,0)\n"); return 1; }
    std::printf("  PASS\n");
    return 0;
}

// #558: WriteOIIO, an output format (the project's) not at (0,0), at (-6,-10) and at (6,10), with Clip To RoD in DPX,
// RLA and EXR: the file must be that of the same frame with the format at (0,0), moved by the offset in the formats
// that hold negative origins (EXR, RLA), and the same in the others (DPX, which stores no display window origin). With
// Clip To RoD, the data window was flipped in a display window at y = 0 (EXR and RLA: the data window was the format's
// y1 rows off, since Natron 2.5.0 in EXR); in DPX it was cropped to x >= 0 and y >= 0 before it was moved, which dropped
// the columns and rows of the format left of and above (0,0), and at a positive offset it kept the format's x offset.
// Without Clip To RoD (EXR), the data window is the display window: unchanged by #558, a guard that passes on master.
int testWriteOIIOFormatOffsetWindows(const std::string& outFile)
{
    const int W = 48, H = 32;
    std::printf("==== WriteOIIO: the windows of a project format not at (0,0), in DPX, RLA and EXR (issue #558) ====\n");
    struct Case {
        const char* ext;
        bool clipToRoD;
        OfxRectI rod; // the input RoD, relative to the format (OFX coordinates: y up)
    };
    const Case cases[] = {
        { "dpx", true, { 8, 4, 40, 28 } },
        { "rla", true, { 8, 4, 40, 28 } },
        { "exr", true, { 8, 4, 40, 28 } },
        { "dpx", true, { -6, 4, 40, 36 } }, // (6 columns left of the format, 4 rows above it)
        { "rla", true, { -6, 4, 40, 36 } },
        { "exr", true, { -6, 4, 40, 36 } },
        { "exr", false, { 0, 0, W, H } },
    };
    const OfxPointI offsets[] = { { -6, -10 }, { 6, 10 } }; // the project offsets
    int failures = 0;
    for (const OfxPointI& offset : offsets) {
        const int OX = offset.x, OY = offset.y;
        for (const Case& c : cases) {
            std::unique_ptr<OIIO::ImageOutput> output(OIIO::ImageOutput::create(c.ext));
            const bool negativeOrigin = output && output->supports("negativeorigin");
            output.reset();
            (void)OIIO::geterror();
            char label[96];
            std::snprintf(label, sizeof(label), "%s, %s, RoD (%d,%d)-(%d,%d), offset (%d,%d)", c.ext, c.clipToRoD ? "Clip To RoD" : "no Clip To RoD",
                          c.rod.x1, c.rod.y1, c.rod.x2, c.rod.y2, OX, OY);
            std::vector<float> images[2];
            OIIO::ImageSpec specs[2];
            bool written = true;
            for (int k = 0; k < 2; ++k) {
                const int ox = k ? OX : 0, oy = k ? OY : 0;
                const std::string file = outFile + ".i558offset" + std::to_string(k) + "." + c.ext;
                const ScopedRemove removeFile { file };
                WriterSession s;
                if (s.create(file, W, H, 1, WriterParams(), "fr.inria.openfx.WriteOIIO")) {
                    written = false;
                    break;
                }
                s.setProject(OfxPointD { (double)W, (double)H }, OfxPointD { (double)ox, (double)oy }, 1.);
                // (explicitly: the param defaults to true)
                if (paramIsSecret(s, "clipToRoD")) {
                    std::printf("  FAIL: %s: the Clip To RoD param is not visible\n", label);
                    written = false;
                    break;
                }
                s.setInt("clipToRoD", c.clipToRoD ? 1 : 0);
                float* px = s.sourcePixels();
                for (int y = 0; y < H; ++y) {
                    for (int x = 0; x < W; ++x) {
                        float* p = px + ((size_t)y * W + x) * 4;
                        p[0] = (x + 0.5f) / W;
                        p[1] = (y + 0.5f) / H;
                        p[2] = 0.25f;
                        p[3] = 1.f;
                    }
                }
                // the source image is the format (the same pixels, at the offset), and its RoD is c.rod at the offset
                const int b[4] = { ox, oy, ox + W, oy + H };
                pSetIntN(PH(&s.source().image), kOfxImagePropBounds, 4, b);
                pSetIntN(PH(&s.source().image), kOfxImagePropRegionOfDefinition, 4, b);
                const OfxRectI rod = { c.rod.x1 + ox, c.rod.y1 + oy, c.rod.x2 + ox, c.rod.y2 + oy };
                const double r[4] = { (double)rod.x1, (double)rod.y1, (double)rod.x2, (double)rod.y2 };
                pSetDoubleN(PH(&s.source().props), kOfxImageEffectPropRegionOfDefinition, 4, r);
                // (the render window is the output RoD: the input RoD with Clip To RoD, else the format)
                const OfxRectI window = c.clipToRoD ? rod : OfxRectI { ox, oy, ox + W, oy + H };
                const OfxStatus st = s.begin(1);
                const OfxStatus rst = ok(st) ? s.render(1., window) : st;
                const OfxStatus est = ok(st) ? s.end(1) : st;
                if (!ok(rst) || !ok(est)) {
                    std::printf("  FAIL: %s, format at (%d,%d): the render: \"%s\"\n", label, ox, oy, persistentError().c_str());
                    written = false;
                    break;
                }
                images[k] = readPixelsOIIO<float>(file, &specs[k]);
                if (images[k].empty()) {
                    written = false;
                    break;
                }
                const OIIO::ImageSpec& spec = specs[k];
                std::printf("  %s, format at (%d,%d): data window %dx%d at (%d,%d), display window %dx%d at (%d,%d)\n", label, ox, oy, spec.width,
                            spec.height, spec.x, spec.y, spec.full_width, spec.full_height, spec.full_x, spec.full_y);
            }
            if (!written) {
                ++failures;
                continue;
            }
            // (in the file, y down from the display window's origin, which is the format's y1: both windows move by the
            // offset)
            const int dx = negativeOrigin ? OX : 0, dy = negativeOrigin ? OY : 0;
            const OIIO::ImageSpec& a = specs[0];
            const OIIO::ImageSpec& b = specs[1];
            if ((b.x != a.x + dx) || (b.y != a.y + dy) || (b.width != a.width) || (b.height != a.height) || (b.full_x != a.full_x + dx)
                || (b.full_y != a.full_y + dy) || (b.full_width != a.full_width) || (b.full_height != a.full_height)) {
                std::printf("  FAIL: %s: expected the windows of the format at (0,0) moved by (%d,%d)\n", label, dx, dy);
                ++failures;
                continue;
            }
            if (images[0] != images[1]) {
                std::printf("  FAIL: %s: the pixels differ from those of the format at (0,0)\n", label);
                ++failures;
            }
        }
    }
    if (!failures)
        std::printf("  PASS\n");
    return failures;
}

// WriteOIIO writes the PAR of the output format (GenericWriterPlugin::getOutputRoD()) as the PixelAspectRatio
// attribute, only when it isn't 1 (EXR always has one), in EXR, TIFF and DPX: with Format Type Input, the PAR of the
// source clip; with Project, the project's (3); with Fixed, the format's (PAL, 1.09), whatever the source's. The output
// RoD is the format in canonical coordinates (W * PAR wide), and the file is W x H. The test host sets no
// kOfxImageClipPropFormat, so Format Type Input takes the format from the source RoD (the OFX 1.4 fallback): the
// 48-pixel source of PAR 2 has a canonical RoD 96 wide. With Clip To RoD (in the formats with a display window), the
// file has the source's PAR and RoD, and its display window is the format in the source's pixels: PAL from a source of
// PAR 2 is 392x576 (784.8 / 2), not 720x576, which was 1440 canonical units wide at that PAR.
int testWriteOIIOPixelAspectRatio(const std::string& outFile)
{
    std::printf("==== WriteOIIO: the PixelAspectRatio of the output format in EXR, TIFF and DPX ====\n");
    struct Case {
        const char* label;
        int formatType;     // 0: Input Format, 1: Project Format, 2: Fixed Format (PAL)
        bool clipToRoD;
        double sourcePar;   // the source is 48x32 pixels
        double expectedPar; // in the file (1: no attribute, or 1)
        int W, H;           // the file (its data window), in pixels
        int fullW, fullH;   // its display window
    };
    const Case cases[] = {
        { "Input", 0, false, 2., 2., 48, 32, 48, 32 },
        { "Input", 0, false, 1., 1., 48, 32, 48, 32 },
        { "Project (PAR 3)", 1, false, 2., 3., 48, 32, 48, 32 },
        { "Fixed PAL", 2, false, 2., 1.09, 720, 576, 720, 576 },
        { "Fixed PAL, Clip To RoD", 2, true, 2., 2., 48, 32, 392, 576 },
    };
    const int SW = 48, SH = 32; // the source
    int failures = 0;
    for (const char* ext : { "exr", "tif", "dpx" }) {
        const std::unique_ptr<OIIO::ImageOutput> output(OIIO::ImageOutput::create(ext));
        if (!output) {
            (void)OIIO::geterror();
            std::printf("  SKIP: %s: OpenImageIO has no writer for it\n", ext);
            continue;
        }
        // Clip To RoD is hidden for a format without a display window (tif), and only then
        const bool hasDisplayWindow = output->supports("displaywindow");
        for (const Case& c : cases) {
            char label[80];
            std::snprintf(label, sizeof(label), "%s, %s, source PAR %g", ext, c.label, c.sourcePar);
            const std::string file = outFile + ".par." + ext;
            const ScopedRemove removeFile { file };
            WriterSession s;
            // (the render window, W x H, is the output RoD in pixels, which is checked below)
            if (s.create(file, c.W, c.H, 1, WriterParams(), "fr.inria.openfx.WriteOIIO")) { ++failures; continue; }
            if (paramIsSecret(s, "clipToRoD") == hasDisplayWindow) {
                std::printf("  FAIL: %s: Clip To RoD is %s, the format has %s display window\n", label, hasDisplayWindow ? "hidden" : "shown",
                            hasDisplayWindow ? "a" : "no");
                ++failures;
                continue;
            }
            if (c.clipToRoD && !hasDisplayWindow) {
                std::printf("  ok: %s: Clip To RoD is hidden (no display window)\n", label);
                continue;
            }
            s.setInt("clipToRoD", c.clipToRoD ? 1 : 0);
            s.setInt("formatType", c.formatType);
            bool set = ok(s.instanceChanged(kOfxTypeParameter, "formatType"));
            if (c.formatType == 1) {
                s.setProject(OfxPointD { SW * c.expectedPar, (double)SH }, OfxPointD { 0., 0. }, c.expectedPar);
            } else if (c.formatType == 2) {
                set = set && s.setChoice(kNatronParamFormatChoice, "PAL 720x576 1.09")
                      && ok(s.instanceChanged(kOfxTypeParameter, kNatronParamFormatChoice));
            }
            if (!set) { std::printf("  FAIL: %s: the Format Type or the format can not be set\n", label); ++failures; continue; }
            s.setSourcePar(c.sourcePar);
            const int bounds[4] = { 0, 0, SW, SH };
            pSetIntN(PH(&s.source().image), kOfxImagePropBounds, 4, bounds);
            pSetIntN(PH(&s.source().image), kOfxImagePropRegionOfDefinition, 4, bounds);
            const double srcRoD[4] = { 0., 0., SW * c.sourcePar, (double)SH };
            pSetDoubleN(PH(&s.source().props), kOfxImageEffectPropRegionOfDefinition, 4, srcRoD);
            OfxRectD rod;
            if (!ok(s.regionOfDefinition(1., &rod)) || (std::abs(rod.x1) > 1e-6) || (std::abs(rod.y1) > 1e-6)
                || (std::abs(rod.x2 - c.W * c.expectedPar) > 1e-6) || (std::abs(rod.y2 - c.H) > 1e-6)) {
                std::printf("  FAIL: %s: the output RoD is (%g,%g)-(%g,%g), expected (0,0)-(%g,%d)\n", label, rod.x1, rod.y1, rod.x2, rod.y2,
                            c.W * c.expectedPar, c.H);
                ++failures;
                continue;
            }
            if (s.renderAll(1)) { std::printf("  FAIL: %s: the render: \"%s\"\n", label, persistentError().c_str()); ++failures; continue; }
            OIIO::ImageSpec spec;
            if (readPixelsOIIO<float>(file, &spec).empty()) { ++failures; continue; }
            const OIIO::ParamValue* attr = spec.find_attribute("PixelAspectRatio");
            const float par = attr ? attr->get_float() : 1.f;
            std::printf("  %s: %dx%d, display window %dx%d, PixelAspectRatio %s%g\n", label, spec.width, spec.height, spec.full_width,
                        spec.full_height, attr ? "" : "(none) ", par);
            // (the attribute is a float, compared with a double)
            if ((std::abs(par - c.expectedPar) > 1e-4) || (spec.width != c.W) || (spec.height != c.H) || (spec.full_width != c.fullW)
                || (spec.full_height != c.fullH)) {
                std::printf("  FAIL: %s: expected %dx%d, the display window %dx%d and the PAR %g\n", label, c.W, c.H, c.fullW, c.fullH,
                            c.expectedPar);
                ++failures;
            }
        }
    }
    if (!failures)
        std::printf("  PASS\n");
    return failures;
}

// #81: WriteOIIO's Metadata param: each line "name = value" or "type name = value" is an attribute of the file, with
// the given OpenImageIO type, or an int, float or string guessed from the value (as oiiotool --attrib); the standard
// names reach the formats that hold them (ImageDescription and Artist in TIFF); the attributes are in a texture too
// (Texture Format, whose file make_texture() writes). A line that can't be read, or that gives a name that the
// plug-in writes from its params or an instruction to OpenImageIO (oiio:, maketx:), fails the render with its line
// number, and its error is shown as soon as the param changes.
int testWriteOIIOMetadata(const std::string& outFile)
{
    const int W = 16, H = 8;
    std::printf("==== WriteOIIO Metadata: typed and guessed attributes in EXR and TIFF, invalid lines (issue #81) ====\n");
    int failures = 0;
    // (the explicit string is not named version: OpenEXR's required "version" header attribute is an int, and a
    // string one is dropped when the file is read)
    const char* metadata = "# a comment, and an empty line\n"
                           "\n"
                           "shot = sh010\n"
                           "  take = 3  \r\n"
                           "gain = 1.5\n"
                           "string takeName = 42\n"
                           "matrix cameraMatrix = 1 0 0 0, 0 2 0 0, 0 0 3 0, 0 0 0 1\n"
                           "vector whiteLevel = 0.5, 1, 2\n"
                           // (a rational as the last value: its denominator check indexed the value buffer one past
                           // its end, which libstdc++'s assertions abort on, in CI)
                           "rational frameRateRatio = 24000/1001\n"
                           "rational pixelRatio = 4 3\n"
                           "ImageDescription = a test image\n"
                           "Artist = WriteOIIO\n"
                           "where = Inf\n"
                           "level = nan\n"
                           "float tiny = 1e-400\n"
                           "double big = 123.5e305\n"
                           "float lz = 00012e36\n"
                           "double z = 0.0000123e310\n"
                           "float u = 1e-99999999999\n";
    struct Case {
        const char* ext;
        bool texture; // Texture Format Plain Texture
    };
    for (const Case& c : { Case { "exr", false }, Case { "tif", false }, Case { "exr", true } }) {
        const std::string file = outFile + ".i81meta." + c.ext;
        const std::string label = std::string(c.ext) + (c.texture ? " texture" : "");
        const ScopedRemove removeFile { file };
        WriterSession s;
        if (s.create(file, W, H, 1, WriterParams(), "fr.inria.openfx.WriteOIIO")) { ++failures; continue; }
        s.setString("metadata", metadata);
        if (c.texture && !s.setChoice("textureFormat", "Plain Texture")) { ++failures; continue; }
        if (s.renderAll(1)) { std::printf("  FAIL: %s: the render: \"%s\"\n", label.c_str(), persistentError().c_str()); ++failures; continue; }
        auto in = OIIO::ImageInput::open(file);
        if (!in) { std::printf("  FAIL: %s: cannot read back %s: %s\n", label.c_str(), file.c_str(), OIIO::geterror().c_str()); ++failures; continue; }
        const OIIO::ImageSpec spec = in->spec();
        in->close();
        const auto check = [&](const char* name, bool good, const std::string& got) {
            std::printf("  %s: %s: %s\n", label.c_str(), name, got.c_str());
            if (!good) { std::printf("  FAIL: %s: unexpected %s\n", label.c_str(), name); ++failures; }
        };
        const auto describe = [&](const char* name) {
            const OIIO::ParamValue* p = spec.find_attribute(name);
            return p ? (std::string(p->type().c_str()) + " " + spec.metadata_val(*p)) : std::string("(none)");
        };
        // (make_texture() adds its hash to the ImageDescription of a texture)
        if (!c.texture) check("ImageDescription", spec.get_string_attribute("ImageDescription") == "a test image", describe("ImageDescription"));
        check("Artist", spec.get_string_attribute("Artist") == "WriteOIIO", describe("Artist"));
        if (std::string(c.ext) != "exr") continue; // (the other attributes have no TIFF tag)
        check("shot", spec.get_string_attribute("shot") == "sh010", describe("shot"));
        if (c.texture) continue; // (the texture: the attributes are there)
        // (in the range of their type from their text: 1e-400 gives 0, 1.235e307 is below 1e308)
        const OIIO::ParamValue* tiny = spec.find_attribute("tiny");
        check("tiny", tiny && (tiny->type() == OIIO::TypeFloat) && (tiny->get_float() == 0.f), describe("tiny"));
        const OIIO::ParamValue* big = spec.find_attribute("big");
        check("big", big && (big->type() == OIIO::TypeDesc::DOUBLE) && (*static_cast<const double*>(big->data()) == 123.5e305), describe("big"));
        // (the position of the first nonzero digit: 1.2e37 and 1.23e305 are in the range, 1e-99999999999 is 0)
        const OIIO::ParamValue* lz = spec.find_attribute("lz");
        check("lz", lz && (lz->type() == OIIO::TypeFloat) && (lz->get_float() == 12e36f), describe("lz"));
        const OIIO::ParamValue* z = spec.find_attribute("z");
        check("z", z && (z->type() == OIIO::TypeDesc::DOUBLE) && (*static_cast<const double*>(z->data()) == 0.0000123e310), describe("z"));
        const OIIO::ParamValue* u = spec.find_attribute("u");
        check("u", u && (u->type() == OIIO::TypeFloat) && (u->get_float() == 0.f), describe("u"));
        // (not numbers, which a test of the value would need: strings)
        for (const char* name : { "where", "level" }) {
            const OIIO::ParamValue* p = spec.find_attribute(name);
            check(name, p && (p->type() == OIIO::TypeString), describe(name));
        }
        const OIIO::ParamValue* take = spec.find_attribute("take");
        check("take", take && (take->type() == OIIO::TypeInt) && (take->get_int() == 3), describe("take"));
        const OIIO::ParamValue* gain = spec.find_attribute("gain");
        check("gain", gain && (gain->type() == OIIO::TypeFloat) && (gain->get_float() == 1.5f), describe("gain"));
        const OIIO::ParamValue* takeName = spec.find_attribute("takeName");
        check("takeName", takeName && (takeName->type() == OIIO::TypeString) && (takeName->get_string() == "42"), describe("takeName"));
        const OIIO::ParamValue* m = spec.find_attribute("cameraMatrix");
        const float* mv = (m && (m->type() == OIIO::TypeMatrix44)) ? static_cast<const float*>(m->data()) : nullptr;
        check("cameraMatrix", mv && (mv[0] == 1.f) && (mv[5] == 2.f) && (mv[10] == 3.f) && (mv[15] == 1.f) && (mv[1] == 0.f), describe("cameraMatrix"));
        const OIIO::ParamValue* v = spec.find_attribute("whiteLevel");
        const float* vv = (v && (v->type().basetype == OIIO::TypeDesc::FLOAT) && (v->type().aggregate == OIIO::TypeDesc::VEC3)) ? static_cast<const float*>(v->data()) : nullptr;
        check("whiteLevel", vv && (vv[0] == 0.5f) && (vv[1] == 1.f) && (vv[2] == 2.f), describe("whiteLevel"));
        for (const char* name : { "frameRateRatio", "pixelRatio" }) {
            const OIIO::ParamValue* fr = spec.find_attribute(name);
            const int* fv = (fr && (fr->type() == OIIO::TypeRational)) ? static_cast<const int*>(fr->data()) : nullptr;
            const bool good = fv && ((std::string(name) == "frameRateRatio") ? ((fv[0] == 24000) && (fv[1] == 1001)) : ((fv[0] == 4) && (fv[1] == 3)));
            check(name, good, describe(name));
        }
    }
    // invalid lines: the error is shown when the param changes, and the render fails with it
    struct Bad {
        const char* text;
        const char* error; // that the persistent error must contain
    };
    const Bad bads[] = {
        { "shot = sh010\nno equal sign\n", "Metadata line 2" },
        { "pointer p = 1\n", "unsupported type \"pointer\"" },
        { "float[] a = 1\n", "unsupported type \"float[]\"" },
        { "string[2] s = a, b\n", "unsupported type \"string[2]\"" },
        { " = 1\n", "no name" },
        { "float two words = 1\n", "a name cannot contain blanks" },
        { "int take = abc\n", "\"abc\" is not a number of type int" },
        { "float[3] v = 1\n", "a float[3] has 3 values, not 1" },
        { "uint16 u = 70000\n", "\"70000\" is not a number of type uint16" },
        { "rational r = 24000/1001/2\n", "a rational has 2 values, not 3" },
        { "rational r = 1/0\n", "a rational's denominator cannot be 0" },
        { "float g = nan\n", "\"nan\" is not a number of type float" },
        { "double d = -inf\n", "\"-inf\" is not a number of type double" },
        { "float f = 1e39\n", "\"1e39\" is out of the range of float (below 1e38)" },
        { "double d = 1e400\n", "\"1e400\" is out of the range of double (below 1e308)" },
        { "double e = 1e99999999999\n", "\"1e99999999999\" is out of the range of double (below 1e308)" },
        { "float hf = 0x1p3\n", "\"0x1p3\" is not a number of type float" },
        { "int h = 0x10\n", "\"0x10\" is not a number of type int" },
        { "int p = +-5\n", "\"+-5\" is not a number of type int" },
        { "timecode tc = 24:00:00:00\n", "a timecode is hh:mm:ss:ff, or hh:mm:ss;ff for drop frame" },
        { "timecode tc = 01:00:60:00\n", "a timecode is hh:mm:ss:ff" },
        // (frames 0 to 29: from 40 on, the tens digit would set the drop frame flag)
        { "timecode tc = 01:00:00:30\n", "and frames below 30" },
        { "timecode tc = 01:00:00:45\n", "and frames below 30" },
        { "timecode tc = 01:00:00\n", "a timecode is hh:mm:ss:ff" },
        { "timecode tc = 01;00:00:00\n", "a timecode is hh:mm:ss:ff" },
        { "timecode tc = 001:00:00:00\n", "a timecode is hh:mm:ss:ff" },
        { "timecode tc = 01:00:00:00:00\n", "a timecode is hh:mm:ss:ff" },
        { "timecode tc = 16777216 0\n", "a timecode is hh:mm:ss:ff" },
        { "timecode[3] tc = 01:00:00:00\n", "unsupported type \"timecode[3]\"" },
        { "keycode kc = 1 2 3\n", "a keycode has 7 values, not 3" },
        { "keycode kc = 0 0 0 0 0 0 0\n", "the perforations per frame of a keycode is 1 to 15, not 0" },
        { "keycode kc = 100 0 0 0 0 1 20\n", "the film manufacturer code of a keycode is 0 to 99, not 100" },
        { "keycode kc = 0 0 0 0 0 1 121\n", "the perforations per count of a keycode is 20 to 120, not 121" },
        { "keycode[2] kc = 1 2\n", "unsupported type \"keycode[2]\"" },
        { "float[100000000] a = 1\n", "more than 1024 values" },
        { "matrix[2000000000] m = 1\n", "more than 1024 values" },
        { "take = 1\n\nTake = 2\n", "Metadata line 3 \"Take = 2\": \"Take\" is already given on line 1" },
        { "Orientation = 3\n", "\"Orientation\" is written by this plug-in" },
        { "PixelAspectRatio = 2\n", "\"PixelAspectRatio\" is written by this plug-in" },
        { "CompressionQuality = 50\n", "\"CompressionQuality\" is written by this plug-in" },
        { "iccprofile = abc\n", "\"iccprofile\" is written by this plug-in" },
        { "float[5] multiView = 1 2 3 4 5\n", "\"multiView\" is written by this plug-in" },
        { "textureformat = Plain Texture\n", "\"textureformat\" is written by this plug-in" },
        { "box2i dataWindow = 0 0 1 1\n", "\"dataWindow\" is written by this plug-in" },
        { "box2i DisplayWindow = 0 0 99 99\n", "\"DisplayWindow\" is written by this plug-in" },
        { "oiio:UnassociatedAlpha = 1\n", "\"oiio:\" are instructions to OpenImageIO" },
        { "maketx:filtername = lanczos3\n", "\"maketx:\" are instructions to OpenImageIO" },
    };
    for (const Bad& b : bads) {
        const std::string file = outFile + ".i81metabad.exr";
        const ScopedRemove removeFile { file };
        WriterSession s;
        if (s.create(file, W, H, 1, WriterParams(), "fr.inria.openfx.WriteOIIO")) { ++failures; continue; }
        std::string shown = b.text; // (on one line)
        for (size_t i = shown.find('\n'); i != std::string::npos; i = shown.find('\n', i)) shown.replace(i, 1, "\\n");
        msgClear(nullptr);
        s.setString("metadata", b.text);
        s.instanceChanged(kOfxTypeParameter, "metadata");
        const std::string shownError = persistentError();
        msgClear(nullptr);
        const OfxStatus st = s.begin(1);
        const OfxStatus rst = ok(st) ? s.render(1) : st;
        if (ok(st)) (void)s.end(1);
        const std::string error = persistentError();
        std::printf("  \"%s\": render %d, error \"%s\"\n", shown.c_str(), rst, error.c_str());
        if (ok(rst) || (error.find(b.error) == std::string::npos)) { std::printf("  FAIL: expected a failed render with an error that contains \"%s\"\n", b.error); ++failures; }
        if (shownError != error) { std::printf("  FAIL: the change of the param showed \"%s\", not the error of the render\n", shownError.c_str()); ++failures; }
    }
    // a valid text after an invalid one: the change of the param clears the error that it showed
    {
        WriterSession s;
        if (s.create(outFile + ".i81metaclear.exr", W, H, 1, WriterParams(), "fr.inria.openfx.WriteOIIO")) {
            ++failures;
        } else {
            msgClear(nullptr);
            s.setString("metadata", "no equal sign\n");
            s.instanceChanged(kOfxTypeParameter, "metadata");
            const bool shown = !persistentError().empty();
            s.setString("metadata", "shot = sh010\n");
            s.instanceChanged(kOfxTypeParameter, "metadata");
            const std::string after = persistentError();
            std::printf("  invalid then valid text: error shown %s, then \"%s\"\n", shown ? "yes" : "no", after.c_str());
            if (!shown || !after.empty()) { std::printf("  FAIL: expected the error to be shown, then cleared\n"); ++failures; }
        }
    }
    if (!failures) std::printf("  PASS\n");
    return failures;
}

// #81: the Metadata param's SMPTE time code and key code (the last of #81's metadata). "timecode smpte:TimeCode =
// hh:mm:ss:ff" (";ff" for drop frame) is the 2 packed ints of OpenImageIO's TypeTimeCode, in OpenEXR's 60-field
// packing; "keycode smpte:KeyCode = ..." its 7 ints. OpenImageIO's EXR and DPX writers store both, and its readers
// give them back (DPX: the time code, the first 4 numbers of the key code, the perforation offset when below 100 (2
// digits), and the perforations as the film format name of dpx:Format). The timecode type was refused.
int testWriteOIIOMetadataTimecode(const std::string& outFile)
{
    const int W = 16, H = 8;
    std::printf("==== WriteOIIO Metadata: SMPTE timecode and keycode in EXR and DPX (issue #81) ====\n");
    int failures = 0;
    struct Case {
        const char* text;
        unsigned int timeAndFlags; // the first int of the timecode
        const char* shown;         // as OpenImageIO prints it (TypeDesc::tostring(), without the drop frame flag)
        int keycode[7];            // the numbers of the key code
        const char* dpxFormat;     // the film format that OpenImageIO's DPX writer names from the perforations
    };
    // (BCD: frames in bits 0-5, the drop frame flag in bit 6, seconds in 8-14, minutes in 16-22, hours in 24-29)
    const Case cases[] = {
        { "timecode smpte:TimeCode = 01:02:03:04\nkeycode smpte:KeyCode = 1 2 3 4 5 4 64\n", 0x01020304u, "01:02:03:04",
          { 1, 2, 3, 4, 5, 4, 64 }, "Full Aperture" },
        { "timecode smpte:TimeCode = 23:59:59;29\nkeycode smpte:KeyCode = 99, 99, 999999, 9999, 119, 15, 120\n", 0x23595969u,
          "23:59:59:29", { 99, 99, 999999, 9999, 119, 15, 120 }, "8kimax" },
        { "timecode smpte:TimeCode = 0:0:0:0\nkeycode smpte:KeyCode = 0 0 0 0 0 1 20\n", 0u, "00:00:00:00", { 0, 0, 0, 0, 0, 1, 20 },
          "Unknown" },
    };
    for (const char* ext : { "exr", "dpx" }) {
        for (const Case& c : cases) {
            const std::string file = outFile + ".i81tc." + ext;
            const ScopedRemove removeFile { file };
            std::string shownText = c.text; // (on one line)
            for (size_t i = shownText.find('\n'); i != std::string::npos; i = shownText.find('\n', i)) shownText.replace(i, 1, "\\n");
            const std::string label = std::string(ext) + " \"" + shownText + "\"";
            WriterSession s;
            if (s.create(file, W, H, 1, WriterParams(), "fr.inria.openfx.WriteOIIO")) { ++failures; continue; }
            s.setString("metadata", c.text);
            if (s.renderAll(1)) { std::printf("  FAIL: %s: the render: \"%s\"\n", label.c_str(), persistentError().c_str()); ++failures; continue; }
            auto in = OIIO::ImageInput::open(file);
            if (!in) { std::printf("  FAIL: %s: cannot read back %s: %s\n", label.c_str(), file.c_str(), OIIO::geterror().c_str()); ++failures; continue; }
            const OIIO::ImageSpec spec = in->spec();
            in->close();
            const OIIO::ParamValue* tc = spec.find_attribute("smpte:TimeCode", OIIO::TypeTimeCode);
            const unsigned int* tv = tc ? static_cast<const unsigned int*>(tc->data()) : nullptr;
            const std::string tcShown = tc ? spec.metadata_val(*tc) : std::string("(none)");
            std::printf("  %s: smpte:TimeCode %s (0x%08x)\n", label.c_str(), tcShown.c_str(), tv ? tv[0] : 0u);
            if (!tv || (tv[0] != c.timeAndFlags) || (tv[1] != 0u) || (tcShown.find(c.shown) == std::string::npos)) {
                std::printf("  FAIL: %s: expected the timecode %s (0x%08x, user data 0)\n", label.c_str(), c.shown, c.timeAndFlags);
                ++failures;
            }
            const OIIO::ParamValue* kc = spec.find_attribute("smpte:KeyCode", OIIO::TypeKeyCode);
            const std::string kcShown = kc ? spec.metadata_val(*kc) : std::string("(none)");
            std::printf("  %s: smpte:KeyCode %s\n", label.c_str(), kcShown.c_str());
            // DPX keeps the perforation offset in 2 digits (OpenImageIO 3.1.17 dpxoutput.cpp:760-763), so it is compared
            // below 100 only; and OpenImageIO's DPX reader gives back 4 and 64 perforations per frame and per count
            // whatever the film format written, since it compares the NUL-padded 32-byte format field with the format
            // names (dpxinput.cpp:728-745; an upstream bug, #582): the perforations are checked in dpx:Format, the film
            // format name that the writer gives them (dpxoutput.cpp:766-786). Once OpenImageIO's reader gives the real
            // perforations back (#582), compare all 7 numbers when the offset is below 100.
            const bool dpx = (std::string(ext) == "dpx");
            const int* kv = kc ? static_cast<const int*>(kc->data()) : nullptr; // (find_attribute() checked the type)
            const int compared = !dpx ? 7 : (c.keycode[4] < 100) ? 5 : 4;
            if (!kv || !std::equal(kv, kv + compared, c.keycode)) {
                std::string expected;
                for (int i = 0; i < compared; ++i) expected += (i ? ", " : "") + std::to_string(c.keycode[i]);
                std::printf("  FAIL: %s: expected the keycode %s%s\n", label.c_str(), expected.c_str(), (compared < 7) ? ", ..." : "");
                ++failures;
            }
            if (dpx) {
                const std::string format = spec.get_string_attribute("dpx:Format");
                std::printf("  %s: dpx:Format \"%s\"\n", label.c_str(), format.c_str());
                if (format != c.dpxFormat) {
                    std::printf("  FAIL: %s: expected the film format \"%s\"\n", label.c_str(), c.dpxFormat);
                    ++failures;
                }
            }
        }
    }
    if (!failures) std::printf("  PASS\n");
    return failures;
}

// #82: WriteOIIO, a PNG file in a color space that the plug-in has no OpenImageIO name for, but that has a Color Interop
// ID in the OCIO config (OpenColorIO 2.5): the ID is given to OpenImageIO as oiio:ColorSpace, and OpenImageIO 3.1 writes
// the matching cICP chunk (Display P3: primaries 12, P3-D65, and transfer 13, sRGB). It wrote the sRGB chunk, its
// default, so that other applications read the file as sRGB. Skipped without OpenImageIO 3.1, or a libpng that writes
// cICP chunks (ImageOutput::supports("cicp")).
int testWriteOIIOInteropColorSpace(const std::string& outFile)
{
    const int W = 16, H = 8;
    std::printf("==== WriteOIIO PNG, a Display P3 color space with a Color Interop ID: a cICP chunk (issue #82) ====\n");
    std::unique_ptr<OIIO::ImageOutput> png(OIIO::ImageOutput::create("png"));
    if ((OIIO::openimageio_version() < 30100) || !png || !png->supports("cicp")) {
        (void)OIIO::geterror();
        std::printf("  SKIPPED: OpenImageIO is older than 3.1, or its PNG writer writes no cICP chunk\n");
        return 0;
    }
    png.reset();
    const std::string config = outFile + ".i82.ocio";
    const std::string file = outFile + ".i82.png";
    const ScopedRemove removeFiles { config, file };
    {
        std::FILE* f = std::fopen(config.c_str(), "w");
        const bool written = f
            && (std::fputs("ocio_profile_version: 2.5\n"
                           "roles: {default: raw, scene_linear: linear, data: raw, color_picking: raw, color_timing: raw,"
                           " compositing_log: raw, matte_paint: raw, texture_paint: raw}\n"
                           "displays:\n  none:\n    - !<View> {name: Raw, colorspace: raw}\n"
                           "colorspaces:\n"
                           "  - !<ColorSpace> {name: raw, isdata: true}\n"
                           "  - !<ColorSpace> {name: linear}\n"
                           "  - !<ColorSpace> {name: Display P3 Test, interop_id: srgb_p3d65_display}\n",
                           f)
                >= 0);
        if (!f || (std::fclose(f) != 0) || !written) { std::printf("  FAIL: cannot write %s\n", config.c_str()); return 1; }
    }
    std::remove(file.c_str());
    WriterParams wp;
    wp.strings = { { "ocioConfigFile", config } }; // (loaded when the instance is created)
    WriterSession s;
    if (s.create(file, W, H, 1, wp, "fr.inria.openfx.WriteOIIO")) return 1;
    // (after the instance guessed the colorspaces from the file name)
    s.setString("ocioInputSpace", "linear");
    s.setString("ocioOutputSpace", "Display P3 Test");
    if (s.renderAll(1)) { std::printf("  FAIL: the render: \"%s\"\n", persistentError().c_str()); return 1; }
    auto in = OIIO::ImageInput::open(file);
    if (!in) { std::printf("  FAIL: cannot read back %s: %s\n", file.c_str(), OIIO::geterror().c_str()); return 1; }
    const OIIO::ImageSpec spec = in->spec();
    in->close();
    int cicp[4] = { -1, -1, -1, -1 };
    const bool hasCICP = spec.getattribute("CICP", OIIO::TypeDesc(OIIO::TypeDesc::INT, 4), cicp);
    std::printf("  oiio:ColorSpace \"%s\", CICP %s%d,%d,%d,%d\n", std::string(spec.get_string_attribute("oiio:ColorSpace")).c_str(),
                hasCICP ? "" : "(none) ", cicp[0], cicp[1], cicp[2], cicp[3]);
    if (!hasCICP || (cicp[0] != 12) || (cicp[1] != 13)) {
        std::printf("  FAIL: expected the cICP chunk of Display P3 (12, 13, 0, 1)\n");
        return 1;
    }
    std::printf("  PASS\n");
    return 0;
}

// ---- #82: the ICC profiles of WriteOIIO and WritePNG (option --icc-profile) ----

static std::vector<unsigned char> readFileBytes(const std::string& file)
{
    std::vector<unsigned char> data;
    std::FILE* f = std::fopen(file.c_str(), "rb");
    if (!f) return data;
    unsigned char buf[65536];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) data.insert(data.end(), buf, buf + n);
    std::fclose(f);
    return data;
}

// the chunk types of a PNG file, in order ("" if it is not one)
static std::vector<std::string> pngChunks(const std::vector<unsigned char>& d)
{
    std::vector<std::string> chunks;
    static const unsigned char sig[8] = { 0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a };
    if ((d.size() < 8) || (std::memcmp(d.data(), sig, 8) != 0)) return chunks;
    for (size_t i = 8; i + 8 <= d.size();) {
        const size_t n = ((size_t)d[i] << 24) | ((size_t)d[i + 1] << 16) | ((size_t)d[i + 2] << 8) | (size_t)d[i + 3];
        chunks.push_back(std::string(d.begin() + i + 4, d.begin() + i + 8));
        i += 12 + n;
    }
    return chunks;
}

static bool hasChunk(const std::vector<std::string>& chunks, const char* type)
{
    return std::find(chunks.begin(), chunks.end(), type) != chunks.end();
}

// the ICCProfile attribute of the file, read back with OpenImageIO (empty if none)
static std::vector<unsigned char> oiioICCProfile(const std::string& file)
{
    std::vector<unsigned char> icc;
    auto in = OIIO::ImageInput::open(file);
    if (!in) { (void)OIIO::geterror(); return icc; }
    const OIIO::ParamValue* p = in->spec().find_attribute("ICCProfile");
    if (p) {
        const unsigned char* b = static_cast<const unsigned char*>(p->data());
        icc.assign(b, b + p->type().size());
    }
    in->close();
    return icc;
}

#ifdef OFX_IO_ICC_GENERATOR
// CIELAB (D50) of the XYZ (D65 white, Y = 1) colour xyz, adapted with the Bradford matrix, written here rather than
// taken from lcms2 or OpenColorIO, which the profile generator uses
static void xyzD65ToLabD50(const double xyz[3], const double white[3], double lab[3])
{
    static const double B[3][3] = { { 0.8951, 0.2664, -0.1614 }, { -0.7502, 1.7135, 0.0367 }, { 0.0389, -0.0685, 1.0296 } };
    static const double Binv[3][3] = { { 0.9869929, -0.1470543, 0.1599627 }, { 0.4323053, 0.5183603, 0.0492912 }, { -0.0085287, 0.0400428, 0.9684867 } };
    static const double D50[3] = { 0.9642, 1., 0.8249 };
    double ls[3], ld[3], c[3], x[3];
    for (int i = 0; i < 3; ++i) {
        ls[i] = B[i][0] * white[0] + B[i][1] * white[1] + B[i][2] * white[2];
        ld[i] = B[i][0] * D50[0] + B[i][1] * D50[1] + B[i][2] * D50[2];
        c[i] = (B[i][0] * xyz[0] + B[i][1] * xyz[1] + B[i][2] * xyz[2]) * ld[i] / ls[i];
    }
    for (int i = 0; i < 3; ++i) x[i] = (Binv[i][0] * c[0] + Binv[i][1] * c[1] + Binv[i][2] * c[2]) / D50[i];
    auto f = [](double t) { return (t > 216. / 24389.) ? std::cbrt(t) : (t * 24389. / 27. + 16.) / 116.; };
    lab[0] = 116. * f(x[1]) - 16.;
    lab[1] = 500. * (f(x[0]) - f(x[1]));
    lab[2] = 200. * (f(x[1]) - f(x[2]));
}

#endif // OFX_IO_ICC_GENERATOR

// Writes the OCIO 1 config of the fallback test in dir (as those that Natron 2.6 ships, e.g. nuke-default: no
// interchange role, scene_linear is linear Rec.709, sRGB and rec709 are 1D LUTs to it), with its LUT files; its path
static std::string writeOCIO1Config(const std::string& dir)
{
    auto writeLut = [&](const char* name, double (*decode)(double)) {
        std::FILE* f = std::fopen((dir + "/" + name).c_str(), "w");
        if (!f) return false;
        const int n = 4096;
        std::fprintf(f, "Version 1\nFrom 0.0 1.0\nLength %d\nComponents 1\n{\n", n);
        for (int i = 0; i < n; ++i) std::fprintf(f, "%.9f\n", decode(i / (n - 1.)));
        std::fprintf(f, "}\n");
        return std::fclose(f) == 0;
    };
    const bool luts = writeLut("icc_srgb.spi1d", [](double v) { return (v <= 0.04045) ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4); })
        && writeLut("icc_rec709.spi1d", [](double v) { return (v < 0.081) ? v / 4.5 : std::pow((v + 0.099) / 1.099, 1. / 0.45); });
    const std::string config = dir + "/icc_v1.ocio";
    std::FILE* f = std::fopen(config.c_str(), "w");
    const bool written = luts && f
        && (std::fputs("ocio_profile_version: 1\n"
                       "search_path: .\n"
                       "strictparsing: true\n"
                       "roles: {scene_linear: linear, default: linear, reference: linear, data: raw, color_picking: sRGB,"
                       " color_timing: rec709, compositing_log: rec709, matte_paint: sRGB, texture_paint: sRGB}\n"
                       "displays:\n  default:\n    - !<View> {name: None, colorspace: raw}\n"
                       "active_displays: [default]\nactive_views: [None]\n"
                       "colorspaces:\n"
                       "  - !<ColorSpace> {name: linear, family: \"\", bitdepth: 32f, isdata: false, allocation: uniform}\n"
                       "  - !<ColorSpace>\n    name: sRGB\n    bitdepth: 32f\n    isdata: false\n"
                       "    to_reference: !<FileTransform> {src: icc_srgb.spi1d, interpolation: linear}\n"
                       "  - !<ColorSpace>\n    name: rec709\n    bitdepth: 32f\n    isdata: false\n"
                       "    to_reference: !<FileTransform> {src: icc_rec709.spi1d, interpolation: linear}\n"
                       "  - !<ColorSpace> {name: raw, family: \"\", bitdepth: 32f, isdata: true, allocation: uniform}\n",
                       f)
            >= 0);
    if (f && (std::fclose(f) != 0)) return std::string();
    return written ? config : std::string();
}

#ifdef OFX_IO_ICC_GENERATOR
// The profiles of the colour spaces of a config, through lcms2 (relative colorimetric, to Lab D50) vs OpenColorIO (the
// reference: to CIE XYZ D65, adapted to D50 here) on a grid of file values. Each case: the expected kind, version
// (2.4 for matrix/TRC, 4 for CLUT), the largest Delta E, and for a CLUT profile the largest B2A0 round-trip error
// inside the cube (on its faces, the colours are on the boundary of the look's gamut, where B2A0's nodes out of the
// gamut are clamped, and its interpolation is off by up to 0.07 at pure blue). The tolerances are about 3 times the
// errors measured with OpenColorIO 2.6 and lcms2 2.20 (noted in the cases).
struct ICCGeneratorCase {
    const char* colorspace;
    bool clut;
    double maxDeltaE;
    double maxRoundTrip;
    bool fallback; // the warning of the fallback (no interchange role) is expected
};

static int checkICCProfiles(const OCIO_NAMESPACE::ConstConfigRcPtr& config, const std::vector<ICCGeneratorCase>& cases,
                            const std::function<OCIO_NAMESPACE::ConstCPUProcessorRcPtr(const char*)>& reference)
{
    int failures = 0;
    cmsHPROFILE lab = cmsCreateLab4Profile(nullptr); // (D50)
    for (const ICCGeneratorCase& c : cases) {
        OFX::IO::GeneratedICCProfile prof;
        try {
            prof = OFX::IO::generateICCProfile(config, config->getCurrentContext(), c.colorspace);
        } catch (const std::exception& e) {
            std::printf("  FAIL: %s: %s\n", c.colorspace, e.what());
            ++failures;
            continue;
        }
        const bool isCLUT = (prof.kind == OFX::IO::ICCProfileKind::eCLUT);
        cmsHPROFILE h = cmsOpenProfileFromMem(prof.bytes.data(), static_cast<cmsUInt32Number>(prof.bytes.size()));
        if (!h) { std::printf("  FAIL: %s: lcms2 can't open the profile\n", c.colorspace); ++failures; continue; }
        char desc[256] = { 0 };
        cmsGetProfileInfoASCII(h, cmsInfoDescription, "en", "US", desc, sizeof(desc));
        const double version = cmsGetProfileVersion(h);
        // the profile ID (header bytes 84-99): computed in a version 4 profile, reserved (zero) in a version 2 one
        const bool zeroID = std::all_of(prof.bytes.begin() + 84, prof.bytes.begin() + 100, [](unsigned char b) { return b == 0; });
        const bool hasB2A = cmsIsTag(h, cmsSigBToA0Tag);
        cmsHTRANSFORM toLab = cmsCreateTransform(h, TYPE_RGB_DBL, lab, TYPE_Lab_DBL, INTENT_RELATIVE_COLORIMETRIC, cmsFLAGS_NOOPTIMIZE);
        cmsHTRANSFORM fromLab = (isCLUT && hasB2A) ? cmsCreateTransform(lab, TYPE_Lab_DBL, h, TYPE_RGB_DBL, INTENT_RELATIVE_COLORIMETRIC, cmsFLAGS_NOOPTIMIZE) : nullptr;
        const OCIO_NAMESPACE::ConstCPUProcessorRcPtr ref = reference(c.colorspace);
        float w[3] = { 1.f, 1.f, 1.f };
        ref->applyRGB(w);
        const double white[3] = { w[0] / w[1], 1., w[2] / w[1] };
        double maxDE = 0., maxRoundTrip = 0.;
        const int N = 9;
        for (int ir = 0; ir < N; ++ir) {
            for (int ig = 0; ig < N; ++ig) {
                for (int ib = 0; ib < N; ++ib) {
                    const double rgb[3] = { ir / (N - 1.), ig / (N - 1.), ib / (N - 1.) };
                    float p[3] = { static_cast<float>(rgb[0]), static_cast<float>(rgb[1]), static_cast<float>(rgb[2]) };
                    ref->applyRGB(p);
                    const double xyz[3] = { p[0] / w[1], p[1] / w[1], p[2] / w[1] };
                    double expected[3];
                    xyzD65ToLabD50(xyz, white, expected);
                    double got[3];
                    cmsDoTransform(toLab, rgb, got, 1);
                    const double dE = std::sqrt((got[0] - expected[0]) * (got[0] - expected[0]) + (got[1] - expected[1]) * (got[1] - expected[1])
                                                + (got[2] - expected[2]) * (got[2] - expected[2]));
                    maxDE = (std::max)(maxDE, dE);
                    const bool inside = (ir > 0) && (ir < N - 1) && (ig > 0) && (ig < N - 1) && (ib > 0) && (ib < N - 1);
                    if (fromLab && inside) {
                        double back[3];
                        cmsDoTransform(fromLab, got, back, 1);
                        for (int k = 0; k < 3; ++k) maxRoundTrip = (std::max)(maxRoundTrip, std::fabs(back[k] - rgb[k]));
                    }
                }
            }
        }
        if (fromLab) cmsDeleteTransform(fromLab);
        cmsDeleteTransform(toLab);
        cmsCloseProfile(h);
        std::printf("  %s: %s profile, version %.1f, %zu bytes, \"%s\"%s, max Delta E %.4f", c.colorspace, isCLUT ? "CLUT" : "matrix/TRC",
                    version, prof.bytes.size(), desc, isCLUT ? (hasB2A ? ", with B2A0" : ", without B2A0") : "", maxDE);
        if (fromLab) std::printf(", B2A0 round trip %.4f", maxRoundTrip);
        std::printf("%s%s\n", prof.warning.empty() ? "" : ", warning: ", prof.warning.c_str());
        if (isCLUT != c.clut) { std::printf("  FAIL: %s: expected a %s profile\n", c.colorspace, c.clut ? "CLUT" : "matrix/TRC"); ++failures; }
        if (isCLUT ? !(version >= 4.) : !(std::fabs(version - 2.4) < 0.01)) { std::printf("  FAIL: %s: expected version %s\n", c.colorspace, isCLUT ? "4" : "2.4"); ++failures; }
        if (zeroID == isCLUT) { std::printf("  FAIL: %s: the header bytes 84-99 must be %s\n", c.colorspace, isCLUT ? "the profile ID" : "zero (reserved in version 2)"); ++failures; }
        if (!(maxDE <= c.maxDeltaE)) { std::printf("  FAIL: %s: Delta E above %.3f\n", c.colorspace, c.maxDeltaE); ++failures; }
        if (std::string(desc).rfind(c.colorspace, 0) != 0) { std::printf("  FAIL: %s: the description is not the colour space\n", c.colorspace); ++failures; }
        if (isCLUT && (!hasB2A || !(maxRoundTrip <= c.maxRoundTrip))) { std::printf("  FAIL: %s: no B2A0, or its round trip is above %.3f\n", c.colorspace, c.maxRoundTrip); ++failures; }
        const bool fallback = (prof.warning.find("has no interchange role") != std::string::npos);
        if (fallback != c.fallback) { std::printf("  FAIL: %s: the fallback was%s expected\n", c.colorspace, c.fallback ? "" : " not"); ++failures; }
    }
    cmsCloseProfile(lab);
    return failures;
}

// #82: the profile of each colour space of tests/icc.ocio is a matrix/TRC one, or for the look a CLUT one, that gives
// OpenColorIO's colours within a small Delta E, and whose description is the colour space's name; an OCIO 1 config as
// Natron's (no interchange role) gives the same through the fallback (scene_linear is linear Rec.709), with its
// warning; the colour spaces that can't be converted fail with a message: a data colour space, an unknown one, and a
// config without interchange roles or scene_linear role.
static int testICCProfileGenerator(const std::string& configFile, const std::string& dir)
{
    namespace OCIO = OCIO_NAMESPACE;
    std::printf("==== ICC profiles generated from OCIO colour spaces, through lcms2 vs OpenColorIO (issue #82) ====\n");
    int failures = 0;
    OCIO::ConstConfigRcPtr config;
    try {
        config = OCIO::Config::CreateFromFile(configFile.c_str());
    } catch (const OCIO::Exception& e) {
        std::printf("  FAIL: cannot load %s: %s\n", configFile.c_str(), e.what());
        return 1;
    }
    // (without processor cache: its key doesn't hold the values of the LUTs of createGroupTransform(), see
    // ICCProfile.cpp makeToXYZ(), #526)
    const OCIO::ConstConfigRcPtr raw = OCIO::Config::CreateRaw();
    raw->setProcessorCacheFlags(OCIO::PROCESSOR_CACHE_OFF);
    // the reference: the colour space to CIE XYZ D65 in the config (display-referred), or ACEScg to it with
    // OpenColorIO's built-in transform
    failures += checkICCProfiles(config,
                                 {
                                     { "sRGB - Display", false, 0.05, 0., false }, // (measured: 0.013)
                                     { "Rec.1886 Rec.709 - Display", false, 0.05, 0., false }, // (0.008)
                                     { "Display P3 - Display", false, 0.05, 0., false }, // (0.016)
                                     { "ACEScg", false, 0.05, 0., false }, // (0.011)
                                     { "sRGB - Display Desaturated", true, 0.02, 0.1, false }, // (0.005, round trip 0.036)
                                 },
                                 [&](const char* cs) {
                                     if (std::string(cs) == "ACEScg") {
                                         OCIO::BuiltinTransformRcPtr b = OCIO::BuiltinTransform::Create();
                                         b->setStyle("UTILITY - ACES-AP1_to_CIE-XYZ-D65_BFD");
                                         return raw->getProcessor(b)->getDefaultCPUProcessor();
                                     }
                                     return config->getProcessor(cs, "CIE-XYZ-D65")->getDefaultCPUProcessor();
                                 });
    // the fallback: an OCIO 1 config as nuke-default, with sRGB and Rec.709 LUTs; the reference: to scene_linear in
    // the config, then linear Rec.709 to CIE XYZ (D65), as the fallback assumes
    const std::string v1 = writeOCIO1Config(dir);
    if (v1.empty()) {
        std::printf("  FAIL: cannot write the OCIO 1 config in %s\n", dir.c_str());
        ++failures;
    } else {
        try {
            const OCIO::ConstConfigRcPtr config1 = OCIO::Config::CreateFromFile(v1.c_str());
            failures += checkICCProfiles(config1,
                                         {
                                             { "sRGB", false, 0.05, 0., true }, // (measured: 0.012)
                                             { "rec709", false, 0.05, 0., true }, // (0.007)
                                             { "linear", false, 0.05, 0., true }, // (0.007)
                                         },
                                         [&](const char* cs) {
                                             OCIO::GroupTransformRcPtr g = config1->getProcessor(cs, OCIO::ROLE_SCENE_LINEAR)->createGroupTransform();
                                             OCIO::MatrixTransformRcPtr m = OCIO::MatrixTransform::Create();
                                             const double rec709ToXYZ[16] = { 0.4123908, 0.3575843, 0.1804808, 0., 0.2126390, 0.7151687, 0.0721923, 0.,
                                                                              0.0193308, 0.1191948, 0.9505322, 0., 0., 0., 0., 1. };
                                             m->setMatrix(rec709ToXYZ);
                                             g->appendTransform(m);
                                             return raw->getProcessor(g)->getDefaultCPUProcessor();
                                         });
        } catch (const OCIO::Exception& e) {
            std::printf("  FAIL: the OCIO 1 config %s: %s\n", v1.c_str(), e.what());
            ++failures;
        }
    }
    // the failures
    struct Failure {
        OCIO::ConstConfigRcPtr config;
        const char* colorspace;
        const char* expected; // in the message
    };
    OCIO::ConfigRcPtr noRoles = OCIO::Config::CreateRaw()->createEditableCopy();
    {
        OCIO::ColorSpaceRcPtr cs = OCIO::ColorSpace::Create();
        cs->setName("Gamma 2.2");
        OCIO::ExponentTransformRcPtr e = OCIO::ExponentTransform::Create();
        const double v[4] = { 2.2, 2.2, 2.2, 1. };
        e->setValue(v);
        cs->setTransform(e, OCIO::COLORSPACE_DIR_TO_REFERENCE);
        noRoles->addColorSpace(cs);
    }
    const Failure fails[] = {
        { config, "Raw", "data" },
        { config, "No Such Space", "no colour space" },
        { noRoles, "Gamma 2.2", "no scene_linear role" },
    };
    for (const Failure& f : fails) {
        try {
            (void)OFX::IO::generateICCProfile(f.config, f.config->getCurrentContext(), f.colorspace);
            std::printf("  FAIL: %s: a profile was generated\n", f.colorspace);
            ++failures;
        } catch (const std::exception& e) {
            std::printf("  %s: \"%s\"\n", f.colorspace, e.what());
            if (!std::strstr(e.what(), f.expected)) { std::printf("  FAIL: the message doesn't say \"%s\"\n", f.expected); ++failures; }
        }
    }
    if (!failures) std::printf("  PASS\n");
    return failures;
}
#endif // OFX_IO_ICC_GENERATOR

// Whether the TIFF files a and b have the same image (size, channels, format and pixels), and b has no ICC profile.
// Not their bytes or all their metadata: OpenImageIO's TIFF writer stores the write time, in the DateTime tag and in
// its XMP packet (v3.2.2.0 tiffoutput.cpp:863-873 and :948-950). What matters here is that None writes the same image
// without a profile; the metadata that differ are printed as a NOTE, except oiio:SourcePath, the name of the file read,
// which an ImageBuf of OpenImageIO 3.2.2 sets on its spec (v3.2.2.0 src/doc/stdmetadata.md,
// https://github.com/AcademySoftwareFoundation/OpenImageIO/pull/5511): it always differs.
static bool sameTIFFImageWithoutProfile(const std::string& a, const std::string& b)
{
    OIIO::ImageBuf ia(a), ib(b);
    if (!ia.read() || !ib.read()) { (void)OIIO::geterror(); return false; }
    const OIIO::ImageSpec& sa = ia.spec();
    const OIIO::ImageSpec& sb = ib.spec();
    std::string differ;
    for (const OIIO::ParamValue& p : sa.extra_attribs) {
        if (p.name() == "oiio:SourcePath") continue;
        const OIIO::ParamValue* q = sb.find_attribute(p.name());
        if (!q || (q->get_string() != p.get_string())) differ += " " + std::string(p.name().string());
    }
    for (const OIIO::ParamValue& q : sb.extra_attribs) {
        if (!sa.find_attribute(q.name())) differ += " " + std::string(q.name().string());
    }
    if (!differ.empty()) std::printf("  NOTE: %s and %s: metadata that differ:%s\n", a.c_str(), b.c_str(), differ.c_str());
    if ((sa.width != sb.width) || (sa.height != sb.height) || (sa.nchannels != sb.nchannels) || (sa.format != sb.format)) return false;
    if (sb.find_attribute("ICCProfile")) return false;
    return OIIO::ImageBufAlgo::compare(ia, ib, 0., 0.).nfail == 0;
}

// #82: WritePNG and WriteOIIO embed the ICC profile: generated from the File Colorspace (From OCIO Colour Space,
// the profile that "Save ICC Profile..." writes), or read from a file (From File), read back with OpenImageIO; a PNG
// file has iCCP and no sRGB chunk, also for a colour space whose Color Interop ID is sRGB (OpenColorIO 2.5); the
// profile is generated once per sequence render; None embeds nothing, and writes the same file after a profile;
// WriteOIIO disables the params for formats that hold no profile (EXR, and WebP before OpenImageIO 3.0.11); a config
// without interchange roles ends the render with the fallback's warning.
static int testICCProfileWriters(const std::string& outFile, const std::string& configFile, const std::string& dir)
{
    std::printf("==== WritePNG and WriteOIIO embed ICC profiles (issue #82) ====\n");
    int failures = 0;
    const int W = 16, H = 8;
    const std::string saved = outFile + ".saved.icc";
    const ScopedRemove removeSaved { saved };
    // the config: tests/icc.ocio, and a copy of "sRGB - Display" with the Color Interop ID of
    // sRGB, which OpenImageIO's PNG writer would tag with an sRGB chunk
    std::string config = configFile;
    std::string outputSpace = "Display P3 - Display";
    const std::string interopConfig = outFile + ".interop.ocio";
    const ScopedRemove removeInteropConfig { interopConfig };
    try {
        namespace OCIO = OCIO_NAMESPACE;
        OCIO::ConfigRcPtr c = OCIO::Config::CreateFromFile(configFile.c_str())->createEditableCopy();
        c->setMajorVersion(2);
        c->setMinorVersion(5);
        OCIO::ColorSpaceRcPtr cs = c->getColorSpace("sRGB - Display")->createEditableCopy();
        cs->setName("sRGB - Display Interop");
        cs->setInteropID("srgb_rec709_display");
        c->addColorSpace(cs);
        std::ofstream os(interopConfig);
        c->serialize(os);
        os.close();
        if (!os) throw std::runtime_error("cannot write " + interopConfig);
        config = interopConfig;
        outputSpace = "sRGB - Display Interop";
    } catch (const std::exception& e) {
        std::printf("  FAIL: the config with a Color Interop ID: %s\n", e.what());
        ++failures;
    }
    WriterParams wp;
    wp.strings = { { "ocioConfigFile", config } };
    struct Target {
        const char* plugin;
        const char* ext;
    };
    const Target targets[] = {
        { "fr.inria.openfx.WritePNG", "png" },
        { "fr.inria.openfx.WriteOIIO", "png" },
        { "fr.inria.openfx.WriteOIIO", "jpg" },
        { "fr.inria.openfx.WriteOIIO", "tif" },
        { "fr.inria.openfx.WriteOIIO", "webp" },
        { "fr.inria.openfx.WriteOIIO", "jxl" },
    };
    for (const Target& t : targets) {
        const std::string label = std::string(t.plugin + 16) + " ." + t.ext;
        {
            std::unique_ptr<OIIO::ImageOutput> o(OIIO::ImageOutput::create(t.ext));
            if (!o) { (void)OIIO::geterror(); std::printf("  SKIP: %s: OpenImageIO has no writer for it\n", label.c_str()); continue; }
        }
        const std::string none1 = outFile + ".none1." + t.ext, none2 = outFile + ".none2." + t.ext;
        const std::string ocio = outFile + ".ocio." + t.ext, file = outFile + ".file." + t.ext;
        const ScopedRemove removeFiles { none1, none2, ocio, file };
        std::remove(saved.c_str());
        WriterSession s;
        if (s.create(none1, W, H, 1, wp, t.plugin)) { ++failures; continue; }
        s.setString("ocioInputSpace", "Linear Rec.709 - Display"); // (display-referred, as the output)
        s.setString("ocioOutputSpace", outputSpace);
        // WebP: OpenImageIO's writer embeds a profile from 3.0.11 (WriteOIIO.cpp, kOIIOVersionWebPICC)
        const bool canEmbed = (std::string(t.ext) != "webp") || (OIIO::openimageio_version() >= 30011);
        if (paramIsEnabled(s, kParamICCProfileMode) != canEmbed) {
            std::printf("  FAIL: %s: Embed ICC Profile is %s\n", label.c_str(), canEmbed ? "disabled" : "enabled");
            ++failures;
        }
        if (!canEmbed) {
            std::printf("  %s: OpenImageIO %d writes no profile: Embed ICC Profile is disabled\n", label.c_str(), OIIO::openimageio_version());
            continue;
        }
        // None
        if (s.renderAll(1)) { ++failures; continue; }
        const std::vector<unsigned char> n1 = readFileBytes(none1);
        if (const char* keep = std::getenv("ICC_TEST_KEEP")) {
            // (a copy of the None file, to compare with the files of another build, e.g. master's)
            std::FILE* k = std::fopen((std::string(keep) + "/" + (t.plugin + 16) + "." + t.ext).c_str(), "wb");
            if (k) { std::fwrite(n1.data(), 1, n1.size(), k); std::fclose(k); }
        }
        // (OpenImageIO's JPEG XL writer embeds libjxl's own profile of its colour encoding, also with None)
        const std::vector<unsigned char> noneICC = oiioICCProfile(none1);
        if (!noneICC.empty()) std::printf("  NOTE: %s: None: the file has a profile (%zu bytes) that the plug-in didn't embed\n", label.c_str(), noneICC.size());
        // From OCIO Colour Space, and the saved profile
        if (!s.setChoice(kParamICCProfileMode, "From OCIO Colour Space")) { ++failures; continue; }
        s.instanceChanged(kOfxTypeParameter, kParamICCProfileMode);
        if (!paramIsEnabled(s, kParamICCProfileSave) || paramIsEnabled(s, kParamICCProfileFile)) {
            std::printf("  FAIL: %s: From OCIO Colour Space: Save must be enabled, the file disabled\n", label.c_str());
            ++failures;
        }
        s.setFilename(ocio);
#ifdef OFX_IO_ICC_GENERATOR
        if (s.renderAll(1)) { ++failures; continue; }
        s.setString(kParamICCProfileSave, saved);
        s.instanceChanged(kOfxTypeParameter, kParamICCProfileSave);
        const std::vector<unsigned char> savedBytes = readFileBytes(saved);
        const std::vector<unsigned char> embedded = oiioICCProfile(ocio);
        std::printf("  %s: From OCIO Colour Space: %zu bytes embedded, %zu saved\n", label.c_str(), embedded.size(), savedBytes.size());
        if (embedded.empty() || (embedded != savedBytes) || (embedded == noneICC)) { std::printf("  FAIL: %s: the embedded profile is not the saved one\n", label.c_str()); ++failures; }
        if (std::string(t.ext) == "png") {
            const std::vector<std::string> chunks = pngChunks(readFileBytes(ocio));
            if (!hasChunk(chunks, "iCCP") || hasChunk(chunks, "sRGB")) { std::printf("  FAIL: %s: expected an iCCP chunk and no sRGB chunk\n", label.c_str()); ++failures; }
        }
        // From File: the saved profile
        if (!s.setChoice(kParamICCProfileMode, "From File")) { ++failures; continue; }
        s.instanceChanged(kOfxTypeParameter, kParamICCProfileMode);
        if (!paramIsEnabled(s, kParamICCProfileFile)) { std::printf("  FAIL: %s: From File: the file is disabled\n", label.c_str()); ++failures; }
        s.setString(kParamICCProfileFile, saved);
        s.setFilename(file);
        if (s.renderAll(1)) { ++failures; continue; }
        if (oiioICCProfile(file) != savedBytes) { std::printf("  FAIL: %s: From File: the embedded profile is not the file's\n", label.c_str()); ++failures; }
#else
        // without the generator (no lcms2), From OCIO Colour Space fails the render
        // with its message (and the host ends the sequence render)
        {
            const OfxStatus st = s.begin(1);
            const std::string error = persistentError();
            (void)s.end(1);
            if (ok(st) || (error.find("no ICC profile generator") == std::string::npos)) {
                std::printf("  FAIL: %s: From OCIO Colour Space without the generator: status %d, error \"%s\"\n", label.c_str(), st, error.c_str());
                ++failures;
            }
        }
        std::printf("  SKIP: %s: From File (with the generated profile): this build has no ICC profile generator\n", label.c_str());
#endif
        // None again: the same file as the first one (a TIFF file: the same image, and no profile)
        if (!s.setChoice(kParamICCProfileMode, "None")) { ++failures; continue; }
        s.instanceChanged(kOfxTypeParameter, kParamICCProfileMode);
        s.setFilename(none2);
        if (s.renderAll(1)) { ++failures; continue; }
        const bool same = (std::string(t.ext) == "tif") ? sameTIFFImageWithoutProfile(none1, none2) : (readFileBytes(none2) == n1);
        if (!same) { std::printf("  FAIL: %s: None after a profile wrote another file\n", label.c_str()); ++failures; }
    }
    // a format that holds no profile: the params are disabled
    {
        const std::string exr = outFile + ".exr";
        WriterSession s;
        if (s.create(exr, W, H, 1, wp, "fr.inria.openfx.WriteOIIO")) return failures + 1;
        if (paramIsEnabled(s, kParamICCProfileMode)) { std::printf("  FAIL: WriteOIIO .exr: Embed ICC Profile is enabled\n"); ++failures; }
    }
#ifdef OFX_IO_ICC_GENERATOR
    // once per sequence: 3 frames generate it once, a second render of the same instance not again, another File
    // Colorspace once more; a bad colour space fails beginSequenceRender with a message
    {
        const std::string seq = outFile + ".seq.####.png";
        WriterSession s;
        if (s.create(seq, W, H, 3, wp, "fr.inria.openfx.WritePNG")) return failures + 1;
        s.setString("ocioInputSpace", "Linear Rec.709 - Display"); // (display-referred, as the output)
        s.setString("ocioOutputSpace", "sRGB - Display Desaturated");
        if (!s.setChoice(kParamICCProfileMode, "From OCIO Colour Space")) return failures + 1;
        const unsigned long g0 = OFX::IO::iccProfileGenerations();
        failures += s.renderAll(3);
        const unsigned long g1 = OFX::IO::iccProfileGenerations();
        failures += s.renderAll(3);
        const unsigned long g2 = OFX::IO::iccProfileGenerations();
        s.setString("ocioOutputSpace", "sRGB - Display");
        failures += s.renderAll(3);
        const unsigned long g3 = OFX::IO::iccProfileGenerations();
        std::printf("  WritePNG, 3 frames: generated %lu, then %lu, then %lu (another colour space)\n", g1 - g0, g2 - g1, g3 - g2);
        if ((g1 - g0 != 1) || (g2 - g1 != 0) || (g3 - g2 != 1)) { std::printf("  FAIL: expected 1, 0, 1\n"); ++failures; }
        std::remove(seq.c_str()); // (this host gives the writer the file param's value, without a frame number)
        s.setString("ocioOutputSpace", "Raw");
        if (ok(s.begin(3))) { std::printf("  FAIL: a data colour space: beginSequenceRender succeeded\n"); ++failures; s.end(3); }
        else { std::printf("  Raw: \"%s\"\n", persistentError().c_str()); }
    }
    // an alpha output (WriteOIIO: WritePNG has none): a profile only in an RGB or RGBA image, generated for it
    {
        const std::string alpha = outFile + ".alpha.png";
        const ScopedRemove removeAlpha { alpha };
        WriterSession s;
        if (s.create(alpha, W, H, 1, wp, "fr.inria.openfx.WriteOIIO")) return failures + 1;
        s.setString("ocioInputSpace", "Linear Rec.709 - Display");
        s.setString("ocioOutputSpace", "Display P3 - Display");
        if (!s.setChoice(kParamICCProfileMode, "From OCIO Colour Space") || !s.setChoice("outputComponents", "Alpha")) return failures + 1;
        const unsigned long g0 = OFX::IO::iccProfileGenerations();
        failures += s.renderAll(1);
        const unsigned long g1 = OFX::IO::iccProfileGenerations();
        int nchannels = 0;
        if (auto in = OIIO::ImageInput::open(alpha)) { nchannels = in->spec().nchannels; in->close(); } else { (void)OIIO::geterror(); }
        std::printf("  WriteOIIO, an alpha output: generated %lu (the file: %d channel(s), %zu bytes of profile)\n", g1 - g0, nchannels,
                    oiioICCProfile(alpha).size());
        // (the frames decide: in this host, a multi-plane one, WriteOIIO writes the input's RGBA plane whatever Output
        // Components says, and that image gets the profile; beginSequenceRender only skips the generation)
        const bool embedded = !oiioICCProfile(alpha).empty();
        if ((embedded != (nchannels >= 3)) || ((g1 - g0) != (embedded ? 1u : 0u))) {
            std::printf("  FAIL: expected a profile, generated once, only in an RGB or RGBA image\n");
            ++failures;
        }
    }
    // the fallback (an OCIO 1 config without interchange roles, as Natron's): every sequence render ends with its
    // warning. As Natron renders an image sequence, frames 1 and 2 are two one-frame sequence renders that overlap:
    // the end of frame 1 posts the warning, the end of frame 2's render clears the persistent message (as
    // GenericWriterPlugin does after each frame: here, by the test), and the end of frame 2 must post it again.
    {
        const std::string v1 = writeOCIO1Config(dir);
        // (one file name: this host gives the writer the file param's value, without a frame number)
        const std::string seq = outFile + ".v1.png";
        const ScopedRemove removePng { seq };
        WriterParams wp1;
        wp1.strings = { { "ocioConfigFile", v1 } };
        WriterSession s;
        if (v1.empty() || s.create(seq, W, H, 2, wp1, "fr.inria.openfx.WritePNG")) return failures + 1;
        s.setString("ocioInputSpace", "linear");
        s.setString("ocioOutputSpace", "sRGB");
        if (!s.setChoice(kParamICCProfileMode, "From OCIO Colour Space")) return failures + 1;
        auto takeWarning = []() {
            std::lock_guard<std::mutex> lock(gMessagesMutex);
            std::string w;
            w.swap(gPersistentWarning);
            return w;
        };
        (void)takeWarning();
        const char* const expected = "assuming its scene_linear colour space has linear Rec.709 primaries";
        OfxStatus st[6] = { s.begin(1., 1., 1.), s.render(1.), s.begin(2., 2., 1.), s.render(2.), s.end(1., 1., 1.), kOfxStatOK };
        const std::string w1 = takeWarning(); // (cleared, as by the end of a frame)
        st[5] = s.end(2., 2., 1.);
        const std::string w2 = takeWarning();
        const bool ok1 = std::all_of(std::begin(st), std::end(st), [](OfxStatus x) { return ok(x); });
        std::printf("  OCIO 1 config, sRGB, overlapping frames (statuses %d %d %d %d %d %d): %zu bytes embedded; warning at the end "
                    "of frame 1 \"%s\", of frame 2 \"%s\"\n",
                    st[0], st[1], st[2], st[3], st[4], st[5], oiioICCProfile(seq).size(), w1.c_str(), w2.c_str());
        if (!ok1 || oiioICCProfile(seq).empty() || (w1.find(expected) == std::string::npos)
            || (w2.find(expected) == std::string::npos)) {
            std::printf("  FAIL: expected a profile, and the fallback's warning at the end of both frames\n");
            ++failures;
        }
    }
    // #527: the fallback's warning only after a sequence render that embedded the profile, and never instead of the
    // error of a failed frame
    {
        const std::string v1 = writeOCIO1Config(dir);
        const std::string png = outFile + ".i527.png", exr = outFile + ".i527.exr";
        const ScopedRemove removePng { png }, removeExr { exr };
        WriterParams wp1;
        wp1.strings = { { "ocioConfigFile", v1 } };
        const char* const expected = "assuming its scene_linear colour space has linear Rec.709 primaries";
        auto warning = []() { std::lock_guard<std::mutex> lock(gMessagesMutex); return gPersistentWarning; };
        {
            // WriteOIIO: a PNG file embeds the profile (the warning), then the file is an EXR one, which holds none
            WriterSession s;
            if (v1.empty() || s.create(png, W, H, 1, wp1, "fr.inria.openfx.WriteOIIO")) return failures + 1;
            s.setString("ocioInputSpace", "linear");
            s.setString("ocioOutputSpace", "sRGB");
            if (!s.setChoice(kParamICCProfileMode, "From OCIO Colour Space")) return failures + 1;
            msgClear(nullptr);
            const int failedPng = s.renderAll(1);
            const std::string wPng = warning();
            s.setFilename(exr);
            s.instanceChanged(kOfxTypeParameter, kOfxImageEffectFileParamName);
            s.setString("ocioOutputSpace", "sRGB"); // (the file change guessed another one: the profile's again)
            msgClear(nullptr);
            const int failedExr = s.renderAll(1);
            const std::string wExr = warning();
            std::printf("  WriteOIIO, OCIO 1 config: warning after the PNG file \"%s\", after the EXR file \"%s\"\n", wPng.c_str(), wExr.c_str());
            if (failedPng || failedExr || (wPng.find(expected) == std::string::npos) || !wExr.empty()) {
                std::printf("  FAIL: expected the fallback's warning after the PNG file only (issue #527)\n");
                ++failures;
            }
        }
        {
            // WritePNG: frame 1 is written, frame 2 fails (its directory does not exist): the end keeps frame 2's error
            WriterSession s;
            if (v1.empty() || s.create(png, W, H, 2, wp1, "fr.inria.openfx.WritePNG")) return failures + 1;
            s.context().params[kOfxImageEffectFileParamName].stringAtTime = [&](double t) {
                return (t < 2.) ? png : dir + "/i527-no-such-dir/frame2.png";
            };
            s.setString("ocioInputSpace", "linear");
            s.setString("ocioOutputSpace", "sRGB");
            if (!s.setChoice(kParamICCProfileMode, "From OCIO Colour Space")) return failures + 1;
            msgClear(nullptr);
            const OfxStatus st[4] = { s.begin(1., 2., 1.), s.render(1.), s.render(2.), s.end(1., 2., 1.) };
            const std::string error = persistentError();
            std::printf("  WritePNG, OCIO 1 config, frame 2 fails (statuses %d %d %d %d): error after the end \"%s\", warning \"%s\"\n",
                        st[0], st[1], st[2], st[3], error.c_str(), warning().c_str());
            if (!ok(st[0]) || !ok(st[1]) || ok(st[2]) || !ok(st[3]) || (error.find("frame2.png") == std::string::npos)) {
                std::printf("  FAIL: expected frame 2's error after the end of the sequence render (issue #527)\n");
                ++failures;
            }
        }
    }
#endif
    if (!failures) std::printf("  PASS\n");
    return failures;
}

int testICCProfile(const std::string& outFile)
{
    const char* config = std::getenv("ICC_TEST_OCIO");
    if (!config || !config[0]) { std::printf("  FAIL: ICC_TEST_OCIO is not set (tests/icc.ocio)\n"); return 1; }
    // (the directory of the OCIO 1 config and its LUTs: next to the output files)
    const std::string dir = outFile + ".v1";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);
    int failures = 0;
#ifdef OFX_IO_ICC_GENERATOR
    failures += testICCProfileGenerator(config, dir);
#else
    std::printf("  SKIP: the ICC profile generator: not in this build (it needs lcms2)\n");
#endif
    failures += testICCProfileWriters(outFile, config, dir);
    std::filesystem::remove_all(dir, ec);
    return failures;
}

// ---- #294, #296: the PFM plug-ins fail on write errors and on invalid headers (options --writer-disk-full, --pfm-read-errors) ----

// #476: WriteOIIO, a PFM file of more than 64 MiB (4096x1500 RGB float, 73.7 MB). Before OpenImageIO 3.2.1,
// ImageOutput::write_image() wrote it in chunks of about 64 MiB, and the PFM writer stored each chunk bottom row first on
// its own: the rows of the file were rotated. Each row of the source holds its row number (R) and column numbers (G),
// and PFM is stored bottom row first, which is row 0 of an OFX image: row k of the file must hold k.
int testWriteOIIOPFMRows(const std::string& outFile)
{
    const int W = 4096, H = 1500;
    const std::string file = outFile + ".i476.pfm";
    std::printf("==== WriteOIIO PFM, 4096x1500 RGB float (more than 64 MiB): the rows are in order (issue #476) ====\n");
    std::remove(file.c_str());
    const ScopedRemove removeFile { file }; // (73.7 MB)
    WriterSession s;
    if (s.create(file, W, H, 1, WriterParams(), "fr.inria.openfx.WriteOIIO") || !s.setChoice("outputComponents", "RGB")) return 1;
    s.setInt(kNatronOfxParamProcessA, 0); // RGB (the checkboxes of a Natron-like host)
    // an RGB source, as the host gives it for Output Components RGB (getClipPreferences)
    setupClipImage(&s.source(), W, H, kOfxImageComponentRGB, kOfxBitDepthFloat, true);
    float* src = reinterpret_cast<float*>(s.source().buffer.data());
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            float* px = src + ((size_t)y * W + x) * 3;
            px[0] = (float)y;
            px[1] = (float)x;
            px[2] = 0.5f;
        }
    }
    if (s.renderAll(1)) return 1;
    const std::string data = fileContents(file);
    // the header: "PF", the width, the height and the scale (negative: little-endian), each followed by one whitespace
    size_t pos = 0;
    std::string fields[4];
    for (std::string& f : fields) {
        while ((pos < data.size()) && std::isspace((unsigned char)data[pos])) ++pos;
        while ((pos < data.size()) && !std::isspace((unsigned char)data[pos])) f += data[pos++];
    }
    ++pos; // the whitespace after the scale
    const size_t rowSize = (size_t)W * 3 * sizeof(float);
    if ((fields[0] != "PF") || (fields[1] != std::to_string(W)) || (fields[2] != std::to_string(H)) || (fields[3].empty() || fields[3][0] != '-')
        || (data.size() != pos + rowSize * H)) {
        std::printf("  FAIL: not a %dx%d little-endian RGB PFM file of %zu bytes: \"%s %s %s %s\", %zu bytes\n", W, H, pos + rowSize * H,
                    fields[0].c_str(), fields[1].c_str(), fields[2].c_str(), fields[3].c_str(), data.size());
        return 1;
    }
    int badRows = 0;
    for (int k = 0; k < H; ++k) {
        float px[3], last[3];
        std::memcpy(px, data.data() + pos + rowSize * k, sizeof(px)); // (a little-endian host)
        std::memcpy(last, data.data() + pos + rowSize * k + rowSize - sizeof(last), sizeof(last));
        if ((px[0] != (float)k) || (px[1] != 0.f) || (last[0] != (float)k) || (last[1] != (float)(W - 1))) {
            if (badRows++ < 3) std::printf("  FAIL: row %d of the file holds row %g (columns %g to %g)\n", k, px[0], px[1], last[1]);
        }
    }
    if (badRows) { std::printf("  FAIL: %d of %d rows are out of order\n", badRows, H); return 1; }
    std::printf("  PASS\n");
    return 0;
}

// #294, POSIX only: WritePFM, the file can not grow beyond 16 KB (RLIMIT_FSIZE, as on a full disk), so that fwrite()
// or fclose() fails: the render must fail with an error that names the file. The same instance then writes the whole
// file without the limit, to check that the failure came from the limit. Exits with 77 (skipped) on MS Windows, which
// has no RLIMIT_FSIZE.
int testWritePFMDiskFull(const std::string& outFile)
{
#ifdef _WIN32
    (void)outFile;
    skipWithoutRlimitFsize();
#else
    const int W = 512, H = 512;
    const rlim_t kMaxFileSize = 16384; // more than the header, much less than the file (3 MB)
    const std::string file = outFile + ".i294.pfm";
    std::printf("==== WritePFM, the disk is full after %d bytes (issue #294) ====\n", (int)kMaxFileSize);
    std::remove(file.c_str());
    int failures = 0;
    FileSizeLimit fileSizeLimit(file);
    WriterSession s;
    if (s.create(file, W, H, 1, WriterParams(), "fr.inria.openfx.WritePFM")) return 1;
    OfxStatus st = s.begin(1);
    if (!ok(st)) { std::printf("  FAIL: beginSequenceRender = %d\n", st); return 1; }
    const std::optional<OfxStatus> limited = renderWithFileSizeLimit(s, fileSizeLimit, kMaxFileSize);
    if (!limited) return 1;
    st = *limited;
    const std::string error = persistentError();
    std::printf("  render = %d (error: \"%s\"), file size %ld\n", st, error.c_str(), fileSize(file));
    if (ok(st)) { std::printf("  FAIL: the render succeeded, the file is truncated\n"); ++failures; }
    else if (error.find(file) == std::string::npos) { std::printf("  FAIL: the error does not name the file\n"); ++failures; }
    s.end(1);

    // without the limit, the same instance writes the whole file: the header, then W x H RGB floats
    if (s.renderAll(1)) { std::printf("  FAIL: the render without the limit\n"); ++failures; }
    else if (fileSize(file) <= (long)W * H * 3 * 4) {
        std::printf("  FAIL: the file without the limit is not larger than %d bytes\n", W * H * 3 * 4);
        ++failures;
    }

    // With "Overwrite" unchecked, an existing file that the user can not read (mode 000, in a writable directory)
    // exists: the render must leave it as it is. GenericWriter took a file that fopen(..., "rb") can not open for
    // absent, and WritePFM, as the other writers, removes an existing file (OFX::exists_utf8()) before writing it.
    std::printf("==== WritePFM, \"Overwrite\" unchecked, the file exists but can not be read ====\n");
    if (::geteuid() == 0) {
        std::printf("  SKIP: running as root, which can read a file with mode 000\n");
    } else if (::chmod(file.c_str(), 0) != 0) {
        std::printf("  FAIL: chmod: %s\n", std::strerror(errno));
        ++failures;
    } else {
        struct stat before;
        const bool statted = (::stat(file.c_str(), &before) == 0);
        s.setInt("overwrite", 0);
        const int renderFailed = s.renderAll(1);
        s.setInt("overwrite", 1);
        struct stat after;
        const bool exists = (::stat(file.c_str(), &after) == 0);
        std::printf("  render %s, file %s\n", renderFailed ? "failed" : "succeeded", exists ? "exists" : "removed");
        if (!statted || !exists) {
            std::printf("  FAIL: the file was removed\n");
            ++failures;
        } else if ((after.st_ino != before.st_ino) || (after.st_size != before.st_size) ||
                   ((after.st_mode & 07777) != 0) || (after.st_mtime != before.st_mtime)) {
            std::printf("  FAIL: the file was replaced or changed\n");
            ++failures;
        }
        (void)::chmod(file.c_str(), 0644);
    }
    std::remove(file.c_str());
    if (!failures) std::printf("  PASS\n");
    return failures;
#endif
}

// #438: a writer (GenericWriter, here WritePFM) at a render scale other than 1 (0.5, and 0.75, which is not a power of
// two, #194). beginSequenceRender and render fail with an error message that says why (they used to fail with no
// message), and write no file. isIdentity returns "not an identity" (it used to fail with no message, #194), and so
// does endSequenceRender, which fetches no image either: it succeeds at any scale, and ends the sequence render (a
// WriteFFmpeg movie is complete before the instance is destroyed; the end used to fail, and leave it open).
// getRegionOfDefinition fails with no message: Natron calls it at scale 0.5 to find out whether the plug-in supports
// render scales (Engine/OfxEffectInstance.cpp), then renders it at scale 1 only. At scale 1, the same instance writes
// the file.
int testWriterRenderScale(const std::string& outFile)
{
    const std::string file = outFile + ".i438.pfm";
    int failures = 0;
    const Expect expect { failures };
    auto exists = [&file]() { return fileSize(file) >= 0; };
    for (double scale : { 0.5, 0.75 }) {
        char at[32];
        std::snprintf(at, sizeof(at), "at scale %g", scale);
        std::printf("==== WritePFM %s: the render fails with an error message (issues #438, #194) ====\n", at);
        std::remove(file.c_str());
        WriterSession s;
        if (s.create(file, 8, 4, 1, WriterParams(), "fr.inria.openfx.WritePFM")) return failures + 1;
        msgClear(nullptr);
        OfxStatus st = s.regionOfDefinition(scale);
        std::string error = persistentError();
        expect(!ok(st) && error.empty(), std::string("getRegionOfDefinition ") + at + " fails (" + std::to_string(st) + ") without a message: \"" + error + "\"");
        // isIdentity: a writer is never an identity, at any scale (it used to fail without a message, #194)
        msgClear(nullptr);
        st = s.isIdentity(scale);
        error = persistentError();
        expect(st == kOfxStatReplyDefault && error.empty(),
               std::string("isIdentity ") + at + " is not an identity (" + std::to_string(st) + "), without a message: \"" + error + "\"");
        msgClear(nullptr);
        st = s.begin(1, scale);
        error = persistentError();
        expect(!ok(st) && error.find("render scale") != std::string::npos,
              std::string("beginSequenceRender ") + at + " fails (" + std::to_string(st) + ") with a message: \"" + error + "\"");
        msgClear(nullptr);
        st = s.end(1, scale);
        error = persistentError();
        expect(ok(st) && error.empty(),
               std::string("endSequenceRender ") + at + " succeeds (" + std::to_string(st) + "), without a message: \"" + error + "\"");
        msgClear(nullptr);
        st = s.render(1, scale);
        error = persistentError();
        expect(!ok(st) && error.find("render scale") != std::string::npos,
              std::string("render ") + at + " fails (" + std::to_string(st) + ") with a message: \"" + error + "\"");
        expect(!exists(), std::string("no file is written ") + at);
        // (no msgClear: a successful render must clear the error itself, as a host shows it until then)
        expect(s.renderAll(1) == 0 && exists(), std::string("after the failures ") + at + ", at scale 1, the file is written");
        error = persistentError();
        expect(error.empty(), std::string("after the failures ") + at + ", the render at scale 1 leaves no error: \"" + error + "\"");
        std::remove(file.c_str());
    }
    {
        std::printf("==== WriteFFmpeg: an endSequenceRender at scale 0.5 ends the movie ====\n");
        const int N = 2;
        const std::string movie = outFile + ".i438.mov";
        std::remove(movie.c_str());
        WriterSession s;
        if (s.create(movie, 64, 48, N, WriterParams())) return failures + 1;
        msgClear(nullptr);
        int failed = ok(s.begin(N)) ? 0 : 1;
        for (int t = 1; t <= N; ++t) failed += ok(s.render(t)) ? 0 : 1;
        expect(!failed, "beginSequenceRender and the renders at scale 1 succeed (error: \"" + persistentError() + "\")");
        msgClear(nullptr);
        // (#507: no begin was rejected, so an end at another render scale than the active render's is its end)
        const OfxStatus st = s.end(N, 0.5);
        const std::string error = persistentError();
        expect(ok(st) && error.empty(), "endSequenceRender at scale 0.5 succeeds (" + std::to_string(st) + "), without a message: \"" + error + "\"");
        // (before the instance is destroyed, which also closes the movie)
        int nFrames = 0, nIFrames = 0;
        expect(!probeVideoFrames(movie, &nFrames, &nIFrames) && (nFrames == N),
               "the movie is complete: " + std::to_string(nFrames) + " frames");
        std::remove(movie.c_str());
    }
    if (!failures) std::printf("  PASS\n");
    return failures;
}

// #184: values from the host out of the range of int, which GenericWriter and WriteFFmpeg convert to int. Out of that
// range (or NaN), the conversion is undefined behaviour: test-writer-int-ranges runs this in ofx_render_test_ubsan
// (-fsanitize=float-cast-overflow,signed-integer-overflow, stopping at the first error), except with MinGW (no UBSan).
//  - the Project format of a huge project, or of a tiny pixel aspect ratio (GenericWriter::getSelectedOutputFormat()):
//    the RoD is clamped to the range of int
//  - WriteFFmpeg, frames up to INT_MAX (the last frame plus the step overflowed an int, which gave the "failed" value);
//    frames beyond the range of int, and a NaN frame range and step: beginSequenceRender fails with an error; fielded
//    renders (a frame step of 0.5, which was 0: the second frame waited forever), for positive and negative frames: the
//    movie has the images of the whole frames; an fps of 1e12 (from the input clip)
int testWriterIntRanges(const std::string& outFile)
{
    int failures = 0;
    const Expect expect { failures };
    // a frame that never comes to encode() would wait forever (a fielded render did, before #184): fail instead
    std::thread([] {
        std::this_thread::sleep_for(std::chrono::minutes(5));
        std::printf("  FAIL: timeout, a render waits forever\n");
        std::_Exit(1);
    }).detach();

    std::printf("==== GenericWriter (WritePFM), Project format out of the range of int: the RoD is clamped (issue #184) ====\n");
    {
        const std::string file = outFile + ".i184.pfm";
        WriterSession s;
        if (s.create(file, 8, 4, 1, WriterParams(), "fr.inria.openfx.WritePFM")) return 1;
        const struct {
            OfxPointD size;
            OfxPointD offset;
            double par;
            OfxRectD rod; // the expected RoD: the format in pixels, clamped, times the PAR
        } cases[] = {
            { { 8., 4. }, { 0., 0. }, 1., { 0., 0., 8., 4. } }, // unchanged
            { { 1e10, 1e10 }, { 0., 0. }, 1., { 0., 0., (double)INT_MAX, (double)INT_MAX } },
            { { 3e10, 3e10 }, { -2e10, -2e10 }, 1., { (double)INT_MIN, (double)INT_MIN, (double)INT_MAX, (double)INT_MAX } },
            { { 768., 576. }, { 0., 0. }, 1e-300, { 0., 0., INT_MAX * 1e-300, 576. } },
        };
        for (const auto& c : cases) {
            s.setProject(c.size, c.offset, c.par);
            OfxRectD rod;
            const OfxStatus st = s.regionOfDefinition(1., &rod);
            char what[256];
            std::snprintf(what, sizeof(what), "project %gx%g at (%g, %g), PAR %g: RoD (%g, %g)-(%g, %g), status %d (expected (%g, %g)-(%g, %g))",
                          c.size.x, c.size.y, c.offset.x, c.offset.y, c.par, rod.x1, rod.y1, rod.x2, rod.y2, st, c.rod.x1, c.rod.y1, c.rod.x2, c.rod.y2);
            expect(ok(st) && (rod.x1 == c.rod.x1) && (rod.y1 == c.rod.y1) && (rod.x2 == c.rod.x2) && (rod.y2 == c.rod.y2), what);
        }
        std::remove(file.c_str());
    }

    std::printf("==== WriteFFmpeg, frames near and out of the range of int, a frame step of 0.5, a NaN frame range (issue #184) ====\n");
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const char* const kOutOfRange = "is out of the range of frame numbers";
    // fielded renders: the images rendered at the whole frames are grey levels 0.2, 0.5 and 0.8, at the half frames white
    const std::vector<float> fieldGreys = { 0.2f, 1.f, 0.5f, 1.f, 0.8f };
    const struct {
        const char* what;
        double first, last, step;
        std::vector<double> times; // the render times, in order
        int frames; // the frames written; 0: not checked
        const char* error; // if not null: beginSequenceRender fails with this error
        std::vector<float> greys; // if not empty: the grey level of the image of each render (else 0.5)
        double fps; // if not 0: the fps param
    } cases[] = {
        { "frames INT_MAX - 2 to INT_MAX", INT_MAX - 2., (double)INT_MAX, 1., { INT_MAX - 2., INT_MAX - 1., (double)INT_MAX }, 3, nullptr, {}, 0. },
        { "frames INT_MIN + 1 to INT_MIN + 3", INT_MIN + 1., INT_MIN + 3., 1., { INT_MIN + 1., INT_MIN + 2., INT_MIN + 3. }, 3, nullptr, {}, 0. },
        { "frames 3e9 to 3e9 + 2 (above INT_MAX)", 3e9, 3e9 + 2., 1., {}, 0, kOutOfRange, {}, 0. },
        { "frames INT_MIN to INT_MIN + 2 (INT_MIN is not a frame)", (double)INT_MIN, INT_MIN + 2., 1., {}, 0, kOutOfRange, {}, 0. },
#if defined(__FINITE_MATH_ONLY__) && __FINITE_MATH_ONLY__
        // with -ffinite-math-only, the comparisons that reject a NaN may be folded (no NaN test, by rule): only no
        // undefined behaviour
        { "a NaN frame range and step (-ffinite-math-only)", nan, nan, nan, {}, 0, nullptr, {}, 0. },
#else
        { "a NaN frame range and step", nan, nan, nan, {}, 0, kOutOfRange, {}, 0. },
#endif
        { "a fielded render, frames 1 to 3 at a step of 0.5", 1., 3., 0.5, { 1., 1.5, 2., 2.5, 3. }, 3, nullptr, fieldGreys, 0. },
        { "a fielded render, frames -3 to -1 at a step of 0.5", -3., -1., 0.5, { -3., -2.5, -2., -1.5, -1. }, 3, nullptr, fieldGreys, 0. },
        { "an fps of 1e12", 1., 2., 1., { 1., 2. }, 0, nullptr, {}, 1e12 },
    };
    for (const auto& c : cases) {
        const std::string file = outFile + ".i184.mov";
        std::remove(file.c_str());
        WriterSession s;
        if (s.create(file, 16, 16, 3, WriterParams())) return failures + 1;
        if (c.fps != 0.) {
            s.setFps(c.fps);
        }
        msgClear(nullptr);
        const OfxStatus beginStatus = s.begin(c.first, c.last, c.step);
        if (c.error) {
            const std::string error = persistentError();
            expect(!ok(beginStatus) && (error.find(c.error) != std::string::npos),
                  std::string(c.what) + ": beginSequenceRender = " + std::to_string(beginStatus) + ", error: \"" + error + "\"");
            s.end(c.first, c.last, c.step);
            std::remove(file.c_str());
            continue;
        }
        bool rendered = ok(beginStatus);
        for (size_t k = 0; k < c.times.size(); ++k) {
            const float grey = c.greys.empty() ? 0.5f : c.greys[k];
            float* pix = s.sourcePixels();
            for (int i = 0; i < 16 * 16; ++i) {
                pix[4 * i] = pix[4 * i + 1] = pix[4 * i + 2] = grey;
                pix[4 * i + 3] = 1.f;
            }
            rendered = rendered && ok(s.render(c.times[k]));
        }
        rendered = ok(s.end(c.first, c.last, c.step)) && rendered;
        if (c.frames == 0) {
            expect(true, std::string(c.what) + ": no undefined behaviour (render " + (rendered ? "succeeded" : "failed") + ")");
            std::remove(file.c_str());
            continue;
        }
        int nFrames = 0, nIFrames = 0;
        const bool probed = rendered && !probeVideoFrames(file, &nFrames, &nIFrames);
        expect(probed && (nFrames == c.frames), std::string(c.what) + ": " + std::to_string(nFrames) + " frames written, expected " +
              std::to_string(c.frames) + (rendered ? "" : " (error: \"" + persistentError() + "\")"));
        if (probed && !c.greys.empty()) {
            // the images of the whole frames (increasing grey levels), not the white images of the half frames
            int w = 0, h = 0, depth = 0;
            std::vector<std::vector<int>> values;
            // (a white image, which would be the brightest, can't be followed by a brighter one)
            const bool read = !probePixels(file, { { 8, 8 } }, &w, &h, &depth, &values) && (values.size() == 3);
            const bool order = read && (values[0][0] < values[1][0]) && (values[1][0] < values[2][0]);
            std::string got;
            for (const auto& v : values) got += " " + std::to_string(v.empty() ? -1 : v[0]);
            expect(order, std::string(c.what) + ": the luma of the frames is" + got + " (expected increasing: the images of the whole frames)");
        }
        std::remove(file.c_str());
    }
    if (!failures) std::printf("  PASS\n");
    return failures;
}

// #296: ReadPFM, a header with an empty, negative or huge size: getRegionOfDefinition must fail (as decode() does),
// instead of giving the host that RoD. A valid header gives the RoD of the image.
int testReadPFMHeaderSize(const std::string& outFile)
{
    std::printf("==== ReadPFM, a header with an empty, negative or huge size: the RoD fails (issue #296) ====\n");
    OfxPlugin* p = findPlugin("fr.inria.openfx.ReadPFM");
    if (!p) { std::printf("  FAIL: ReadPFM not found\n"); return 1; }
    Effect ctx;
    if (loadAndDescribe(p, ctx, ctx, kOfxImageEffectContextReader) != 0) { std::printf("  FAIL: load/describe\n"); return 1; }
    struct Header {
        const char* size; // "W H" in the header
        bool valid;
    };
    const Header headers[] = { { "3 2", true }, { "-5 3", false }, { "3 -5", false }, { "0 2", false }, { "3 0", false },
                               { "65536 2", false }, { "3 65536", false }, { "2000000000 2000000000", false } };
    const std::string file = outFile + ".i296.pfm";
    int failures = 0;
    for (const Header& h : headers) {
        {
            // a little-endian RGB file, with the pixels of a 3x2 image (the invalid sizes fail before the pixels)
            std::FILE* f = std::fopen(file.c_str(), "wb");
            const float pixels[3 * 2 * 3] = {};
            const bool written = f && (std::fprintf(f, "PF\n%s\n-1.0\n", h.size) > 0) && (std::fwrite(pixels, sizeof(pixels), 1, f) == 1);
            if (!f || (std::fclose(f) != 0) || !written) { std::printf("  FAIL: cannot write %s\n", file.c_str()); ++failures; continue; }
        }
        // (cleared, so that an error can only come from this header)
        msgClear(nullptr);
        setOverrideString(&ctx, kOfxImageEffectFileParamName, file);
        Effect inst;
        inst.delegate = &ctx;
        setInstanceProps(inst, 3, 2, 1, kOfxImageEffectContextReader);
        const OfxImageEffectHandle handle = EH(inst);
        if (!ok(p->mainEntry(kOfxActionCreateInstance, handle, nullptr, nullptr))) { std::printf("  FAIL: CreateInstance\n"); ++failures; continue; }
        instanceChanged(p, inst, kOfxImageEffectFileParamName);
        PropSet a; pSetDouble(PH(&a), kOfxPropTime, 0, 1.);
        double rs[2] = { 1., 1. }; pSetDoubleN(PH(&a), kOfxImageEffectPropRenderScale, 2, rs);
        pSetInt(PH(&a), kFnOfxImageEffectPropView, 0, 0);
        PropSet o;
        const OfxStatus st = p->mainEntry(kOfxImageEffectActionGetRegionOfDefinition, handle, PH(&a), PH(&o));
        double rod[4] = { -1, -1, -1, -1 }; pGetDoubleN(PH(&o), kOfxImageEffectPropRegionOfDefinition, 4, rod);
        const std::string error = persistentError();
        std::printf("  \"%s\": getRegionOfDefinition = %d, [%.0f %.0f %.0f %.0f] (error: \"%s\")\n", h.size, st, rod[0], rod[1], rod[2], rod[3], error.c_str());
        if (h.valid && (!ok(st) || (rod[0] != 0) || (rod[1] != 0) || (rod[2] != 3) || (rod[3] != 2))) {
            std::printf("  FAIL: the RoD must be [0 0 3 2]\n");
            ++failures;
        } else if (!h.valid && (st != kOfxStatFailed)) {
            std::printf("  FAIL: getRegionOfDefinition must fail\n");
            ++failures;
        } else if (!h.valid && (error.find(file) == std::string::npos)) {
            std::printf("  FAIL: the error does not name the file\n");
            ++failures;
        }
        p->mainEntry(kOfxActionDestroyInstance, handle, nullptr, nullptr);
    }
    p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
    std::remove(file.c_str());
    if (!failures) std::printf("  PASS\n");
    return failures;
}

// #251: a test writer of image files (".partial"), whose encode() writes kTestWriterFileSize bytes, or writes part of
// the file and then fails or sets the host's abort flag (as a writer that stops when the render is aborted), as
// gTestWriterMode says.
} // namespace

namespace TestWriter251 {
using namespace OFX;
enum class Mode { eWrite, eFail, eAbort };
std::atomic<Mode> gTestWriterMode { Mode::eWrite };
constexpr long kTestWriterFileSize = 1000;

class TestWriterPlugin : public IO::GenericWriterPlugin {
public:
    TestWriterPlugin(OfxImageEffectHandle handle, const std::vector<std::string>& extensions)
        : IO::GenericWriterPlugin(handle, extensions, true, true, false, true) {}

private:
    void encode(const std::string& filename, OfxTime, const std::string&, const float*, const OfxRectI&, float, int, int, int, int) override
    {
        const Mode mode = gTestWriterMode;
        const std::vector<char> data((mode == Mode::eWrite) ? kTestWriterFileSize : 10, 'x');
        std::FILE* f = fopen_utf8(filename.c_str(), "wb");
        const bool written = f && (std::fwrite(data.data(), 1, data.size(), f) == data.size());
        if (!f || (std::fclose(f) != 0) || !written) { setPersistentMessage(Message::eMessageError, "", "cannot write " + filename); throwSuiteStatusException(kOfxStatFailed); }
        if (mode == Mode::eFail) { setPersistentMessage(Message::eMessageError, "", "test failure"); throwSuiteStatusException(kOfxStatFailed); }
        if (mode == Mode::eAbort) gAbort = 1; // the host aborts the render: encode() returns without an error
    }
    bool isImageFile(const std::string&) const override { return true; }
    PreMultiplicationEnum getExpectedInputPremultiplication() const override { return eImageUnPreMultiplied; }
    void onOutputFileChanged(const std::string&, bool) override {}
    bool supportsAlpha(const std::string&) const override { return true; }
};

mDeclareWriterPluginFactory(TestWriterPluginFactory, {}, false);
void TestWriterPluginFactory::load() { _extensions = { "partial" }; }
void TestWriterPluginFactory::describe(ImageEffectDescriptor& desc)
{
    IO::GenericWriterDescribe(desc, eRenderFullySafe, _extensions, -1, false, false);
    desc.setLabel("TestWriter251");
}
void TestWriterPluginFactory::describeInContext(ImageEffectDescriptor& desc, ContextEnum context)
{
    PageParamDescriptor* page = IO::GenericWriterDescribeInContextBegin(desc, context, true, true, false, true, "scene_linear", "scene_linear", false);
    IO::GenericWriterDescribeInContextEnd(desc, context, page);
}
ImageEffect* TestWriterPluginFactory::createInstance(OfxImageEffectHandle handle, ContextEnum)
{
    TestWriterPlugin* ret = new TestWriterPlugin(handle, _extensions);
    ret->restoreStateFromParams();
    return ret;
}
TestWriterPluginFactory gTestWriterFactory("fr.inria.openfx.tests.TestWriter251", 1, 0);
mRegisterPluginFactoryInstance(gTestWriterFactory)
} // namespace TestWriter251

namespace {

// #251: a failed or aborted render of an image file must not leave a partial file, which a render with "Overwrite"
// unchecked would take for a written frame (the test then does that render, which must write the whole file):
// - the test writer (on every system, with a non-ASCII file name) writes part of the file, then fails or the render is
//   aborted, with no previous file and over a previous file: no file must be left;
// - POSIX only, with WritePNG (built with libpng): the file can not grow beyond 16 KB (RLIMIT_FSIZE, as on a full
//   disk), with no previous file and over a previous file: the render must fail and leave no file. A render that fails
//   before the file is written (no R/G/B/A checkbox checked) must leave the previous file as it is.
int testWriterRemovePartialFile(const std::string& outFile)
{
    using TestWriter251::Mode;
    int failures = 0;
    // the contents of a file, or nothing if there is none
    auto contents = [](const std::string& file) -> std::optional<std::vector<char>> {
        std::FILE* f = OFX::fopen_utf8(file.c_str(), "rb");
        if (!f) return std::nullopt;
        std::vector<char> data;
        char buf[65536];
        for (size_t n; (n = std::fread(buf, 1, sizeof(buf), f)) > 0;) data.insert(data.end(), buf, buf + n);
        std::fclose(f);
        return data;
    };
    // a render of frame 1 that must fail (or be aborted) and leave no file
    auto expectNoFile = [&](WriterSession& s, const std::string& file, const std::function<OfxStatus()>& render, bool aborted) {
        OfxStatus st = s.begin(1);
        if (!ok(st)) { std::printf("  FAIL: beginSequenceRender = %d\n", st); ++failures; return; }
        st = render();
        s.end(1);
        const auto data = contents(file);
        std::printf("  render = %d (error: \"%s\"), file size %ld\n", st, persistentError().c_str(), data ? (long)data->size() : -1L);
        if (!aborted && ok(st)) { std::printf("  FAIL: the render succeeded\n"); ++failures; }
        else if (data) { std::printf("  FAIL: the render left a partial file\n"); ++failures; }
    };
    // with "Overwrite" unchecked, a render must write the whole file (minSize bytes or more), as after a failure
    auto expectWholeFile = [&](WriterSession& s, const std::string& file, size_t minSize) -> std::optional<std::vector<char>> {
        s.setInt("overwrite", 0);
        const int renderFailed = s.renderAll(1);
        s.setInt("overwrite", 1);
        const auto data = contents(file);
        if (renderFailed || !data || (data->size() < minSize)) {
            std::printf("  FAIL: with \"Overwrite\" unchecked, the file is not written (size %ld)\n", data ? (long)data->size() : -1L);
            ++failures;
            return std::nullopt;
        }
        return data;
    };

    {
        const std::string file = outFile + ".i251-\xc3\xa9t\xc3\xa9.partial"; // "-été": UTF-8 (MS Windows: _wstat64())
        OFX::remove_utf8(file.c_str());
        WriterSession s;
        if (s.create(file, 16, 16, 1, WriterParams(), "fr.inria.openfx.tests.TestWriter251")) return failures + 1;
        for (const Mode mode : { Mode::eFail, Mode::eAbort }) {
            const char* what = (mode == Mode::eFail) ? "fails" : "is aborted";
            for (const bool previous : { false, true }) {
                std::printf("==== test writer, the render %s after writing part of the file, %s (issue #251) ====\n", what, previous ? "over a previous file" : "no previous file");
                TestWriter251::gTestWriterMode = Mode::eWrite;
                OFX::remove_utf8(file.c_str());
                if (previous && s.renderAll(1)) ++failures;
                TestWriter251::gTestWriterMode = mode;
                expectNoFile(s, file, [&s]() { return s.render(1); }, mode == Mode::eAbort);
                gAbort = 0;
                TestWriter251::gTestWriterMode = Mode::eWrite;
                (void)expectWholeFile(s, file, TestWriter251::kTestWriterFileSize);
            }
        }
        OFX::remove_utf8(file.c_str());
    }

#ifdef _WIN32
    std::printf("SKIP: WritePNG on a full disk: no RLIMIT_FSIZE on MS Windows\n");
#else
    if (!findPlugin("fr.inria.openfx.WritePNG")) {
        std::printf("SKIP: WritePNG on a full disk: no WritePNG (libpng)\n");
    } else {
        const int W = 512, H = 512;
        const rlim_t kMaxFileSize = 16384; // more than the header, much less than the file (about 1 MB)
        const std::string file = outFile + ".i251.png";
        std::remove(file.c_str());
        FileSizeLimit fileSizeLimit(file);
        WriterSession s;
        if (s.create(file, W, H, 1, WriterParams(), "fr.inria.openfx.WritePNG")) return failures + 1;
        fillNoise(s, W, H, 251);
        // frame 1 can not be written
        auto renderDiskFull = [&]() { return renderWithFileSizeLimit(s, fileSizeLimit, kMaxFileSize).value_or(kOfxStatErrFatal); };

        std::printf("==== WritePNG, the disk is full after %d bytes, no previous file (issue #251) ====\n", (int)kMaxFileSize);
        expectNoFile(s, file, renderDiskFull, false);
        const auto written = expectWholeFile(s, file, (size_t)kMaxFileSize + 1);
        if (!written) return failures;
        std::printf("  then with \"Overwrite\" unchecked: file size %ld\n", (long)written->size());

        std::printf("==== WritePNG, a render that fails before the file is written keeps the previous file (issue #251) ====\n");
        const char* const checkboxes[] = { kNatronOfxParamProcessR, kNatronOfxParamProcessG, kNatronOfxParamProcessB, kNatronOfxParamProcessA };
        for (const char* name : checkboxes) s.setInt(name, 0);
        {
            const OfxStatus st = s.begin(1);
            const OfxStatus rst = s.render(1);
            if (ok(st)) s.end(1);
            const auto data = contents(file);
            std::printf("  render = %d (error: \"%s\"), file size %ld\n", rst, persistentError().c_str(), data ? (long)data->size() : -1L);
            if (ok(rst)) { std::printf("  FAIL: the render succeeded\n"); ++failures; }
            else if (data != written) { std::printf("  FAIL: the previous file was changed\n"); ++failures; }
        }
        for (const char* name : checkboxes) s.setInt(name, 1);

        std::printf("==== WritePNG, the disk is full after %d bytes, over a previous file (issue #251) ====\n", (int)kMaxFileSize);
        expectNoFile(s, file, renderDiskFull, false);
        if (const auto again = expectWholeFile(s, file, (size_t)kMaxFileSize + 1)) {
            std::printf("  then with \"Overwrite\" unchecked: file size %ld\n", (long)again->size());
        }
    }
#endif
    if (!failures) std::printf("  PASS\n");
    return failures;
}

// ---- SupportExt#414: GenericReader and GenericWriter (un)premultiply by the Reference rule (option --premult-rule) ----

// A test writer of image files (".premult") that keeps the pixels that GenericWriter gives encode(), and expects
// premultiplied or unpremultiplied input as gPremultExpectsPremultiplied says, for a format with or without alpha as
// gPremultSupportsAlpha says.
} // namespace

namespace TestWriterPremult {
using namespace OFX;
std::atomic<bool> gPremultExpectsPremultiplied { false };
std::atomic<bool> gPremultSupportsAlpha { true }; // the file format has alpha (supportsAlpha())
std::vector<float> gPremultEncoded; // the RGBA pixels of the last encode(), bottom-up rows, from the bounds' origin
int gPremultEncodedComps = 0;       // their number of components

class TestWriterPlugin : public IO::GenericWriterPlugin {
public:
    TestWriterPlugin(OfxImageEffectHandle handle, const std::vector<std::string>& extensions)
        : IO::GenericWriterPlugin(handle, extensions, true, true, false, true) {}

private:
    void encode(const std::string& filename, OfxTime, const std::string&, const float* pixelData, const OfxRectI& bounds, float, int pixelDataNComps, int, int, int rowBytes) override
    {
        const int w = bounds.x2 - bounds.x1, h = bounds.y2 - bounds.y1;
        gPremultEncodedComps = pixelDataNComps;
        gPremultEncoded.assign((size_t)w * h * pixelDataNComps, 0.f);
        for (int y = 0; y < h; ++y) {
            const float* row = reinterpret_cast<const float*>(reinterpret_cast<const char*>(pixelData) + (ptrdiff_t)y * rowBytes);
            std::memcpy(&gPremultEncoded[(size_t)y * w * pixelDataNComps], row, (size_t)w * pixelDataNComps * sizeof(float));
        }
        std::FILE* f = fopen_utf8(filename.c_str(), "wb");
        if (!f || (std::fclose(f) != 0)) { setPersistentMessage(Message::eMessageError, "", "cannot write " + filename); throwSuiteStatusException(kOfxStatFailed); }
    }
    bool isImageFile(const std::string&) const override { return true; }
    PreMultiplicationEnum getExpectedInputPremultiplication() const override { return gPremultExpectsPremultiplied ? eImagePreMultiplied : eImageUnPreMultiplied; }
    void onOutputFileChanged(const std::string&, bool) override {}
    bool supportsAlpha(const std::string&) const override { return gPremultSupportsAlpha; }
};

mDeclareWriterPluginFactory(TestWriterPluginFactory, {}, false);
void TestWriterPluginFactory::load() { _extensions = { "premult" }; }
void TestWriterPluginFactory::describe(ImageEffectDescriptor& desc)
{
    IO::GenericWriterDescribe(desc, eRenderFullySafe, _extensions, -1, false, false);
    desc.setLabel("TestWriterPremult");
}
void TestWriterPluginFactory::describeInContext(ImageEffectDescriptor& desc, ContextEnum context)
{
    PageParamDescriptor* page = IO::GenericWriterDescribeInContextBegin(desc, context, true, true, false, true, "scene_linear", "scene_linear", false);
    IO::GenericWriterDescribeInContextEnd(desc, context, page);
}
ImageEffect* TestWriterPluginFactory::createInstance(OfxImageEffectHandle handle, ContextEnum)
{
    TestWriterPlugin* ret = new TestWriterPlugin(handle, _extensions);
    ret->restoreStateFromParams();
    return ret;
}
TestWriterPluginFactory gTestWriterFactory("fr.inria.openfx.tests.TestWriterPremult", 1, 0);
mRegisterPluginFactoryInstance(gTestWriterFactory)
} // namespace TestWriterPremult

namespace {

// The edge alphas of SupportExt#414 (one column each) and the colours (one row each) of the --premult-rule images
const float kPremultAlphas[] = { -0.5f, -0.f, 0.f, 1e-40f, 1e-9f, FLT_EPSILON, 1e-6f, 0.5f, 1.f, 1.5f,
                                 std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity(),
                                 std::numeric_limits<float>::quiet_NaN() };
const float kPremultColours[][3] = { { 0.25f, 1.f, 0.f }, { 0.6f, -0.25f, 3.f },
                                     { std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN(), -std::numeric_limits<float>::infinity() } };
constexpr int kPremultW = (int)std::size(kPremultAlphas);
constexpr int kPremultH = (int)std::size(kPremultColours);

// The test image, RGBA, bottom-up rows: row y has colour y, column x alpha x
std::vector<float> premultTestImage()
{
    std::vector<float> img((size_t)kPremultW * kPremultH * 4);
    for (int y = 0; y < kPremultH; ++y) {
        for (int x = 0; x < kPremultW; ++x) {
            float* p = &img[((size_t)y * kPremultW + x) * 4];
            p[0] = kPremultColours[y][0];
            p[1] = kPremultColours[y][1];
            p[2] = kPremultColours[y][2];
            p[3] = kPremultAlphas[x];
        }
    }
    return img;
}

// The Reference rule (SupportExt#414, from its statement, not from SupportExt's code): the factor b is 0 for an alpha
// a <= 0 (-inf included), a for 0 < a < 1, and 1 otherwise (a >= 1, +inf, NaN). Unpremult: the colour divided by b
// where 0 < b < 1, else as it is. Premult: black (+0) where b is 0, the colour times b where b < 1, else as it is. The
// alpha is kept bit for bit. op: the colour transform between the two (the identity if null).
float premultRefFactor(float a) { return (a <= 0.f) ? 0.f : ((a < 1.f) ? a : 1.f); }
float premultRefUnpremult(float c, float a)
{
    const float b = premultRefFactor(a);
    return ((b > 0.f) && (b < 1.f)) ? c / b : c;
}
float premultRefPremult(float c, float a)
{
    const float b = premultRefFactor(a);
    return (b > 0.f) ? ((b < 1.f) ? c * b : c) : 0.f;
}

// x and y are the same float, bit for bit, or both NaN
bool premultSameFloat(float x, float y) { return (std::isnan(x) && std::isnan(y)) || (std::memcmp(&x, &y, sizeof(float)) == 0); }

// Compares got with expected (RGBA, kPremultW x kPremultH, bottom-up): exactly, or, where tolerance(c, a, x, y) gives
// a bound (not NaN), within it. Prints the differences; returns the number of failing samples.
int premultCompare(const char* what, const std::vector<float>& got, const std::vector<float>& expected,
                   const std::function<float(int c, int x, int y)>& tolerance = nullptr)
{
    if (got.size() != expected.size()) { std::printf("  FAIL: %s: %d samples, expected %d\n", what, (int)got.size(), (int)expected.size()); return 1; }
    int failures = 0;
    for (int y = 0; y < kPremultH; ++y) {
        for (int x = 0; x < kPremultW; ++x) {
            for (int c = 0; c < 4; ++c) {
                const size_t i = ((size_t)y * kPremultW + x) * 4 + c;
                const float tol = tolerance ? tolerance(c, x, y) : std::numeric_limits<float>::quiet_NaN();
                const bool same = std::isnan(tol) ? premultSameFloat(got[i], expected[i])
                                                  : (premultSameFloat(got[i], expected[i]) || (std::fabs(got[i] - expected[i]) <= tol));
                if (!same) {
                    if (failures < 20) {
                        std::printf("  FAIL: %s: alpha %g, colour row %d, channel %d: %.9g, expected %.9g\n", what, (double)kPremultAlphas[x], y, c,
                                    (double)got[i], (double)expected[i]);
                    }
                    ++failures;
                }
            }
        }
    }
    std::printf("  %s: %s (%d samples)\n", what, failures ? "FAIL" : "PASS", (int)expected.size());
    return failures;
}

// Writes a float RGBA TIFF of the --premult-rule size from img (bottom-up rows), tagged unassociated (straight) or
// associated (premultiplied) alpha.
bool premultWriteTIFF(const std::string& file, const std::vector<float>& img, bool straight)
{
    auto out = OIIO::ImageOutput::create(file);
    if (!out) { std::printf("  FAIL: no TIFF writer: %s\n", OIIO::geterror().c_str()); return false; }
    OIIO::ImageSpec spec(kPremultW, kPremultH, 4, OIIO::TypeDesc::FLOAT);
    spec.attribute("oiio:UnassociatedAlpha", straight ? 1 : 0);
    if (!out->open(file, spec)) { std::printf("  FAIL: cannot write %s: %s\n", file.c_str(), out->geterror().c_str()); return false; }
    for (int r = 0; r < kPremultH; ++r) {
        if (!out->write_scanline(r, 0, OIIO::TypeDesc::FLOAT, &img[(size_t)(kPremultH - 1 - r) * kPremultW * 4])) {
            std::printf("  FAIL: cannot write %s: %s\n", file.c_str(), out->geterror().c_str());
            return false;
        }
    }
    return out->close();
}

// Renders the file with ReadOIIO (RGBA, File Premult filePremult, Output Premult PreMultiplied, the File Colorspace
// fileSpace of swap.ocio, Output Colorspace x1) into *pixels; 0 on success.
int premultReadOIIO(const std::string& file, const std::string& swapOCIO, int filePremult, const char* fileSpace, std::vector<float>* pixels)
{
    OfxPlugin* p = findPlugin("fr.inria.openfx.ReadOIIO");
    if (!p) { std::printf("  FAIL: ReadOIIO not found\n"); return 1; }
    Effect ctx;
    if (loadAndDescribe(p, ctx, ctx, kOfxImageEffectContextReader) != 0) { std::printf("  FAIL: load/describe\n"); return 1; }
    Effect inst;
    LoadedPlugin loaded(p); // (destroyed before inst)
    setOverrideString(&ctx, kOfxImageEffectFileParamName, file);
    setOverrideString(&ctx, "ocioConfigFile", swapOCIO); // (loaded when the instance is created)
    inst.delegate = &ctx;
    setInstanceProps(inst, kPremultW, kPremultH, 1, kOfxImageEffectContextReader);
    if (!ok(p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr))) { std::printf("  FAIL: CreateInstance\n"); return 1; }
    loaded.created(&inst);
    instanceChanged(p, inst, kOfxImageEffectFileParamName);
    // (after the instance guessed them from the file)
    const int optRGBA = choiceIndex(ctx, "outputComponents", "RGBA");
    if (optRGBA < 0) { std::printf("  FAIL: no RGBA option in outputComponents\n"); return 1; }
    setOverrideInt(&ctx, "outputComponents", optRGBA);
    setOverrideInt(&ctx, "filePremult", filePremult);
    setOverrideInt(&ctx, "outputPremult", 1); // premultiplied
    setOverrideString(&ctx, "ocioInputSpace", fileSpace);
    setOverrideString(&ctx, "ocioOutputSpace", "x1");
    Clip* out = ctx.clips.count(kOfxImageEffectOutputClipName) ? ctx.clips[kOfxImageEffectOutputClipName] : nullptr;
    if (!out) { std::printf("  FAIL: no Output clip\n"); return 1; }
    out->connected = true;
    setupClipImage(out, kPremultW, kPremultH, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
    { PropSet o; const OfxStatus st = p->mainEntry(kOfxImageEffectActionGetClipPreferences, EH(inst), nullptr, PH(&o)); if (!ok(st)) { std::printf("  FAIL: getClipPreferences = %d\n", st); return 1; } }
    PropSet a = makeRenderInArgs(1., kPremultW, kPremultH);
    const OfxStatus st = p->mainEntry(kOfxImageEffectActionRender, EH(inst), PH(&a), nullptr);
    if (!ok(st)) { std::printf("  FAIL: render = %d (error: \"%s\")\n", st, persistentError().c_str()); return 1; }
    const float* fp = reinterpret_cast<const float*>(out->buffer.data());
    pixels->assign(fp, fp + (size_t)kPremultW * kPremultH * 4);
    return 0;
}

// Renders the image in (RGBA, bottom-up rows) with the test writer (Input Premult inputPremult, the input colorspace x1
// of swap.ocio and the output colorspace outSpace), which expects premultiplied input if expectsPremultiplied, and
// sets *encoded to the pixels that encode() got (*comps: their number of components, if not null; else they must be
// RGBA); supportsAlpha: the format has alpha. 0 on success.
int premultTestWrite(const std::string& outFile, const std::string& swapOCIO, const std::vector<float>& in, int inputPremult, const char* outSpace,
                     bool expectsPremultiplied, std::vector<float>* encoded, bool supportsAlpha = true, int* comps = nullptr)
{
    TestWriterPremult::gPremultExpectsPremultiplied = expectsPremultiplied;
    TestWriterPremult::gPremultSupportsAlpha = supportsAlpha;
    TestWriterPremult::gPremultEncoded.clear();
    WriterParams wp;
    wp.strings = { { "ocioConfigFile", swapOCIO } };
    wp.ints = { { "inputPremult", inputPremult } };
    WriterSession s;
    if (s.create(outFile, kPremultW, kPremultH, 1, wp, "fr.inria.openfx.tests.TestWriterPremult")) return 1;
    s.setString("ocioInputSpace", "x1");
    s.setString("ocioOutputSpace", outSpace);
    std::copy(in.begin(), in.end(), s.sourcePixels());
    if (s.renderAll(1)) return 1;
    std::remove(outFile.c_str());
    if (comps) {
        *comps = TestWriterPremult::gPremultEncodedComps;
        *encoded = TestWriterPremult::gPremultEncoded;
        return 0;
    }
    if (TestWriterPremult::gPremultEncodedComps != 4) { std::printf("  FAIL: encode() got %d components, expected 4\n", TestWriterPremult::gPremultEncodedComps); return 1; }
    *encoded = TestWriterPremult::gPremultEncoded;
    return 0;
}

// SupportExt#414: GenericReader and GenericWriter (un)premultiply by the Reference rule, the reference host's: every
// alpha 0 < a < 1 divides (subnormals included), a >= 1, +inf and NaN leave the colour as it is, a <= 0 gives black
// after the premult, and the alpha is kept bit for bit. The images have the edge alphas of the issue, and finite,
// infinite and NaN colours; the conversions are those of swap.ocio (next to $OCIO), xN being N times x1:
// - ReadOIIO, a straight float TIFF read premultiplied (premult only), and the same premultiplied file read with
//   File Premult PreMultiplied from x2 to x1 (unpremult, colours times 2, premult);
// - the test writer: unpremult only (a premultiplied input to a straight format), premult only (a straight input to a
//   premultiplied format), and unpremult, x1 to x2 (colours halved), premult;
// - the round trips: straight file -> read premultiplied -> written straight gives back the file, and a premultiplied
//   image -> unpremult, x1 to x2, premult gives back half of it, at every alpha a > 0, within the rounding of the
//   products (exact where the colour is not divided);
// - WritePNG, 16 bits (with libpng), the premultiplied image of the straight file: the file holds the straight
//   colours, clamped and quantized, at every alpha a > 0 (a NaN sample is written as 0: floatToInt(), ofxsLut.h).
int testPremultRule(const std::string& outFile)
{
    std::printf("==== GenericReader and GenericWriter: (un)premult by the Reference rule (SupportExt#414) ====\n");
    const std::string ocio = std::getenv("OCIO") ? std::getenv("OCIO") : "";
    const size_t slash = ocio.find_last_of("/\\");
    const std::string swapOCIO = ((slash == std::string::npos) ? std::string() : ocio.substr(0, slash + 1)) + "swap.ocio";
    int failures = 0;
    const std::vector<float> straight = premultTestImage();
    // the image with each sample transformed by f(channel, value, alpha), the alpha kept
    auto map = [](const std::vector<float>& img, const std::function<float(float c, float a)>& f) {
        std::vector<float> r = img;
        for (size_t i = 0; i < r.size(); i += 4) {
            for (int c = 0; c < 3; ++c) r[i + c] = f(img[i + c], img[i + 3]);
        }
        return r;
    };
    const std::vector<float> premultiplied = map(straight, premultRefPremult);
    // the bound of a round trip c -> c * b -> (c * b) / b, or of c -> c / b -> (c / b) * b: 2 FLT_EPSILON |v| (2 to 4
    // ulp of the colour, the rounding of both operations) plus denorm_min / b (twice the error of a subnormal product,
    // divided by b); NaN (exact) where the colour is not divided or multiplied (b = 0 or 1, the alpha)
    auto roundTripTolerance = [](const std::vector<float>& ref) {
        return [ref](int c, int x, int y) -> float {
            const float b = premultRefFactor(kPremultAlphas[x]);
            const float v = ref[((size_t)y * kPremultW + x) * 4 + c];
            if ((c == 3) || !(b > 0.f) || !(b < 1.f) || !std::isfinite(v)) return std::numeric_limits<float>::quiet_NaN();
            return 2.f * std::fabs(v) * FLT_EPSILON + std::numeric_limits<float>::denorm_min() / b;
        };
    };

    // ReadOIIO
    std::vector<float> readStraight;
    {
        const std::string file = outFile + ".premult-straight.tif";
        if (!premultWriteTIFF(file, straight, true)) return failures + 1;
        std::printf("  ReadOIIO, a straight float TIFF, File Premult UnPreMultiplied, Output Premult PreMultiplied (premult):\n");
        if (premultReadOIIO(file, swapOCIO, 2, "x1", &readStraight)) ++failures;
        else failures += premultCompare("ReadOIIO, premult of a straight file", readStraight, premultiplied);
        std::remove(file.c_str());
    }
    {
        const std::string file = outFile + ".premult-premultiplied.tif";
        if (!premultWriteTIFF(file, premultiplied, false)) return failures + 1;
        std::printf("  ReadOIIO, a premultiplied float TIFF, File Premult PreMultiplied, x2 to x1 (unpremult, times 2, premult):\n");
        std::vector<float> got;
        if (premultReadOIIO(file, swapOCIO, 1, "x2", &got)) ++failures;
        else {
            failures += premultCompare("ReadOIIO, unpremult, x2 to x1, premult", got,
                                       map(premultiplied, [](float c, float a) { return premultRefPremult(premultRefUnpremult(c, a) * 2.f, a); }));
            failures += premultCompare("ReadOIIO round trip, premultiplied file, x2 to x1", got, map(premultiplied, [](float c, float a) { return (a <= 0.f) ? 0.f : 2.f * c; }),
                                       roundTripTolerance(map(premultiplied, [](float c, float) { return 2.f * c; })));
        }
        std::remove(file.c_str());
    }

    // the test writer
    const std::string file = outFile + ".premult";
    std::vector<float> got;
    std::printf("  test writer, Input Premult PreMultiplied, a straight format, no conversion (unpremult):\n");
    if (premultTestWrite(file, swapOCIO, straight, 1, "x1", false, &got)) ++failures;
    else failures += premultCompare("writer, unpremult", got, map(straight, premultRefUnpremult));
    std::printf("  test writer, Input Premult UnPreMultiplied, a premultiplied format, no conversion (premult):\n");
    if (premultTestWrite(file, swapOCIO, straight, 2, "x1", true, &got)) ++failures;
    else failures += premultCompare("writer, premult", got, premultiplied);
    std::printf("  test writer, Input Premult PreMultiplied, a premultiplied format, x1 to x2 (unpremult, halved, premult):\n");
    if (premultTestWrite(file, swapOCIO, straight, 1, "x2", true, &got)) ++failures;
    else failures += premultCompare("writer, unpremult, x1 to x2, premult", got,
                                    map(straight, [](float c, float a) { return premultRefPremult(premultRefUnpremult(c, a) * 0.5f, a); }));
    std::printf("  round trip: the premultiplied straight file, written to a straight format, gives back the file at every alpha > 0:\n");
    if (readStraight.empty() || premultTestWrite(file, swapOCIO, readStraight, 1, "x1", false, &got)) ++failures;
    else failures += premultCompare("round trip, straight file -> premult -> unpremult", got, map(straight, [](float c, float a) { return (a <= 0.f) ? 0.f : c; }),
                                    roundTripTolerance(straight));
    std::printf("  round trip: a premultiplied image, unpremult, x1 to x2, premult, is half the image at every alpha > 0:\n");
    if (premultTestWrite(file, swapOCIO, premultiplied, 1, "x2", true, &got)) ++failures;
    else failures += premultCompare("round trip, premultiplied -> unpremult, x1 to x2, premult", got, map(premultiplied, [](float c, float a) { return (a <= 0.f) ? 0.f : 0.5f * c; }),
                                    roundTripTolerance(map(premultiplied, [](float c, float) { return 0.5f * c; })));

    // WritePNG, 16 bits
    if (!findPlugin("fr.inria.openfx.WritePNG")) {
        std::printf("  SKIP: WritePNG: no WritePNG (libpng)\n");
    } else if (!readStraight.empty()) {
        std::printf("  WritePNG, 16 bits, Input Premult PreMultiplied, the premultiplied straight file (unpremult):\n");
        const std::string png = outFile + ".premult.png";
        std::remove(png.c_str());
        WriterParams wp;
        wp.strings = { { "ocioConfigFile", swapOCIO } };
        wp.ints = { { "inputPremult", 1 }, { "bitDepth", 1 } }; // 16-bit
        WriterSession s;
        if (s.create(png, kPremultW, kPremultH, 1, wp, "fr.inria.openfx.WritePNG")) return failures + 1;
        s.setString("ocioInputSpace", "x1");
        s.setString("ocioOutputSpace", "x1");
        std::copy(readStraight.begin(), readStraight.end(), s.sourcePixels());
        if (s.renderAll(1)) return failures + 1;
        OIIO::ImageSpec config;
        config.attribute("oiio:UnassociatedAlpha", 1);
        auto in = OIIO::ImageInput::open(png, &config);
        if (!in) { std::printf("  FAIL: cannot read back %s: %s\n", png.c_str(), OIIO::geterror().c_str()); return failures + 1; }
        std::vector<uint16_t> q((size_t)kPremultW * kPremultH * 4);
        const bool read = (in->spec().nchannels == 4) && in->read_image(0, 0, 0, 4, OIIO::TypeDesc::UINT16, q.data());
        in->close();
        if (!read) { std::printf("  FAIL: %s is not a 4-channel image\n", png.c_str()); return failures + 1; }
        int pngFailures = 0, roundTripFailures = 0;
        // (NaN is 0, as floatToInt() writes it)
        auto quantize = [](float v) { return std::isnan(v) ? 0 : (int)std::lround((double)std::min(1.f, std::max(0.f, v)) * 65535.); };
        for (int y = 0; y < kPremultH; ++y) {
            for (int x = 0; x < kPremultW; ++x) {
                const float a = kPremultAlphas[x];
                const float* p = &readStraight[((size_t)y * kPremultW + x) * 4];
                const uint16_t* f = &q[((size_t)(kPremultH - 1 - y) * kPremultW + x) * 4]; // (top-down rows)
                for (int c = 0; c < 4; ++c) {
                    const float expected = (c == 3) ? a : premultRefUnpremult(p[c], a);
                    if (std::abs((int)f[c] - quantize(expected)) > 1) {
                        if (pngFailures < 20) std::printf("  FAIL: WritePNG: alpha %g, colour row %d, channel %d: %d, expected %d\n", (double)a, y, c, (int)f[c], quantize(expected));
                        ++pngFailures;
                    }
                    const float file = (c == 3) ? a : kPremultColours[y][c];
                    if ((a > 0.f) && (std::abs((int)f[c] - quantize(file)) > 1)) {
                        if (roundTripFailures < 20) std::printf("  FAIL: WritePNG round trip: alpha %g, colour row %d, channel %d: %d, the file's %d\n", (double)a, y, c, (int)f[c], quantize(file));
                        ++roundTripFailures;
                    }
                }
            }
        }
        std::printf("  WritePNG, unpremult: %s\n", pngFailures ? "FAIL" : "PASS");
        std::printf("  WritePNG round trip, straight file -> premult -> 16-bit straight PNG: %s\n", roundTripFailures ? "FAIL" : "PASS");
        failures += pngFailures + roundTripFailures;
        std::remove(png.c_str());
    }
    std::printf(failures ? "  FAIL\n" : "  PASS\n");
    return failures;
}

// A writer that expects premultiplied colours, for a format without alpha (as WriteOIIO for JPEG, HDR, PNM): the RGB
// of the input is written as it is, converted, with and without a colour conversion, whether the input is
// premultiplied or not (GenericWriter's table: "false | U | P | no | NO", "false | P | P | NO | NO"). An unpremultiplied
// input used to be premultiplied (merged over black) when the conversion was the identity only. The test writer of
// --premult-rule, the image of --premult-rule (its edge alphas, finite, infinite and NaN colours), x1 to x1 (the
// identity) and x1 to x2 (the colours halved) of swap.ocio; the RGB is compared bit for bit.
int testWriterNoAlphaPremult(const std::string& outFile)
{
    std::printf("==== GenericWriter: a format without alpha gets the input's RGB with and without a colour conversion ====\n");
    const std::string ocio = std::getenv("OCIO") ? std::getenv("OCIO") : "";
    const size_t slash = ocio.find_last_of("/\\");
    const std::string swapOCIO = ((slash == std::string::npos) ? std::string() : ocio.substr(0, slash + 1)) + "swap.ocio";
    const std::string file = outFile + ".noalpha.premult";
    const std::vector<float> in = premultTestImage();
    int failures = 0;
    for (const int inputPremult : { 2, 1 }) {
        for (const char* outSpace : { "x1", "x2" }) {
            const float scale = std::strcmp(outSpace, "x2") ? 1.f : 0.5f;
            std::printf("  Input Premult %s, x1 to %s%s:\n", (inputPremult == 2) ? "UnPreMultiplied" : "PreMultiplied", outSpace,
                        (scale == 1.f) ? " (the identity)" : "");
            std::vector<float> got;
            int comps = 0;
            if (premultTestWrite(file, swapOCIO, in, inputPremult, outSpace, true, &got, /*supportsAlpha=*/false, &comps)) { ++failures; continue; }
            if ((comps < 3) || (got.size() != (size_t)kPremultW * kPremultH * comps)) { std::printf("  FAIL: encode() got %d components\n", comps); ++failures; continue; }
            int bad = 0;
            for (int y = 0; y < kPremultH; ++y) {
                for (int x = 0; x < kPremultW; ++x) {
                    for (int c = 0; c < 3; ++c) {
                        const float e = in[((size_t)y * kPremultW + x) * 4 + c] * scale;
                        const float g = got[((size_t)y * kPremultW + x) * comps + c];
                        if (!premultSameFloat(g, e)) {
                            if (bad < 10) std::printf("  FAIL: alpha %g, colour row %d, channel %d: %.9g, expected %.9g\n", (double)kPremultAlphas[x], y, c, (double)g, (double)e);
                            ++bad;
                        }
                    }
                }
            }
            std::printf("  %s (%d components)\n", bad ? "FAIL" : "PASS", comps);
            failures += bad;
        }
    }
    TestWriterPremult::gPremultSupportsAlpha = true;
    std::printf(failures ? "  FAIL\n" : "  PASS\n");
    return failures;
}

// ---- #207, #220, #316: exact values of the conversions between Y'CbCr and RGB (option --swscale-exact) ----

// The BT.601 matrix (ITU-T H.273 §8.3, MatrixCoefficients 6), which ReadFFmpeg (Auto, untagged or SMPTE 170M) and
// WriteFFmpeg use in SD.
constexpr double kKr601 = 0.299, kKb601 = 0.114;

// The exact R', G', B' in [0, 1] (clamped) of a Y'CbCr sample with n bits, in video or full range: ITU-T H.273 §8.3
// (video range: Y' = 219·2^(n-8)·E'Y + 16·2^(n-8), Cb = 224·2^(n-8)·E'PB + 2^(n-1); full range: Y' = (2^n - 1)·E'Y,
// Cb = (2^n - 1)·E'PB + 2^(n-1)).
void exactRgb(int y, int cb, int cr, int bits, bool fullRange, double rgb[3])
{
    const double scale = (double)(1 << (bits - 8)), half = (double)(1 << (bits - 1)), max = (double)((1 << bits) - 1);
    const double ey = fullRange ? y / max : (y - 16. * scale) / (219. * scale);
    const double pb = fullRange ? (cb - half) / max : (cb - half) / (224. * scale);
    const double pr = fullRange ? (cr - half) / max : (cr - half) / (224. * scale);
    const double r = ey + 2. * (1. - kKr601) * pr;
    const double b = ey + 2. * (1. - kKb601) * pb;
    const double g = (ey - kKr601 * r - kKb601 * b) / (1. - kKr601 - kKb601);
    const double v[3] = { r, g, b };
    for (int k = 0; k < 3; ++k) rgb[k] = std::min(1., std::max(0., v[k]));
}

// The exact Y', Cb, Cr (not rounded) of R', G', B' in [0, 1], n bits, video range (ITU-T H.273 §8.3, BT.601 matrix).
void exactYCbCr(const float rgb[3], int bits, double ycbcr[3])
{
    const double scale = (double)(1 << (bits - 8));
    const double ey = kKr601 * rgb[0] + (1. - kKr601 - kKb601) * rgb[1] + kKb601 * rgb[2];
    ycbcr[0] = scale * (219. * ey + 16.);
    ycbcr[1] = scale * (224. * (rgb[2] - ey) / (2. * (1. - kKb601)) + 128.);
    ycbcr[2] = scale * (224. * (rgb[0] - ey) / (2. * (1. - kKr601)) + 128.);
}

// Frees what an FFmpeg muxing or decoding session allocated (C++ Core Guidelines R.1
// https://isocpp.github.io/CppCoreGuidelines/CppCoreGuidelines#rr-raii); not copyable (C.21
// https://isocpp.github.io/CppCoreGuidelines/CppCoreGuidelines#rc-five).
struct AvSession {
    AVFormatContext* fmt = nullptr;
    bool output = false;
    AVCodecContext* codec = nullptr;
    AVFrame* frame = av_frame_alloc();
    AVPacket* pkt = av_packet_alloc();
    AvSession() = default;
    AvSession(const AvSession&) = delete;
    AvSession& operator=(const AvSession&) = delete;
    ~AvSession()
    {
        av_packet_free(&pkt);
        av_frame_free(&frame);
        avcodec_free_context(&codec);
        if (output) {
            if (fmt && !(fmt->oformat->flags & AVFMT_NOFILE)) avio_closep(&fmt->pb);
            avformat_free_context(fmt);
        } else {
            avformat_close_input(&fmt);
        }
    }
};

// Writes the packets that the encoder of s gives into stream st.
int writePackets(AvSession& s, AVStream* st)
{
    int ret;
    while ((ret = avcodec_receive_packet(s.codec, s.pkt)) >= 0) {
        av_packet_rescale_ts(s.pkt, s.codec->time_base, st->time_base);
        s.pkt->stream_index = st->index;
        if (av_interleaved_write_frame(s.fmt, s.pkt) < 0) { std::printf("  FAIL: write packet\n"); return 1; }
    }
    return ((ret == AVERROR(EAGAIN)) || (ret == AVERROR_EOF)) ? 0 : 1;
}

// The value of component c (in the order of the pixel format's descriptor: Y', Cb, Cr, A) at sample (x, y) of the
// component's plane (chroma coordinates for Cb and Cr), in frame t.
using SampleFunction = std::function<uint32_t(int c, int x, int y, int t)>;

// Writes nFrames frames in pixFmt with a lossless codec (rawvideo or FFV1, or another with the encoder options that
// make it lossless, e.g. "lossless=1" for libvpx-vp9), tagged with the BT.601 (SMPTE 170M) matrix and the range, and
// with the stream metadata streamTags ("key=value:..."), into file (the container is given by its extension), without
// swscale: the decoded samples are the ones of sample().
int writeLosslessVideo(const std::string& file, AVCodecID codecId, AVPixelFormat pixFmt, int W, int H, int nFrames, bool fullRange, const SampleFunction& sample,
                       const char* encoderOptions = nullptr, const char* streamTags = nullptr)
{
    AvSession s;
    s.output = true;
    if ((avformat_alloc_output_context2(&s.fmt, nullptr, nullptr, file.c_str()) < 0) || !s.fmt) { std::printf("  FAIL: no muxer for %s\n", file.c_str()); return 1; }
    const AVCodec* enc = avcodec_find_encoder(codecId);
    AVStream* st = avformat_new_stream(s.fmt, nullptr);
    if (!enc || !st || !(s.codec = avcodec_alloc_context3(enc)) || !s.frame || !s.pkt) { std::printf("  FAIL: no %s encoder\n", avcodec_get_name(codecId)); return 1; }
    s.codec->width = W;
    s.codec->height = H;
    s.codec->pix_fmt = pixFmt;
    s.codec->time_base = AVRational { 1, 24 };
    s.codec->color_range = fullRange ? AVCOL_RANGE_JPEG : AVCOL_RANGE_MPEG;
    s.codec->colorspace = AVCOL_SPC_SMPTE170M;
    if (s.fmt->oformat->flags & AVFMT_GLOBALHEADER) s.codec->flags |= AV_CODEC_FLAG_GLOBAL_HEADER; // (FFV1 in Matroska)
    AVDictionary* options = nullptr;
    const bool opened = (!encoderOptions || (av_dict_parse_string(&options, encoderOptions, "=", ":", 0) >= 0)) &&
                        (avcodec_open2(s.codec, enc, &options) >= 0) && (av_dict_count(options) == 0);
    av_dict_free(&options);
    if (!opened || (avcodec_parameters_from_context(st->codecpar, s.codec) < 0) ||
        (streamTags && (av_dict_parse_string(&st->metadata, streamTags, "=", ":", 0) < 0))) {
        std::printf("  FAIL: cannot open the %s encoder for %s%s%s\n", enc->name, av_get_pix_fmt_name(pixFmt), encoderOptions ? " with " : "",
                    encoderOptions ? encoderOptions : "");
        return 1;
    }
    st->time_base = s.codec->time_base;
    if (avio_open(&s.fmt->pb, file.c_str(), AVIO_FLAG_WRITE) < 0 || avformat_write_header(s.fmt, nullptr) < 0) { std::printf("  FAIL: cannot write %s\n", file.c_str()); return 1; }
    s.frame->format = pixFmt;
    s.frame->width = W;
    s.frame->height = H;
    if (av_frame_get_buffer(s.frame, 0) < 0) { std::printf("  FAIL: av_frame_get_buffer\n"); return 1; }
    const AVPixFmtDescriptor* d = av_pix_fmt_desc_get(pixFmt);
    std::vector<uint32_t> line((size_t)W);
    for (int t = 1; t <= nFrames; ++t) {
        if (av_frame_make_writable(s.frame) < 0) { std::printf("  FAIL: av_frame_make_writable\n"); return 1; }
        // av_write_image_line2() ORs the samples into the planes (libavutil/pixdesc.c:163-190 in FFmpeg n9.0.2):
        // clear them
        size_t planeSizes[4] = {};
        const ptrdiff_t linesizes[4] = { s.frame->linesize[0], s.frame->linesize[1], s.frame->linesize[2], s.frame->linesize[3] };
        if (av_image_fill_plane_sizes(planeSizes, pixFmt, H, linesizes) < 0) { std::printf("  FAIL: av_image_fill_plane_sizes\n"); return 1; }
        for (int i = 0; i < 4; ++i) {
            if (s.frame->data[i]) std::memset(s.frame->data[i], 0, planeSizes[i]);
        }
        for (int c = 0; c < d->nb_components; ++c) {
            const bool chroma = (c == 1 || c == 2) && (d->nb_components >= 3);
            const int cw = chroma ? AV_CEIL_RSHIFT(W, d->log2_chroma_w) : W, ch = chroma ? AV_CEIL_RSHIFT(H, d->log2_chroma_h) : H;
            for (int y = 0; y < ch; ++y) {
                for (int x = 0; x < cw; ++x) line[(size_t)x] = sample(c, x, y, t);
                av_write_image_line2(line.data(), s.frame->data, s.frame->linesize, d, 0, y, c, cw, 4);
            }
        }
        s.frame->pts = t - 1;
        if (avcodec_send_frame(s.codec, s.frame) < 0) { std::printf("  FAIL: %s encode\n", enc->name); return 1; }
        if (writePackets(s, st)) return 1;
    }
    if ((avcodec_send_frame(s.codec, nullptr) < 0) || writePackets(s, st) || (av_write_trailer(s.fmt) < 0)) { std::printf("  FAIL: cannot finish %s\n", file.c_str()); return 1; }
    return 0;
}

// Decodes the video stream of file with libavcodec (no swscale), with ReadFFmpeg's choice of pixel format
// (FFmpeg::firstSoftwarePixelFormat(): FFmpeg 8's default choice drops the alpha layer of HEVC, #642), and calls
// check(frame, index) for each frame.
int decodeFrames(const std::string& file, const std::function<void(const AVFrame*, int)>& check)
{
    AvSession s;
    if (avformat_open_input(&s.fmt, file.c_str(), nullptr, nullptr) < 0) { std::printf("  FAIL: cannot open %s\n", file.c_str()); return 1; }
    const AVCodec* codec = nullptr;
    const int si = (avformat_find_stream_info(s.fmt, nullptr) >= 0) ? av_find_best_stream(s.fmt, AVMEDIA_TYPE_VIDEO, -1, -1, &codec, 0) : -1;
    if ((si >= 0) && codec && (s.codec = avcodec_alloc_context3(codec))) {
        s.codec->get_format = OFX::FFmpeg::firstSoftwarePixelFormat;
    }
    if ((si < 0) || !codec || !s.codec || (avcodec_parameters_to_context(s.codec, s.fmt->streams[si]->codecpar) < 0)
        || (avcodec_open2(s.codec, codec, nullptr) < 0) || !s.frame || !s.pkt) {
        std::printf("  FAIL: cannot decode the video stream of %s\n", file.c_str());
        return 1;
    }
    int index = 0;
    auto drain = [&]() {
        while (avcodec_receive_frame(s.codec, s.frame) >= 0) {
            check(s.frame, index++);
            av_frame_unref(s.frame);
        }
    };
    while (av_read_frame(s.fmt, s.pkt) >= 0) {
        if ((s.pkt->stream_index == si) && (avcodec_send_packet(s.codec, s.pkt) >= 0)) drain();
        av_packet_unref(s.pkt);
    }
    avcodec_send_packet(s.codec, nullptr);
    drain();
    return index ? 0 : 1;
}

// Renders frames 1..nFrames of file with ReadFFmpeg (Auto Y'CbCr matrix, the YCbCr Range option whose label is range,
// RGBA unpremultiplied output if rgba): frames[t - 1] is frame t, top-down (row 0 is the top of the movie), 3 or 4
// components per pixel.
int readFFmpegFrames(const std::string& file, int W, int H, int nFrames, bool rgba, const char* range, std::vector<std::vector<float>>* frames)
{
    frames->clear();
    OfxPlugin* p = findPlugin("fr.inria.openfx.ReadFFmpeg");
    if (!p) { std::printf("  FAIL: ReadFFmpeg not found\n"); return 1; }
    Effect ctx;
    if (loadAndDescribe(p, ctx, ctx, kOfxImageEffectContextReader) != 0) { std::printf("  FAIL: load/describe\n"); return 1; }
    setOverrideString(&ctx, kOfxImageEffectFileParamName, file);
    Effect inst;
    inst.delegate = &ctx;
    setInstanceProps(inst, W, H, nFrames, kOfxImageEffectContextReader);
    if (!ok(p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr))) { std::printf("  FAIL: CreateInstance\n"); return 1; }
    instanceChanged(p, inst, kOfxImageEffectFileParamName);
    const int optRange = choiceIndex(ctx, "ycbcrRange", range);
    if (optRange < 0) { std::printf("  FAIL: no %s option in ycbcrRange\n", range); return 1; }
    setOverrideInt(&ctx, "ycbcrRange", optRange);
    if (rgba) {
        const int optRGBA = choiceIndex(ctx, "outputComponents", "RGBA");
        if (optRGBA < 0) { std::printf("  FAIL: no RGBA option in outputComponents\n"); return 1; }
        setOverrideInt(&ctx, "outputComponents", optRGBA);
        setOverrideInt(&ctx, "filePremult", 2); // unpremultiplied
        setOverrideInt(&ctx, "outputPremult", 2);
    }
    Clip* out = ctx.clips.count(kOfxImageEffectOutputClipName) ? ctx.clips[kOfxImageEffectOutputClipName] : nullptr;
    if (!out) { std::printf("  FAIL: no Output clip\n"); return 1; }
    out->connected = true;
    const int comps = rgba ? 4 : 3;
    setupClipImage(out, W, H, rgba ? kOfxImageComponentRGBA : kOfxImageComponentRGB, kOfxBitDepthFloat, true);
    { PropSet outArgs; OfxStatus cp = p->mainEntry(kOfxImageEffectActionGetClipPreferences, EH(inst), nullptr, PH(&outArgs)); if (!ok(cp)) { std::printf("  FAIL: getClipPreferences = %d\n", cp); return 1; } }
    float* fp = reinterpret_cast<float*>(out->buffer.data());
    int failures = 0;
    for (int t = 1; t <= nFrames; ++t) {
        for (size_t i = 0; i < out->buffer.size() / sizeof(float); ++i) fp[i] = -1.f; // sentinel
        PropSet a = makeRenderInArgs((double)t, W, H);
        const OfxStatus st = p->mainEntry(kOfxImageEffectActionRender, EH(inst), PH(&a), nullptr);
        if (!ok(st)) { std::printf("  FAIL: ReadFFmpeg render frame %d = %d\n", t, st); ++failures; break; }
        std::vector<float> f((size_t)W * H * comps);
        for (int r = 0; r < H; ++r) { // the OFX image is bottom-up
            std::copy(fp + (size_t)(H - 1 - r) * W * comps, fp + (size_t)(H - r) * W * comps, f.begin() + (ptrdiff_t)r * W * comps);
        }
        frames->push_back(std::move(f));
    }
    p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
    p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
    return failures;
}

// A lossless Y'CbCr file that ReadFFmpeg must decode to the exact R'G'B' (ITU-T H.273 §8.3), within tolerance.
struct ReadExactCase {
    const char* label;
    const char* ext;
    AVCodecID codec;
    AVPixelFormat pixFmt;
    int W, H;
    bool fullRange;
    double tolerance;     // the largest error of R', G', B', A (x 255)
    double biasTolerance; // the largest mean error of R', G', B' (x 255)
};

// #207, #220, #316: Y' is a ramp over every code value of the range (frame t starts at another value), Cb and Cr are
// flat (so that chroma interpolation and siting do not matter): neutral in frame 1 (whose first pixels are black and
// white: R' = G' = B' = 0 and 1), saturated in frames 2 and 3. Alpha, if any, is a ramp over every code value.
// ReadFFmpeg must give the exact R'G'B' in every pixel, the last column included (#220: it was not written at odd
// widths), rounded to the nearest at 8 bits (#207: the error was up to 1.5/255 with NEON, 2.9/255 without), and white
// must be 1 at more than 8 bits (#316: it was 65283/65535, 0.99615).
int testReadExact(const std::string& outFile, const ReadExactCase& c)
{
    const int N = 3;
    const AVPixFmtDescriptor* d = av_pix_fmt_desc_get(c.pixFmt);
    const int bits = d->comp[0].depth;
    const bool alpha = (d->flags & AV_PIX_FMT_FLAG_ALPHA) != 0;
    const int scale = 1 << (bits - 8);
    const int lo = c.fullRange ? 0 : 16 * scale, hi = c.fullRange ? (1 << bits) - 1 : 235 * scale; // nominal black and white
    const int chroma[N][2] = { { 128 * scale, 128 * scale }, { 60 * scale, 200 * scale }, { 210 * scale, 40 * scale } };
    auto lumaAt = [&](int x, int y, int t) -> int {
        const int i = x + y * c.W;
        if (t == 1 && i < 2) return i ? hi : lo; // black and white
        return lo + (i * 7 + t * 101) % (hi - lo + 1);
    };
    auto alphaAt = [&](int x, int y) -> int { return (x * 37 + y * c.W * 37) % (1 << bits); };
    const SampleFunction sample = [&](int comp, int x, int y, int t) -> uint32_t {
        if (comp == 0) return (uint32_t)lumaAt(x, y, t);
        if (comp == 3) return (uint32_t)alphaAt(x, y);
        return (uint32_t)chroma[(t - 1) % N][comp - 1];
    };
    const std::string file = outFile + "." + c.ext;
    // one frame more than read: ReadFFmpeg reads one frame less from NUT (see testUncompressed())
    if (writeLosslessVideo(file, c.codec, c.pixFmt, c.W, c.H, N + 1, c.fullRange, sample)) return 1;
    std::vector<std::vector<float>> frames;
    // Matroska stores the range (Auto); NUT does not: the YCbCr Range param
    if (readFFmpegFrames(file, c.W, c.H, N, alpha, std::string(c.ext) == "nut" ? (c.fullRange ? "Full" : "Video") : "Auto", &frames)) return 1;
    std::remove(file.c_str());
    const int comps = alpha ? 4 : 3;
    double maxErr = 0., maxAlphaErr = 0., sum = 0., lastColumnErr = 0.;
    long n = 0;
    int worst[3] = { 0, 0, 0 };
    double worstGot = 0., worstRef = 0.;
    for (int t = 1; t <= N; ++t) {
        const std::vector<float>& f = frames[(size_t)t - 1];
        for (int y = 0; y < c.H; ++y) {
            for (int x = 0; x < c.W; ++x) {
                double ref[3];
                exactRgb(lumaAt(x, y, t), chroma[t - 1][0], chroma[t - 1][1], bits, c.fullRange, ref);
                const float* v = &f[((size_t)y * c.W + x) * comps];
                for (int k = 0; k < 3; ++k) {
                    const double e = ((double)v[k] - ref[k]) * 255.;
                    sum += e;
                    ++n;
                    if (!(std::fabs(e) <= maxErr)) { // (NaN is the largest)
                        maxErr = std::fabs(e);
                        worst[0] = x; worst[1] = y; worst[2] = t;
                        worstGot = v[k]; worstRef = ref[k];
                    }
                    if ((x == c.W - 1) && !(std::fabs(e) <= lastColumnErr)) lastColumnErr = std::fabs(e);
                }
                if (alpha) {
                    const double e = ((double)v[3] - alphaAt(x, y) / (double)((1 << bits) - 1)) * 255.;
                    if (!(std::fabs(e) <= maxAlphaErr)) maxAlphaErr = std::fabs(e);
                }
            }
        }
    }
    const float* first = frames[0].data();
    std::printf("  frame 1: black %.6f %.6f %.6f, white %.6f %.6f %.6f (x 65535: %.1f)\n", first[0], first[1], first[2], first[comps], first[comps + 1],
                first[comps + 2], first[comps] * 65535.);
    const double bias = sum / (double)n;
    std::printf("  R'G'B' error (x 255): mean %+.4f, max %.4f at (%d,%d) frame %d (%.6f, exact %.6f; Y' %d), last column %.4f (tolerance %.3f, mean %.3f)", bias,
                maxErr, worst[0], worst[1], worst[2], worstGot, worstRef, lumaAt(worst[0], worst[1], worst[2]), lastColumnErr, c.tolerance, c.biasTolerance);
    if (alpha) std::printf(", alpha max %.4f", maxAlphaErr);
    std::printf("\n");
    int failures = 0;
    if (!(maxErr <= c.tolerance)) { std::printf("  FAIL: an R'G'B' error is %.4f/255\n", maxErr); ++failures; }
    if (!(std::fabs(bias) <= c.biasTolerance)) { std::printf("  FAIL: the mean R'G'B' error is %+.4f/255\n", bias); ++failures; }
    if (alpha && !(maxAlphaErr <= c.tolerance)) { std::printf("  FAIL: an alpha error is %.4f/255\n", maxAlphaErr); ++failures; }
    std::printf(failures ? "  FAIL (%s)\n" : "  PASS (%s)\n", c.label);
    return failures;
}

// #642: VP9 with alpha in WebM, whose alpha is in the BlockAdditional of each block (the stream parameters say yuv420p),
// which FFmpeg's native vp9 decoder drops and only the libvpx-vp9 decoder outputs. Where this FFmpeg has that decoder,
// ReadFFmpeg must give RGBA with the alpha of the movie (the left half transparent, the right half opaque, exact: the
// movie is lossless), and no persistent warning; otherwise RGB, with the persistent warning that the alpha is read as
// opaque. An opaque VP9 movie with the alpha_mode tag (AlphaMode, but no alpha in the blocks) must give RGB and that
// warning with any decoder. Skipped (exit status 77) without the libvpx-vp9 encoder.
int testReadFFmpegWebMAlpha(const std::string& outFile)
{
    const int W = 64, H = 48, N = 3;
    if (!avcodec_find_encoder_by_name("libvpx-vp9")) {
        std::printf("SKIP: no libvpx-vp9 encoder\n");
        std::exit(77);
    }
    const bool alphaDecoder = avcodec_find_decoder_by_name("libvpx-vp9") != nullptr;
    if (alphaDecoder) {
        std::printf("  the libvpx-vp9 decoder is there: the alpha must be read\n");
    } else {
        // (a visible skip, listed by tests/ctest_skips.sh: the warning is checked instead)
        std::printf("SKIP: no libvpx-vp9 decoder: the alpha of VP9 in WebM is not checked, only the warning that it is read as opaque\n");
    }
    int failures = 0;
    for (const bool tagOnly : { false, true }) {
        const std::string file = outFile + (tagOnly ? ".i642tag.webm" : ".i642.webm");
        const bool alpha = !tagOnly && alphaDecoder;
        std::printf("  -- %s\n", tagOnly ? "opaque VP9 with the alpha_mode tag" : "VP9 yuva420p");
        // gray, and the alpha of yuva420p: 0 in the left half, 255 in the right one
        const SampleFunction sample = [W](int c, int x, int, int) -> uint32_t { return (c == 3) ? ((x < W / 2) ? 0u : 255u) : 128u; };
        if (writeLosslessVideo(file, AV_CODEC_ID_VP9, tagOnly ? AV_PIX_FMT_YUV420P : AV_PIX_FMT_YUVA420P, W, H, N, false, sample, "lossless=1",
                               tagOnly ? "alpha_mode=1" : nullptr)) {
            ++failures;
            continue;
        }
        {
            std::lock_guard<std::mutex> lock(gMessagesMutex);
            gPersistentWarning.clear();
        }
        std::vector<std::vector<float>> frames;
        const int rf = readFFmpegFrames(file, W, H, N, alpha, "Auto", &frames);
        std::remove(file.c_str());
        std::string warning;
        {
            std::lock_guard<std::mutex> lock(gMessagesMutex);
            warning = gPersistentWarning;
        }
        std::printf("  persistent warning: \"%s\"\n", warning.c_str());
        if (rf || (frames.size() != (size_t)N)) {
            ++failures;
            continue;
        }
        if (alpha != warning.empty()) {
            std::printf("  FAIL: %s\n", alpha ? "the alpha is read, but there is a warning" : "the alpha is read as opaque, but there is no warning that says it");
            ++failures;
        }
        if (alpha) {
            double maxErr = 0.;
            for (const std::vector<float>& f : frames) {
                for (int y = 0; y < H; ++y) {
                    for (int x = 0; x < W; ++x) {
                        const double e = std::fabs(f[((size_t)y * W + x) * 4 + 3] - ((x < W / 2) ? 0. : 1.)) * 255.;
                        if (!(e <= maxErr)) maxErr = e;
                    }
                }
            }
            std::printf("  alpha: largest error (x 255) %.4f\n", maxErr);
            if (!(maxErr <= 0.5)) {
                std::printf("  FAIL: the alpha is not that of the movie\n");
                ++failures;
            }
        }
    }
    std::printf(failures ? "  FAIL\n" : "  PASS\n");
    return failures;
}

// #220: an odd-width MPEG-4 movie (4:2:0) written by WriteFFmpeg, gray frames of three levels: the last column that
// ReadFFmpeg gives must be the same gray as the others (it was not written, and kept the values of another frame).
int testReadOddWidthMpeg4(const std::string& outFile)
{
    const int W = 49, H = 48, N = 3;
    WriterParams wp;
    wp.strings = { { "codecShortName", "mpeg4" } };
    wp.frameValues = { 0.25f, 0.75f, 0.5f };
    const std::string file = outFile + ".i220.mov";
    if (testWriteFFmpeg(file, W, H, N, wp)) return 1;
    std::vector<std::vector<float>> frames;
    if (readFFmpegFrames(file, W, H, N, false, "Auto", &frames)) return 1;
    std::remove(file.c_str());
    double maxErr = 0.; // the largest difference of the last column with the mean of the other columns of its row
    for (const std::vector<float>& f : frames) {
        for (int y = 0; y < H; ++y) {
            for (int k = 0; k < 3; ++k) {
                double mean = 0.;
                for (int x = 0; x < W - 1; ++x) mean += f[((size_t)y * W + x) * 3 + k];
                mean /= (W - 1);
                const double e = std::fabs(f[((size_t)y * W + W - 1) * 3 + k] - mean) * 255.;
                if (!(e <= maxErr)) maxErr = e;
            }
        }
    }
    const double tolerance = 2.;
    std::printf("  last column: largest difference with its row (x 255) %.3f (tolerance %.1f)\n", maxErr, tolerance);
    const bool pass = maxErr <= tolerance;
    std::printf(pass ? "  PASS (MPEG-4 at 49x48)\n" : "  FAIL (MPEG-4 at 49x48)\n");
    return pass ? 0 : 1;
}

// #207: WriteFFmpeg's 4:2:0 and 4:2:2 chroma of alternating red and blue lines or columns (pattern),
// decoded without swscale: each chroma sample must be the average of the two pixels it covers (it was one of them
// with SWS_POINT: Cb 240 or 90, instead of 165). At an odd width, the last chroma sample covers one column, and must
// be between red and blue.
int testWriteChroma(const std::string& outFile, const char* label, const char* ext, int prefCoding, WriterParams::Pattern pattern, int W, int H, const char* expectPixFmt)
{
    const int N = 2;
    WriterParams wp;
    wp.strings = { { "codecShortName", "rawvideo" } };
    wp.ints = { { "prefPixelCoding", prefCoding }, { "prefBitDepth", 0 }, { "enableAlpha", 0 }, { "inputPremult", 2 } };
    wp.pattern = pattern;
    const std::string file = outFile + ".i207chroma." + ext;
    if (testWriteFFmpeg(file, W, H, N, wp)) return 1;
    const float red[3] = { 1.f, 0.f, 0.f }, blue[3] = { 0.f, 0.f, 1.f };
    double yRed[3], yBlue[3];
    exactYCbCr(red, 8, yRed);
    exactYCbCr(blue, 8, yBlue);
    double maxErr = 0.;
    int failures = 0;
    std::string pixFmt;
    const int dec = decodeFrames(file, [&](const AVFrame* frame, int) {
        const AVPixFmtDescriptor* d = av_pix_fmt_desc_get((AVPixelFormat)frame->format);
        pixFmt = av_get_pix_fmt_name((AVPixelFormat)frame->format);
        const int cw = AV_CEIL_RSHIFT(frame->width, d->log2_chroma_w), ch = AV_CEIL_RSHIFT(frame->height, d->log2_chroma_h);
        for (int c = 1; c <= 2; ++c) {
            for (int y = 0; y < ch; ++y) {
                const uint8_t* row = frame->data[c] + (ptrdiff_t)y * frame->linesize[c];
                for (int x = 0; x < cw; ++x) {
                    // the pixels the sample covers: two lines (4:2:0) or two columns
                    const bool covers2 = (pattern == WriterParams::Pattern::eRedBlueLines) ? (d->log2_chroma_h > 0) : ((2 * x + 1) < frame->width);
                    const double lo = std::min(yRed[c], yBlue[c]), hi = std::max(yRed[c], yBlue[c]);
                    const double e = covers2 ? std::fabs(row[x] - 0.5 * (yRed[c] + yBlue[c])) : ((row[x] < lo - 0.5) || (row[x] > hi + 0.5) ? 255. : 0.);
                    if (!(e <= maxErr)) maxErr = e;
                }
            }
        }
    });
    std::remove(file.c_str());
    if (dec) return 1;
    // the average is 165.1 for Cb, 174.9 for Cr; SWS_AREA gives 164 and 176 at odd widths (it resamples 49 to 25)
    const double tolerance = 1.5;
    std::printf("  %s: chroma error (code values) %.2f (tolerance %.1f)\n", pixFmt.c_str(), maxErr, tolerance);
    if (pixFmt != expectPixFmt) { std::printf("  FAIL: pixel format %s, expected %s\n", pixFmt.c_str(), expectPixFmt); ++failures; }
    if (!(maxErr <= tolerance)) { std::printf("  FAIL: a chroma sample is not the average of its pixels\n"); ++failures; }
    std::printf(failures ? "  FAIL (%s)\n" : "  PASS (%s)\n", label);
    return failures;
}

// #316, writer side: WriteFFmpeg's Y'CbCr at more than 8 bits, decoded without swscale, must be the exact one of the
// image (colorPattern() on no grid), rounded to the nearest (it was too bright by 0.4%: Y' 943 for white at 10 bits).
int testWriteExact(const std::string& outFile, const char* label, int prefCoding, int prefDepth, const char* expectPixFmt, double tolerance)
{
    const int W = 64, H = 48, N = 2;
    WriterParams wp;
    wp.strings = { { "codecShortName", "rawvideo" } };
    wp.ints = { { "prefPixelCoding", prefCoding }, { "prefBitDepth", prefDepth }, { "enableAlpha", 0 }, { "inputPremult", 2 } };
    wp.pattern = WriterParams::Pattern::eColor;
    wp.patternQuant = 0;
    const std::string file = outFile + ".i316w.nut";
    if (testWriteFFmpeg(file, W, H, N, wp)) return 1;
    double maxErr[3] = { 0., 0., 0. }, sum = 0.;
    long n = 0;
    std::string pixFmt;
    const int dec = decodeFrames(file, [&](const AVFrame* frame, int index) {
        const AVPixFmtDescriptor* d = av_pix_fmt_desc_get((AVPixelFormat)frame->format);
        pixFmt = av_get_pix_fmt_name((AVPixelFormat)frame->format);
        const int bits = d->comp[0].depth;
        for (int y = 0; y < frame->height; ++y) {
            for (int x = 0; x < frame->width; ++x) {
                // row y of the frame (top-down) is row H - 1 - y of the image (bottom-up)
                float rgba[4];
                colorPattern(x, H - 1 - y, index + 1, W, H, false, rgba, 0);
                double ref[3];
                exactYCbCr(rgba, bits, ref);
                for (int c = 0; c < 3; ++c) {
                    // 4:2:2: only the chroma samples of the even columns (the odd ones are averaged)
                    if ((c > 0) && d->log2_chroma_w && (x & 1)) continue;
                    if ((c > 0) && d->log2_chroma_w) {
                        float next[4];
                        colorPattern(x + 1, H - 1 - y, index + 1, W, H, false, next, 0);
                        double refNext[3];
                        exactYCbCr(next, bits, refNext);
                        ref[c] = 0.5 * (ref[c] + refNext[c]);
                    }
                    const uint16_t* row = reinterpret_cast<const uint16_t*>(frame->data[c] + (ptrdiff_t)y * frame->linesize[c]);
                    const double e = row[c ? (x >> d->log2_chroma_w) : x] - ref[c];
                    if (c == 0) { sum += e; ++n; }
                    if (!(std::fabs(e) <= maxErr[c])) maxErr[c] = std::fabs(e);
                }
            }
        }
    });
    std::remove(file.c_str());
    if (dec) return 1;
    int failures = 0;
    const double bias = sum / (double)n;
    std::printf("  %s: error (code values) Y' mean %+.3f max %.3f, Cb max %.3f, Cr max %.3f (tolerance %.2f)\n", pixFmt.c_str(), bias, maxErr[0], maxErr[1], maxErr[2], tolerance);
    if (pixFmt != expectPixFmt) { std::printf("  FAIL: pixel format %s, expected %s\n", pixFmt.c_str(), expectPixFmt); ++failures; }
    for (int c = 0; c < 3; ++c) {
        if (!(maxErr[c] <= tolerance)) { std::printf("  FAIL: component %d differs by %.3f\n", c, maxErr[c]); ++failures; }
    }
    std::printf(failures ? "  FAIL (%s)\n" : "  PASS (%s)\n", label);
    return failures;
}

int testSwscaleExact(const std::string& outFile)
{
    int failures = 0;
    // Tolerances, x 255. 8 bits: rounded to the nearest, plus swscale's fixed-point coefficients (measured: 0.514 at
    // most, +0.003 on average, on FFmpeg 8.0 and 9.0.2). More than 8 bits: the 16-bit rounding and the scaling to white
    // (measured: 0.019 at most).
    // The mean error at 8 bits: +0.006 in video range; up to +0.13 in full range with saturated chroma (measured with a
    // flat Cb, Cr of 60, 200 and 210, 40: the full-range chroma of swscale is a little strong), where every value is
    // still within 0.5 (before: -0.22 to -0.94, and 1.5 to 2.9 at most).
    const double tol8 = 0.52, bias8 = 0.15, tol16 = 0.03, bias16 = 0.01;
    // 8 bits: rawvideo (Matroska has no rawvideo tag for planar 4:2:2: NUT); more than 8 bits: FFV1, whose decoder
    // gives the bit depth (ReadFFmpeg takes it from bits_per_raw_sample, which rawvideo does not set)
    const AVCodecID raw = AV_CODEC_ID_RAWVIDEO, ffv1 = AV_CODEC_ID_FFV1;
    const ReadExactCase reads[] = {
        { "ReadFFmpeg 4:2:0 8-bit, video range, odd width (rawvideo I420 in Matroska)", "mkv", raw, AV_PIX_FMT_YUV420P, 49, 48, false, tol8, bias8 },
        { "ReadFFmpeg 4:2:2 8-bit, video range, odd width (rawvideo Y42B in NUT)", "nut", raw, AV_PIX_FMT_YUV422P, 49, 48, false, tol8, bias8 },
        { "ReadFFmpeg 4:2:0 8-bit, full range (rawvideo in Matroska)", "mkv", raw, AV_PIX_FMT_YUV420P, 64, 48, true, tol8, bias8 },
        { "ReadFFmpeg 4:2:0 8-bit, video range (rawvideo I420 in Matroska)", "mkv", raw, AV_PIX_FMT_YUV420P, 64, 48, false, tol8, bias8 },
        { "ReadFFmpeg 4:2:0 10-bit, video range, odd width (FFV1)", "mkv", ffv1, AV_PIX_FMT_YUV420P10LE, 49, 48, false, tol16, bias16 },
        { "ReadFFmpeg 4:2:2 10-bit, video range (FFV1)", "mkv", ffv1, AV_PIX_FMT_YUV422P10LE, 64, 48, false, tol16, bias16 },
        { "ReadFFmpeg 4:2:0 12-bit, video range (FFV1)", "mkv", ffv1, AV_PIX_FMT_YUV420P12LE, 64, 48, false, tol16, bias16 },
        { "ReadFFmpeg 4:4:4 12-bit, video range (FFV1)", "mkv", ffv1, AV_PIX_FMT_YUV444P12LE, 64, 48, false, tol16, bias16 },
        { "ReadFFmpeg 4:2:0 10-bit, full range (FFV1)", "mkv", ffv1, AV_PIX_FMT_YUV420P10LE, 64, 48, true, tol16, bias16 },
        { "ReadFFmpeg 4:2:0 12-bit, full range (FFV1)", "mkv", ffv1, AV_PIX_FMT_YUV420P12LE, 64, 48, true, tol16, bias16 },
        { "ReadFFmpeg 4:4:4 10-bit with alpha, video range (FFV1)", "mkv", ffv1, AV_PIX_FMT_YUVA444P10LE, 64, 48, false, tol16, bias16 },
    };
    for (size_t i = 0; i < sizeof(reads) / sizeof(reads[0]); ++i) {
        std::printf("==== %s: exact R'G'B' (issues #207, #220, #316) ====\n", reads[i].label);
        failures += testReadExact(outFile + ".i207-" + std::to_string(i), reads[i]);
    }
    std::printf("==== ReadFFmpeg MPEG-4 at an odd width: the last column (issue #220) ====\n");
    failures += testReadOddWidthMpeg4(outFile);
    struct ChromaCase { const char* label; const char* ext; int prefCoding; WriterParams::Pattern pattern; int W, H; const char* pixFmt; };
    const WriterParams::Pattern lines = WriterParams::Pattern::eRedBlueLines, columns = WriterParams::Pattern::eRedBlueColumns;
    const ChromaCase chromas[] = {
        { "WriteFFmpeg 4:2:0, red and blue lines", "mkv", 0, lines, 64, 48, "yuv420p" },
        { "WriteFFmpeg 4:2:0, red and blue lines, odd width", "mkv", 0, lines, 49, 48, "yuv420p" },
        { "WriteFFmpeg 4:2:0, red and blue columns, odd width", "mkv", 0, columns, 49, 48, "yuv420p" },
        { "WriteFFmpeg 4:2:2, red and blue columns, odd width (NUT)", "nut", 1, columns, 49, 48, "yuv422p" },
    };
    for (const ChromaCase& c : chromas) {
        std::printf("==== %s: the chroma is the average (issue #207) ====\n", c.label);
        failures += testWriteChroma(outFile, c.label, c.ext, c.prefCoding, c.pattern, c.W, c.H, c.pixFmt);
    }
    // the exact Y'CbCr rounded to the nearest (0.5 code value), plus the error of swscale's BT.601 coefficients, which
    // only shows in Cb and Cr (measured on FFmpeg 8.0 and 9.0.2, from 16-bit RGB with the 65280 white: Y' 0.52, Cb and
    // Cr 0.75 code value at 10 bits; Y' 2.2, Cb and Cr 16.5 at 16 bits, i.e. 0.065/255; before, Y' was up to 3.9 code
    // values too high at 10 bits, 205 at 16 bits)
    std::printf("==== WriteFFmpeg 4:4:4 10-bit: exact Y'CbCr (issue #316) ====\n");
    failures += testWriteExact(outFile, "WriteFFmpeg 4:4:4 10-bit", 2, 1, "yuv444p10le", 0.8);
    std::printf("==== WriteFFmpeg 4:2:2 10-bit: exact Y'CbCr (issue #316) ====\n");
    failures += testWriteExact(outFile, "WriteFFmpeg 4:2:2 10-bit", 1, 1, "yuv422p10le", 0.8);
    std::printf("==== WriteFFmpeg 4:4:4 16-bit: exact Y'CbCr (issue #316) ====\n");
    failures += testWriteExact(outFile, "WriteFFmpeg 4:4:4 16-bit", 2, 3, "yuv444p16le", 24.);
    return failures;
}

// #304: while a movie is rendered (between beginSequenceRender and endSequenceRender, the frames on a render thread),
// the host calls, on its main thread, kOfxActionInstanceChanged for the params and the clip whose change updates the
// pixel format info (updatePixelFormat(), availPixelFormats()), and kOfxActionSyncPrivateData (when it saves the
// project), which updates it too. They must not free the format context of the render: every frame must be encoded,
// and the file must be complete. The changes are between frames, not during one, so that the test host, whose params
// are not thread-safe, has no data race.
int testWriteFFmpegParamChangeDuringRender(const std::string& outFile)
{
    std::printf("==== WriteFFmpeg, param and clip changes, and sync private data, during a render: every frame is encoded (issue #304) ====\n");
    struct Change {
        const char* type; // nullptr: kOfxActionSyncPrivateData
        const char* name;
    };
    const Change changes[] = { { kOfxTypeParameter, "codec" }, { kOfxTypeParameter, "format" },
                               { kOfxTypeParameter, "prefPixelCoding" }, { kOfxTypeParameter, "prefBitDepth" },
                               { kOfxTypeParameter, "enableAlpha" }, { kOfxTypeParameter, "prefShow" },
                               { kOfxTypeParameter, "DNxHDCodecProfile" }, { kOfxTypeParameter, "HapFormat" },
                               { kOfxTypeClip, kOfxImageEffectSimpleSourceClipName }, { nullptr, "syncPrivateData" } };
    const int nChanges = (int)(sizeof(changes) / sizeof(changes[0]));
    const int N = nChanges + 1;
    std::remove(outFile.c_str());
    int failures = 0;
    {
        WriterSession s;
        if (s.create(outFile, 128, 128, N, WriterParams())) return 1;
        OfxStatus st = s.begin(N);
        if (!ok(st)) { std::printf("  FAIL: beginSequenceRender = %d\n", st); return 1; }
        for (int t = 1; t <= N; ++t) {
            st = std::async(std::launch::async, [&s, t]() { return s.render(t); }).get();
            if (!ok(st)) {
                std::printf("  FAIL: render frame %d = %d (error: \"%s\")\n", t, st, persistentError().c_str());
                ++failures;
            }
            if (t <= nChanges) {
                const Change& c = changes[t - 1];
                st = c.type ? s.instanceChanged(c.type, c.name) : s.syncPrivateData();
                std::printf("  after frame %d: %s(%s %s) = %d\n", t, c.type ? "instanceChanged" : "syncPrivateData", c.type ? c.type : "", c.name, st);
                if ((st != kOfxStatOK) && (st != kOfxStatReplyDefault)) {
                    std::printf("  FAIL: %s = %d (error: \"%s\")\n", c.name, st, persistentError().c_str());
                    ++failures;
                }
            }
        }
        st = s.end(N);
        if (!ok(st)) { std::printf("  FAIL: endSequenceRender = %d (error: \"%s\")\n", st, persistentError().c_str()); ++failures; }
    }
    int nFrames = 0, nIFrames = 0;
    if (probeVideoFrames(outFile, &nFrames, &nIFrames) || (nFrames != N)) {
        std::printf("  FAIL: %d frames in the file, expected %d\n", nFrames, N);
        ++failures;
    }
    std::remove(outFile.c_str());
    if (!failures) std::printf("  PASS\n");
    return failures;
}

// #319: the host calls kOfxImageEffectActionBeginSequenceRender on a render thread while its main thread calls
// kOfxActionInstanceChanged ("An instance must be able to handle simultaneous actions called on the main and render
// threads", OFX Thread and Recursion Safety). The user edits the Codec while beginSequenceRender sends its warning
// (rawvideo in QuickTime with Pref. RGB, 16 bits, which rawvideo does not write there): the render thread stops in
// setPersistentMessage, without synchronizing with the main thread (relaxed atomics, which ThreadSanitizer does not
// count as synchronization), until the instanceChanged returns. The state of WriteFFmpeg that both actions read or
// write must be guarded: with ThreadSanitizer (test-writeffmpeg-codec-edit-during-begin-tsan), the data race on the
// replaced codec, which beginSequenceRender reads and the Codec edit clears, is reported without the fix. (This works
// only because the render thread makes no host call between that read, in WriteFFmpeg's encodeWarnings(), and this
// hook: a param read added there would take gHostDataMutex (ofx_test_host.h), a happens-before that would hide a
// regression.) Then the frames are rendered, and the file must be complete.
std::atomic<int> gCodecRaceStep { 0 }; // 1: the render thread is stopped in setPersistentMessage, 2: it may go on
thread_local bool tCodecRaceRenderThread = false;

void codecRaceHook(const char* type)
{
    if (!tCodecRaceRenderThread || !type || std::strcmp(type, kOfxMessageWarning) || (gCodecRaceStep.load(std::memory_order_relaxed) != 0)) {
        return;
    }
    gCodecRaceStep.store(1, std::memory_order_relaxed);
    while (gCodecRaceStep.load(std::memory_order_relaxed) != 2) {
        std::this_thread::yield();
    }
}

int testWriteFFmpegCodecEditDuringBegin(const std::string& outFile)
{
    std::printf("==== WriteFFmpeg, the Codec edited on the main thread while beginSequenceRender runs on a render thread (issue #319) ====\n");
    const int N = 3;
    std::remove(outFile.c_str());
    int failures = 0;
    {
        WriterSession s;
        WriterParams wp;
        wp.strings = { { "codecShortName", "rawvideo" } };
        wp.ints = { { "prefPixelCoding", 3 }, { "prefBitDepth", 3 }, { "enableAlpha", 0 } }; // RGB, 16 bits
        if (s.create(outFile, 64, 48, N, wp)) return 1;
        gCodecRaceStep.store(0, std::memory_order_relaxed);
        gPersistentMessageHook = codecRaceHook;
        OfxStatus beginStatus = kOfxStatFailed;
        std::atomic<bool> beginDone { false };
        std::thread renderThread([&]() {
            tCodecRaceRenderThread = true;
            beginStatus = s.begin(N);
            beginDone.store(true);
        });
        while ((gCodecRaceStep.load(std::memory_order_relaxed) == 0) && !beginDone.load()) {
            std::this_thread::yield();
        }
        const bool stopped = (gCodecRaceStep.load(std::memory_order_relaxed) == 1);
        OfxStatus st = kOfxStatOK;
        if (stopped) {
            st = s.instanceChanged(kOfxTypeParameter, "codec");
            gCodecRaceStep.store(2, std::memory_order_relaxed);
        }
        renderThread.join();
        gPersistentMessageHook = nullptr;
        if (!stopped) {
            std::printf("  FAIL: beginSequenceRender sent no persistent warning\n");
            ++failures;
        }
        if ((st != kOfxStatOK) && (st != kOfxStatReplyDefault)) {
            std::printf("  FAIL: instanceChanged(codec) = %d (error: \"%s\")\n", st, persistentError().c_str());
            ++failures;
        }
        if (!ok(beginStatus)) {
            std::printf("  FAIL: beginSequenceRender = %d (error: \"%s\")\n", beginStatus, persistentError().c_str());
            return failures + 1;
        }
        for (int t = 1; t <= N; ++t) {
            st = s.render(t);
            if (!ok(st)) {
                std::printf("  FAIL: render frame %d = %d (error: \"%s\")\n", t, st, persistentError().c_str());
                ++failures;
            }
        }
        st = s.end(N);
        if (!ok(st)) { std::printf("  FAIL: endSequenceRender = %d (error: \"%s\")\n", st, persistentError().c_str()); ++failures; }
    }
    int nFrames = 0, nIFrames = 0;
    if (probeVideoFrames(outFile, &nFrames, &nIFrames) || (nFrames != N)) {
        std::printf("  FAIL: %d frames in the file, expected %d\n", nFrames, N);
        ++failures;
    }
    std::remove(outFile.c_str());
    if (!failures) std::printf("  PASS\n");
    return failures;
}

// Whether this process has the file open, or nothing if that can't be told.
// POSIX: an open file descriptor with the same device and inode (the descriptors are listed in /proc/self/fd on
// Linux, /dev/fd on macOS and the BSDs). MS Windows: FFmpeg's file protocol opens files without FILE_SHARE_DELETE, so
// opening the file with DELETE access fails with a sharing violation while it is open (the file is not changed).
std::optional<bool> fileIsOpen(const std::string& file)
{
#ifdef _WIN32
    const int n = ::MultiByteToWideChar(CP_UTF8, 0, file.c_str(), -1, nullptr, 0);
    if (n <= 0) { std::printf("  FAIL: MultiByteToWideChar(%s)\n", file.c_str()); return std::nullopt; }
    std::wstring wfile(static_cast<size_t>(n), L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, file.c_str(), -1, &wfile[0], n);
    const HANDLE h = ::CreateFileW(wfile.c_str(), DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        ::CloseHandle(h);
        return false;
    }
    const DWORD error = ::GetLastError();
    if (error == ERROR_SHARING_VIOLATION) {
        return true;
    }
    std::printf("  FAIL: CreateFileW(%s) error %lu\n", file.c_str(), (unsigned long)error);
    return std::nullopt;
#else
    struct stat fileStat;
    if (::stat(file.c_str(), &fileStat) != 0) {
        std::printf("  FAIL: stat(%s): %s\n", file.c_str(), std::strerror(errno));
        return std::nullopt;
    }
#ifdef __linux__
    const char* const fdDir = "/proc/self/fd";
#else
    const char* const fdDir = "/dev/fd";
#endif
    DIR* dir = ::opendir(fdDir);
    if (!dir) {
        std::printf("  FAIL: opendir(%s): %s\n", fdDir, std::strerror(errno));
        return std::nullopt;
    }
    bool open = false;
    while (const struct dirent* entry = ::readdir(dir)) {
        char* end = nullptr;
        const long fd = std::strtol(entry->d_name, &end, 10);
        if ((end == entry->d_name) || (*end != '\0') || (fd < 0) || (fd > INT_MAX)) {
            continue; // "." and ".."
        }
        struct stat fdStat;
        if ((::fstat(static_cast<int>(fd), &fdStat) == 0) && (fdStat.st_dev == fileStat.st_dev) && (fdStat.st_ino == fileStat.st_ino)) {
            open = true;
            break;
        }
    }
    ::closedir(dir);
    return open;
#endif
}

// Issue #290: destroying a ReadFFmpeg instance must close its movie file (and free its decoder), while the plug-in is
// still loaded (other instances may still exist), not only at kOfxActionUnload.
// Two instances, one after the other; between them, the movie is rewritten at another size: the second instance must
// read the new movie, even if it gets the address of the first one (the open files of the plug-in are keyed by the
// address of the instance).
int testReadFFmpegDestroyClosesFile(const std::string& outFile)
{
    const int N = 3;
    const int sizes[2][2] = { { 64, 64 }, { 32, 48 } };
    OfxPlugin* p = findPlugin("fr.inria.openfx.ReadFFmpeg");
    if (!p) { std::printf("  FAIL: ReadFFmpeg not found\n"); return 1; }
    Effect ctx;
    if (loadAndDescribe(p, ctx, ctx, kOfxImageEffectContextReader) != 0) { std::printf("  FAIL: load/describe\n"); return 1; }
    setOverrideString(&ctx, kOfxImageEffectFileParamName, outFile);
    int failures = 0;
    void* firstInstance = nullptr;
    // one instance: returns the number of failures
    auto runPass = [&](int pass) -> int {
        const int W = sizes[pass][0], H = sizes[pass][1];
        if (testWriteFFmpeg(outFile, W, H, N) != 0) {
            return 1;
        }
        int fails = 0;
        Effect inst;
        inst.delegate = &ctx;
        setInstanceProps(inst, W, H, N, kOfxImageEffectContextReader);
        const OfxImageEffectHandle handle = EH(inst);
        if (!ok(p->mainEntry(kOfxActionCreateInstance, handle, nullptr, nullptr))) { std::printf("  FAIL: CreateInstance\n"); return 1; }
        void* instance = nullptr;
        pGetPointer(PH(&inst.props), kOfxPropInstanceData, 0, &instance);
        if (pass == 0) {
            firstInstance = instance;
        } else {
            std::printf("  pass %d: the instance %s the address of the first one\n", pass + 1, (instance == firstInstance) ? "has" : "does not have");
        }
        {
            const OfxStatus st = instanceChanged(p, inst, kOfxImageEffectFileParamName);
            if (!ok(st)) { std::printf("  FAIL: InstanceChanged = %d\n", st); ++fails; }
        }
        {
            PropSet a; pSetDouble(PH(&a), kOfxPropTime, 0, 1.);
            double rs[2] = { 1., 1. }; pSetDoubleN(PH(&a), kOfxImageEffectPropRenderScale, 2, rs);
            pSetInt(PH(&a), kFnOfxImageEffectPropView, 0, 0);
            PropSet o;
            const OfxStatus st = p->mainEntry(kOfxImageEffectActionGetRegionOfDefinition, handle, PH(&a), PH(&o));
            double rod[4] = { -1, -1, -1, -1 }; pGetDoubleN(PH(&o), kOfxImageEffectPropRegionOfDefinition, 4, rod);
            std::printf("  pass %d: region of definition [%.0f %.0f %.0f %.0f] (the movie is %dx%d)\n", pass + 1, rod[0], rod[1], rod[2], rod[3], W, H);
            if (!ok(st) || (rod[0] != 0) || (rod[1] != 0) || (rod[2] != W) || (rod[3] != H)) {
                std::printf("  FAIL: getRegionOfDefinition = %d, must be the size of the movie\n", st);
                ++fails;
            }
        }
        Clip* out = ctx.clips.count(kOfxImageEffectOutputClipName) ? ctx.clips[kOfxImageEffectOutputClipName] : nullptr;
        if (!out) {
            std::printf("  FAIL: no Output clip\n");
            ++fails;
        } else {
            out->connected = true;
            setupClipImage(out, W, H, kOfxImageComponentRGB, kOfxBitDepthFloat, true);
            PropSet outArgs;
            OfxStatus st = p->mainEntry(kOfxImageEffectActionGetClipPreferences, handle, nullptr, PH(&outArgs));
            if (!ok(st)) { std::printf("  FAIL: GetClipPreferences = %d\n", st); ++fails; }
            PropSet a = makeRenderInArgs(1., W, H);
            st = p->mainEntry(kOfxImageEffectActionRender, handle, PH(&a), nullptr);
            if (!ok(st)) { std::printf("  FAIL: ReadFFmpeg render = %d\n", st); ++fails; }
        }
        // (also checks that fileIsOpen() sees the files that FFmpeg opens)
        const std::optional<bool> openWhileAlive = fileIsOpen(outFile);
        std::printf("  pass %d: the movie is %s while the instance exists\n", pass + 1, !openWhileAlive ? "?" : (*openWhileAlive ? "open" : "closed"));
        if (openWhileAlive != true) { std::printf("  FAIL: the movie must be open while the instance exists\n"); ++fails; }
        const OfxStatus st = p->mainEntry(kOfxActionDestroyInstance, handle, nullptr, nullptr);
        if (!ok(st)) { std::printf("  FAIL: DestroyInstance = %d\n", st); ++fails; }
        const std::optional<bool> openAfterDestroy = fileIsOpen(outFile);
        std::printf("  pass %d: the movie is %s after DestroyInstance\n", pass + 1, !openAfterDestroy ? "?" : (*openAfterDestroy ? "open" : "closed"));
        if (openAfterDestroy != false) { std::printf("  FAIL: DestroyInstance must close the movie (issue #290)\n"); ++fails; }
        return fails;
    };
    for (int pass = 0; pass < 2; ++pass) {
        failures += runPass(pass);
    }
    // (also after a failure)
    p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
    if (fileIsOpen(outFile) != false) { std::printf("  FAIL: the movie must be closed after Unload\n"); ++failures; }
    return failures;
}

// Whether the muxer of a container takes a video stream of an encoder's codec: avformat_query_codec(), and
// avformat_init_output(), which refuses some of them (e.g. VP8 and AV1 in mov), with the first pixel format of the
// encoder (rawvideo, which lists none: uyvy422, which mov and nut tag).
bool muxerTakesEncoder(const char* ext, const AVCodec* c)
{
    const std::string name = std::string("x.") + ext;
    const AVOutputFormat* f = av_guess_format(nullptr, name.c_str(), nullptr);
    if (!f || (avformat_query_codec(f, c->id, FF_COMPLIANCE_NORMAL) != 1)) return false;
    AvSession s;
    s.output = true;
    if ((avformat_alloc_output_context2(&s.fmt, f, nullptr, name.c_str()) < 0) || !s.fmt) return false;
    AVStream* st = avformat_new_stream(s.fmt, nullptr);
    if (!st) return false;
    const void* pixFmts = nullptr;
    int nPixFmts = 0;
    avcodec_get_supported_config(nullptr, c, AV_CODEC_CONFIG_PIX_FORMAT, 0, &pixFmts, &nPixFmts);
    st->codecpar->codec_type = AVMEDIA_TYPE_VIDEO;
    st->codecpar->codec_id = c->id;
    st->codecpar->width = 256;
    st->codecpar->height = 144;
    st->codecpar->format = (pixFmts && (nPixFmts > 0)) ? static_cast<const AVPixelFormat*>(pixFmts)[0] : AV_PIX_FMT_UYVY422;
    st->time_base = AVRational { 1, 25 };
    if (avio_open_dyn_buf(&s.fmt->pb) < 0) return false;
    const bool initialized = (avformat_init_output(s.fmt, nullptr) >= 0);
    uint8_t* buf = nullptr;
    avio_close_dyn_buf(s.fmt->pb, &buf);
    av_free(buf);
    s.fmt->pb = nullptr;
    return initialized;
}

// The container of the movies of an encoder: the first of mov, mkv, nut and avi that takes it, or an empty string.
std::string testContainerFor(const std::string& encoderName)
{
    const AVCodec* c = avcodec_find_encoder_by_name(encoderName.c_str());
    if (!c) return std::string();
    const int level = av_log_get_level();
    av_log_set_level(AV_LOG_QUIET); // the muxers that do not take the codec say it
    std::string container;
    for (const char* ext : { "mov", "mkv", "nut", "avi" }) {
        if (muxerTakesEncoder(ext, c)) {
            container = ext;
            break;
        }
    }
    av_log_set_level(level);
    return container;
}

// The video stream of a movie: its codec, profile, pixel format and color tags, its number of packets and of key
// packets, and a hash (FNV-1a) of their data, which do not depend on the container (Matroska writes a random segment
// UID).
std::string videoStreamSignature(const std::string& file)
{
    AvSession s;
    if (avformat_open_input(&s.fmt, file.c_str(), nullptr, nullptr) < 0) return "cannot open";
    const int si = (avformat_find_stream_info(s.fmt, nullptr) >= 0) ? av_find_best_stream(s.fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0) : -1;
    if ((si < 0) || !s.pkt) return "no video stream";
    const AVCodecParameters* par = s.fmt->streams[si]->codecpar;
    uint64_t h = 14695981039346656037ull;
    int nPackets = 0;
    int nKeyPackets = 0;
    while (av_read_frame(s.fmt, s.pkt) >= 0) {
        if (s.pkt->stream_index == si) {
            ++nPackets;
            if (s.pkt->flags & AV_PKT_FLAG_KEY) ++nKeyPackets;
            for (int i = 0; i < s.pkt->size; ++i) {
                h = (h ^ (uint64_t)s.pkt->data[i]) * 1099511628211ull;
            }
        }
        av_packet_unref(s.pkt);
    }
    const char* pixFmt = av_get_pix_fmt_name((AVPixelFormat)par->format);
    char buf[256];
    std::snprintf(buf, sizeof(buf), "%s profile %d %s range %d matrix %d primaries %d trc %d, %d packets (%d key), hash %016llx",
                  avcodec_get_name(par->codec_id), par->profile, pixFmt ? pixFmt : "none", (int)par->color_range,
                  (int)par->color_space, (int)par->color_primaries, (int)par->color_trc, nPackets, nKeyPackets, (unsigned long long)h);
    return buf;
}

// Encode 3 frames (W x H, colorPattern() with its alpha ramp, which changes with the frame) with an encoder of the
// Codec menu and extra int params. Returns 0 on success, else 1 and the persistent error in *error.
int encodeCodecVariant(const std::string& file, const std::string& shortName, const std::vector<std::pair<std::string, int>>& ints,
                       std::string* error, int W = 256, int H = 144)
{
    const int nFrames = 3;
    std::remove(file.c_str());
    WriterParams wp;
    wp.strings = { { "codecShortName", shortName } };
    wp.ints = ints;
    WriterSession s;
    if (s.create(file, W, H, nFrames, wp)) {
        *error = "cannot create the instance";
        return 1;
    }
    bool succeeded = ok(s.begin(nFrames));
    for (int t = 1; succeeded && (t <= nFrames); ++t) {
        float* rgba = s.sourcePixels();
        for (int r = 0; r < H; ++r) {
            for (int x = 0; x < W; ++x) colorPattern(x, r, t, W, H, true, &rgba[((size_t)r * W + x) * 4]);
        }
        succeeded = ok(s.render(t));
    }
    succeeded = ok(s.end(nFrames)) && succeeded;
    if (!succeeded) {
        *error = persistentError();
        std::replace(error->begin(), error->end(), '\n', ' '); // one line per movie
    }
    return succeeded ? 0 : 1;
}

// The value of a string param that the plug-in set, or "?".
std::string stringParamValue(const Effect& ctx, const char* name)
{
    const auto it = ctx.params.find(name);
    return ((it != ctx.params.end()) && it->second.hasOv && !it->second.ov.s.empty()) ? it->second.ov.s[0] : std::string("?");
}

// The encoder of a Codec menu entry (its codecShortName): the ProRes entries are prores_ks with a profile suffix
// (e.g. prores_ksapch), the others are the name of the encoder.
std::string encoderOfShortName(const std::string& shortName)
{
    return (shortName.rfind("prores_ks", 0) == 0) ? std::string("prores_ks") : shortName;
}

// #208: an odd image size with a chroma-subsampled pixel format. The encoders that accept it must write a stream of
// that size and pixel format (not padded, nor 4:4:4), whose every pixel ReadFFmpeg decodes to the gray of its frame,
// the last column and row included. One that refuses it (libx264 in 4:2:0 or 4:2:2) must fail in
// beginSequenceRender, without writing a file, with an error that gives the reason (it was "Generic error in an
// external library").
struct OddSizeCase {
    const char* label;
    const char* codec;   // codecShortName
    int W, H;
    int prefPixelCoding; // 0: YUV420, 1: YUV422, 2: YUV444
    int dnxhdProfile;    // DNxHDCodecProfile, or -1
    const char* pixFmt;  // the pixel format of the stream (if error is nullptr)
    const char* error;   // nullptr: the movie must be written; else beginSequenceRender fails with this text
};

int testWriteOddSize(const std::string& outFile, const OddSizeCase& c)
{
    const int N = 2;
    if (!avcodec_find_encoder_by_name(encoderOfShortName(c.codec).c_str())) {
        std::printf("  SKIP: no %s encoder\n", c.codec);
        return 0;
    }
    WriterParams wp;
    wp.strings = { { "codecShortName", c.codec } };
    wp.ints = { { "prefPixelCoding", c.prefPixelCoding } };
    if (c.dnxhdProfile >= 0) wp.ints.push_back({ "DNxHDCodecProfile", c.dnxhdProfile });
    wp.frameValues = { 0.25f, 0.75f };
    wp.expectBeginFailure = (c.error != nullptr);
    wp.expectNoFile = (c.error != nullptr);
    {
        std::lock_guard<std::mutex> lock(gMessagesMutex);
        gMessages.clear();
    }
    if (testWriteFFmpeg(outFile, c.W, c.H, N, wp)) return 1;
    if (c.error) {
        std::lock_guard<std::mutex> lock(gMessagesMutex);
        if (gMessages.find(c.error) == std::string::npos) {
            std::printf("  FAIL: no \"%s\" in the messages:\n%s", c.error, gMessages.c_str());
            return 1;
        }
        std::printf("  PASS (%s)\n", c.label);
        return 0;
    }
    bool bad = false;
    StreamInfo si;
    if (probeStream(outFile, &si)) {
        std::remove(outFile.c_str());
        return 1;
    }
    if ((si.width != c.W) || (si.height != c.H)) {
        std::printf("  FAIL: the stream is %dx%d, expected %dx%d\n", si.width, si.height, c.W, c.H);
        bad = true;
    }
    if (si.pixFmt != c.pixFmt) { std::printf("  FAIL: the stream is %s, expected %s\n", si.pixFmt.c_str(), c.pixFmt); bad = true; }
    std::vector<std::vector<float>> frames;
    const int rf = readFFmpegFrames(outFile, c.W, c.H, N, false, "Auto", &frames);
    std::remove(outFile.c_str());
    if (rf || (frames.size() != (size_t)N)) { std::printf("  FAIL: %zu frames read back\n", frames.size()); return 1; }
    const double tolerance = 3.; // x 255: lossy codecs, on a constant gray
    size_t nBad = 0;             // the pixel components out of tolerance (an unwritten one keeps the sentinel, -1)
    for (int t = 0; t < N; ++t) {
        for (float v : frames[(size_t)t]) {
            if (!(std::fabs(v - wp.frameValues[(size_t)t]) * 255. <= tolerance)) ++nBad;
        }
    }
    if (nBad) { std::printf("  FAIL: %zu components differ from the gray by more than %.1f/255\n", nBad, tolerance); bad = true; }
    std::printf(bad ? "  FAIL (%s)\n" : "  PASS (%s)\n", c.label);
    return bad ? 1 : 0;
}

// #76: whether an encoder uses hardware (AV_CODEC_CAP_HARDWARE) or may use it (AV_CODEC_CAP_HYBRID), or, with neither
// flag, takes a hardware device or frames context (a hw config with AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX or
// HW_FRAMES_CTX: FFmpeg 8's h264_videotoolbox), as WriteFFmpeg's isHardwareEncoder(). WriteFFmpeg offers those that
// take frames in system memory at the end of the Codec menu. They fail to open on a computer without a device that they
// support, e.g. NVENC, QSV and AMF on the CI runners, whose FFmpeg builds have them, and VideoToolbox in a VM: the tests
// over the whole menu leave them out, by this rule (they are tested by test-writeffmpeg-hardware-encoders and
// test-writeffmpeg-videotoolbox).
bool hasHardwareContextConfig(const AVCodec* c)
{
    for (int i = 0; const AVCodecHWConfig* config = avcodec_get_hw_config(c, i); ++i) {
        const int contextMethods = AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX | AV_CODEC_HW_CONFIG_METHOD_HW_FRAMES_CTX;
        if (config->methods & contextMethods) return true;
    }
    return false;
}

bool isHardwareEncoder(const AVCodec* c)
{
    if (!c) return false;
    if (c->capabilities & (AV_CODEC_CAP_HARDWARE | AV_CODEC_CAP_HYBRID)) return true;
    return av_codec_is_encoder(c) && hasHardwareContextConfig(c);
}

// The codecShortName of each entry of WriteFFmpeg's Codec menu, in menu order (empty if there is none, or on error),
// without the hardware encoders (isHardwareEncoder()) unless withHardware.
std::vector<std::string> codecMenuShortNames(const std::string& outFile, bool withHardware = false)
{
    std::vector<std::string> shortNames;
    WriterSession s;
    if (s.create(outFile + ".mov", 64, 48, 1, WriterParams())) return shortNames;
    const Effect& ctx = s.context();
    const auto codec = ctx.params.find("codec");
    if (codec == ctx.params.end()) return shortNames;
    const auto opt = codec->second.props->props.find(kOfxParamPropChoiceOption);
    const size_t nCodecs = (opt == codec->second.props->props.end()) ? 0 : opt->second.s.size();
    for (size_t i = 0; i < nCodecs; ++i) {
        s.setInt("codec", (int)i);
        s.instanceChanged(kOfxTypeParameter, "codec");
        const std::string shortName = stringParamValue(ctx, "codecShortName");
        if (withHardware || !isHardwareEncoder(avcodec_find_encoder_by_name(encoderOfShortName(shortName).c_str()))) {
            shortNames.push_back(shortName);
        }
    }
    return shortNames;
}

// #343: for each encoder of the Codec menu, the encoder settings that WriteFFmpeg shows (- hidden, d disabled, E
// enabled) and the pixel format it selects for each Pref. Pixel Coding, Bit Depth and Alpha, and movies encoded with
// the default settings (in the container given by testContainerFor()), with Keyframe Interval = 1, Max B-Frames = 2
// and Output Quality = Lossless if they are shown, and with Alpha checked: each one must encode, or, for Lossless with
// an encoder that has no lossless mode (e.g. libvpx), fail with an error that says it. The output (with the signature of the video
// stream of each movie) is the same with two builds if the settings and the movies are the same: compare it with diff.
int testWriteFFmpegCodecParams(const std::string& outFile)
{
    std::printf("==== WriteFFmpeg: the settings of each encoder, and its movies (issue #343) ====\n");
    av_log_set_level(AV_LOG_ERROR);
    const std::vector<std::string> shortNames = codecMenuShortNames(outFile);
    if (shortNames.empty()) { std::printf("  FAIL: no Codec menu entry (or no Codec param)\n"); return 1; }
    const char* const settings[] = { "crf", "x26xSpeed", "qscale", "bitrateMbps", "bitrateToleranceMbps", "quality", "gopSize", "bFrames" };
    int failures = 0;
    for (const std::string& shortName : shortNames) {
        const std::string encoder = encoderOfShortName(shortName);
        const AVCodec* c = avcodec_find_encoder_by_name(encoder.c_str());
        const std::string ext = testContainerFor(encoder);
        if (!c || ext.empty()) { std::printf("  FAIL: %s: no container takes the encoder %s\n", shortName.c_str(), encoder.c_str()); ++failures; continue; }
        const std::string file = outFile + "." + ext;
        bool bFramesShown = false;
        bool crfShown = false;
        bool gopShown = false;
        {
            WriterParams wp;
            wp.strings = { { "codecShortName", shortName } };
            WriterSession s;
            if (s.create(file, 64, 48, 1, wp)) { ++failures; continue; }
            const Effect& ctx = s.context();
            std::string line = "  " + shortName + " (" + ext + "):";
            for (const char* name : settings) {
                const auto it = ctx.params.find(name);
                int secret = 0;
                int enabled = 0;
                if ((it == ctx.params.end()) || (pGetInt(PH(it->second.props), kOfxParamPropSecret, 0, &secret) != kOfxStatOK)
                    || (pGetInt(PH(it->second.props), kOfxParamPropEnabled, 0, &enabled) != kOfxStatOK)) {
                    std::printf("  FAIL: %s: no param %s, or its secret or enabled property is not set\n", shortName.c_str(), name);
                    ++failures;
                    continue;
                }
                line += std::string(" ") + name + "=" + (secret ? "-" : (enabled ? "E" : "d"));
                if (!secret && !std::strcmp(name, "bFrames")) bFramesShown = true;
                if (!secret && !std::strcmp(name, "crf")) crfShown = true;
                if (!secret && !std::strcmp(name, "gopSize")) gopShown = true;
            }
            std::printf("%s\n", line.c_str());
            for (int alpha = 0; alpha <= 1; ++alpha) {
                line = std::string("    pixel formats, alpha ") + (alpha ? "1" : "0") + ":";
                for (int coding = 0; coding <= 4; ++coding) {
                    for (int depth = 0; depth <= 3; ++depth) {
                        s.setInt("enableAlpha", alpha);
                        s.setInt("prefPixelCoding", coding);
                        s.setInt("prefBitDepth", depth);
                        s.instanceChanged(kOfxTypeParameter, "enableAlpha");
                        line += " " + stringParamValue(ctx, "infoPixelFormat");
                    }
                }
                std::printf("%s\n", line.c_str());
            }
        }
        // CRF 0 may be lossless if the encoder has a lossless option or its codec a lossless mode (else it may fail)
        const AVCodecDescriptor* desc = avcodec_descriptor_get(c->id);
        const bool lossless = (c->priv_class && av_opt_find(const_cast<const AVClass**>(&c->priv_class), "lossless", nullptr, 0, AV_OPT_SEARCH_FAKE_OBJ))
                              || (desc && (desc->props & AV_CODEC_PROP_LOSSLESS));
        struct Variant {
            const char* label;
            std::vector<std::pair<std::string, int>> ints;
            bool enabled;
            const char* failureHint; // if not nullptr, the encode may fail, with an error that contains it
        };
        const Variant variants[] = { { "default", {}, true, nullptr },
                                     { "gopSize=1", { { "gopSize", 1 } }, gopShown, nullptr },
                                     { "bFrames=2", { { "bFrames", 2 } }, bFramesShown, nullptr },
                                     { "crf=Lossless", { { "crf", 1 } }, crfShown, lossless ? nullptr : "Lossless (CRF 0) may not be available" },
                                     { "alpha", { { "enableAlpha", 1 } }, true, nullptr } };
        for (const Variant& v : variants) {
            if (!v.enabled) continue;
            std::string error;
            const int fail = encodeCodecVariant(file, shortName, v.ints, &error);
            if (fail && v.failureHint) {
                const bool hinted = (error.find(v.failureHint) != std::string::npos);
                std::printf("    %s: %s: %s\n", v.label, hinted ? "failed with the expected error" : "FAIL, the error must contain", hinted ? error.c_str() : v.failureHint);
                failures += hinted ? 0 : 1;
            } else if (fail) {
                std::printf("    %s: FAIL: %s\n", v.label, error.c_str());
                ++failures;
            } else {
                std::printf("    %s: encoded, %s\n", v.label, videoStreamSignature(file).c_str());
            }
        }
        std::remove(file.c_str());
    }
    if (!failures) std::printf("  PASS\n");
    return failures;
}

// The pixel format of the video stream of a movie, or "none".
std::string videoStreamPixelFormat(const std::string& file)
{
    AvSession s;
    if (avformat_open_input(&s.fmt, file.c_str(), nullptr, nullptr) < 0) return "none";
    const int si = (avformat_find_stream_info(s.fmt, nullptr) >= 0) ? av_find_best_stream(s.fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0) : -1;
    const char* name = (si >= 0) ? av_get_pix_fmt_name(static_cast<AVPixelFormat>(s.fmt->streams[si]->codecpar->format)) : nullptr;
    return name ? name : "none";
}

// The duration in seconds of the video stream of a movie (its duration, else the container's), or -1.
double videoStreamDuration(const std::string& file)
{
    AvSession s;
    if (avformat_open_input(&s.fmt, file.c_str(), nullptr, nullptr) < 0) return -1.;
    const int si = (avformat_find_stream_info(s.fmt, nullptr) >= 0) ? av_find_best_stream(s.fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0) : -1;
    if (si < 0) return -1.;
    const AVStream* st = s.fmt->streams[si];
    if (st->duration != AV_NOPTS_VALUE) return st->duration * av_q2d(st->time_base);
    return (s.fmt->duration != AV_NOPTS_VALUE) ? s.fmt->duration / (double)AV_TIME_BASE : -1.;
}

// Whether the encoder lists a pixel format that fits a Pref. Pixel Coding of Y'CbCr 4:2:2 or 4:4:4: a color format
// without vertical chroma subsampling, and at most 2 to 1 horizontally (4:2:2, 4:4:4, RGB). False if it lists none.
bool encoderHasFormatFor422(const AVCodec* c)
{
    const void* configs = nullptr;
    int n = 0;
    if ((avcodec_get_supported_config(nullptr, c, AV_CODEC_CONFIG_PIX_FORMAT, 0, &configs, &n) < 0) || !configs) return false;
    const AVPixelFormat* fmts = static_cast<const AVPixelFormat*>(configs);
    for (int i = 0; i < n; ++i) {
        const AVPixFmtDescriptor* d = av_pix_fmt_desc_get(fmts[i]);
        if (d && (d->nb_components >= 3) && !(d->flags & (AV_PIX_FMT_FLAG_PAL | AV_PIX_FMT_FLAG_HWACCEL | AV_PIX_FMT_FLAG_BAYER))
            && (d->log2_chroma_h == 0) && (d->log2_chroma_w <= 1)) {
            return true;
        }
    }
    return false;
}

// Whether the encoder lists a pixel format with alpha, this chroma subsampling (log2) and this bit depth.
bool encoderHasAlphaFormat(const AVCodec* c, int log2w, int log2h, int depth)
{
    const void* configs = nullptr;
    int n = 0;
    if ((avcodec_get_supported_config(nullptr, c, AV_CODEC_CONFIG_PIX_FORMAT, 0, &configs, &n) < 0) || !configs) return false;
    const AVPixelFormat* fmts = static_cast<const AVPixelFormat*>(configs);
    for (int i = 0; i < n; ++i) {
        const AVPixFmtDescriptor* d = av_pix_fmt_desc_get(fmts[i]);
        if (d && (d->flags & AV_PIX_FMT_FLAG_ALPHA) && !(d->flags & AV_PIX_FMT_FLAG_RGB) && (d->log2_chroma_w == log2w)
            && (d->log2_chroma_h == log2h) && (d->comp[0].depth == depth)) {
            return true;
        }
    }
    return false;
}

// #218: the pixel format that WriteFFmpeg selects must fit the Pref. Pixel Coding. 4:4:0 (one chroma sample per 1x2
// luma samples) has as many chroma samples as 4:2:2, and was taken as 4:2:2: FFV1, which lists yuv440p before yuv422p,
// was encoded in yuv440p with the default preferences (4:2:2, 8 bits), at every size.
//  - FFV1 at 720x576 and 720x480, Pref. Pixel Coding 4:2:0, 4:2:2 and 4:4:4, Bit Depth 8, 10, 12 and 16 (the source
//    clip is float, so the Bit Depth is what selects the depth): the stream must have the format of that coding and
//    depth (FFV1 has them all); with Alpha (at 720x576), the format must have alpha, at least that depth, and the
//    chroma subsampling of the coding (or be RGB), or a less subsampled one if FFV1 has no format with alpha of that
//    subsampling and depth (it has yuva422p12, but no yuva420p12, #403);
//  - every encoder of the Codec menu that lists a format for 4:2:2 (see encoderHasFormatFor422()): the selected
//    format must not be 4:4:0 with a 4:2:2 or 4:4:4 preference, with or without alpha, at every bit depth.
// #403: the coding and bit depth of a pixel format come from its descriptor, so that the formats that a list of names
// did not have (e.g. p210, nv24, y210: "none", bit depth 0) are classified too: some formats of each kind are checked
// by name, and every pixel format of this FFmpeg, except the hardware ones, must have a coding and a bit depth.
int testPixelFormatCoding()
{
    std::printf("==== FFmpeg pixel formats: the coding and bit depth come from the descriptor (issue #403) ====\n");
    using OFX::FFmpeg::PixelCodingEnum;
    int failures = 0;
    struct Case {
        const char* name;
        PixelCodingEnum coding;
        int depth;
    };
    const Case cases[] = {
        { "yuv420p", OFX::FFmpeg::ePixelCodingYUV420, 8 }, { "yuv440p", OFX::FFmpeg::ePixelCodingYUV440, 8 },
        { "yuv422p10le", OFX::FFmpeg::ePixelCodingYUV422, 10 }, { "ayuv64le", OFX::FFmpeg::ePixelCodingYUV444, 16 },
        { "p210le", OFX::FFmpeg::ePixelCodingYUV422, 10 }, { "nv24", OFX::FFmpeg::ePixelCodingYUV444, 8 },
        { "y210le", OFX::FFmpeg::ePixelCodingYUV422, 10 }, { "p016le", OFX::FFmpeg::ePixelCodingYUV420, 16 },
        { "yuv410p", OFX::FFmpeg::ePixelCodingYUV410, 8 }, { "uyyvyy411", OFX::FFmpeg::ePixelCodingYUV411, 8 },
        { "gray", OFX::FFmpeg::ePixelCodingGray, 8 }, { "ya16le", OFX::FFmpeg::ePixelCodingGray, 16 },
        { "grayf32le", OFX::FFmpeg::ePixelCodingGray, 32 }, { "pal8", OFX::FFmpeg::ePixelCodingPalette, 8 },
        { "bayer_rggb8", OFX::FFmpeg::ePixelCodingBayer, 8 }, { "bayer_rggb16le", OFX::FFmpeg::ePixelCodingBayer, 16 },
        { "xyz12le", OFX::FFmpeg::ePixelCodingXYZ, 12 }, { "gbrp", OFX::FFmpeg::ePixelCodingRGB, 8 },
        { "rgb565le", OFX::FFmpeg::ePixelCodingRGB, 5 }, { "x2rgb10le", OFX::FFmpeg::ePixelCodingRGB, 10 },
        { "gbrap14le", OFX::FFmpeg::ePixelCodingRGB, 14 }, { "videotoolbox_vld", OFX::FFmpeg::ePixelCodingNone, 0 },
    };
    for (const Case& c : cases) {
        const AVPixelFormat f = av_get_pix_fmt(c.name);
        if (f == AV_PIX_FMT_NONE) {
            std::printf("  SKIP: pixel format %s: not in this FFmpeg\n", c.name);
            continue;
        }
        const PixelCodingEnum coding = OFX::FFmpeg::pixelFormatCoding(f);
        const int depth = OFX::FFmpeg::pixelFormatBitDepth(f);
        if ((coding != c.coding) || (depth != c.depth)) {
            std::printf("  FAIL: %s: coding %d, bit depth %d; expected %d, %d\n", c.name, (int)coding, depth, (int)c.coding, c.depth);
            ++failures;
        }
    }
    int formats = 0;
    for (const AVPixFmtDescriptor* d = av_pix_fmt_desc_next(nullptr); d; d = av_pix_fmt_desc_next(d)) {
        const AVPixelFormat f = av_pix_fmt_desc_get_id(d);
        ++formats;
        const PixelCodingEnum coding = OFX::FFmpeg::pixelFormatCoding(f);
        if (!(d->flags & AV_PIX_FMT_FLAG_HWACCEL) && ((coding == OFX::FFmpeg::ePixelCodingNone) || (OFX::FFmpeg::pixelFormatBitDepth(f) <= 0))) {
            std::printf("  FAIL: %s has no coding (%d) or bit depth (%d)\n", d->name, (int)coding, OFX::FFmpeg::pixelFormatBitDepth(f));
            ++failures;
        }
    }
    std::printf(failures ? "  FAIL (pixel format coding, %d formats)\n" : "  PASS (pixel format coding, %d formats)\n", formats);
    return failures;
}

// #76: when no format of an encoder has the Pref. pixel coding or a better one, WriteFFmpeg keeps the Pref. bit depth
// (FFmpeg::pixelFormatKeepingBitDepth()), on a fixed list, so that it runs on every platform: h264_amf's nv12, yuv420p
// and p010 (amfenc.c:55-73 in n9.0.2, its Y'CbCr ones) give an 8-bit format for 8 bits (p010 made the fallback write
// High 10), and p010 for 10 bits; a list without the Pref. alpha or depth gives none (the other rules of
// getPixelFormatsFromList()).
int testPixelFormatKeepingBitDepth()
{
    std::printf("==== WriteFFmpeg: the Pref. bit depth is kept when no format has the Pref. coding (issue #76) ====\n");
    int failures = 0;
    Expect expect { failures };
    const AVPixelFormat amf[] = { AV_PIX_FMT_NV12, AV_PIX_FMT_YUV420P, AV_PIX_FMT_P010, AV_PIX_FMT_NONE };
    const AVPixelFormat at8 = OFX::FFmpeg::pixelFormatKeepingBitDepth(amf, OFX::FFmpeg::ePixelCodingYUV422, 8, false);
    expect(OFX::FFmpeg::pixelFormatBitDepth(at8) == 8, std::string("{nv12, yuv420p, p010} at 8 bits: ") + (av_get_pix_fmt_name(at8) ? av_get_pix_fmt_name(at8) : "none") + " is 8-bit");
    const AVPixelFormat at10 = OFX::FFmpeg::pixelFormatKeepingBitDepth(amf, OFX::FFmpeg::ePixelCodingYUV422, 10, false);
    expect(at10 == AV_PIX_FMT_P010, std::string("{nv12, yuv420p, p010} at 10 bits: ") + (av_get_pix_fmt_name(at10) ? av_get_pix_fmt_name(at10) : "none"));
    expect(OFX::FFmpeg::pixelFormatKeepingBitDepth(amf, OFX::FFmpeg::ePixelCodingYUV422, 12, false) == AV_PIX_FMT_NONE, "{nv12, yuv420p, p010} at 12 bits: none");
    expect(OFX::FFmpeg::pixelFormatKeepingBitDepth(amf, OFX::FFmpeg::ePixelCodingYUV422, 8, true) == AV_PIX_FMT_NONE, "{nv12, yuv420p, p010} with alpha: none");
    // the best coding of the Pref. depth (for Pref. 4:4:4, which none has): 4:2:2 before 4:2:0
    const AVPixelFormat mixed[] = { AV_PIX_FMT_YUV420P, AV_PIX_FMT_YUV422P, AV_PIX_FMT_YUV420P10, AV_PIX_FMT_NONE };
    expect(OFX::FFmpeg::pixelFormatKeepingBitDepth(mixed, OFX::FFmpeg::ePixelCodingYUV444, 8, false) == AV_PIX_FMT_YUV422P, "{yuv420p, yuv422p, yuv420p10} for 4:4:4 at 8 bits: yuv422p");
    // without a format of the Pref. depth, the best coding of the deeper ones: cfhd's yuv422p10, gbrp12 and gbrap12
    // (the cfhd encoder's list) give gbrp12 for XYZ at 8 bits, and yuv422p10 at 10 bits
    const AVPixelFormat cfhd[] = { AV_PIX_FMT_YUV422P10, AV_PIX_FMT_GBRP12, AV_PIX_FMT_GBRAP12, AV_PIX_FMT_NONE };
    expect(OFX::FFmpeg::pixelFormatKeepingBitDepth(cfhd, OFX::FFmpeg::ePixelCodingXYZ, 8, false) == AV_PIX_FMT_GBRP12, "{yuv422p10, gbrp12, gbrap12} for XYZ at 8 bits: gbrp12");
    expect(OFX::FFmpeg::pixelFormatKeepingBitDepth(cfhd, OFX::FFmpeg::ePixelCodingXYZ, 10, false) == AV_PIX_FMT_YUV422P10, "{yuv422p10, gbrp12, gbrap12} for XYZ at 10 bits: yuv422p10");
    // a color Pref. coding keeps the color before the depth: jpegls's rgb24, gray and gray16 give none for XYZ
    // at 10 bits (rgb24, by the other rules)
    const AVPixelFormat jpegls[] = { AV_PIX_FMT_RGB24, AV_PIX_FMT_GRAY8, AV_PIX_FMT_GRAY16, AV_PIX_FMT_NONE };
    expect(OFX::FFmpeg::pixelFormatKeepingBitDepth(jpegls, OFX::FFmpeg::ePixelCodingXYZ, 10, false) == AV_PIX_FMT_NONE, "{rgb24, gray, gray16} for XYZ at 10 bits: none");
    expect(OFX::FFmpeg::pixelFormatKeepingBitDepth(jpegls, OFX::FFmpeg::ePixelCodingXYZ, 8, false) == AV_PIX_FMT_RGB24, "{rgb24, gray, gray16} for XYZ at 8 bits: rgb24");
    std::printf(failures ? "  FAIL\n" : "  PASS\n");
    return failures;
}

int testWriteFFmpegPixelFormatChoice(const std::string& outFile)
{
    std::printf("==== WriteFFmpeg: the selected pixel format fits the Pref. Pixel Coding, not 4:4:0 for 4:2:2 (issue #218) ====\n");
    av_log_set_level(AV_LOG_ERROR);
    int failures = 0;
    const char* const codings[] = { "420", "422", "444" }; // Pref. Pixel Coding 0 to 2
    const int depths[] = { 8, 10, 12, 16 }; // Pref. Bit Depth 0 to 3
    if (!avcodec_find_encoder_by_name("ffv1")) {
        std::printf("  FAIL: no ffv1 encoder\n");
        return 1;
    }
    const std::string file = outFile + ".mkv";
    struct Size {
        int w, h;
        bool alpha; // also with Alpha
    };
    for (const Size& size : { Size { 720, 576, true }, Size { 720, 480, false } }) {
        for (int alpha = 0; alpha <= (size.alpha ? 1 : 0); ++alpha) {
            for (int coding = 0; coding < 3; ++coding) {
                for (int depth = 0; depth < 4; ++depth) {
                    std::string error;
                    if (encodeCodecVariant(file, "ffv1", { { "prefPixelCoding", coding }, { "prefBitDepth", depth }, { "enableAlpha", alpha } }, &error, size.w, size.h)) {
                        std::printf("  FAIL: ffv1 %dx%d %s/%d alpha %d: %s\n", size.w, size.h, codings[coding], depths[depth], alpha, error.c_str());
                        ++failures;
                        continue;
                    }
                    const std::string got = videoStreamPixelFormat(file);
                    const AVPixFmtDescriptor* d = av_pix_fmt_desc_get(av_get_pix_fmt(got.c_str()));
                    bool pass;
                    std::string expected;
                    if (!alpha) {
                        // e.g. yuv422p10, the native-endian format (av_get_pix_fmt())
                        expected = std::string("yuv") + codings[coding] + "p" + ((depths[depth] == 8) ? std::string() : std::to_string(depths[depth]));
                        pass = (av_get_pix_fmt(expected.c_str()) == av_get_pix_fmt(got.c_str()));
                    } else {
                        // the log2 chroma subsampling of each coding (width, height), or RGB; a less subsampled
                        // format only if FFV1 has no format with alpha of that subsampling and depth (4:2:0 at 12
                        // bits: yuva422p12, the smallest that fits, since FFV1 has no yuva420p12, #403)
                        const int log2w[] = { 1, 1, 0 };
                        const int log2h[] = { 1, 0, 0 };
                        const bool exactListed = encoderHasAlphaFormat(avcodec_find_encoder_by_name("ffv1"), log2w[coding], log2h[coding], depths[depth]);
                        expected = std::string("with alpha, ") + codings[coding] + (exactListed ? "" : " (or less subsampled)") + " or RGB, at least "
                            + std::to_string(depths[depth]) + " bits";
                        const bool chromaFits = d
                            && (exactListed ? ((d->log2_chroma_w == log2w[coding]) && (d->log2_chroma_h == log2h[coding]))
                                            : ((d->log2_chroma_w <= log2w[coding]) && (d->log2_chroma_h <= log2h[coding])));
                        pass = d && (d->flags & AV_PIX_FMT_FLAG_ALPHA) && (d->comp[0].depth >= depths[depth])
                               && ((d->flags & AV_PIX_FMT_FLAG_RGB) || chromaFits);
                    }
                    std::printf("  %sffv1 %dx%d %s/%d alpha %d: %s%s%s\n", pass ? "" : "FAIL: ", size.w, size.h, codings[coding], depths[depth], alpha,
                                got.c_str(), pass ? "" : ", expected ", pass ? "" : expected.c_str());
                    failures += pass ? 0 : 1;
                }
            }
        }
    }
    std::remove(file.c_str());

    // every encoder of the Codec menu: the Selected Pixel Coding (infoPixelFormat, e.g. YUV440 or YUVA440/10) is not
    // 4:4:0 with a 4:2:2 or 4:4:4 preference
    const std::vector<std::string> shortNames = codecMenuShortNames(outFile);
    if (shortNames.empty()) { std::printf("  FAIL: no Codec menu entry (or no Codec param)\n"); return failures + 1; }
    int nChecked = 0;
    for (const std::string& shortName : shortNames) {
        const std::string encoder = encoderOfShortName(shortName);
        const AVCodec* c = avcodec_find_encoder_by_name(encoder.c_str());
        const std::string ext = testContainerFor(encoder);
        if (!c || ext.empty() || !encoderHasFormatFor422(c)) continue;
        WriterParams wp;
        wp.strings = { { "codecShortName", shortName } };
        WriterSession s;
        if (s.create(outFile + "." + ext, 64, 48, 1, wp)) { std::printf("  FAIL: %s: cannot create the instance\n", shortName.c_str()); ++failures; continue; }
        ++nChecked;
        const Effect& ctx = s.context();
        for (int alpha = 0; alpha <= 1; ++alpha) {
            for (int coding = 1; coding < 3; ++coding) {
                for (int depth = 0; depth < 4; ++depth) {
                    s.setInt("enableAlpha", alpha);
                    s.setInt("prefPixelCoding", coding);
                    s.setInt("prefBitDepth", depth);
                    // a change of any of these params calls updatePixelFormat() (WriteFFmpegPlugin::changedParam()), which
                    // reads all of them: one instanceChanged is enough
                    s.instanceChanged(kOfxTypeParameter, "enableAlpha");
                    const std::string label = stringParamValue(ctx, "infoPixelFormat");
                    if (label.find("440") != std::string::npos) {
                        std::printf("  FAIL: %s %s/%d alpha %d: %s\n", shortName.c_str(), codings[coding], depths[depth], alpha, label.c_str());
                        ++failures;
                    }
                }
            }
        }
    }
    std::printf("  %d encoders of the Codec menu checked for 4:4:0 with a 4:2:2 or 4:4:4 preference\n", nChecked);
    if (!failures) std::printf("  PASS\n");
    return failures;
}

// The names of the encoders whose codec context logged (AVCodecContext's item_name() is the name of its codec,
// libavcodec/options.c), while logEncoderNames() is the av_log callback. The encoders may log from their threads:
// the mutex guards names.
struct EncoderLog {
    std::mutex mutex;
    std::set<std::string> names;
};
EncoderLog gEncoderLog;

void logEncoderNames(void* avcl, int level, const char* fmt, va_list vl)
{
    const AVClass* cls = avcl ? *static_cast<const AVClass* const*>(avcl) : nullptr;
    if (cls && cls->item_name && !std::strcmp(cls->class_name, "AVCodecContext")) {
        const AVClassCategory category = cls->get_category ? cls->get_category(avcl) : cls->category;
        if (category == AV_CLASS_CATEGORY_ENCODER) {
            const std::lock_guard<std::mutex> lock(gEncoderLog.mutex);
            gEncoderLog.names.insert(cls->item_name(avcl));
        }
    }
    if (level <= AV_LOG_ERROR) {
        av_log_default_callback(avcl, level, fmt, vl);
    }
}

// While it exists, logEncoderNames() records the encoders that log at the debug level (gEncoderLog.names is cleared
// first); the default callback and the AV_LOG_ERROR level are restored on destruction.
class EncoderLogScope {
public:
    EncoderLogScope()
    {
        {
            const std::lock_guard<std::mutex> lock(gEncoderLog.mutex);
            gEncoderLog.names.clear();
        }
        av_log_set_callback(logEncoderNames);
        av_log_set_level(AV_LOG_DEBUG);
    }
    ~EncoderLogScope()
    {
        av_log_set_level(AV_LOG_ERROR);
        av_log_set_callback(av_log_default_callback);
    }
    EncoderLogScope(const EncoderLogScope&) = delete;
    EncoderLogScope& operator=(const EncoderLogScope&) = delete;
};

// Encode 3 frames with a Codec menu entry and its default settings. Returns 0 on success (else 1 and the error), and
// the names of the encoders that logged.
int encodeLoggingEncoders(const std::string& file, const std::string& shortName, std::string* error, std::set<std::string>* names)
{
    int fail;
    {
        const EncoderLogScope scope;
        fail = encodeCodecVariant(file, shortName, {}, error);
    }
    const std::lock_guard<std::mutex> lock(gEncoderLog.mutex);
    *names = gEncoderLog.names;
    return fail;
}

std::string joinNames(const std::set<std::string>& names)
{
    std::string list;
    for (const std::string& n : names) list += (list.empty() ? "" : ", ") + n;
    return list;
}

// #348: WriteFFmpeg must encode with the encoder selected in the Codec menu, not with the default encoder of its codec
// ID (avcodec_find_encoder(), the first one registered in libavcodec/allcodecs.c), as "ffmpeg -c:v name" does. For
// each encoder S of the menu that is not that default D (e.g. libx264rgb and libopenh264 for H.264, libxvid for
// MPEG-4, libopenjpeg for JPEG 2000, if this FFmpeg build has them), encode 3 frames with the default settings, and
// record which encoder contexts log at the debug level: only S may log. Positive control: D must be in the menu, and
// log when it is selected; otherwise the pair is not checkable. An encoder that logs nothing itself (e.g. libxvid) is
// not confirmed, but D must not log.
int testWriteFFmpegSelectedEncoder(const std::string& outFile)
{
    std::printf("==== WriteFFmpeg encodes with the encoder selected in the Codec menu (issue #348) ====\n");
    av_log_set_level(AV_LOG_ERROR);
    const std::vector<std::string> shortNames = codecMenuShortNames(outFile);
    if (shortNames.empty()) { std::printf("  FAIL: no Codec menu entry (or no Codec param)\n"); return 1; }
    int failures = 0;
    int tested = 0;
    int notCheckable = 0;
    for (const std::string& shortName : shortNames) {
        const std::string encoder = encoderOfShortName(shortName);
        const AVCodec* c = avcodec_find_encoder_by_name(encoder.c_str());
        const AVCodec* d = c ? avcodec_find_encoder(c->id) : nullptr;
        if (!c || !d || (d == c)) continue;
        const std::string label = "  " + shortName + " (default encoder of " + avcodec_get_name(c->id) + ": " + d->name + ")";
        const std::string ext = testContainerFor(encoder);
        if (ext.empty()) { std::printf("%s: FAIL: no container takes the encoder %s\n", label.c_str(), encoder.c_str()); ++failures; continue; }
        const std::string file = outFile + "." + ext;
        // positive control: the default encoder, selected in the menu, logs its name
        std::string error;
        std::set<std::string> names;
        const bool dInMenu = (std::find(shortNames.begin(), shortNames.end(), std::string(d->name)) != shortNames.end());
        if (!dInMenu || encodeLoggingEncoders(file, d->name, &error, &names) || !names.count(d->name)) {
            std::printf("%s: not checkable: %s\n", label.c_str(), dInMenu ? (std::string(d->name) + " does not log when it is selected").c_str() : (std::string(d->name) + " is not in the Codec menu").c_str());
            ++notCheckable;
            std::remove(file.c_str());
            continue;
        }
        ++tested;
        error.clear();
        const int fail = encodeLoggingEncoders(file, shortName, &error, &names);
        const bool confirmed = (names.erase(c->name) > 0);
        const std::string others = joinNames(names);
        if (fail) {
            std::printf("%s, %s: FAIL: %s%s%s\n", label.c_str(), ext.c_str(), error.c_str(), others.empty() ? "" : "; encoders opened: ", others.c_str());
            ++failures;
        } else if (!others.empty()) {
            std::printf("%s, %s: FAIL: encoded by %s\n", label.c_str(), ext.c_str(), others.c_str());
            ++failures;
        } else {
            std::printf("%s, %s: %s, %s\n", label.c_str(), ext.c_str(),
                        confirmed ? "encoded by the selected encoder" : "encoded, not by the default encoder (the selected one logs nothing to confirm it)",
                        videoStreamSignature(file).c_str());
        }
        std::remove(file.c_str());
    }
    if (!tested) {
        std::printf("  SKIP: no checkable encoder (%d not checkable): in this FFmpeg build, the Codec menu has no encoder that is not the default encoder of its codec ID, with that default in the menu\n", notCheckable);
        std::exit(77);
    }
    if (!failures) {
        std::printf("  PASS (%d encoders, %d not checkable)\n", tested, notCheckable);
    }
    return failures;
}

// #388: WriteFFmpeg must fail the render when the encoder of the selected Codec menu entry is missing from the FFmpeg
// build, instead of encoding with the default encoder of the container (avcodec_find_encoder(fmt->video_codec)). Run
// with OFX_IO_TEST_HIDE_ENCODERS=prores_ks: avcodec_find_encoder_by_name() (above) does not find it. The ProRes entries
// stay in the menu, so that the menu indices of a saved project do not change: index 0 (ProRes 4444) with an empty
// codecShortName (as in a project saved by an old version, which checkCodec() does not check) and ProRes 422 HQ must
// fail, with an error that names the encoder. Positive control: an encoder of the menu that is not hidden renders.
int testWriteFFmpegMissingEncoder(const std::string& outFile)
{
    std::printf("==== WriteFFmpeg, a Codec menu encoder missing from the FFmpeg build fails the render (issue #388) ====\n");
    av_log_set_level(AV_LOG_ERROR);
    if (avcodec_find_encoder_by_name("prores_ks")) {
        std::printf("  FAIL: run with OFX_IO_TEST_HIDE_ENCODERS=prores_ks\n");
        return 1;
    }
    int failures = 0;
    const std::vector<std::string> shortNames = codecMenuShortNames(outFile);
    if (shortNames.empty()) { std::printf("  FAIL: no Codec menu entry (or no Codec param)\n"); return 1; }
    const long nProRes = std::count_if(shortNames.begin(), shortNames.end(), [](const std::string& n) { return encoderOfShortName(n) == "prores_ks"; });
    if ((nProRes != 6) || (encoderOfShortName(shortNames[0]) != "prores_ks")) {
        std::printf("  FAIL: the Codec menu must start with the 6 ProRes entries (it has %ld, and starts with %s)\n", nProRes, shortNames[0].c_str());
        ++failures;
    }
    // the default Codec (index 0) of a project saved by an old version (empty codecShortName), and ProRes 422 HQ
    for (const char* shortName : { "", "prores_ksapch" }) {
        const std::string label = *shortName ? shortName : "index 0, empty codecShortName";
        const std::string file = outFile + "." + (*shortName ? shortName : "index0") + ".mov";
        std::string error;
        if (!encodeCodecVariant(file, shortName, {}, &error)) {
            std::printf("  %s: FAIL: the render succeeded, encoded with %s\n", label.c_str(), videoStreamSignature(file).c_str());
            ++failures;
        } else if (((error.find("Unable to find codec") == std::string::npos) && (error.find("writer was configured for unavailable codec") == std::string::npos))
                   || (error.find("prores_ks") == std::string::npos)) {
            std::printf("  %s: FAIL: the render failed, but the error does not say that prores_ks is missing: \"%s\"\n", label.c_str(), error.c_str());
            ++failures;
        } else {
            std::printf("  %s: the render failed: %s\n", label.c_str(), error.c_str());
        }
        std::remove(file.c_str());
    }
    // positive control: the first encoder of the menu that is not hidden, in a container that takes it
    std::string control;
    for (const std::string& shortName : shortNames) {
        if ((encoderOfShortName(shortName) != "prores_ks") && !testContainerFor(shortName).empty()) {
            control = shortName;
            break;
        }
    }
    if (control.empty()) {
        std::printf("  FAIL: positive control: no encoder of the Codec menu that is not hidden\n");
        ++failures;
    } else {
        const std::string file = outFile + "." + control + "." + testContainerFor(control);
        std::string error;
        if (encodeCodecVariant(file, control, {}, &error)) {
            std::printf("  %s (positive control): FAIL: %s\n", control.c_str(), error.c_str());
            ++failures;
        } else {
            std::printf("  %s (positive control): rendered, %s\n", control.c_str(), videoStreamSignature(file).c_str());
        }
        std::remove(file.c_str());
    }
    if (!failures) {
        std::printf("  PASS\n");
    }
    return failures;
}

// #76: whether a hardware encoder takes frames in system memory that WriteFFmpeg gives it: its pixel formats
// (avcodec_get_supported_config()) include one that is neither a hardware format (AV_PIX_FMT_FLAG_HWACCEL) nor an RGB
// one (WriteFFmpeg gives hardware encoders Y'CbCr only).
bool takesSystemMemoryFrames(const AVCodec* c)
{
    const void* configs = nullptr;
    int n = 0;
    if ((avcodec_get_supported_config(nullptr, c, AV_CODEC_CONFIG_PIX_FORMAT, 0, &configs, &n) < 0) || !configs) return false;
    for (const AVPixelFormat* f = static_cast<const AVPixelFormat*>(configs); *f != AV_PIX_FMT_NONE; ++f) {
        const AVPixFmtDescriptor* d = av_pix_fmt_desc_get(*f);
        if (d && !(d->flags & (AV_PIX_FMT_FLAG_HWACCEL | AV_PIX_FMT_FLAG_RGB))) return true;
    }
    return false;
}

// #76: the hardware encoders of the Codec menu, without opening them (no device is needed: this runs on CI, whose
// FFmpeg builds list NVENC, QSV or AMF encoders without the hardware).
// - They are selected by their capabilities: each encoder with AV_CODEC_CAP_HARDWARE or AV_CODEC_CAP_HYBRID, or with
//   neither flag but a hw config that takes a hardware device or frames context (FFmpeg 8's h264_videotoolbox), that
//   takes frames in system memory, is not experimental, and whose codec mov or Matroska can store, is in the menu; the
//   others (e.g. VAAPI, Vulkan, D3D12, which only take hardware frames) are not.
// - A smoke check that the rule does not take common software encoders for hardware ones: FFmpeg's own mpeg4, mjpeg
//   and ffv1 encoders are software entries of the menu, before the hardware ones. Each encoder that is a hardware
//   encoder only by its hw configs is listed in a NOTE line.
// - They come after every other entry, so that the index of every other entry is the same as without them.
// - A project saved with a hardware encoder that this FFmpeg does not have fails the render with an error that names it
//   (as #388), with any saved index, and a project whose codecShortName is another encoder gets that encoder, even if
//   its saved index is now that of a hardware entry (a project saved with another encoder list).
int testWriteFFmpegHardwareEncoders(const std::string& outFile)
{
    std::printf("==== WriteFFmpeg: the hardware encoders of the Codec menu (issue #76) ====\n");
    av_log_set_level(AV_LOG_ERROR);
    int failures = 0;
    Expect expect { failures };
    const std::vector<std::string> menu = codecMenuShortNames(outFile, /*withHardware=*/true);
    if (menu.empty()) { std::printf("  FAIL: no Codec menu entry (or no Codec param)\n"); return 1; }
    size_t firstHardware = menu.size();
    for (size_t i = 0; i < menu.size(); ++i) {
        const AVCodec* c = avcodec_find_encoder_by_name(encoderOfShortName(menu[i]).c_str());
        if (!isHardwareEncoder(c)) {
            expect(firstHardware == menu.size(), "the entry " + std::to_string(i) + " (" + menu[i] + ") is not a hardware encoder, and comes before the hardware ones");
            continue;
        }
        if (firstHardware == menu.size()) firstHardware = i;
        std::printf("  entry %zu: %s (hardware)\n", i, menu[i].c_str());
        expect(takesSystemMemoryFrames(c) && !(c->capabilities & AV_CODEC_CAP_EXPERIMENTAL),
               menu[i] + " takes frames in system memory and is not experimental");
    }
    std::printf("  %zu entries, %zu of them hardware encoders\n", menu.size(), menu.size() - firstHardware);
    for (const char* name : { "mpeg4", "mjpeg", "ffv1" }) {
        const AVCodec* c = avcodec_find_encoder_by_name(name);
        if (!c) {
            std::printf("  SKIP: this FFmpeg has no %s encoder\n", name);
            continue;
        }
        const auto entry = std::find(menu.begin(), menu.end(), std::string(name));
        expect(!isHardwareEncoder(c) && (entry != menu.end()) && ((size_t)(entry - menu.begin()) < firstHardware),
               std::string(name) + " is a software entry of the Codec menu, before the hardware encoders"
                                   " (smoke check of the rule)");
    }
    const AVOutputFormat* const containers[] = { av_guess_format("mov", nullptr, nullptr), av_guess_format("matroska", nullptr, nullptr) };
    void* it = nullptr;
    while (const AVCodec* c = av_codec_iterate(&it)) {
        if (!av_codec_is_encoder(c) || (c->type != AVMEDIA_TYPE_VIDEO) || !isHardwareEncoder(c)) continue;
        if (!(c->capabilities & (AV_CODEC_CAP_HARDWARE | AV_CODEC_CAP_HYBRID))) {
            std::printf("  NOTE: %s has neither AV_CODEC_CAP_HARDWARE nor AV_CODEC_CAP_HYBRID:"
                        " a hardware encoder by its hw configs\n", c->name);
        }
        const bool inMenu = std::find(menu.begin(), menu.end(), std::string(c->name)) != menu.end();
        bool stored = false;
        for (const AVOutputFormat* f : containers) stored = stored || (f && (avformat_query_codec(f, c->id, FF_COMPLIANCE_NORMAL) == 1));
        const bool offered = takesSystemMemoryFrames(c) && !(c->capabilities & AV_CODEC_CAP_EXPERIMENTAL) && c->long_name;
        if (offered && stored) {
            expect(inMenu, std::string(c->name) + " (takes frames in system memory) is in the Codec menu");
        } else if (!offered) {
            const void* configs = nullptr;
            int n = 0;
            const bool listed = (avcodec_get_supported_config(nullptr, c, AV_CODEC_CONFIG_PIX_FORMAT, 0, &configs, &n) >= 0) && configs;
            const char* reason = !listed                                     ? "no pixel format list, e.g. V4L2 mem2mem"
                                 : !takesSystemMemoryFrames(c)               ? "hardware frames only"
                                 : (c->capabilities & AV_CODEC_CAP_EXPERIMENTAL) ? "experimental"
                                                                             : "no long name";
            expect(!inMenu, std::string(c->name) + " (" + reason + ") is not in the Codec menu");
        } else {
            std::printf("  SKIP: %s: neither mov nor Matroska stores its codec, not checked\n", c->name);
        }
    }
    // a project saved with a hardware encoder of another FFmpeg build (the first of these that this one does not have),
    // at an index past the end of this menu
    const char* missing = nullptr;
    for (const char* name : { "h264_nvenc", "h264_videotoolbox", "h264_qsv", "h264_amf", "h264_mf" }) {
        if (std::find(menu.begin(), menu.end(), std::string(name)) == menu.end()) {
            missing = name;
            break;
        }
    }
    if (!missing) {
        std::printf("  SKIP: this FFmpeg has all the hardware encoders of the list: no project with a missing one is checked\n");
    } else {
        const std::string file = outFile + ".i76.missing.mov";
        std::string error;
        const bool failed = encodeCodecVariant(file, missing, { { "codec", (int)menu.size() } }, &error) != 0;
        expect(failed && (error.find("unavailable codec") != std::string::npos) && (error.find(missing) != std::string::npos),
               std::string("a project saved with ") + missing + " (not in this FFmpeg) fails with an error that names it: \"" + error + "\"");
        std::remove(file.c_str());
    }
    // a project saved with mpeg4 at the index of the last entry of this menu (a hardware encoder, if there is one)
    if (std::find(menu.begin(), menu.end(), std::string("mpeg4")) == menu.end()) {
        std::printf("  SKIP: no mpeg4 encoder in the Codec menu: a saved name over a saved index is not checked\n");
    } else {
        const std::string file = outFile + ".i76.mpeg4.mov";
        std::string error;
        const bool encoded = encodeCodecVariant(file, "mpeg4", { { "codec", (int)menu.size() - 1 } }, &error) == 0;
        const std::string signature = encoded ? videoStreamSignature(file) : error;
        expect(encoded && (signature.rfind("mpeg4 ", 0) == 0),
               "a project saved with mpeg4 at the index of " + menu.back() + " is encoded with mpeg4: " + signature);
        std::remove(file.c_str());
    }
    std::printf(failures ? "  FAIL\n" : "  PASS\n");
    return failures;
}

// #660: the hint of each hardware encoder's Codec menu entry says that it is a hardware encoder, and where it works,
// from the device types of its hw configs (VideoToolbox: macOS, CUDA: NVIDIA, QSV: Intel, AMF: AMD); a software
// encoder's hint does not. The option ID, which a project stores, stays the encoder's name. It uses the encoders of
// this FFmpeg build: without a hardware encoder in the menu, that part is skipped (with a SKIP line).
int testWriteFFmpegEncoderPlatformHints()
{
    std::printf("==== WriteFFmpeg: the hints of the hardware encoders say where they work (issue #660) ====\n");
    OfxPlugin* p = findPlugin("fr.inria.openfx.WriteFFmpeg");
    if (!p) { std::printf("  FAIL: WriteFFmpeg not found\n"); return 1; }
    Effect ctx;
    if (loadAndDescribe(p, ctx, ctx, kOfxImageEffectContextWriter) != 0) { std::printf("  FAIL: load/describe\n"); return 1; }
    int failures = 0;
    Expect expect { failures };
    const auto codec = ctx.params.find("codec");
    if (codec == ctx.params.end()) {
        std::printf("  FAIL: no param codec\n");
        p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
        return 1;
    }
    const auto& props = codec->second.props->props;
    const auto labels = props.find(kOfxParamPropChoiceOption);
    const auto ids = props.find(kOfxParamPropChoiceEnum);
    const auto hints = props.find(kOfxParamPropChoiceLabelOption);
    const size_t n = (labels == props.end()) ? 0 : labels->second.s.size();
    expect((n > 0) && (ids != props.end()) && (ids->second.s.size() == n) && (hints != props.end()) && (hints->second.s.size() == n),
           "the Codec menu has " + std::to_string(n) + " options, each with an ID and a hint");
    if (failures) {
        p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
        return failures;
    }
    const struct { AVHWDeviceType type; const char* platform; } platforms[] = {
        { AV_HWDEVICE_TYPE_VIDEOTOOLBOX, "(macOS only)" }, { AV_HWDEVICE_TYPE_CUDA, "(NVIDIA GPUs only)" },
        { AV_HWDEVICE_TYPE_QSV, "(Intel GPUs only)" }, { AV_HWDEVICE_TYPE_AMF, "(AMD GPUs only)" },
    };
    size_t nHardware = 0;
    size_t nSoftware = 0;
    for (size_t i = 0; i < n; ++i) {
        const std::string& id = ids->second.s[i];
        const std::string& hint = hints->second.s[i];
        const AVCodec* c = avcodec_find_encoder_by_name(encoderOfShortName(id).c_str());
        const bool marked = hint.find("Hardware encoder") != std::string::npos;
        if (!isHardwareEncoder(c)) {
            ++nSoftware;
            if (marked) expect(false, id + " (software) has no hardware hint: \"" + hint + "\"");
            continue;
        }
        ++nHardware;
        expect(marked, id + " (hardware) has a hardware hint: \"" + hint + "\"");
        expect(id == c->name, "the option ID " + id + " is its encoder name (" + c->name + ")");
        const char* platform = nullptr;
        for (int k = 0; const AVCodecHWConfig* config = avcodec_get_hw_config(c, k); ++k) {
            for (const auto& pl : platforms) {
                if (!platform && (pl.type == config->device_type)) platform = pl.platform;
            }
        }
        if (platform) expect(hint.find(platform) != std::string::npos, id + " says " + platform);
        // #668: a VideoToolbox encoder that lists a pixel format with alpha, of a codec whose decoder has layers (the
        // alpha is a layer: HEVC), says it may write none in a VM
        const void* fmts = nullptr;
        int nFmts = 0;
        bool listsAlpha = false;
        if (avcodec_get_supported_config(nullptr, c, AV_CODEC_CONFIG_PIX_FORMAT, 0, &fmts, &nFmts) >= 0) {
            for (int k = 0; k < nFmts; ++k) {
                const AVPixFmtDescriptor* d = av_pix_fmt_desc_get(static_cast<const AVPixelFormat*>(fmts)[k]);
                listsAlpha = listsAlpha || (d && (d->flags & AV_PIX_FMT_FLAG_ALPHA));
            }
        }
        const bool vmNote = hint.find("In a macOS virtual machine, it may write no alpha.") != std::string::npos;
        bool layered = false;
        if (const AVCodec* dec = avcodec_find_decoder(c->id)) {
            AVCodecContext* dctx = avcodec_alloc_context3(dec);
            layered = dctx && OFX::FFmpeg::decoderLayers(dctx);
            avcodec_free_context(&dctx);
        }
        const bool wantVmNote = platform && (std::string(platform) == "(macOS only)") && listsAlpha && layered;
        expect(vmNote == wantVmNote, id + (wantVmNote ? " says" : " does not say") + " that it may write no alpha in a VM");
    }
    expect(nSoftware > 0, std::to_string(nSoftware) + " software encoders have no hardware hint");
    if (!nHardware) {
        std::printf("  SKIP: no hardware encoder in this FFmpeg's Codec menu: the hardware hints are not checked\n");
    }
    p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
    std::printf(failures ? "  FAIL\n" : "  PASS\n");
    return failures;
}

// The pixel formats that the encoder lists (avcodec_get_supported_config()), terminated by AV_PIX_FMT_NONE, or nullptr.
const AVPixelFormat* supportedPixelFormatsOf(const AVCodec* c)
{
    const void* configs = nullptr;
    int n = 0;
    if (!c || (avcodec_get_supported_config(nullptr, c, AV_CODEC_CONFIG_PIX_FORMAT, 0, &configs, &n) < 0)) return nullptr;
    return static_cast<const AVPixelFormat*>(configs);
}

// #76: whether the encoder opens with these options (space-separated key=value) by a bare avcodec_open2() at 320x240,
// with one of its system-memory pixel formats.
bool encoderOpensBare(const AVCodec* c, const std::string& options)
{
    const void* configs = nullptr;
    int n = 0;
    if (!c || (avcodec_get_supported_config(nullptr, c, AV_CODEC_CONFIG_PIX_FORMAT, 0, &configs, &n) < 0) || !configs) return false;
    for (const AVPixelFormat* f = static_cast<const AVPixelFormat*>(configs); *f != AV_PIX_FMT_NONE; ++f) {
        const AVPixFmtDescriptor* d = av_pix_fmt_desc_get(*f);
        if (!d || (d->flags & AV_PIX_FMT_FLAG_HWACCEL)) continue;
        AVCodecContext* ctx = avcodec_alloc_context3(c);
        if (!ctx) return false;
        ctx->width = 320;
        ctx->height = 240;
        ctx->pix_fmt = *f;
        ctx->time_base = av_make_q(1, 25);
        ctx->framerate = av_make_q(25, 1);
        AVDictionary* dict = nullptr;
        av_dict_parse_string(&dict, options.c_str(), "=", " ", 0);
        const int level = av_log_get_level();
        av_log_set_level(AV_LOG_QUIET);
        const bool opens = avcodec_open2(ctx, c, &dict) >= 0;
        av_log_set_level(level);
        av_dict_free(&dict);
        avcodec_free_context(&ctx);
        if (opens) return true;
    }
    return false;
}

// #76: the Codec Options that make a VideoToolbox encoder open on this computer, by a bare avcodec_open2() (not through
// WriteFFmpeg, so that a WriteFFmpeg regression fails the test instead of skipping it), with each of its system-memory
// pixel formats at 320x240: "" if the hardware encoder opens, "require_sw=1" if only Apple's software encoder does
// (videotoolboxenc.c n9.0.2 :1698-1708 and :2776-2779: by default FFmpeg requires the hardware encoder, which a VM such
// as the CI runners has not), or nullopt if neither opens. With $OFX_IO_TEST_VT_REQUIRE_SW set, only require_sw=1 is
// tried, to run the path of the CI runners on a Mac that has the hardware encoders. The extra options are given to the
// bare open too (e.g. the quality mode), and are not part of the result.
std::optional<std::string> videoToolboxOpenOptions(const AVCodec* c, const std::string& extraOptions = std::string())
{
    const bool softwareOnly = std::getenv("OFX_IO_TEST_VT_REQUIRE_SW") != nullptr;
    for (const char* options : { "", "require_sw=1" }) {
        if (softwareOnly && !*options) continue;
        if (encoderOpensBare(c, std::string(options) + " " + extraOptions)) return std::string(options);
    }
    return std::nullopt;
}

// #650: the error text of an FFmpeg error code (av_err2str() is a C compound literal).
std::string ffmpegError(int error)
{
    char buf[AV_ERROR_MAX_STRING_SIZE] = {};
    av_strerror(error, buf, sizeof(buf));
    return buf;
}

// #650: encodes one black frame of the open encoder enc (its size and pixel format) and flushes it: the packets, or
// an error text.
std::string encodeOneFrame(AVCodecContext* enc, std::vector<AVPacket*>* packets)
{
    AVFrame* frame = av_frame_alloc();
    AVPacket* pkt = av_packet_alloc();
    std::string error;
    int ret = 0;
    if (!frame || !pkt) {
        error = "out of memory";
    } else {
        frame->width = enc->width;
        frame->height = enc->height;
        frame->format = enc->pix_fmt;
        frame->pts = 0;
        if ((ret = av_frame_get_buffer(frame, 0)) < 0) error = "av_frame_get_buffer(): " + ffmpegError(ret);
    }
    if (error.empty()) {
        ptrdiff_t linesizes[4] = {};
        for (int i = 0; i < 4; ++i) linesizes[i] = frame->linesize[i];
        if ((ret = av_image_fill_black(frame->data, linesizes, enc->pix_fmt, AVCOL_RANGE_MPEG, enc->width, enc->height)) < 0) {
            error = "av_image_fill_black(): " + ffmpegError(ret);
        } else if (((ret = avcodec_send_frame(enc, frame)) < 0) || ((ret = avcodec_send_frame(enc, nullptr)) < 0)) {
            error = "avcodec_send_frame(): " + ffmpegError(ret);
        }
    }
    while (error.empty() && ((ret = avcodec_receive_packet(enc, pkt)) >= 0)) {
        packets->push_back(av_packet_clone(pkt));
        av_packet_unref(pkt);
    }
    if (error.empty() && (ret != AVERROR_EOF)) error = "avcodec_receive_packet(): " + ffmpegError(ret);
    av_packet_free(&pkt);
    av_frame_free(&frame);
    return error;
}

// #650: decodes the packets with the open decoder dec: the pixel format of its first frame, or AV_PIX_FMT_NONE and an
// error text.
AVPixelFormat decodeFirstFrame(AVCodecContext* dec, const std::vector<AVPacket*>& packets, std::string* error)
{
    AVFrame* frame = av_frame_alloc();
    AVPixelFormat format = AV_PIX_FMT_NONE;
    auto receive = [&]() {
        while ((format == AV_PIX_FMT_NONE) && (avcodec_receive_frame(dec, frame) >= 0)) {
            format = AVPixelFormat(frame->format);
            av_frame_unref(frame);
        }
    };
    for (size_t i = 0; frame && error->empty() && (i <= packets.size()); ++i) {
        const int ret = avcodec_send_packet(dec, (i < packets.size()) ? packets[i] : nullptr); // (then the flush)
        if (ret < 0) *error = "avcodec_send_packet(): " + ffmpegError(ret);
        receive();
    }
    if (error->empty() && (format == AV_PIX_FMT_NONE)) {
        *error = "the decoder output no frame (" + std::to_string(packets.size()) + " packet(s))";
    }
    av_frame_free(&frame);
    return format;
}

// #650: the probe of whether this computer's encoder writes an alpha layer (videoToolboxAlphaProbe()).
struct AlphaProbe {
    std::string error;  // why the probe could not tell, else empty
    bool alpha = false; // the decoded frame has an alpha plane
    std::string detail; // the pixel formats, and the layers of the extradata (FFmpeg::decoderLayers())
};

// #650: whether this computer's encoder c, opened with the Codec Options options (space-separated key=value) and
// alpha_quality=0.5, writes an alpha layer: one frame of the first of its Y'CbCr system-memory pixel formats with alpha
// that it opens with (as WriteFFmpeg, which gives the hardware encoders Y'CbCr only: hevc_videotoolbox's ayuv, not its
// bgra), encoded after a bare avcodec_open2() at 320x240 with a global header (as for the mov muxer), then decoded by
// FFmpeg's decoder with ReadFFmpeg's choice of pixel format (FFmpeg::firstSoftwarePixelFormat(): FFmpeg 8's default
// choice drops the alpha layer), whose frames have an alpha plane if the stream has an alpha layer. This does not go
// through WriteFFmpeg, so that a WriteFFmpeg regression fails the test instead of skipping it. The paravirtualized
// HEVC encoder of a macOS CI runner (a virtual machine) may write no alpha layer, with no error, depending on the
// runner (its image or its host): on macos-15-arm64 image 20261207.0585.1 (Hosted Compute Agent 20261111.635, weekly
// run 49009912248) it wrote none, on image 20261215.0602.1 (agent 20261207.648, weekly run 50470152845: no SKIP line)
// it wrote it; $OFX_IO_TEST_VT_NO_ALPHA makes hevc_videotoolbox write none everywhere (see avcodec_open2() above). The
// detail has the layers that the decoder finds in the extradata, which do not tell whether the alpha is written: in
// run 49009912248, the encoder listed 2 layers there, and wrote frames without alpha (#668), so WriteFFmpeg's warning
// depends on the decoded first packet, as this probe does.
AlphaProbe videoToolboxAlphaProbe(const AVCodec* c, const std::string& options)
{
    AlphaProbe probe;
    const AVCodec* decoder = c ? avcodec_find_decoder(c->id) : nullptr;
    if (!decoder) return AlphaProbe { "no decoder" };
    for (const AVPixelFormat* f = supportedPixelFormatsOf(c); f && (*f != AV_PIX_FMT_NONE); ++f) {
        const AVPixFmtDescriptor* d = av_pix_fmt_desc_get(*f);
        if (!d || !(d->flags & AV_PIX_FMT_FLAG_ALPHA) || (d->flags & (AV_PIX_FMT_FLAG_HWACCEL | AV_PIX_FMT_FLAG_RGB))) continue;
        AVCodecContext* enc = avcodec_alloc_context3(c);
        if (!enc) return AlphaProbe { "avcodec_alloc_context3() failed" };
        enc->width = 320;
        enc->height = 240;
        enc->pix_fmt = *f;
        enc->time_base = av_make_q(1, 25);
        enc->framerate = av_make_q(25, 1);
        enc->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
        AVDictionary* dict = nullptr;
        av_dict_parse_string(&dict, (options + " alpha_quality=0.5").c_str(), "=", " ", 0);
        const int level = av_log_get_level();
        av_log_set_level(AV_LOG_QUIET);
        const bool opened = avcodec_open2(enc, c, &dict) >= 0;
        av_log_set_level(level);
        av_dict_free(&dict);
        if (!opened) {
            avcodec_free_context(&enc);
            continue;
        }
        std::vector<AVPacket*> packets;
        probe.error = encodeOneFrame(enc, &packets);
        AVCodecContext* dec = avcodec_alloc_context3(decoder);
        AVCodecParameters* par = avcodec_parameters_alloc();
        if (dec) {
            dec->get_format = OFX::FFmpeg::firstSoftwarePixelFormat; // (as ReadFFmpeg: the format with alpha, #642)
        }
        int ret = 0;
        if (probe.error.empty()
            && (!dec || !par || ((ret = avcodec_parameters_from_context(par, enc)) < 0) || ((ret = avcodec_parameters_to_context(dec, par)) < 0)
                || ((ret = avcodec_open2(dec, decoder, nullptr)) < 0))) {
            probe.error = "the decoder does not open: " + ffmpegError(ret);
        }
        if (probe.error.empty()) {
            const std::optional<unsigned> layers = OFX::FFmpeg::decoderLayers(dec);
            const AVPixelFormat decoded = decodeFirstFrame(dec, packets, &probe.error);
            const char* name = av_get_pix_fmt_name(decoded);
            probe.alpha = OFX::FFmpeg::pixelFormatAlpha(decoded);
            probe.detail = std::string("given ") + d->name + ", it writes frames that FFmpeg decodes to " + (name ? name : "?") + ", and "
                + (layers ? std::to_string(*layers) : std::string("no")) + " layers in the extradata";
        }
        if (!probe.error.empty()) probe.error = std::string("given ") + d->name + ": " + probe.error;
        for (AVPacket*& p : packets) av_packet_free(&p);
        avcodec_parameters_free(&par);
        avcodec_free_context(&dec);
        avcodec_free_context(&enc);
        return probe;
    }
    return AlphaProbe { "it opens with no Y'CbCr pixel format with alpha" };
}

// #76: the movies of the hardware encoder tests: kPatternN frames of kPatternW x kPatternH of colorPattern() (with its
// alpha ramp if alpha), and their PSNR read back by ReadFFmpeg.
constexpr int kPatternW = 320, kPatternH = 240, kPatternN = 5;

// Encodes the pattern with the encoder of the Codec menu entry, the Codec Options and the int params (Bitrate 0 if
// bitrateZero); returns 0 on success, else 1 and the persistent error in *error. *warning gets the persistent warning
// after the render.
int encodePattern(const std::string& file, const std::string& encoder, const std::string& codecOptions,
                  const std::vector<std::pair<std::string, int>>& ints, bool bitrateZero, bool alpha, std::string* error,
                  std::string* warning)
{
    const int W = kPatternW, H = kPatternH, N = kPatternN;
    WriterParams wp;
    wp.strings = { { "codecShortName", encoder }, { "codecOptions", codecOptions } };
    wp.ints = ints;
    wp.ints.push_back({ "inputPremult", 2 }); // unpremultiplied: the pattern is written as is
    if (alpha) wp.ints.push_back({ "enableAlpha", 1 });
    if (bitrateZero) wp.doubles = { { "bitrateMbps", 0. } };
    WriterSession s;
    if (s.create(file, W, H, N, wp)) {
        *error = "cannot create the instance";
        return 1;
    }
    bool succeeded = ok(s.begin(N));
    for (int t = 1; succeeded && (t <= N); ++t) {
        float* rgba = s.sourcePixels();
        for (int r = 0; r < H; ++r) {
            for (int x = 0; x < W; ++x) colorPattern(x, r, t, W, H, alpha, &rgba[((size_t)r * W + x) * 4]);
        }
        succeeded = ok(s.render(t));
    }
    succeeded = ok(s.end(N)) && succeeded;
    {
        std::lock_guard<std::mutex> lock(gMessagesMutex);
        *warning = gPersistentWarning;
    }
    if (!succeeded) {
        *error = persistentError();
        std::replace(error->begin(), error->end(), '\n', ' ');
    }
    return succeeded ? 0 : 1;
}

// The PSNR of the RGB of the movie's frames, read by ReadFFmpeg, against colorPattern(), or -1 if it can not be read.
// With alpha, that of the alpha of its RGBA output, unpremultiplied, against the alpha ramp of colorPattern() (ReadFFmpeg
// gives an opaque alpha to a movie without alpha). With rgbaOutput, the RGB of its RGBA output (a movie with alpha, whose
// output ReadFFmpeg makes RGBA).
double patternPsnr(const std::string& file, bool alpha = false, bool rgbaOutput = false)
{
    const int W = kPatternW, H = kPatternH, N = kPatternN;
    const int comps = (alpha || rgbaOutput) ? 4 : 3;
    std::vector<std::vector<float>> frames;
    if (readFFmpegFrames(file, W, H, N, comps == 4, "Auto", &frames) || (frames.size() != (size_t)N)) return -1.;
    double se = 0.;
    size_t n = 0;
    for (int t = 1; t <= N; ++t) {
        const std::vector<float>& f = frames[(size_t)t - 1];
        for (int y = 0; y < H; ++y) {
            for (int x = 0; x < W; ++x) {
                float ref[4];
                colorPattern(x, H - 1 - y, t, W, H, alpha, ref); // row y of the frame (top-down) is row H - 1 - y of the image
                for (int c = alpha ? 3 : 0; c < (alpha ? 4 : 3); ++c) {
                    const double e = (double)f[((size_t)y * W + x) * comps + c] - ref[c];
                    se += e * e;
                    ++n;
                }
            }
        }
    }
    return (se > 0.) ? 10. * std::log10((double)n / se) : 99.;
}

// #76: the message of the Hardware Encoders button of a WriteFFmpeg instance (an mpeg4 one), or "" if it sent none.
std::string hardwareEncodersButtonMessage(const std::string& outFile)
{
    WriterParams wp;
    wp.strings = { { "codecShortName", "mpeg4" } };
    WriterSession s;
    if (s.create(outFile + ".i76.button.mov", kPatternW, kPatternH, 1, wp)) return std::string();
    {
        std::lock_guard<std::mutex> lock(gMessagesMutex);
        gMessages.clear();
    }
    s.instanceChanged(kOfxTypeParameter, "hardwareEncoders");
    std::lock_guard<std::mutex> lock(gMessagesMutex);
    const std::string prefix = std::string(kOfxMessageMessage) + ": ";
    const size_t at = gMessages.find(prefix);
    return (at == std::string::npos) ? std::string() : gMessages.substr(at + prefix.size());
}

// #76: checks the message of the Hardware Encoders button: one line per hardware encoder of the menu, "<name> (<long
// name>): available" or "<name> (<long name>): unavailable: <reason>", in the menu order, then the Software Fallback
// line; available[name], if there, says which it must be. Returns the number of failures.
int checkHardwareEncodersButton(const std::string& outFile, const std::vector<std::string>& menu,
                                const std::map<std::string, bool>& available)
{
    int failures = 0;
    Expect expect { failures };
    const std::string message = hardwareEncodersButtonMessage(outFile);
    std::printf("  Hardware Encoders button:\n%s\n", message.c_str());
    std::vector<std::string> lines;
    for (size_t b = 0; b < message.size();) {
        const size_t e = message.find('\n', b);
        lines.push_back(message.substr(b, (e == std::string::npos ? message.size() : e) - b));
        b = (e == std::string::npos) ? message.size() : e + 1;
    }
    while (!lines.empty() && lines.back().empty()) lines.pop_back();
    std::vector<const AVCodec*> hardware;
    for (const std::string& name : menu) {
        const AVCodec* c = avcodec_find_encoder_by_name(encoderOfShortName(name).c_str());
        if (isHardwareEncoder(c)) hardware.push_back(c);
    }
    if (hardware.empty()) {
        expect((lines.size() == 1) && (lines[0] == "This FFmpeg has no hardware encoder in the Codec menu."), "the button says that there is no hardware encoder");
        return failures;
    }
    const bool counted = lines.size() == hardware.size() + 1;
    expect(counted, std::to_string(hardware.size()) + " encoder lines and the Software Fallback line, got " + std::to_string(lines.size()) + " lines");
    if (!counted) return failures;
    for (size_t i = 0; i < hardware.size(); ++i) {
        const std::string head = std::string(hardware[i]->name) + " (" + (hardware[i]->long_name ? hardware[i]->long_name : "") + "): ";
        const bool isAvailable = lines[i] == head + "available";
        const bool isUnavailable = (lines[i].rfind(head + "unavailable: ", 0) == 0) && (lines[i].size() > head.size() + 13);
        expect(isAvailable || isUnavailable, "line " + std::to_string(i + 1) + " is \"" + head + "available\" or \"" + head + "unavailable: <reason>\"");
        const auto it = available.find(hardware[i]->name);
        if (it != available.end()) {
            expect(isAvailable == it->second, std::string(hardware[i]->name) + " is " + (it->second ? "available" : "unavailable"));
        }
    }
    expect(lines.back().find("Software Fallback") != std::string::npos, "the last line is about Software Fallback");
    return failures;
}

// #76: round trips through the VideoToolbox encoders (h264_videotoolbox, hevc_videotoolbox, prores_videotoolbox), read
// back by ReadFFmpeg: the PSNR of the frames must be at least kMinPsnr. Hardware output is not bit-exact (it depends on
// the device and the macOS version), hence the bound. Each encoder runs with the hardware encoder if it opens, else
// with Apple's software encoder (Codec Options require_sw=1, see videoToolboxOpenOptions()), so that WriteFFmpeg's path
// also runs on the CI runners (VMs); WriteFFmpeg must then encode, or the test fails. Also: h264_videotoolbox and
// hevc_videotoolbox with the quality mode of the Codec param's hint (Bitrate 0, global_quality=65), each where a bare
// open with it succeeds, hardware or software; h264_videotoolbox with Field Order Top Field First (VideoToolbox codes no
// fields: the render succeeds, and the warning says the stream is only marked interlaced); h264_videotoolbox with Alpha
// (no format with alpha: WriteFFmpeg warns that the alpha is dropped); a render that fails to open
// the encoder (a bad Codec Option) gives an error that names the encoder and keeps the previous movie; hevc_videotoolbox with Alpha
// (a Y'CbCr format with alpha, WriteFFmpeg gives hardware encoders no RGB format; without alpha_quality the alpha is
// dropped, and WriteFFmpeg warns, saying "(its default)" only without alpha_quality; with alpha_quality=0.5 it is
// written, with no warning, and ReadFFmpeg reads it back within the PSNR bound; two copies of the alpha stream are two
// RGBA views, and a stream without alpha after it is not a view; where the encoder writes no alpha layer even with
// alpha_quality=0.5, as on the CI runners (#650, videoToolboxAlphaProbe()), a SKIP line says so and WriteFFmpeg must
// warn that the alpha is dropped), and with the RGB Pref. Pixel Coding (a Y'CbCr format; the PSNR bound holds). An encoder that is not in this FFmpeg build, or
// that opens neither way, is skipped with a message; the test is skipped (exit status 77) if none ran.
int testWriteFFmpegVideoToolbox(const std::string& outFile)
{
    std::printf("==== WriteFFmpeg: VideoToolbox round trips (issue #76) ====\n");
    av_log_set_level(AV_LOG_ERROR);
    const double kMinPsnr = 35.; // dB, on the values in [0, 1]
    const std::vector<std::string> menu = codecMenuShortNames(outFile, /*withHardware=*/true);
    std::string lastWarning; // the persistent warning after the last encode()
    auto encode = [&](const std::string& file, const std::string& encoder, const std::string& codecOptions,
                      const std::vector<std::pair<std::string, int>>& ints, bool bitrateZero, bool alpha, std::string* error) {
        return encodePattern(file, encoder, codecOptions, ints, bitrateZero, alpha, error, &lastWarning);
    };
    auto psnr = [](const std::string& file) { return patternPsnr(file); };
    int failures = 0;
    int ran = 0;
    auto checkPsnr = [&](const std::string& label, double p) {
        std::printf("  %s: PSNR %.1f dB (at least %.0f)\n", label.c_str(), p, kMinPsnr);
        if (!(p >= kMinPsnr)) {
            std::printf("  FAIL: %s: PSNR %.1f dB\n", label.c_str(), p);
            ++failures;
        }
    };
    for (const char* encoder : { "h264_videotoolbox", "hevc_videotoolbox", "prores_videotoolbox" }) {
        if (std::find(menu.begin(), menu.end(), std::string(encoder)) == menu.end()) {
            // (an encoder of this FFmpeg build that is not in the menu is not offered, see isHardwareEncoderOffered())
            const AVCodec* c = avcodec_find_encoder_by_name(encoder);
            std::printf("  SKIP: %s is not in the Codec menu (%s)\n", encoder,
                        !c                                             ? "this FFmpeg build has no such encoder"
                        : (c->capabilities & AV_CODEC_CAP_EXPERIMENTAL) ? "this FFmpeg's encoder is experimental"
                        : !takesSystemMemoryFrames(c)                   ? "this FFmpeg's encoder takes no frame in system memory"
                                                                        : "this FFmpeg's encoder is not offered for another reason");
            continue;
        }
        const std::optional<std::string> base = videoToolboxOpenOptions(avcodec_find_encoder_by_name(encoder));
        if (!base) {
            std::printf("  SKIP: %s opens neither with the hardware encoder nor with require_sw=1 on this computer (avcodec_open2())\n", encoder);
            continue;
        }
        const std::string mode = base->empty() ? "hardware encoder" : "software encoder, " + *base;
        const std::string file = outFile + ".i76." + encoder + ".mov";
        std::remove(file.c_str());
        std::string error;
        if (encode(file, encoder, *base, {}, false, false, &error)) {
            std::printf("  FAIL: %s (%s, which avcodec_open2() opens): %s\n", encoder, mode.c_str(), error.c_str());
            ++failures;
            std::remove(file.c_str());
            continue;
        }
        ++ran;
        std::printf("  %s (%s): %s\n", encoder, mode.c_str(), videoStreamSignature(file).c_str());
        checkPsnr(std::string(encoder) + " (" + mode + ")", psnr(file));
        if (std::strcmp(encoder, "prores_videotoolbox") != 0) {
            // the quality mode of the hint of the Codec param, where a bare open with it succeeds
            const std::optional<std::string> qBase = videoToolboxOpenOptions(avcodec_find_encoder_by_name(encoder), "b=0 global_quality=65");
            const std::string qLabel = std::string(encoder) + ", Bitrate 0, global_quality=65";
            const std::string qFile = outFile + ".i76.quality.mov";
            if (!qBase) {
                std::printf("  SKIP: %s: avcodec_open2() opens it neither with the hardware encoder nor with require_sw=1%s\n", qLabel.c_str(),
                            std::getenv("OFX_IO_TEST_VT_REQUIRE_SW") ? " (only require_sw=1 tried: OFX_IO_TEST_VT_REQUIRE_SW)" : "");
            } else if (encode(qFile, encoder, *qBase + " global_quality=65", {}, true, false, &error)) {
                std::printf("  FAIL: %s (%s): %s\n", qLabel.c_str(), qBase->empty() ? "hardware encoder" : qBase->c_str(), error.c_str());
                ++failures;
            } else {
                checkPsnr(qLabel + " (" + (qBase->empty() ? std::string("hardware encoder") : *qBase) + ")", psnr(qFile));
            }
            std::remove(qFile.c_str());
        }
        if (!std::strcmp(encoder, "h264_videotoolbox")) {
            // Field Order Top Field First: field coding is not requested from a hardware encoder, the render succeeds and
            // the warning says that the stream is only marked interlaced
            const std::string iFile = outFile + ".i76.interlaced.mov";
            if (encode(iFile, encoder, *base, { { "fieldOrder", 1 } }, false, false, &error)) {
                std::printf("  FAIL: %s, Top Field First: %s\n", encoder, error.c_str());
                ++failures;
            } else {
                std::printf("  %s, Top Field First: %s, warning \"%s\"\n", encoder, videoStreamSignature(iFile).c_str(), lastWarning.c_str());
                if ((lastWarning.find("only marked interlaced") == std::string::npos) || (lastWarning.find("uses hardware") == std::string::npos)) {
                    std::printf("  FAIL: %s, Top Field First: the warning does not say that the hardware encoder only marks the stream interlaced\n", encoder);
                    ++failures;
                }
                checkPsnr(std::string(encoder) + ", Top Field First", psnr(iFile));
            }
            std::remove(iFile.c_str());
            // Alpha: h264_videotoolbox lists no pixel format with alpha (videotoolboxenc.c n9.1 :2809-2814): the alpha is
            // dropped, and WriteFFmpeg warns
            const std::string aFile = outFile + ".i76.alpha.mov";
            if (encode(aFile, encoder, *base, {}, false, true, &error)) {
                std::printf("  FAIL: %s, Alpha: %s\n", encoder, error.c_str());
                ++failures;
            } else {
                std::printf("  %s, Alpha: %s, warning \"%s\"\n", encoder, videoStreamSignature(aFile).c_str(), lastWarning.c_str());
                if (lastWarning.find("the alpha channel is dropped") == std::string::npos) {
                    std::printf("  FAIL: %s, Alpha: WriteFFmpeg does not warn that the alpha channel is dropped\n", encoder);
                    ++failures;
                }
            }
            std::remove(aFile.c_str());
            // the encoder fails to open: the error names it, and the previous movie is kept. Where it opens without the
            // Codec Options (the device is available), even with Software Fallback (the default); elsewhere (e.g. the CI
            // runners), it would fall back (see below), so Software Fallback is unchecked
            const bool hardwareOpens = encoderOpensBare(avcodec_find_encoder_by_name(encoder), "");
            const std::vector<std::pair<std::string, int>> noFallback = { { "softwareFallback", 0 } };
            const std::string before = videoStreamSignature(file);
            if (!encode(file, encoder, *base + " g=abc", hardwareOpens ? std::vector<std::pair<std::string, int>>() : noFallback, false, false, &error)) {
                std::printf("  FAIL: %s, Codec Options g=abc: the render succeeded\n", encoder);
                ++failures;
            } else {
                const std::string after = videoStreamSignature(file);
                std::printf("  %s, Codec Options g=abc: %s\n", encoder, error.c_str());
                if ((error.find(std::string("Could not open video codec ") + encoder) == std::string::npos)
                    || (error.find("uses hardware") == std::string::npos)) {
                    std::printf("  FAIL: the error does not name the encoder, or does not say that it uses hardware\n");
                    ++failures;
                }
                if (after != before) {
                    std::printf("  FAIL: the previous movie was not kept: %s, then %s\n", before.c_str(), after.c_str());
                    ++failures;
                }
            }
            const std::string fFile = outFile + ".i76.fallback.mov";
            // without the hardware (e.g. on the CI runners), the default settings fall back to software
            if (hardwareOpens) {
                std::printf("  SKIP: %s opens here: the fallback without the hardware is checked by test-writeffmpeg-hardware-fallback\n", encoder);
            } else if (encode(fFile, encoder, "", {}, false, false, &error)) {
                std::printf("  FAIL: %s without the hardware, Software Fallback: %s\n", encoder, error.c_str());
                ++failures;
            } else {
                std::printf("  %s without the hardware, Software Fallback: warning \"%s\"\n", encoder, lastWarning.c_str());
                if (lastWarning.find("encoded with ") == std::string::npos) {
                    std::printf("  FAIL: the warning does not say which encoder replaced %s\n", encoder);
                    ++failures;
                }
                checkPsnr(std::string(encoder) + " without the hardware, Software Fallback", psnr(fFile));
            }
            std::remove(fFile.c_str());
        }
        if (!std::strcmp(encoder, "hevc_videotoolbox")) {
            // Alpha: the alpha is only written with alpha_quality > 0 (videotoolboxenc.c n9.0.2 :528-530, :2877)
            const std::string aFile = outFile + ".i76.alpha.mov";
            const std::string noAlphaFile = outFile + ".i76.noalpha.mov"; // (written with alpha_quality=0)
            // #650: and only where this computer's encoder writes an alpha layer (not every CI runner's
            // paravirtualized one, see videoToolboxAlphaProbe()); elsewhere, WriteFFmpeg must warn that the alpha is
            // dropped. With $OFX_IO_TEST_VT_NO_ALPHA (test-writeffmpeg-videotoolbox-no-alpha), the probe must find no
            // alpha
            const AlphaProbe probe = videoToolboxAlphaProbe(avcodec_find_encoder_by_name(encoder), *base);
            const bool alphaMissing = probe.error.empty() && !probe.alpha;
            if (!probe.error.empty()) {
                std::printf("  FAIL: %s, the alpha_quality=0.5 probe: %s\n", encoder, probe.error.c_str());
                ++failures;
            } else if (alphaMissing && std::getenv("OFX_IO_TEST_VT_NO_ALPHA")) {
                // (not a skip: no alpha layer is what this variant forces, and its checks run)
                std::printf("  %s: no alpha layer, as forced by $OFX_IO_TEST_VT_NO_ALPHA (alpha_quality=0) (%s): only WriteFFmpeg's "
                            "warning that the alpha channel is dropped is checked\n",
                            encoder, probe.detail.c_str());
            } else if (alphaMissing) {
                std::printf("  SKIP: %s writes no alpha layer on this computer with alpha_quality=0.5 (%s): its alpha and the views are "
                            "not checked, only WriteFFmpeg's warning that the alpha channel is dropped\n",
                            encoder, probe.detail.c_str());
            } else {
                std::printf("  %s, alpha_quality=0.5 probe: %s\n", encoder, probe.detail.c_str());
            }
            if (std::getenv("OFX_IO_TEST_VT_NO_ALPHA") && !alphaMissing) {
                std::printf("  FAIL: %s: OFX_IO_TEST_VT_NO_ALPHA is set, but the probe does not find the alpha dropped\n", encoder);
                ++failures;
            }
            for (const char* alphaOptions : { "", "alpha_quality=0", "alpha_quality=0.5" }) {
                const bool alphaWanted = !std::strcmp(alphaOptions, "alpha_quality=0.5") && !alphaMissing;
                const std::string label = std::string(encoder) + ", Alpha" + (*alphaOptions ? std::string(", ") + alphaOptions : std::string());
                if (encode(aFile, encoder, *base + " " + alphaOptions, {}, false, true, &error)) {
                    std::printf("  FAIL: %s: %s\n", label.c_str(), error.c_str());
                    ++failures;
                    continue;
                }
                // FFmpeg's decoder tells whether the alpha is written (its frames then have an alpha plane: the alpha is a
                // second layer, which the stream's pixel format does not show), and ReadFFmpeg must read it back
                bool alphaWritten = false;
                decodeFrames(aFile, [&](const AVFrame* frame, int) {
                    const AVPixFmtDescriptor* d = av_pix_fmt_desc_get((AVPixelFormat)frame->format);
                    alphaWritten = alphaWritten || (d && (d->flags & AV_PIX_FMT_FLAG_ALPHA));
                });
                std::printf("  %s: %s, alpha %s, warning \"%s\"\n", label.c_str(), videoStreamSignature(aFile).c_str(), alphaWritten ? "written" : "not written",
                            lastWarning.c_str());
                checkPsnr(label, patternPsnr(aFile, false, alphaWritten));
                if (alphaWritten != alphaWanted) {
                    std::printf("  FAIL: %s: the alpha is %s\n", label.c_str(), alphaWritten ? "written" : "not written");
                    ++failures;
                }
                // WriteFFmpeg warns that the alpha is dropped where it is not written
                const bool warned = lastWarning.find("the alpha channel is dropped") != std::string::npos;
                if (warned == alphaWritten) {
                    std::printf("  FAIL: %s: the alpha is %s, and WriteFFmpeg %s that it is dropped\n", label.c_str(), alphaWritten ? "written" : "not written",
                                warned ? "warns" : "does not warn");
                    ++failures;
                }
                // "(its default)" only where the Codec Options do not set alpha_quality
                if (warned && ((lastWarning.find("(its default)") != std::string::npos) != !*alphaOptions)) {
                    std::printf("  FAIL: %s: the warning %s \"(its default)\"\n", label.c_str(), *alphaOptions ? "says" : "does not say");
                    ++failures;
                }
                if (!alphaWanted && *alphaOptions) {
                    std::rename(aFile.c_str(), noAlphaFile.c_str()); // (for the views below)
                }
                if (alphaWritten) {
                    // ReadFFmpeg reads the alpha layer (the alpha PSNR)
                    checkPsnr(label + ", alpha read by ReadFFmpeg", patternPsnr(aFile, true));
                }
            }
            // The views (one video stream each) of movies whose first stream has an alpha layer: two copies of the
            // alpha stream are two RGBA views (each opens without alpha, and its probe finds the alpha layer), and the
            // stream without alpha after it is not a view (it decodes to another output pixel format). The ffmpeg CLI
            // copies the streams.
            for (const bool twoAlpha : { true, false }) {
                if (alphaMissing) break; // (no stream with an alpha layer: see the SKIP line above)
                const std::string vFile = outFile + (twoAlpha ? ".i76.views-alpha.mov" : ".i76.views-mixed.mov");
                const std::string second = twoAlpha ? aFile : noAlphaFile;
                const std::string cmd = "ffmpeg -y -loglevel error -i \"" + aFile + "\" -i \"" + second + "\" -map 0:v -map 1:v -c copy \"" + vFile + "\"";
                const char* what = twoAlpha ? "two streams with an alpha layer" : "a stream with an alpha layer, then one without";
                if (std::system(cmd.c_str()) != 0) {
                    std::printf("  FAIL: %s: %s\n", what, cmd.c_str());
                    ++failures;
                    continue;
                }
                const unsigned expected = twoAlpha ? 2 : 1;
                FFmpegFile movie(vFile);
                std::printf("  %s, %s: %u view(s), %d components\n", encoder, what, movie.getNbStreams(), movie.getNumberOfComponents());
                if ((movie.getNbStreams() != expected) || (movie.getNumberOfComponents() != 4)) {
                    std::printf("  FAIL: %s: ReadFFmpeg must read %u RGBA view(s)\n", what, expected);
                    ++failures;
                }
                std::remove(vFile.c_str());
            }
            std::remove(aFile.c_str());
            std::remove(noAlphaFile.c_str());
            // RGB Pref. Pixel Coding (3): an RGB pixel format, which the encoder converts to Y'CbCr
            const std::string rgbFile = outFile + ".i76.rgb.mov";
            if (encode(rgbFile, encoder, *base, { { "prefPixelCoding", 3 } }, false, false, &error)) {
                std::printf("  FAIL: %s, RGB Pref. Pixel Coding: %s\n", encoder, error.c_str());
                ++failures;
            } else {
                std::printf("  %s, RGB Pref. Pixel Coding: %s\n", encoder, videoStreamSignature(rgbFile).c_str());
                checkPsnr(std::string(encoder) + ", RGB Pref. Pixel Coding", psnr(rgbFile));
            }
            std::remove(rgbFile.c_str());
        }
        std::remove(file.c_str());
    }
    {
        // the Hardware Encoders button: the VideoToolbox encoders are available where they open without options
        std::map<std::string, bool> available;
        for (const char* encoder : { "h264_videotoolbox", "hevc_videotoolbox", "prores_videotoolbox" }) {
            if (std::find(menu.begin(), menu.end(), std::string(encoder)) != menu.end()) {
                available[encoder] = encoderOpensBare(avcodec_find_encoder_by_name(encoder), "");
            }
        }
        failures += checkHardwareEncodersButton(outFile, menu, available);
    }
    if (failures) return failures;
    if (!ran) {
        std::printf("  SKIPPED: no VideoToolbox encoder of the Codec menu opens here, even with require_sw=1\n");
        std::exit(77); // as testWriteFFmpegSelectedEncoder(): main() returns 1 for any non-zero result
    }
    std::printf("  PASS (%d encoders)\n", ran);
    return 0;
}

// #76: Software Fallback, with the hardware encoders of the Codec menu that do not open: made to fail
// ($OFX_IO_TEST_FAIL_OPEN_ENCODERS, see avcodec_open2() above), or on Windows the ones that fail without a device (the
// CI runners have none). It runs wherever the FFmpeg build has a hardware H.264 encoder (the CI builds have NVENC, QSV
// or AMF ones, macOS has VideoToolbox); HEVC and ProRes are checked where it has hardware encoders of them.
// - The probe of the selected encoder: a persistent warning says that it does not open without the Codec Options, and
//   what renders do (fall back, or fail when Software Fallback is unchecked); it goes when another codec is selected.
// - Software Fallback checked (the default): the render succeeds with the first software encoder of the same codec in
//   the Codec menu, in a format of the chroma subsampling, bit depth and alpha of the hardware encoder's format (the
//   Info's): e.g. h264_videotoolbox's nv12 gives libx264 yuv420p, H.264 High, and hevc_videotoolbox at 10 bits gives
//   libx265 yuv420p10le (HEVC Main 10) from p010 with the Pref. 4:2:0, and yuv422p10le from p210 with the default
//   4:2:2. Its warning names both, no error is set before it, and the movie reads back (PSNR bound). With Codec
//   Options that the software encoder would refuse (g=abc), it gets none of them. ProRes falls back to the prores_ks
//   entry of the hardware encoder's profile (#637): by default (auto, 4:2:2 here) ProRes 422, and with the Codec
//   Options profile=hq and profile=4444, HQ and 4444; the warning names prores_ks.
// - Unchecked: the render fails with the error that names the hardware encoder, and the previous movie is kept.
// - The Hardware Encoders button reports them unavailable, and every hardware encoder of the menu in the expected form.
int testWriteFFmpegHardwareFallback(const std::string& outFile)
{
    std::printf("==== WriteFFmpeg: Software Fallback of the hardware encoders (issue #76) ====\n");
    av_log_set_level(AV_LOG_ERROR);
    int failures = 0;
    Expect expect { failures };
    const double kMinPsnr = 35.; // dB, as testWriteFFmpegVideoToolbox()
    const AVCodecID ids[] = { AV_CODEC_ID_H264, AV_CODEC_ID_HEVC, AV_CODEC_ID_PRORES };
    // The hardware encoders of these codecs fail to open from the start: WriteFFmpeg probes an encoder once per process,
    // and codecMenuShortNames() selects each entry of the menu. setenv() is not thread-safe (C++ Core Guidelines CP.2):
    // it is called here, before any instance or render thread exists, and the variable is left set until the end.
    std::string forced;
    if (kCanFailEncoderOpen) {
        void* it = nullptr;
        while (const AVCodec* c = av_codec_iterate(&it)) {
            if (av_codec_is_encoder(c) && isHardwareEncoder(c) && std::count(std::begin(ids), std::end(ids), c->id)) {
                forced += std::string(forced.empty() ? "" : ",") + c->name;
            }
        }
#ifndef _WIN32
        setenv("OFX_IO_TEST_FAIL_OPEN_ENCODERS", forced.c_str(), 1);
#endif
        std::printf("  OFX_IO_TEST_FAIL_OPEN_ENCODERS=%s\n", forced.c_str());
    }
    const std::vector<std::string> menu = codecMenuShortNames(outFile, /*withHardware=*/true);
    // the first hardware encoder of the menu of the codec that does not open, and the encoder it must fall back to (as
    // WriteFFmpeg's softwareFallbackEncoder(): the first entry of the menu that is a software encoder of the codec by its
    // own name)
    auto hardwareOf = [&](AVCodecID id) -> const AVCodec* {
        for (const std::string& name : menu) {
            const AVCodec* c = avcodec_find_encoder_by_name(encoderOfShortName(name).c_str());
            if (isHardwareEncoder(c) && (c->id == id) && (kCanFailEncoderOpen || !encoderOpensBare(c, ""))) return c;
        }
        return nullptr;
    };
    auto fallbackOf = [&](AVCodecID id) -> const AVCodec* {
        for (const std::string& name : menu) {
            const std::string encoder = encoderOfShortName(name);
            // (ProRes: prores_ks's profile entries, #637)
            if ((encoder != name) && (id != AV_CODEC_ID_PRORES)) continue;
            const AVCodec* c = avcodec_find_encoder_by_name(encoder.c_str());
            if (c && (c->id == id) && !isHardwareEncoder(c) && !(c->capabilities & AV_CODEC_CAP_EXPERIMENTAL)) return c;
        }
        return nullptr;
    };
    auto persistentWarning = [] {
        std::lock_guard<std::mutex> lock(gMessagesMutex);
        return gPersistentWarning;
    };
    const AVCodec* h264 = hardwareOf(AV_CODEC_ID_H264);
    if (!h264 || !fallbackOf(AV_CODEC_ID_H264)) {
        failures += checkHardwareEncodersButton(outFile, menu, {});
        std::printf("  SKIPPED: %s\n", !h264 ? (kCanFailEncoderOpen ? "no hardware H.264 encoder in the Codec menu" : "no hardware H.264 encoder of the Codec menu fails to open here")
                                             : "no software H.264 encoder in the Codec menu");
        if (failures) return failures;
        std::exit(77); // as testWriteFFmpegVideoToolbox()
    }
    {
        // the warning of the probe, when the encoder is selected, and when it is not any more
        const std::string unusable = std::string(h264->name) + " does not open on this computer without Codec Options";
        WriterParams wp;
        wp.strings = { { "codecShortName", h264->name } };
        WriterSession s;
        if (s.create(outFile + ".i76.probe.mov", kPatternW, kPatternH, 1, wp)) return failures + 1;
        std::string warning = persistentWarning();
        expect((warning.find(unusable) != std::string::npos) && (warning.find(std::string("the movie is encoded with ") + fallbackOf(AV_CODEC_ID_H264)->name) != std::string::npos),
               "selected, it is reported, with the fallback: \"" + warning + "\"");
        s.setInt("softwareFallback", 0);
        s.instanceChanged(kOfxTypeParameter, "softwareFallback");
        warning = persistentWarning();
        expect((warning.find(unusable) != std::string::npos) && (warning.find("the render fails") != std::string::npos),
               "without Software Fallback, the render fails: \"" + warning + "\"");
        const auto mpeg4 = std::find(menu.begin(), menu.end(), std::string("mpeg4"));
        if (mpeg4 == menu.end()) {
            std::printf("  SKIP: no mpeg4 in the Codec menu: the warning after another codec is selected is not checked\n");
        } else {
            s.setInt("codec", (int)(mpeg4 - menu.begin()));
            s.instanceChanged(kOfxTypeParameter, "codec");
            warning = persistentWarning();
            expect(warning.find(unusable) == std::string::npos, "with mpeg4 selected, the warning is gone: \"" + warning + "\"");
        }
    }
    const std::string file = outFile + ".i76.fallback.mov";
    std::map<std::string, bool> available;
    struct Case {
        AVCodecID id;
        const char* codecOptions;
        int prefBitDepth; // 0: 8 bits, 1: 10 bits
        int prefPixelCoding; // 0: 4:2:0, 1: 4:2:2 (the default)
        int proresProfile = -1; // ProRes: the profile that the fallback must write (AV_PROFILE_PRORES_*)
    };
    const Case cases[] = { { AV_CODEC_ID_H264, "", 0, 1 }, { AV_CODEC_ID_H264, "g=abc", 0, 1 }, { AV_CODEC_ID_H264, "", 0, 0 }, { AV_CODEC_ID_HEVC, "", 1, 1 },
                           { AV_CODEC_ID_HEVC, "", 1, 0 }, { AV_CODEC_ID_PRORES, "", 1, 1, AV_PROFILE_PRORES_STANDARD },
                           { AV_CODEC_ID_PRORES, "profile=hq", 1, 1, AV_PROFILE_PRORES_HQ }, { AV_CODEC_ID_PRORES, "profile=4444", 1, 1, AV_PROFILE_PRORES_4444 } };
    for (const Case& c : cases) {
        const AVCodec* hw = hardwareOf(c.id);
        const char* codecName = avcodec_get_name(c.id);
        const std::string settings = (*c.codecOptions ? std::string("Codec Options ") + c.codecOptions + ", " : std::string())
            + (c.prefBitDepth ? "10" : "8") + " bits, Pref. " + (c.prefPixelCoding ? "4:2:2" : "4:2:0");
        if (!hw) {
            std::printf("  SKIP: %s, %s: no hardware %s encoder %s\n", codecName, settings.c_str(), codecName,
                        kCanFailEncoderOpen ? "in the Codec menu" : "of the Codec menu fails to open here");
            continue;
        }
        available[hw->name] = false;
        const AVCodec* expected = fallbackOf(c.id);
        const std::string label = std::string(hw->name) + ", " + settings;
        std::remove(file.c_str());
        // the coding that the hardware encoder would write: of its system-memory Y'CbCr formats without alpha, the one
        // of the Pref. chroma subsampling and bit depth, or else the coding that all of those of the Pref. bit depth have
        // (or of all of them, if none has it: h264_videotoolbox's nv12 and yuv420p, h264_amf's nv12 and yuv420p besides
        // its p010), or nullptr if it can not be told (the Info's label, pix_fmt_name_canonical(), can not be parsed
        // back: e.g. NV12)
        const AVPixFmtDescriptor* hd = nullptr;
        {
            const int prefDepth = c.prefBitDepth ? 10 : 8;
            std::vector<const AVPixFmtDescriptor*> formats;
            for (const AVPixelFormat* f = supportedPixelFormatsOf(hw); f && (*f != AV_PIX_FMT_NONE); ++f) {
                const AVPixFmtDescriptor* d = av_pix_fmt_desc_get(*f);
                if (d && !(d->flags & (AV_PIX_FMT_FLAG_HWACCEL | AV_PIX_FMT_FLAG_RGB | AV_PIX_FMT_FLAG_ALPHA))) formats.push_back(d);
            }
            for (const AVPixFmtDescriptor* d : formats) {
                if (!hd && (d->log2_chroma_w == 1) && (d->log2_chroma_h == (c.prefPixelCoding ? 0 : 1)) && (d->comp[0].depth == prefDepth)) hd = d;
            }
            const bool hasPrefDepth = std::any_of(formats.begin(), formats.end(), [&](const AVPixFmtDescriptor* d) { return d->comp[0].depth == prefDepth; });
            const AVPixFmtDescriptor* only = nullptr;
            bool several = false;
            for (const AVPixFmtDescriptor* d : formats) {
                if (hasPrefDepth && (d->comp[0].depth != prefDepth)) continue;
                several = several || (only && ((only->log2_chroma_w != d->log2_chroma_w) || (only->log2_chroma_h != d->log2_chroma_h) || (only->comp[0].depth != d->comp[0].depth)));
                only = only ? only : d;
            }
            if (!hd && !several) hd = only;
        }
        if ((c.proresProfile >= 0) || !expected) {
            // selected, the warning names the fallback (ProRes: prores_ks, #637), or says that there is none
            WriterParams wp;
            wp.strings = { { "codecShortName", hw->name } };
            WriterSession s;
            if (s.create(file, kPatternW, kPatternH, 1, wp)) return failures + 1;
            const std::string probeWarning = persistentWarning();
            const std::string said = expected ? std::string("the movie is encoded with ") + expected->name + " "
                                              : std::string("the Codec menu has no software encoder of ") + codecName + " to fall back to";
            expect(probeWarning.find(said) != std::string::npos, label + ": selected, the warning says \"" + said + "\": \"" + probeWarning + "\"");
        }
        {
            std::lock_guard<std::mutex> lock(gMessagesMutex);
            gMessages.clear();
        }
        std::string error, warning;
        const bool encoded = encodePattern(file, hw->name, c.codecOptions, { { "prefBitDepth", c.prefBitDepth }, { "prefPixelCoding", c.prefPixelCoding } }, false, false, &error, &warning) == 0;
        if (!expected) {
            expect(!encoded && (error.find(std::string("Could not open video codec ") + hw->name) != std::string::npos),
                   label + ": no software " + codecName + " encoder in the Codec menu, the render fails with the error: \"" + error + "\"");
            continue;
        }
        expect(encoded, label + ", Software Fallback: the render succeeds" + (encoded ? std::string() : ": " + error));
        if (!encoded) continue;
        std::string messages;
        {
            std::lock_guard<std::mutex> lock(gMessagesMutex);
            messages = gMessages;
        }
        const std::string signature = videoStreamSignature(file);
        std::printf("  %s: %s, warning \"%s\"\n", label.c_str(), signature.c_str(), warning.c_str());
        expect((warning.find(std::string(hw->name) + " does not open on this computer (") != std::string::npos)
                   && (warning.find(std::string("encoded with ") + expected->name + " ") != std::string::npos),
               label + ": the warning names " + hw->name + " and " + expected->name);
        expect(messages.find(std::string(kOfxMessageError) + ": Could not open video codec") == std::string::npos, label + ": no error is set before the fallback");
        expect(signature.rfind(std::string(codecName) + " ", 0) == 0, label + ": the movie is " + codecName + ": " + signature);
        // the fallback writes the chroma subsampling, bit depth and alpha of the hardware encoder's format (when it
        // has a format of them): e.g. 4:2:0 8 bits gives H.264 High, and 4:2:0 10 bits HEVC Main 10
        int profile = 0;
        char fallbackFormatName[64] = "";
        std::sscanf(signature.c_str(), "%*s profile %d %63s", &profile, fallbackFormatName);
        const AVPixFmtDescriptor* fd = av_pix_fmt_desc_get(av_get_pix_fmt(fallbackFormatName));
        auto sameCoding = [](const AVPixFmtDescriptor* a, const AVPixFmtDescriptor* b) {
            return a && b && (a->log2_chroma_w == b->log2_chroma_w) && (a->log2_chroma_h == b->log2_chroma_h) && (a->comp[0].depth == b->comp[0].depth)
                && (!(a->flags & AV_PIX_FMT_FLAG_ALPHA) == !(b->flags & AV_PIX_FMT_FLAG_ALPHA)) && !(b->flags & AV_PIX_FMT_FLAG_RGB);
        };
        bool fallbackHasIt = false;
        for (const AVPixelFormat* f = supportedPixelFormatsOf(expected); f && (*f != AV_PIX_FMT_NONE); ++f) {
            fallbackHasIt = fallbackHasIt || sameCoding(hd, av_pix_fmt_desc_get(*f));
        }
        if (c.proresProfile >= 0) {
            // (#637: the prores_ks entry of the hardware encoder's profile, whose pixel format the profile sets)
            expect(profile == c.proresProfile, label + ": the movie has ProRes profile " + std::to_string(c.proresProfile) + ": " + signature);
        } else if (!hd) {
            std::printf("  SKIP: %s: the coding that %s writes here is not known: the pixel format is not checked\n", label.c_str(), hw->name);
        } else if (!fallbackHasIt) {
            std::printf("  SKIP: %s: %s has no format of the coding of %s's %s: the pixel format is not checked\n", label.c_str(), expected->name, hw->name, hd->name);
        } else {
            expect(sameCoding(hd, fd), label + ": the movie has the coding of " + hw->name + "'s " + hd->name + ": " + signature);
            if ((hd->log2_chroma_w == 1) && (hd->log2_chroma_h == 1) && !(hd->flags & AV_PIX_FMT_FLAG_ALPHA)) {
                const int expectedProfile = (c.id == AV_CODEC_ID_H264) ? ((hd->comp[0].depth == 8) ? AV_PROFILE_H264_HIGH : AV_PROFILE_H264_HIGH_10)
                                                                       : ((hd->comp[0].depth == 8) ? AV_PROFILE_HEVC_MAIN : AV_PROFILE_HEVC_MAIN_10);
                expect(profile == expectedProfile, label + ": the profile is " + std::to_string(expectedProfile) + " (4:2:0): " + signature);
            }
        }
        const double p = patternPsnr(file);
        std::printf("  %s: PSNR %.1f dB (at least %.0f)\n", label.c_str(), p, kMinPsnr);
        expect(p >= kMinPsnr, label + ": the movie reads back");
    }
    // Software Fallback unchecked: the render fails, and the previous movie is kept
    {
        std::string error, warning;
        const std::string before = videoStreamSignature(file);
        const bool failed = encodePattern(file, h264->name, "", { { "softwareFallback", 0 } }, false, false, &error, &warning) != 0;
        expect(failed && (error.find(std::string("Could not open video codec ") + h264->name) != std::string::npos),
               "without Software Fallback, the render fails with the error: \"" + error + "\"");
        expect(videoStreamSignature(file) == before, "the previous movie is kept");
    }
    std::remove(file.c_str());
    // the Hardware Encoders button
    failures += checkHardwareEncodersButton(outFile, menu, available);
    std::printf(failures ? "  FAIL\n" : "  PASS\n");
    return failures;
}

// Issue #382: WriteFFmpeg sets the Format menu from the output filename with av_guess_format() instead of its own
// suffix table. The container that a file is written in is the Format menu entry, or with "guess from filename"
// (entry 0), the muxer that av_guess_format() guesses from the filename (avOutputFormat()). For each extension that
// WriteFFmpeg declares, that container must not change: it must be the muxer that av_guess_format() guesses, except for
// the extensions of the table below, which the plug-in maps to an entry of the menu. A row whose muxer is not in this
// FFmpeg build's menu is skipped.
int testWriteFFmpegFormatFromFilename(const std::string& outFile)
{
    std::printf("==== WriteFFmpeg: the Format menu entry chosen from the output filename (issue #382) ====\n");
    const struct { const char* ext; const char* format; } table[] = {
        { "mkv", "matroska" }, { "MKV", "matroska" }, { "webm", "matroska" }, // webm: no webm muxer in the menu
        { "WebM", "matroska" },
        { "mpg", "mpeg" }, { "mpeg", "mpeg" }, { "ts", "mpegts" }, { "m2t", "mpegts" }, { "m2ts", "mpegts" },
        { "mts", "mpegts" }, { "mov", "mov" }, { "mp4", "mp4" }, { "3gp", "3gp" }, { "3g2", "3g2" }, // 3gp, 3g2: their own muxers, not mp4 (#382)
        { "avi", "avi" }, { "flv", "flv" }, { "ogv", "ogv" },
    };
    av_log_set_level(AV_LOG_ERROR);
    std::vector<std::string> exts;
    {
        WriterSession s;
        if (s.create(outFile + ".mov", 64, 48, 1, WriterParams())) { return 1; }
        const auto it = s.context().props.props.find(kTuttleOfxImageEffectPropSupportedExtensions);
        if (it != s.context().props.props.end()) { exts = it->second.s; }
    }
    if (exts.empty()) { std::printf("  FAIL: WriteFFmpeg declares no extension\n"); return 1; }
    int failures = 0, checked = 0, skipped = 0, tableChecked = 0;
    const std::vector<std::string> declared = exts;
    for (const auto& row : table) {
        if (!av_guess_format(row.format, nullptr, nullptr)) {
            std::printf("  SKIP: %s: the %s muxer is not in this FFmpeg build\n", row.ext, row.format);
            ++skipped;
            continue;
        }
        std::string lower = row.ext;
        std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        // GenericWriter rejects an extension that is not declared, before onOutputFileChanged()
        if (std::find(declared.begin(), declared.end(), lower) == declared.end()) {
            std::printf("  FAIL: %s: WriteFFmpeg does not declare %s\n", row.ext, lower.c_str());
            ++failures;
        } else if (std::find(exts.begin(), exts.end(), row.ext) == exts.end()) {
            exts.push_back(row.ext);
        }
    }
    for (const std::string& ext : exts) {
        const std::string file = outFile + "." + ext;
        const AVOutputFormat* guessed = av_guess_format(nullptr, file.c_str(), nullptr);
        std::string expected = guessed ? guessed->name : "(none)";
        bool inTable = false;
        for (const auto& row : table) {
            if (ext == row.ext) { expected = row.format; inTable = true; }
        }
        WriterSession s;
        if (s.create(file, 64, 48, 1, WriterParams())) { ++failures; continue; }
        Effect& ctx = s.context();
        const auto fp = ctx.params.find("format");
        if (fp == ctx.params.end()) { std::printf("  FAIL: no param format\n"); return failures + 1; }
        const auto opt = fp->second.props->props.find(kOfxParamPropChoiceOption);
        const std::vector<std::string> none;
        const std::vector<std::string>& labels = (opt != fp->second.props->props.end()) ? opt->second.s : none;
        // the muxer name of a menu entry is in brackets at the end of its label, "Matroska [matroska]"
        auto entryName = [](const std::string& label) {
            const size_t open = label.rfind('['), close = label.rfind(']');
            return ((open != std::string::npos) && (close != std::string::npos) && (open < close)) ? label.substr(open + 1, close - open - 1) : label;
        };
        if (inTable && (std::find_if(labels.begin(), labels.end(), [&](const std::string& l) { return entryName(l) == expected; }) == labels.end())) {
            std::printf("  SKIP: %s: no %s entry in the Format menu of this FFmpeg build\n", ext.c_str(), expected.c_str());
            ++skipped;
            continue;
        }
        const int index = paramInt(&fp->second, 0);
        if ((index < 0) || (index >= (int)labels.size())) { std::printf("  FAIL: %s: Format index %d out of range\n", ext.c_str(), index); ++failures; continue; }
        const std::string container = (index == 0) ? (guessed ? guessed->name : "(none)") : entryName(labels[(size_t)index]);
        ++checked;
        if (container != expected) {
            std::printf("  FAIL: %s: Format \"%s\", written as %s, expected %s\n", ext.c_str(), labels[(size_t)index].c_str(), container.c_str(), expected.c_str());
            ++failures;
        } else if (inTable) {
            std::printf("  %s: %s\n", ext.c_str(), container.c_str());
        }
        tableChecked += inTable ? 1 : 0;
    }
    if (failures) {
        return failures;
    }
    if (!tableChecked) {
        std::printf("  SKIPPED: no row of the table is checkable in this FFmpeg build (%d extensions checked)\n", checked);
        std::exit(77); // as testWriteFFmpegSelectedEncoder(): main() returns 1 for any non-zero result
    }
    std::printf("  PASS (%d extensions, %d skipped)\n", checked, skipped);
    return 0;
}

// The colorspaces that WriteFFmpeg, WriteOIIO and ReadFFmpeg pick from the usual names (Rec709, sRGB, KodakLog,
// GenericOCIO::colorspaceNameInConfig()) in $IO_TEST_NATRON_NAMES_OCIO (tests/ocio_default/natron_names.ocio, the
// names of Natron 2.6's natron config), the node's OCIO config file: a video output file gets "Rec 709 Curve" (before,
// the colorspace stayed), WriteOIIO's 8-bit file "sRGB D65", its 10-bit DPX file compositing_log (the role of Cineon
// Log Curve, as a menu edit saves it) and its 16-bit TIFF file "Rec 709 Curve", and ReadFFmpeg reads a movie without colorspace metadata as "Rec 709 Curve" and one whose
// metadata names sRGB as "sRGB D65" (before, the metadata was ignored: Rec 709 Curve)
int testUsualColorspaces(const std::string& outFile)
{
    std::printf("==== WriteFFmpeg, WriteOIIO and ReadFFmpeg: the colorspaces of the usual names in the natron config ====\n");
    const char* const natronNames = std::getenv("IO_TEST_NATRON_NAMES_OCIO");
    if (!natronNames || !*natronNames) {
        std::printf("  FAIL: $IO_TEST_NATRON_NAMES_OCIO is not set (tests/ocio_default/natron_names.ocio, see tests/CMakeLists.txt)\n");
        return 1;
    }
    int failures = 0;
    WriterParams wp;
    wp.strings = { { "ocioConfigFile", natronNames } };
    // the output file that the user sets (onOutputFileChanged()), the plug-in, its bit depth (WriteOIIO: -1, the
    // default) and the expected Output Colorspace
    const struct {
        const char* file;
        const char* plugin;
        const char* bitDepth;
        const char* expected;
    } cases[] = {
        { ".usual.mkv", "fr.inria.openfx.WriteFFmpeg", nullptr, "Rec 709 Curve" },
        { ".usual.png", "fr.inria.openfx.WriteOIIO", "8i", "sRGB D65" },
        { ".usual.dpx", "fr.inria.openfx.WriteOIIO", "10i", "compositing_log" }, // (Cineon Log Curve's role)
        { ".usual.tif", "fr.inria.openfx.WriteOIIO", "16i", "Rec 709 Curve" },
    };
    for (const auto& c : cases) {
        WriterSession s;
        if (s.create(outFile + ".usual.exr", 64, 48, 1, wp, c.plugin)) { ++failures; continue; }
        s.setString("ocioOutputSpace", "Utility - Raw Data"); // (not a pick)
        if (c.bitDepth && !s.setChoice("bitDepth", c.bitDepth)) { ++failures; continue; }
        s.setFilename(outFile + c.file);
        s.instanceChanged(kOfxTypeParameter, kOfxImageEffectFileParamName);
        const std::string outputSpace = paramString(&s.context().params.at("ocioOutputSpace"));
        std::printf("  %s, %s: Output Colorspace %s\n", c.plugin, c.file, outputSpace.c_str());
        if (outputSpace != c.expected) {
            std::printf("  FAIL: expected %s\n", c.expected);
            ++failures;
        }
    }
    // ReadFFmpeg: a movie without colorspace metadata (MOV), and one whose uk.co.thefoundry.Colorspace metadata, which
    // Matroska keeps, is sRGB, a usual name that natron_names.ocio lacks (written by the ffmpeg CLI)
    const struct {
        const char* file;
        const char* metadata;
        const char* expected;
    } movies[] = {
        { ".usual.mov", "", "Rec 709 Curve" },
        { ".usual-meta.mkv", " -metadata uk.co.thefoundry.Colorspace=sRGB", "sRGB D65" },
    };
    OfxPlugin* p = findPlugin("fr.inria.openfx.ReadFFmpeg");
    if (!p) { std::printf("  FAIL: ReadFFmpeg not found\n"); return failures + 1; }
    Effect ctx;
    if (loadAndDescribe(p, ctx, ctx, kOfxImageEffectContextReader) != 0) { std::printf("  FAIL: load/describe\n"); return failures + 1; }
    for (const auto& m : movies) {
        const std::string movie = outFile + m.file;
        const ScopedRemove removeMovie { movie };
        const std::string cmd = "ffmpeg -y -loglevel error -f lavfi -i \"testsrc2=s=64x48:r=24\" -frames:v 1 -c:v mpeg4 -q:v 2" + std::string(m.metadata) + " \"" + movie + "\"";
        if (std::system(cmd.c_str()) != 0) { std::printf("  FAIL: %s\n", cmd.c_str()); ++failures; continue; }
        Effect inst;
        inst.delegate = &ctx;
        setOverrideString(&ctx, "ocioConfigFile", natronNames);
        setOverrideString(&ctx, kOfxImageEffectFileParamName, movie);
        setOverrideString(&ctx, "ocioInputSpace", "Utility - Raw Data"); // (not a pick)
        setOverrideInt(&ctx, "ParamExistingInstance", 0); // (a new instance, which guesses the params of its file)
        setInstanceProps(inst, 64, 48, 1, kOfxImageEffectContextReader);
        if (!ok(p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr))) { std::printf("  FAIL: CreateInstance\n"); ++failures; continue; }
        instanceChanged(p, inst, kOfxImageEffectFileParamName);
        const std::string inputSpace = paramString(&ctx.params.at("ocioInputSpace"));
        std::printf("  ReadFFmpeg, %s%s: File Colorspace %s\n", m.file, m.metadata, inputSpace.c_str());
        if (inputSpace != m.expected) {
            std::printf("  FAIL: expected %s\n", m.expected);
            ++failures;
        }
        p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
    }
    p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
    std::printf(failures ? "  FAIL\n" : "  PASS\n");
    return failures;
}

// The writers' file metadata for an Output Colorspace saved as a role's name, as a menu edit saves it (GenericOCIO's
// canonicalizeColorSpace()): WriteOIIO's oiio:ColorSpace and WritePNG's sRGB chunk come from tables of colorspace
// names, which now resolve the role to its colorspace (GenericOCIO::colorspaceOwnName()); the role gave no metadata.
// In $IO_TEST_NATRON_NAMES_OCIO (natron_names.ocio, Natron 2.6's natron config, compositing_log: Cineon Log Curve) and
// nuke_names.ocio next to it (nuke-default, color_picking: sRGB, compositing_log: Cineon), each file written with the
// role has the metadata of the file written with its colorspace's own name, and that metadata is not empty: a 10-bit
// DPX file (WriteOIIO, KodakLog) and an 8-bit PNG file (WriteOIIO's oiio:ColorSpace, and WritePNG's sRGB chunk). A
// file pick in nuke-default saves the roles of the usual names (8-bit WritePNG: color_picking, 10-bit WriteOIIO DPX:
// compositing_log), and the files have the sRGB chunk and KodakLog.
// WriteFFmpeg tags its video with the primaries and transfer function of the role's colorspace (natron_names.ocio:
// BT.709 primaries, and the transfer functions linear for scene_linear, log for compositing_log and sRGB for
// color_picking), where scene_linear gave unspecified primaries, and compositing_log and color_picking the SD defaults
// (SMPTE 170M primaries and the BT.709 transfer function); the alias Display P3 (sRGB Encoded P3-D65) gets the Display
// P3 primaries (SMPTE 432) and the sRGB transfer function, where it had the SD defaults too. The file's colorspace
// metadata is the saved name.
int testWritersResolveRoles(const std::string& outFile)
{
    std::printf("==== WriteOIIO, WritePNG and WriteFFmpeg: the file metadata of an Output Colorspace saved as a role ====\n");
    const char* const natronNames = std::getenv("IO_TEST_NATRON_NAMES_OCIO");
    if (!natronNames || !*natronNames) {
        std::printf("  FAIL: $IO_TEST_NATRON_NAMES_OCIO is not set (tests/ocio_default/natron_names.ocio, see tests/CMakeLists.txt)\n");
        return 1;
    }
    const std::string natron = natronNames;
    const std::string nuke = natron.substr(0, natron.size() - std::strlen("natron_names.ocio")) + "nuke_names.ocio";
    const struct {
        const std::string* config;
        const char* plugin;
        const char* ext;
        const char* bitDepth; // WriteOIIO's Bit Depth (WritePNG: its default, 8 bits)
        const char* role;
        const char* own; // the role's colorspace
    } cases[] = {
        { &natron, "fr.inria.openfx.WriteOIIO", ".dpx", "10i", "compositing_log", "Cineon Log Curve" },
        { &nuke, "fr.inria.openfx.WriteOIIO", ".dpx", "10i", "compositing_log", "Cineon" },
        { &nuke, "fr.inria.openfx.WriteOIIO", ".png", "8i", "color_picking", "sRGB" },
        { &nuke, "fr.inria.openfx.WritePNG", ".png", nullptr, "color_picking", "sRGB" },
    };
    int failures = 0;
    // the metadata of the file written with the Output Colorspace space: WriteOIIO's oiio:ColorSpace read back with
    // OpenImageIO, WritePNG's sRGB chunk ("sRGB" or ""); "(failed)" if the file was not written
    auto metadata = [&](const std::string& config, const char* plugin, const char* ext, const char* bitDepth, const char* space, int i) {
        const std::string file = outFile + ".roles" + std::to_string(i) + "-" + space + ext;
        const ScopedRemove removeFile { file };
        std::remove(file.c_str());
        WriterParams wp;
        wp.strings = { { "ocioConfigFile", config } };
        WriterSession s;
        if (s.create(file, 16, 8, 1, wp, plugin)) return std::string("(failed)");
        if (bitDepth && !s.setChoice("bitDepth", bitDepth)) return std::string("(failed)");
        s.setString("ocioInputSpace", "scene_linear");
        s.setString("ocioOutputSpace", space);
        if (s.renderAll(1)) { std::printf("  render: \"%s\"\n", persistentError().c_str()); return std::string("(failed)"); }
        if (!std::strcmp(plugin, "fr.inria.openfx.WritePNG")) {
            return std::string(hasChunk(pngChunks(readFileBytes(file)), "sRGB") ? "sRGB" : "");
        }
        auto in = OIIO::ImageInput::open(file);
        if (!in) { (void)OIIO::geterror(); return std::string("(failed)"); }
        const std::string cs = in->spec().get_string_attribute("oiio:ColorSpace");
        in->close();
        return cs;
    };
    // the file picks (onOutputFileChanged()) in nuke-default: the usual names sRGB and KodakLog
    // (GenericOCIO::colorspaceNameInConfig()) give the names that a menu edit saves, the roles color_picking and
    // compositing_log, and the files have the metadata of sRGB and Cineon
    const struct {
        const char* plugin;
        const char* ext;
        const char* bitDepth;
        const char* expected; // the Output Colorspace
        const char* own;
    } picks[] = {
        { "fr.inria.openfx.WritePNG", ".png", nullptr, "color_picking", "sRGB" },
        { "fr.inria.openfx.WriteOIIO", ".dpx", "10i", "compositing_log", "Cineon" },
    };
    int k = 0;
    for (const auto& c : picks) {
        const std::string file = outFile + ".pick" + std::to_string(k++) + c.ext;
        const ScopedRemove removeFile { file };
        std::remove(file.c_str());
        WriterParams wp;
        wp.strings = { { "ocioConfigFile", nuke } };
        WriterSession s;
        if (s.create(outFile + ".pick.exr", 16, 8, 1, wp, c.plugin)) { ++failures; continue; }
        s.setString("ocioOutputSpace", "raw"); // (not a pick)
        if (c.bitDepth && !s.setChoice("bitDepth", c.bitDepth)) { ++failures; continue; }
        s.setFilename(file);
        s.instanceChanged(kOfxTypeParameter, kOfxImageEffectFileParamName);
        const std::string outputSpace = paramString(&s.context().params.at("ocioOutputSpace"));
        s.setString("ocioInputSpace", "scene_linear");
        std::string got = "(failed)";
        if (!s.renderAll(1)) {
            if (!std::strcmp(c.plugin, "fr.inria.openfx.WritePNG")) {
                got = hasChunk(pngChunks(readFileBytes(file)), "sRGB") ? "sRGB" : "";
            } else if (auto in = OIIO::ImageInput::open(file)) {
                got = in->spec().get_string_attribute("oiio:ColorSpace");
                in->close();
            } else {
                (void)OIIO::geterror();
            }
        }
        std::printf("  nuke_names.ocio, %s, %s file picked: Output Colorspace %s, metadata \"%s\"\n", c.plugin, c.ext, outputSpace.c_str(), got.c_str());
        const bool tagged = !std::strcmp(c.plugin, "fr.inria.openfx.WritePNG") ? (got == "sRGB") : (got == "KodakLog");
        if ((outputSpace != c.expected) || !tagged) {
            std::printf("  FAIL: expected %s, and the metadata of %s\n", c.expected, c.own);
            ++failures;
        }
    }
    int i = 0;
    for (const auto& c : cases) {
        const std::string configName = c.config->substr(c.config->find_last_of("/\\") + 1);
        const std::string withRole = metadata(*c.config, c.plugin, c.ext, c.bitDepth, c.role, i++);
        const std::string withOwn = metadata(*c.config, c.plugin, c.ext, c.bitDepth, c.own, i++);
        std::printf("  %s, %s, %s: %s \"%s\", %s \"%s\"\n", configName.c_str(), c.plugin, c.ext, c.role, withRole.c_str(), c.own, withOwn.c_str());
        if (withOwn.empty() || (withOwn == "(failed)") || (withRole != withOwn)) {
            std::printf("  FAIL: the file written with %s has the metadata of %s's\n", c.role, c.own);
            ++failures;
        }
    }
    // WriteFFmpeg (FFmpeg's built-in MPEG-4 Part 2 encoder in Matroska, which writes the tags for any codec) in
    // natron_names.ocio: the primaries and transfer function of a role, or of an alias, are those of its colorspace
    // (getColorInfo()), and the file's uk.co.thefoundry.Colorspace metadata is the saved name
    const struct {
        const char* role;
        AVColorPrimaries primaries;
        AVColorTransferCharacteristic trc;
    } videos[] = {
        { "scene_linear", AVCOL_PRI_BT709, AVCOL_TRC_LINEAR }, // (Linear sRGB / REC.709 D65)
        { "compositing_log", AVCOL_PRI_BT709, AVCOL_TRC_LOG }, // (Cineon Log Curve)
        { "color_picking", AVCOL_PRI_BT709, AVCOL_TRC_IEC61966_2_1 }, // (sRGB Curve)
        { "Display P3", AVCOL_PRI_SMPTE432, AVCOL_TRC_IEC61966_2_1 }, // (sRGB Encoded P3-D65)
    };
    for (const auto& v : videos) {
        std::string movieName = v.role;
        std::replace(movieName.begin(), movieName.end(), ' ', '_');
        const std::string movie = outFile + ".roles-" + movieName + ".mkv";
        const ScopedRemove removeMovie { movie };
        WriterParams wp;
        wp.strings = { { "ocioConfigFile", natron }, { "codecShortName", "mpeg4" } };
        wp.stringsAfterCreate = { { "ocioOutputSpace", v.role } };
        if (testWriteFFmpeg(movie, 64, 48, 1, wp)) { ++failures; continue; }
        StreamInfo info;
        if (probeStream(movie, &info)) { ++failures; continue; }
        const std::string meta = formatColorspaceMetadata(movie);
        std::printf("  natron_names.ocio, fr.inria.openfx.WriteFFmpeg, .mkv: %s: color_primaries %s, color_transfer %s, %s \"%s\"\n", v.role,
                    av_color_primaries_name(info.primaries), av_color_transfer_name(info.trc), "uk.co.thefoundry.Colorspace", meta.c_str());
        if ((info.primaries != v.primaries) || (info.trc != v.trc) || (meta != v.role)) {
            std::printf("  FAIL: expected color_primaries %s, color_transfer %s, and the metadata %s\n",
                        av_color_primaries_name(v.primaries), av_color_transfer_name(v.trc), v.role);
            ++failures;
        }
    }
    std::printf(failures ? "  FAIL\n" : "  PASS\n");
    return failures;
}

// Issue #206: the Start Timecode param of ReadFFmpeg shows the timecode of the file (the tmcd track of a MOV, which the
// demuxer gives to the video stream), set when the file name changes (kOfxActionInstanceChanged), and empty for a file
// without one. The ffmpeg CLI writes the movies.
int testReadFFmpegTimecode(const std::string& outFile)
{
    std::printf("==== ReadFFmpeg, the Start Timecode param shows the timecode of the file (issue #206) ====\n");
    const std::string withTc = outFile + ".tc.mov";
    const std::string withoutTc = outFile + ".notc.mov";
    // (double quotes: also for cmd.exe, which std::system() uses on MS Windows)
    const std::string gen = "ffmpeg -y -loglevel error -f lavfi -i \"testsrc2=s=64x48:r=24\" -frames:v 2 -c:v mpeg4 -q:v 2 ";
    for (const std::string& cmd : { gen + "-timecode 01:02:03:04 \"" + withTc + "\"", gen + "\"" + withoutTc + "\"" }) {
        if (std::system(cmd.c_str()) != 0) { std::printf("  FAIL: %s\n", cmd.c_str()); return 1; }
    }
    OfxPlugin* p = findPlugin("fr.inria.openfx.ReadFFmpeg");
    if (!p) { std::printf("  FAIL: ReadFFmpeg not found\n"); return 1; }
    Effect ctx;
    if (loadAndDescribe(p, ctx, ctx, kOfxImageEffectContextReader) != 0) { std::printf("  FAIL: load/describe\n"); return 1; }
    int failures = 0;
    Effect inst;
    inst.delegate = &ctx;
    setInstanceProps(inst, 64, 48, 2, kOfxImageEffectContextReader);
    if (!ok(p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr))) { std::printf("  FAIL: CreateInstance\n"); return 1; }
    const std::pair<std::string, std::string> cases[] = { { withTc, "01:02:03:04" }, { withoutTc, "" }, { withTc, "01:02:03:04" } };
    for (const auto& c : cases) {
        setOverrideString(&ctx, kOfxImageEffectFileParamName, c.first);
        const OfxStatus st = instanceChanged(p, inst, kOfxImageEffectFileParamName);
        auto it = ctx.params.find("timecode");
        const std::string got = (it != ctx.params.end() && it->second.hasOv && !it->second.ov.s.empty()) ? it->second.ov.s[0] : std::string();
        std::printf("  %s: Timecode '%s'\n", c.first.c_str(), got.c_str());
        if (!ok(st) || (got != c.second)) {
            std::printf("  FAIL: InstanceChanged = %d, Timecode '%s', expected '%s'\n", st, got.c_str(), c.second.c_str());
            ++failures;
        }
    }
    p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
    p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
    std::remove(withTc.c_str());
    std::remove(withoutTc.c_str());
    if (!failures) {
        std::printf("  PASS\n");
    }
    return failures;
}

// Issue #520: ReadFFmpeg's File Info and Frame Info buttons (kOfxActionInstanceChanged on a push button) send a message
// with the properties of the file, and of the frame at the time. The ffmpeg CLI writes an interlaced MPEG-2 MOV at
// 30000/1001 fps with a drop-frame timecode (the tmcd track, and the GOP header, which the decoder gives to the first
// frame of the GOP as AV_FRAME_DATA_GOP_TIMECODE side data, libavcodec/mpeg12dec.c:2594-2607 in FFmpeg n9.0.2), and one
// without a timecode. Frame 3 is 2 frames after 00:00:59;28: in drop-frame, 00:01:00;02 (frames 00 and 01 of each
// minute but every tenth are skipped). The field order is the one ffprobe shows (tb, from the encoder).
int testReadFFmpegInfo(const std::string& outFile)
{
    std::printf("==== ReadFFmpeg, the File Info and Frame Info buttons (issue #520) ====\n");
    const std::string withTc = outFile + ".tc.mov";
    const std::string withoutTc = outFile + ".notc.mov";
    const ScopedRemove removeFiles({ withTc, withoutTc });
    // (double quotes: also for cmd.exe, which std::system() uses on MS Windows)
    const std::string gen = "ffmpeg -y -loglevel error -f lavfi -i \"testsrc2=s=64x48:r=30000/1001\" -frames:v 5 -c:v mpeg2video -q:v 2 -g 100 "
                            "-vf setfield=tff -flags +ildct+ilme ";
    for (const std::string& cmd : { gen + "-timecode \"00:00:59;28\" \"" + withTc + "\"", gen + "\"" + withoutTc + "\"" }) {
        if (std::system(cmd.c_str()) != 0) { std::printf("  FAIL: %s\n", cmd.c_str()); return 1; }
    }
    OfxPlugin* p = findPlugin("fr.inria.openfx.ReadFFmpeg");
    if (!p) { std::printf("  FAIL: ReadFFmpeg not found\n"); return 1; }
    Effect ctx;
    if (loadAndDescribe(p, ctx, ctx, kOfxImageEffectContextReader) != 0) { std::printf("  FAIL: load/describe\n"); return 1; }
    int failures = 0;
    Effect inst;
    inst.delegate = &ctx;
    setInstanceProps(inst, 64, 48, 5, kOfxImageEffectContextReader);
    if (!ok(p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr))) { std::printf("  FAIL: CreateInstance\n"); return 1; }
    // Presses the button at time t: the message must contain every expected string
    auto press = [&](const char* button, double t, std::initializer_list<const char*> expected) {
        {
            std::lock_guard<std::mutex> lock(gMessagesMutex);
            gMessages.clear();
        }
        const OfxStatus st = instanceChanged(p, inst, button, kOfxChangeUserEdited, kOfxTypeParameter, t);
        std::string got;
        {
            std::lock_guard<std::mutex> lock(gMessagesMutex);
            got = gMessages;
        }
        for (const char* e : expected) {
            if (!ok(st) || (got.find(e) == std::string::npos)) {
                std::printf("  FAIL: %s at time %g: InstanceChanged = %d, expected \"%s\" in:\n%s\n", button, t, st, e, got.c_str());
                ++failures;
            }
        }
    };
    setOverrideString(&ctx, kOfxImageEffectFileParamName, withTc);
    if (!ok(instanceChanged(p, inst, kOfxImageEffectFileParamName))) { std::printf("  FAIL: InstanceChanged (file)\n"); ++failures; }
    press("fileInfo", 1., { "(mpeg2video)", "pixel format yuv420p", "field order: tb", "Frames: 5, at 30000/1001", "Start Timecode: 00:00:59;28" });
    press("frameInfo", 3., { "Displayed frame: 3 of the file", "Timecode: 00:01:00;02 (drop-frame)", "Picture type: P",
                             "interlaced: yes, top field first", "Decode flags: none" });
    press("frameInfo", 1., { "Displayed frame: 1 of the file", "Timecode: 00:00:59;28 (drop-frame)", "GOP timecode (side data): 00:00:59;28",
                             "Picture type: I, keyframe: yes" });
    setOverrideString(&ctx, kOfxImageEffectFileParamName, withoutTc);
    if (!ok(instanceChanged(p, inst, kOfxImageEffectFileParamName))) { std::printf("  FAIL: InstanceChanged (file)\n"); ++failures; }
    press("fileInfo", 1., { "Start Timecode: none" });
    press("frameInfo", 2., { "Displayed frame: 2 of the file", "Timecode: none (no Start Timecode)" });
    p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
    p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
    if (!failures) {
        std::printf("  PASS\n");
    }
    return failures;
}

// Whether the decoder that FFmpeg picks for the video stream of file exports its film grain
// (AV_CODEC_EXPORT_DATA_FILM_GRAIN: the AV_FRAME_DATA_FILM_GRAIN_PARAMS side data on its first frame); *decoder is its
// name. A decoder that ignores the flag (e.g. libaom-av1, n8.1.4 libavcodec/libaomdec.c) applies the grain whatever
// ReadFFmpeg asks. Error (with *error) when the file or the decoder can't be opened, or no frame comes out. Also
// *damagePos and *damageSize: the position and size of the sixth packet of the stream (a non-key frame of the test's
// clips), which the test damages.
enum class GrainExport { Error, None, Exported };
static GrainExport decoderExportsFilmGrain(const std::string& file, std::string* decoder, int64_t* damagePos, int* damageSize, std::string* error)
{
    AvSession s;
    if (avformat_open_input(&s.fmt, file.c_str(), nullptr, nullptr) < 0) { *error = "cannot open " + file; return GrainExport::Error; }
    const AVCodec* codec = nullptr;
    const int si = (avformat_find_stream_info(s.fmt, nullptr) >= 0) ? av_find_best_stream(s.fmt, AVMEDIA_TYPE_VIDEO, -1, -1, &codec, 0) : -1;
    if ((si < 0) || !codec || !(s.codec = avcodec_alloc_context3(codec)) || !s.frame || !s.pkt) { *error = "no video stream or decoder in " + file; return GrainExport::Error; }
    *decoder = codec->name;
    s.codec->export_side_data |= AV_CODEC_EXPORT_DATA_FILM_GRAIN;
    if ((avcodec_parameters_to_context(s.codec, s.fmt->streams[si]->codecpar) < 0) || (avcodec_open2(s.codec, codec, nullptr) < 0)) { *error = "cannot open the decoder " + *decoder; return GrainExport::Error; }
    bool decoded = false, exported = false;
    const auto receive = [&]() {
        if (!decoded && (avcodec_receive_frame(s.codec, s.frame) >= 0)) {
            decoded = true;
            exported = av_frame_get_side_data(s.frame, AV_FRAME_DATA_FILM_GRAIN_PARAMS) != nullptr;
        }
    };
    for (int packets = 0; av_read_frame(s.fmt, s.pkt) >= 0; av_packet_unref(s.pkt)) {
        if (s.pkt->stream_index != si) continue;
        if (++packets == 6) { *damagePos = s.pkt->pos; *damageSize = s.pkt->size; }
        if (!decoded && (avcodec_send_packet(s.codec, s.pkt) >= 0)) receive();
    }
    if (!decoded && (avcodec_send_packet(s.codec, nullptr) >= 0)) receive(); // (the frames that the decoder holds back)
    if (!decoded) { *error = "the decoder " + *decoder + " outputs no frame of " + file; return GrainExport::Error; }
    return exported ? GrainExport::Exported : GrainExport::None;
}

// The standard output of a shell command (std::system()'s shell; empty if it cannot be run)
static std::string commandOutput(const std::string& command)
{
    std::string out;
#ifdef _WIN32
    FILE* pipe = _popen(command.c_str(), "r");
#else
    FILE* pipe = popen(command.c_str(), "r");
#endif
    if (!pipe) return out;
    char buf[4096];
    for (size_t n; (n = std::fread(buf, 1, sizeof(buf), pipe)) > 0;) out.append(buf, n);
#ifdef _WIN32
    _pclose(pipe);
#else
    pclose(pipe);
#endif
    return out;
}

// Whether an AV1 file signals film grain in its bitstream, whatever a decoder does with it: a frame header with
// apply_grain 1, as the trace_headers bitstream filter prints it (n8.1.4 libavcodec/cbs_av1_syntax_template.c:1222)
static bool av1SignalsFilmGrain(const std::string& file)
{
    const std::string trace = commandOutput("ffmpeg -hide_banner -loglevel info -i \"" + file + "\" -c copy -bsf:v trace_headers -f null - 2>&1");
    for (size_t pos = 0; (pos = trace.find(" apply_grain ", pos)) != std::string::npos; ++pos) {
        const size_t eol = trace.find('\n', pos);
        const std::string line = trace.substr(pos, (eol == std::string::npos) ? std::string::npos : eol - pos);
        if (line.find("= 1") != std::string::npos) return true;
    }
    return false;
}

// ReadFFmpeg's Apply Film Grain switch, its Probe Film Grain button, and the film grain line of File Info. The ffmpeg CLI
// writes short AV1 clips with libaom-av1 (keyframes every 4 frames): with film grain (-denoise-noise-level, which
// denoises a noisy gray source and signals its grain), without (the gray source without noise and without the grain
// option), and with film grain from frame 5 on (the noise starts there: a clean head, as a title before the picture);
// the grain clip is also remuxed to FLV, whose demuxer creates its streams while it reads (AVFMTCTX_NOHEADER), and
// damaged in its sixth packet. The film grain of AV1 is synthesized by the decoder (libdav1d.c:228-231 in FFmpeg
// n8.1.4), unless AV_CODEC_EXPORT_DATA_FILM_GRAIN is set. Checks:
// - File Info, from the first frame: "first frame: AV1 grain (applied)", "(not applied)" with the switch off, then also
//   the grain of the frames decoded with it off; "first frame: none (press Probe Film Grain ...)" for the clean clip and
//   the clip with a clean head;
// - Probe Film Grain, which decodes every frame: "AV1 on frames 1-12 of 12", "none in 12 frames", "AV1 on frames 5-12 of
//   12", also on the FLV copy; with a progress suite (V2, as Natron gives, then V1), the same, then a cancelled probe
//   keeps the previous complete result, and a cancelled first probe says where it stopped; without a progress suite
//   (as an OFX 1.4 host), no progress is started and the probe runs to the end;
// - with the switch on, frame 1 has more high-frequency energy than with it off, and is farther from the clean clip;
//   switching it on again gives the first output exactly; two instances on the same file, one with the switch on and
//   one off, each give their own output; with the switch off, a frame decoded after the damaged packet and a seek back
//   (which opens the decoder again, FFmpegFile::flushDecoder()) has no grain either.
// H.274 film grain is tested by testReadFFmpegFilmGrainH274(). Skipped (exit status 77) when the ffmpeg CLI has no
// libaom-av1 encoder, or when the clip signals film grain (apply_grain in its frame headers) but the AV1 decoder of
// this FFmpeg does not export it (e.g. libaom-av1 without libdav1d). A failed encode, or clips without the expected
// grain in their bitstream, fail; so does an FFmpeg without the trace_headers bitstream filter (every CI FFmpeg has
// it).
int testReadFFmpegFilmGrain(const std::string& outFile)
{
    std::printf("==== ReadFFmpeg, the Apply Film Grain switch, Probe Film Grain and the film grain in File Info ====\n");
    const int W = 256, H = 192, N = 12;
    const std::string grain = outFile + ".grain.mkv";
    const std::string clean = outFile + ".clean.mkv";
    const std::string late = outFile + ".late.mkv";
    const std::string flv = outFile + ".grain.flv";
    const std::string damaged = outFile + ".damaged.mkv";
    const ScopedRemove removeFiles({ grain, clean, late, flv, damaged });
    // (double quotes: also for cmd.exe, which std::system() uses on MS Windows; libaom prints its noise model messages
    // on stderr whatever -loglevel says)
#ifdef _WIN32
    const char* quietStderr = " 2>NUL";
#else
    const char* quietStderr = " 2>/dev/null";
#endif
    // (a flat gray source: the encoder estimates the noise in flat blocks, and the clip without grain is then flat)
    const std::string gen = "ffmpeg -y -loglevel quiet -f lavfi -i \"color=c=gray:s=" + std::to_string(W) + "x" + std::to_string(H) + ":r=24";
    const std::string enc = " -frames:v " + std::to_string(N) + " -pix_fmt yuv420p -g 4 -keyint_min 4 -c:v libaom-av1 -cpu-used 8 -crf 30 ";
    // (the encoder is looked for by name, then every encode must succeed: an option it rejects is a failure, not a skip)
    if (commandOutput("ffmpeg -hide_banner -encoders" + std::string(quietStderr)).find(" libaom-av1 ") == std::string::npos) {
        std::printf("SKIP: the ffmpeg CLI has no libaom-av1 encoder\n");
        std::exit(77);
    }
    if ((std::system((gen + ",noise=alls=10:allf=t\"" + enc + "-denoise-noise-level 50 \"" + grain + "\"" + quietStderr).c_str()) != 0) ||
        (std::system((gen + ",noise=alls=10:allf=t:enable='gte(n,4)'\"" + enc + "-denoise-noise-level 50 \"" + late + "\"" + quietStderr).c_str()) != 0) ||
        (std::system((gen + "\"" + enc + "\"" + clean + "\"" + quietStderr).c_str()) != 0)) {
        std::printf("  FAIL: the ffmpeg CLI has libaom-av1 but cannot write the test clips with it\n");
        return 1;
    }
    // (the clips must carry the grain that the test expects, in their bitstream: else the test can't tell anything)
    if (!av1SignalsFilmGrain(grain) || !av1SignalsFilmGrain(late) || av1SignalsFilmGrain(clean)) {
        std::printf("  FAIL: libaom-av1 did not signal film grain as expected (apply_grain: grain %d, late %d, clean %d, 1 expected, 1, 0)\n",
                    int(av1SignalsFilmGrain(grain)), int(av1SignalsFilmGrain(late)), int(av1SignalsFilmGrain(clean)));
        return 1;
    }
    std::string decoder;
    int64_t damagePos = -1;
    int damageSize = 0;
    std::string exportError;
    const GrainExport exported = decoderExportsFilmGrain(grain, &decoder, &damagePos, &damageSize, &exportError);
    if (exported == GrainExport::Error) {
        std::printf("  FAIL: %s\n", exportError.c_str());
        return 1;
    }
    if (exported == GrainExport::None) {
        // (a frame was decoded and the bitstream has grain: the decoder applies it whatever it is asked, as libaom-av1 does)
        std::printf("SKIP: the AV1 decoder of this FFmpeg (%s) does not export the film grain that the clip signals\n", decoder.c_str());
        std::exit(77);
    }
    std::printf("  AV1 decoder: %s\n", decoder.c_str());
    int failures = 0;
    if (std::system(("ffmpeg -y -loglevel error -i \"" + grain + "\" -c copy \"" + flv + "\"").c_str()) != 0) {
        std::printf("  FAIL: the ffmpeg CLI cannot remux AV1 to FLV\n");
        ++failures;
    }
    {
        // the grain clip with its sixth packet overwritten (a damaged non-key frame)
        std::ifstream in(grain, std::ios::binary);
        std::vector<char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        if ((damagePos < 0) || (damagePos + damageSize > (int64_t)bytes.size()) || (damageSize < 16)) {
            std::printf("  FAIL: no packet to damage in %s\n", grain.c_str());
            return failures + 1;
        }
        std::fill(bytes.begin() + (ptrdiff_t)damagePos + 4, bytes.begin() + (ptrdiff_t)(damagePos + damageSize), char(0xA5));
        std::ofstream(damaged, std::ios::binary).write(bytes.data(), (std::streamsize)bytes.size());
    }
    std::vector<float> on, off, onAgain, cleanFrame, twoOn, twoOff, afterDamage;
    // three runs: with a progress suite V2 and V1 (which cancel the second probe), then without one
    for (const int progressSuite : { 2, 1, 0 }) {
        std::printf("  -- %s\n", (progressSuite == 2) ? "with progress suites V1 and V2" : (progressSuite == 1) ? "with the progress suite V1" : "without a progress suite");
        gProgressSuite = progressSuite;
        gProgressCancelAt = -1;
        gProgressStarts = gProgressUpdates = gProgressEnds = 0;
        OfxPlugin* p = findPlugin("fr.inria.openfx.ReadFFmpeg"); // (after the Unload of the previous run)
        if (!p) { std::printf("  FAIL: ReadFFmpeg not found\n"); return 1; }
        Effect ctx;
        if (loadAndDescribe(p, ctx, ctx, kOfxImageEffectContextReader) != 0) { std::printf("  FAIL: load/describe\n"); return 1; }
        if (!ctx.params.count("applyFilmGrain") || !ctx.params.count("probeFilmGrain")) { std::printf("  FAIL: no applyFilmGrain or probeFilmGrain param\n"); return 1; }
        // a second instance, with params of its own (for the two-instance check)
        Effect ctx2;
        {
            PropSet inArgs;
            pSetString(PH(&inArgs), kOfxImageEffectPropContext, 0, kOfxImageEffectContextReader);
            if (!ok(p->mainEntry(kOfxImageEffectActionDescribeInContext, EH(ctx2), PH(&inArgs), nullptr))) { std::printf("  FAIL: describe in context\n"); return 1; }
        }
        Effect inst, inst2;
        inst.delegate = &ctx;
        inst2.delegate = &ctx2;
        setInstanceProps(inst, W, H, N, kOfxImageEffectContextReader);
        setInstanceProps(inst2, W, H, N, kOfxImageEffectContextReader);
        if (!ok(p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr)) || !ok(p->mainEntry(kOfxActionCreateInstance, EH(inst2), nullptr, nullptr))) {
            std::printf("  FAIL: CreateInstance\n");
            return 1;
        }
        for (Effect* c : { &ctx, &ctx2 }) {
            Clip* out = c->clips.count(kOfxImageEffectOutputClipName) ? c->clips[kOfxImageEffectOutputClipName] : nullptr;
            if (!out) { std::printf("  FAIL: no Output clip\n"); return 1; }
            out->connected = true;
            setupClipImage(out, W, H, kOfxImageComponentRGB, kOfxBitDepthFloat, true);
        }
        auto setFile = [&](Effect& in, Effect& c, const std::string& file) {
            setOverrideString(&c, kOfxImageEffectFileParamName, file);
            if (!ok(instanceChanged(p, in, kOfxImageEffectFileParamName))) { std::printf("  FAIL: InstanceChanged (file)\n"); ++failures; }
            std::printf("  %s\n", file.c_str());
        };
        auto setGrain = [&](Effect& in, Effect& c, bool apply) {
            setOverrideInt(&c, "applyFilmGrain", apply ? 1 : 0);
            if (!ok(instanceChanged(p, in, "applyFilmGrain"))) { std::printf("  FAIL: InstanceChanged (applyFilmGrain)\n"); ++failures; }
        };
        // Presses a button of the first instance: its message must contain expected
        auto press = [&](const char* button, const char* expected) {
            {
                std::lock_guard<std::mutex> lock(gMessagesMutex);
                gMessages.clear();
            }
            const OfxStatus st = instanceChanged(p, inst, button);
            std::string got;
            {
                std::lock_guard<std::mutex> lock(gMessagesMutex);
                got = gMessages;
            }
            if (!ok(st) || (got.find(expected) == std::string::npos)) {
                std::printf("  FAIL: %s: InstanceChanged = %d, expected \"%s\" in:\n%s\n", button, st, expected, got.c_str());
                ++failures;
            } else {
                std::printf("  %s: \"%s\"\n", button, expected);
            }
        };
        // frame t (getClipPreferences first, as a host does after a change); check: the render must succeed
        auto render = [&](Effect& in, Effect& c, std::vector<float>* f, int t = 1, bool check = true) {
            PropSet outArgs;
            if (!ok(p->mainEntry(kOfxImageEffectActionGetClipPreferences, EH(in), nullptr, PH(&outArgs)))) { std::printf("  FAIL: getClipPreferences\n"); ++failures; }
            Clip* out = c.clips[kOfxImageEffectOutputClipName];
            float* fp = reinterpret_cast<float*>(out->buffer.data());
            const size_t n = static_cast<size_t>(W) * H * 3;
            fillUnwritten(fp, n);
            PropSet a = makeRenderInArgs((double)t, W, H);
            const OfxStatus st = p->mainEntry(kOfxImageEffectActionRender, EH(in), PH(&a), nullptr);
            if (check && !ok(st)) { std::printf("  FAIL: render of frame %d = %d\n", t, st); ++failures; }
            if (f) f->assign(fp, fp + n);
        };
        if (progressSuite) {
            setFile(inst, ctx, late);
            gProgressCancelAt = 1; // (the first update)
            press("probeFilmGrain", "Film grain: none (probe cancelled "); // (at frame N of 12, or before the first frame)
            gProgressCancelAt = -1;
            setFile(inst, ctx, grain);
            press("probeFilmGrain", "Film grain: AV1 on frames 1-12 of 12 (applied)");
            gProgressCancelAt = gProgressUpdates + 1; // (the next update)
            press("probeFilmGrain", "keeps the result of the previous complete probe");
            press("fileInfo", "Film grain: AV1 on frames 1-12 of 12 (applied)");
            if ((gProgressStarts != 3) || (gProgressEnds != 3) || (gProgressUpdates < 3)) {
                std::printf("  FAIL: progress: %d starts, %d updates, %d ends (expected 3 starts and ends)\n", gProgressStarts, gProgressUpdates, gProgressEnds);
                ++failures;
            }
        } else {
            setFile(inst, ctx, grain);
            press("fileInfo", "Film grain: first frame: AV1 grain (applied)");
            render(inst, ctx, &on);
            setGrain(inst, ctx, false);
            press("fileInfo", "Film grain: first frame: AV1 grain (not applied)");
            render(inst, ctx, &off);
            press("fileInfo", "Film grain: first frame: AV1 grain, decoded frames: AV1 grain (not applied)");
            // two instances on the same file, the second one with the switch on, rendered in turn
            setFile(inst2, ctx2, grain);
            render(inst2, ctx2, &twoOn);
            render(inst, ctx, &twoOff);
            press("probeFilmGrain", "Film grain: AV1 on frames 1-12 of 12 (not applied)");
            press("fileInfo", "Film grain: AV1 on frames 1-12 of 12 (not applied)"); // (kept for the file)
            setGrain(inst, ctx, true);
            render(inst, ctx, &onAgain);
            press("fileInfo", "Film grain: AV1 on frames 1-12 of 12 (applied)");
            setFile(inst, ctx, clean);
            press("fileInfo", "Film grain: first frame: none (press Probe Film Grain to scan the stream)");
            press("probeFilmGrain", "Film grain: none in 12 frames\n");
            render(inst, ctx, &cleanFrame);
            setFile(inst, ctx, late);
            press("fileInfo", "Film grain: first frame: none (press Probe Film Grain to scan the stream)");
            press("probeFilmGrain", "Film grain: AV1 on frames 5-12 of 12 (applied)");
            setFile(inst, ctx, flv);
            press("fileInfo", "Film grain: first frame: AV1 grain (applied)");
            press("probeFilmGrain", "Film grain: AV1 on frames 1-12 of 12 (applied)");
            // with the switch off: every frame of the damaged clip, then frame 2 (a seek back, after the damage)
            setGrain(inst, ctx, false);
            setFile(inst, ctx, damaged);
            for (int t = 1; t <= N; ++t) render(inst, ctx, nullptr, t, false);
            render(inst, ctx, &afterDamage, 2);
            if (gProgressStarts != 0) { std::printf("  FAIL: progress started %d times without a progress suite\n", gProgressStarts); ++failures; }
        }
        p->mainEntry(kOfxActionDestroyInstance, EH(inst2), nullptr, nullptr);
        p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
        p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
        gProgressSuite = 0;
    }
    if (failures) {
        std::printf("  FAIL\n");
        return failures;
    }
    // the mean squared difference of horizontally adjacent pixels (x 255): the high-frequency energy
    auto highFrequency = [&](const std::vector<float>& f) {
        double sum = 0.;
        for (int y = 0; y < H; ++y) {
            for (int x = 0; x + 1 < W; ++x) {
                for (int k = 0; k < 3; ++k) {
                    const double d = (f[((size_t)y * W + x + 1) * 3 + k] - f[((size_t)y * W + x) * 3 + k]) * 255.;
                    sum += d * d;
                }
            }
        }
        return sum / ((double)H * (W - 1) * 3);
    };
    auto rms = [&](const std::vector<float>& a, const std::vector<float>& b) {
        double sum = 0.;
        for (size_t i = 0; i < a.size(); ++i) {
            const double d = (a[i] - b[i]) * 255.;
            sum += d * d;
        }
        return std::sqrt(sum / (double)a.size());
    };
    const double hfOn = highFrequency(on), hfOff = highFrequency(off), hfClean = highFrequency(cleanFrame), hfDamage = highFrequency(afterDamage);
    const double onToClean = rms(on, cleanFrame), offToClean = rms(off, cleanFrame), onToOff = rms(on, off);
    std::printf("  high-frequency energy (x 255^2): on %.2f, off %.2f, clean clip %.2f, off after the damage %.2f; RMS (x 255): on-off %.3f, "
                "on-clean %.3f, off-clean %.3f, on-on again %.3f\n", hfOn, hfOff, hfClean, hfDamage, onToOff, onToClean, offToClean, rms(on, onAgain));
    if (!(onToOff > 1.)) { std::printf("  FAIL: the output with the switch on is that with it off: no grain applied, or not removed\n"); ++failures; }
    if (!(hfOn > 1.2 * hfOff)) { std::printf("  FAIL: the output with the switch on has no more high-frequency energy than with it off\n"); ++failures; }
    if (!(offToClean < onToClean)) { std::printf("  FAIL: the output with the switch off is not closer to the clean clip\n"); ++failures; }
    if (on != onAgain) { std::printf("  FAIL: switching the grain on again does not give the first output\n"); ++failures; }
    if ((twoOn != on) || (twoOff != off)) { std::printf("  FAIL: two instances on the same file, with the switch on and off, do not each give their own output\n"); ++failures; }
    if (!(hfDamage <= 1.2 * hfOff + 1.)) { std::printf("  FAIL: with the switch off, a frame decoded after a damaged packet and a seek back has grain\n"); ++failures; }
    std::printf(failures ? "  FAIL\n" : "  PASS\n");
    return failures;
}

// An H.264 or HEVC film grain characteristics SEI message (payloadType 19, ITU-T H.264 D.1.21 and H.265 D.2.21, as
// FFmpeg n9.1 libavcodec/h2645_sei.c:194-235 reads it), as a NAL unit without its start code: model modelId (0:
// frequency filtering, which FFmpeg synthesizes; 1: auto-regression, which it does not), a luma model only (one
// intensity interval over 0-255, one model value: a strong grain), additive blending, on every picture (H.264:
// film_grain_characteristics_repetition_period 1; HEVC: persistence_flag 1). With ownColour, the message has a colour
// description of its own (separate_colour_description_present_flag): 8 bits, video range, and the matrix, primaries and
// transfer of BT.2020 (9, 9, 14), which differ from those of the stream (BT.709).
static std::vector<unsigned char> filmGrainSeiNal(bool hevc, bool ownColour, unsigned modelId)
{
    std::vector<int> bits;
    const auto u = [&](int n, unsigned v) { for (int i = n - 1; i >= 0; --i) bits.push_back(int((v >> i) & 1u)); };
    const auto ue = [&](unsigned v) { // (Exp-Golomb)
        unsigned n = 0;
        for (unsigned x = v + 1; x > 1; x >>= 1) ++n;
        u(int(n), 0);
        u(int(n) + 1, v + 1);
    };
    u(1, 0); // film_grain_characteristics_cancel_flag
    u(2, modelId); // film_grain_model_id
    u(1, ownColour ? 1 : 0); // separate_colour_description_present_flag
    if (ownColour) {
        u(3, 0); u(3, 0); // film_grain_bit_depth_luma_minus8, film_grain_bit_depth_chroma_minus8
        u(1, 0); // film_grain_full_range_flag
        u(8, 9); u(8, 14); u(8, 9); // film_grain_colour_primaries, film_grain_transfer_characteristics, film_grain_matrix_coefficients
    }
    u(2, 0); // blending_mode_id
    u(4, 4); // log2_scale_factor
    u(1, 1); u(1, 0); u(1, 0); // comp_model_present_flag[3]
    u(8, 0); u(3, 0); // num_intensity_intervals_minus1[0], num_model_values_minus1[0]
    u(8, 0); u(8, 255); // intensity_interval_lower_bound[0][0], intensity_interval_upper_bound[0][0]
    ue(2 * 200 - 1); // comp_model_value[0][0][0] = 200 (se(v))
    if (hevc) {
        u(1, 1); // film_grain_characteristics_persistence_flag
    } else {
        ue(1); // film_grain_characteristics_repetition_period
    }
    if (bits.size() % 8) { // (payload_bit_equal_to_one, then payload_bit_equal_to_zero to the byte)
        bits.push_back(1);
        while (bits.size() % 8) bits.push_back(0);
    }
    std::vector<unsigned char> rbsp = { 19, static_cast<unsigned char>(bits.size() / 8) }; // (last_payload_type_byte, last_payload_size_byte)
    for (size_t i = 0; i < bits.size(); i += 8) {
        unsigned b = 0;
        for (size_t k = 0; k < 8; ++k) b = (b << 1) | unsigned(bits[i + k]);
        rbsp.push_back(static_cast<unsigned char>(b));
    }
    rbsp.push_back(0x80); // (rbsp_trailing_bits)
    // the NAL unit header (H.264: nal_unit_type 6; HEVC: PREFIX_SEI_NUT 39, nuh_temporal_id_plus1 1), then the RBSP with
    // its emulation prevention bytes
    std::vector<unsigned char> nal = hevc ? std::vector<unsigned char> { 39 << 1, 1 } : std::vector<unsigned char> { 6 };
    int zeros = 0;
    for (const unsigned char c : rbsp) {
        if ((zeros >= 2) && (c <= 3)) {
            nal.push_back(3);
            zeros = 0;
        }
        nal.push_back(c);
        zeros = (c == 0) ? zeros + 1 : 0;
    }
    return nal;
}

// Writes the Annex B elementary stream in to out, with a NAL unit (filmGrainSeiNal()) before each VCL NAL unit (H.264:
// nal_unit_type 1 and 5; HEVC: 0-31), i.e. in each picture of a stream of one slice per picture: nal before the
// pictures of decoding order 0 to laterFrom - 1, laterNal before the next ones (none where it is empty). False on a
// read or write error, or without VCL NAL units.
static bool insertBeforePictures(const std::string& in, const std::string& out, bool hevc, const std::vector<unsigned char>& nal, int laterFrom,
                                 const std::vector<unsigned char>& laterNal)
{
    std::ifstream is(in, std::ios::binary);
    const std::vector<unsigned char> es((std::istreambuf_iterator<char>(is)), std::istreambuf_iterator<char>());
    std::vector<size_t> starts; // (the first byte of each NAL unit, after its 00 00 01)
    for (size_t i = 0; i + 3 <= es.size(); ++i) {
        if ((es[i] == 0) && (es[i + 1] == 0) && (es[i + 2] == 1)) {
            starts.push_back(i + 3);
            i += 2;
        }
    }
    std::vector<unsigned char> result;
    int pictures = 0;
    for (size_t k = 0; k < starts.size(); ++k) {
        const size_t begin = starts[k];
        const size_t end = (k + 1 < starts.size()) ? starts[k + 1] - 3 : es.size();
        const unsigned type = hevc ? ((es[begin] >> 1) & 0x3fu) : (es[begin] & 0x1fu);
        if (hevc ? (type < 32) : ((type == 1) || (type == 5))) {
            const std::vector<unsigned char>& sei = (pictures < laterFrom) ? nal : laterNal;
            if (!sei.empty()) {
                result.insert(result.end(), { 0, 0, 1 });
                result.insert(result.end(), sei.begin(), sei.end());
            }
            ++pictures;
        }
        result.insert(result.end(), { 0, 0, 1 });
        result.insert(result.end(), es.begin() + static_cast<ptrdiff_t>(begin), es.begin() + static_cast<ptrdiff_t>(end));
    }
    std::ofstream os(out, std::ios::binary);
    os.write(reinterpret_cast<const char*>(result.data()), static_cast<std::streamsize>(result.size()));
    return (pictures > 0) && bool(os);
}

// Which frames of the video stream of file carry film grain, in their output order (which is the order of the frames
// of the test's streams): AV_FRAME_DATA_FILM_GRAIN_PARAMS on the frames of a decoder with one thread that exports the
// grain. Empty if the file or its decoder can't be opened.
static std::vector<bool> framesWithFilmGrain(const std::string& file)
{
    std::vector<bool> grain;
    AvSession s;
    if (avformat_open_input(&s.fmt, file.c_str(), nullptr, nullptr) < 0) return grain;
    const AVCodec* codec = nullptr;
    const int si = (avformat_find_stream_info(s.fmt, nullptr) >= 0) ? av_find_best_stream(s.fmt, AVMEDIA_TYPE_VIDEO, -1, -1, &codec, 0) : -1;
    if ((si < 0) || !codec || !(s.codec = avcodec_alloc_context3(codec)) || !s.frame || !s.pkt) return grain;
    s.codec->export_side_data |= AV_CODEC_EXPORT_DATA_FILM_GRAIN;
    s.codec->thread_count = 1;
    if ((avcodec_parameters_to_context(s.codec, s.fmt->streams[si]->codecpar) < 0) || (avcodec_open2(s.codec, codec, nullptr) < 0)) return grain;
    const auto receive = [&]() {
        while (avcodec_receive_frame(s.codec, s.frame) >= 0) grain.push_back(av_frame_get_side_data(s.frame, AV_FRAME_DATA_FILM_GRAIN_PARAMS) != nullptr);
    };
    for (; av_read_frame(s.fmt, s.pkt) >= 0; av_packet_unref(s.pkt)) {
        if ((s.pkt->stream_index == si) && (avcodec_send_packet(s.codec, s.pkt) >= 0)) receive();
    }
    if (avcodec_send_packet(s.codec, nullptr) >= 0) receive();
    return grain;
}

// The number of CPUs that the host reports while testReadFFmpegFilmGrainH274() runs (OfxMultiThreadSuiteV1, which the
// test host makes 1): ReadFFmpeg's decoders, the two of Probe Film Grain included, then have OFX_FFMPEG_MAX_THREADS (16)
// frame threads on any machine, as with Natron on 16 cores or more (but one thread for H.264 on the FFmpeg versions of
// ffmpegH264FilmGrainBreaksFrameThreads(), see testReadFFmpegFilmGrainH274(): on those, the HEVC case with B-frames
// is the one whose Probe Film Grain pairs the frames of two decoders with 16 frame threads)
static OfxStatus mtNum16(unsigned int* n) { *n = 16; return kOfxStatOK; }

// ReadFFmpeg's film grain line of File Info and Probe Film Grain, and the Apply Film Grain switch, on H.274 film grain
// (issue #706): no encoder of the ffmpeg CLI writes film grain characteristics SEI, so the test writes H.264 (libx264)
// and HEVC (libx265) streams, tagged BT.709, and adds such an SEI message to every picture (filmGrainSeiNal()), then
// remuxes them. FFmpeg's decoders don't decide alike (n9.1 libavcodec/h264_slice.c:527-541 and h264_picture.c:213-219;
// hevc/hevcdec.c:3554-3558): H.264 synthesizes its H.274 set of model 0 on every 8-bit 4:2:0 frame, HEVC only the set
// that av_film_grain_params_select() matches to the frame, which a set with another matrix does not; neither
// synthesizes model 1 (h274.h:39-42). The cases:
// - 12 frames of a flat gray without B-frames, in Matroska: H.264 and HEVC, with and without a colour description of
//   its own in the SEI message; and HEVC with model 0 on its first 6 pictures and model 1 on the next ones ("applied
//   where FFmpeg synthesizes it", after which Probe Film Grain stops its second decoder);
// - 48 frames of a moving picture (testsrc2) with B-frames (two between the P-frames), whose frames the decoders output
//   in another order than their packets, and some of them (at the end) without a timestamp, in AVI (the Matroska muxer
//   needs the timestamps of the pictures, which a raw stream with B-frames doesn't give): H.264 with a colour
//   description of its own (applied), HEVC with one (not applied, so that a frame paired with another frame of the
//   picture would show), and H.264 with model 1 (not applied); H.264 with model 1 and with model 0 from the 24th
//   picture on (the frames before have no film grain SEI), and H.264 without film grain.
// The HEVC decoder decides whether it synthesizes the grain when the picture starts (FFmpeg n8.0.1
// libavcodec/hevc/hevcdec.c:3357-3366), whereas the H.264 decoder tries to synthesize every set; with frame threads,
// that of FFmpeg 8.0.1 to 8.0.3, 8.1 to 8.1.3 and 9.0 to 9.0.2 then outputs, for a set that it cannot synthesize (a
// model other than 0, or a frame that is not yuv420p, n8.0.1 libavcodec/h274.c:228-233), a grain buffer that it never
// filled (fixed by FFmpeg commit 3a78197c4c, in n8.0.4, n8.1.4 and n9.0.3; see ffmpegH264FilmGrainBreaksFrameThreads()
// in FFmpegFile.cpp). On those versions, with the switch on, ReadFFmpeg decodes H.264 with frame threads and the grain
// exported until a frame has some, then from the keyframe before it with one thread and the grain applied; Probe Film
// Grain decodes H.264 with one thread. The H.264 cases with model 1 check that their frames are not changed (on the
// other versions they cannot fail without this, which the test says), the one with model 0 from the 24th picture that
// the grain is applied from its first frame with grain on, and the threads of the H.264 decoders opened with the switch
// on are checked (not on Windows, where this program can't see the opens): on those versions, none applies the grain
// with frame threads, and the stream without film grain keeps its frame threads.
// The host reports 16 CPUs (mtNum16()), so that the decoders have 16 frame threads, also on CI's 4-core runners: at the
// end of a stream, each decoder of Probe Film Grain then gives more frames at once (its 15 frames in flight, n9.1
// libavcodec/pthread_frame.c:560-630, and the frames held for the B-frames) than the frames that one decoder may be
// ahead of the other (kMaxGrainFrameLag in FFmpegFile.cpp, 16), which must not leave frames unpaired.
// Checks: File Info and Probe Film Grain say "H.274 grain (applied)", "(not applied: ...)" or "(applied where ...)" as
// above (or no grain on the first frame, or in the stream), and each frame rendered with the switch on differs from
// the frame with it off exactly where the grain is applied: on the frames with film grain (framesWithFilmGrain()),
// but only on the pictures with model 0 in the HEVC case with both. The cases of an encoder that the ffmpeg CLI
// doesn't have are skipped, and the test (exit status 77) without libx264 and libx265; a failed encode, or a decoder
// that exports no film grain for the streams, fails.
int testReadFFmpegFilmGrainH274(const std::string& outFile)
{
    std::printf("==== ReadFFmpeg, H.274 film grain in H.264 and HEVC: File Info, Probe Film Grain and the Apply Film Grain switch (issue #706) ====\n");
    const int W = 128, H = 96;
#ifdef _WIN32
    const char* quietStderr = " 2>NUL";
#else
    const char* quietStderr = " 2>/dev/null";
#endif
    const std::string encoders = commandOutput("ffmpeg -hide_banner -encoders" + std::string(quietStderr));
    const bool hasX264 = encoders.find(" libx264 ") != std::string::npos;
    const bool hasX265 = encoders.find(" libx265 ") != std::string::npos;
    if (!hasX264 && !hasX265) {
        std::printf("SKIP: the ffmpeg CLI has no libx264 and no libx265 encoder\n");
        std::exit(77);
    }
    // (restored on return)
    struct NumCPUsGuard {
        decltype(gMTSuite.multiThreadNumCPUs) saved = gMTSuite.multiThreadNumCPUs;
        NumCPUsGuard() { gMTSuite.multiThreadNumCPUs = mtNum16; }
        ~NumCPUsGuard() { gMTSuite.multiThreadNumCPUs = saved; }
    } numCPUs;
    const std::string applied = " (applied)";
    const std::string notApplied = " (not applied: the decoder leaves these frames unchanged)";
    const std::string mixed = " (applied where FFmpeg synthesizes it)";
    struct Case {
        bool hevc;
        bool ownColour;
        bool bFrames; // (and 48 frames, else 12)
        unsigned modelId;
        int model1From; // (the pictures from this one on have model 1; 0: none)
        bool firstApplied; // (what FFmpeg's decoder does on the first frame, see above; on the first frame with grain)
        std::string probe; // (what Probe Film Grain says)
        std::string file;
        int grainFrom = 0; // (the pictures before this one, in decoding order, have no film grain SEI; INT_MAX: none has)
        int frames() const { return bFrames ? 48 : 12; }
    };
    std::vector<Case> cases;
    for (const Case& c : std::vector<Case> {
             { false, false, false, 0, 0, true, applied, "" },
             { false, true, false, 0, 0, true, applied, "" },
             { true, false, false, 0, 0, true, applied, "" },
             { true, true, false, 0, 0, false, notApplied, "" },
             { true, false, false, 0, 6, true, mixed, "" },
             { false, true, true, 0, 0, true, applied, "" },
             { true, true, true, 0, 0, false, notApplied, "" },
             { false, false, true, 1, 0, false, notApplied, "" },
             { false, false, true, 1, 0, false, notApplied, "", 24 },
             { false, false, true, 0, 0, true, applied, "", 24 },
             { false, false, true, 0, 0, false, "", "", INT_MAX },
         }) {
        if (c.hevc ? hasX265 : hasX264) {
            cases.push_back(c);
        } else {
            std::printf("  SKIP: the %s case%s: the ffmpeg CLI has no %s encoder\n", c.hevc ? "HEVC" : "H.264", c.bFrames ? " with B-frames" : "", c.hevc ? "libx265" : "libx264");
        }
    }
    // (the files of each case: its elementary stream, with the SEI messages, and the Matroska or AVI file)
    const auto base = [&](const Case& c) {
        return outFile + (c.hevc ? ".hevc" : ".h264") + (c.ownColour ? ".colour" : "") + (c.bFrames ? ".b" : "") + ".model" + std::to_string(c.modelId)
            + (c.model1From ? ".mixed" : "") + ((c.grainFrom == INT_MAX) ? ".none" : c.grainFrom ? ".from" + std::to_string(c.grainFrom) : "");
    };
    std::vector<std::string> files;
    for (Case& c : cases) {
        c.file = base(c) + (c.bFrames ? ".avi" : ".mkv");
        files.insert(files.end(), { base(c) + ".es", base(c) + ".sei.es", c.file, base(c) + ".seek" + (c.bFrames ? ".avi" : ".mkv"),
                                    base(c) + ".noreopen" + (c.bFrames ? ".avi" : ".mkv") });
    }
    const ScopedRemove removeFiles(files);
    int failures = 0;
    for (const Case& c : cases) {
        const std::string es = base(c) + ".es";
        const std::string withSei = base(c) + ".sei.es";
        // (one slice per picture; double quotes: also for cmd.exe, which std::system() uses on MS Windows)
        const std::string source = c.bFrames ? "testsrc2=s=" : "color=c=gray:s=";
        std::string encoder;
        if (c.hevc) {
            encoder = c.bFrames ? "-c:v libx265 -x265-params log-level=none:bframes=2:b-adapt=0 -f hevc \""
                                : "-c:v libx265 -x265-params log-level=none -bf 0 -f hevc \"";
        } else {
            encoder = c.bFrames ? "-c:v libx264 -threads 1 -x264-params b-adapt=0:bframes=2 -f h264 \""
                                : "-c:v libx264 -threads 1 -bf 0 -f h264 \"";
        }
        const std::string enc = "ffmpeg -y -loglevel error -f lavfi -i \"" + source + std::to_string(W) + "x" + std::to_string(H) + ":r=24\" -frames:v "
            + std::to_string(c.frames()) + " -pix_fmt yuv420p -g 4 -color_primaries bt709 -color_trc bt709 -colorspace bt709 " + encoder + es + "\"" + quietStderr;
        // (-tag:v H265: a tag of HEVC in AVI, n8.0.1 libavformat/riff.c:526, which the muxer does not choose itself)
        const std::string mux = "ffmpeg -y -loglevel error -framerate 24 -i \"" + withSei + "\" -c copy " + ((c.hevc && c.bFrames) ? "-tag:v H265 " : "") + "\"" + c.file + "\"";
        // (pictures without grain, then with model modelId, then with model 1)
        const std::vector<unsigned char> none;
        const std::vector<unsigned char> grain = filmGrainSeiNal(c.hevc, c.ownColour, c.modelId);
        const auto insert = [&]() {
            return c.grainFrom ? insertBeforePictures(es, withSei, c.hevc, none, c.grainFrom, (c.grainFrom == INT_MAX) ? none : grain)
                               : insertBeforePictures(es, withSei, c.hevc, grain, c.model1From ? c.model1From : INT_MAX, filmGrainSeiNal(c.hevc, c.ownColour, 1));
        };
        if ((std::system(enc.c_str()) != 0) || !insert() || (std::system(mux.c_str()) != 0)) {
            std::printf("  FAIL: cannot write %s\n", c.file.c_str());
            ++failures;
            continue;
        }
        std::string decoder;
        std::string error;
        int64_t damagePos = -1;
        int damageSize = 0;
        // (the first frame, which has no grain from grainFrom on: the frames are checked by framesWithFilmGrain() below)
        if (decoderExportsFilmGrain(c.file, &decoder, &damagePos, &damageSize, &error) != (c.grainFrom ? GrainExport::None : GrainExport::Exported)) {
            std::printf("  FAIL: the %s decoder exports %s film grain for %s %s\n", decoder.c_str(), c.grainFrom ? "the" : "no", c.file.c_str(), error.c_str());
            ++failures;
        }
    }
    if (failures) {
        std::printf("  FAIL\n");
        return failures;
    }
    OfxPlugin* p = findPlugin("fr.inria.openfx.ReadFFmpeg");
    if (!p) { std::printf("  FAIL: ReadFFmpeg not found\n"); return 1; }
    Effect ctx;
    if (loadAndDescribe(p, ctx, ctx, kOfxImageEffectContextReader) != 0) { std::printf("  FAIL: load/describe\n"); return 1; }
    Effect inst;
    inst.delegate = &ctx;
    setInstanceProps(inst, W, H, 48, kOfxImageEffectContextReader);
    if (!ok(p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr))) { std::printf("  FAIL: CreateInstance\n"); return 1; }
    Clip* out = ctx.clips.count(kOfxImageEffectOutputClipName) ? ctx.clips[kOfxImageEffectOutputClipName] : nullptr;
    if (!out) { std::printf("  FAIL: no Output clip\n"); return 1; }
    out->connected = true;
    setupClipImage(out, W, H, kOfxImageComponentRGB, kOfxBitDepthFloat, true);
    // Presses a button: its message must contain expected
    auto press = [&](const char* button, const std::string& expected) {
        {
            std::lock_guard<std::mutex> lock(gMessagesMutex);
            gMessages.clear();
        }
        const OfxStatus st = instanceChanged(p, inst, button);
        std::string got;
        {
            std::lock_guard<std::mutex> lock(gMessagesMutex);
            got = gMessages;
        }
        if (!ok(st) || (got.find(expected) == std::string::npos)) {
            std::printf("  FAIL: %s: InstanceChanged = %d, expected \"%s\" in:\n%s\n", button, st, expected.c_str(), got.c_str());
            ++failures;
        } else {
            std::printf("  %s: \"%s\"\n", button, expected.c_str());
        }
    };
    // the frames at those times, in that order, with the switch on or off
    auto renderAt = [&](bool apply, const std::vector<int>& times) {
        setOverrideInt(&ctx, "applyFilmGrain", apply ? 1 : 0);
        if (!ok(instanceChanged(p, inst, "applyFilmGrain"))) { std::printf("  FAIL: InstanceChanged (applyFilmGrain)\n"); ++failures; }
        PropSet outArgs;
        if (!ok(p->mainEntry(kOfxImageEffectActionGetClipPreferences, EH(inst), nullptr, PH(&outArgs)))) { std::printf("  FAIL: getClipPreferences\n"); ++failures; }
        float* fp = reinterpret_cast<float*>(out->buffer.data());
        const size_t n = static_cast<size_t>(W) * H * 3;
        std::vector<std::vector<float>> images;
        for (int t : times) {
            fillUnwritten(fp, n);
            PropSet a = makeRenderInArgs(double(t), W, H);
            if (!ok(p->mainEntry(kOfxImageEffectActionRender, EH(inst), PH(&a), nullptr))) { std::printf("  FAIL: render of frame %d, Apply Film Grain %s\n", t, apply ? "on" : "off"); ++failures; }
            images.emplace_back(fp, fp + n);
        }
        return images;
    };
    // frames 1 to frames, in their order
    auto render = [&](bool apply, int frames) {
        std::vector<int> times;
        for (int t = 1; t <= frames; ++t) times.push_back(t);
        return renderAt(apply, times);
    };
    // Counts the H.264 decoders recorded in gH264Opens; whether they are those expected with Apply Film Grain on, on a
    // stream with or without film grain: on the affected FFmpeg versions, one that applies the grain has 1 thread, and
    // the others export it (FFmpegFile::Stream::_watchFilmGrain), with frame threads; a stream with film grain gets one
    // that applies it, a stream without keeps its frame threads. Elsewhere, every one has frame threads and applies the
    // grain.
    const bool brokenFrameThreads = ffmpegH264FilmGrainBreaksFrameThreads();
    auto checkOpens = [&](bool hasGrain) {
        std::vector<DecoderOpen> opens;
        {
            std::lock_guard<std::mutex> lock(gH264OpensMutex);
            opens = gH264Opens;
        }
        int applyingWithThreads = 0, applyingOneThread = 0, exporting = 0, exportingWithThreads = 0;
        for (const DecoderOpen& o : opens) {
            const bool exports = (o.exportSideData & AV_CODEC_EXPORT_DATA_FILM_GRAIN) != 0;
            exporting += exports ? 1 : 0;
            exportingWithThreads += (exports && (o.threads != 1)) ? 1 : 0;
            applyingOneThread += (!exports && (o.threads == 1)) ? 1 : 0;
            applyingWithThreads += (!exports && (o.threads != 1)) ? 1 : 0;
        }
        std::printf("  H.264 decoders opened with Apply Film Grain on: %d that apply it with frame threads, %d with 1 thread, %d that export it "
                    "(%d with frame threads)\n",
                    applyingWithThreads, applyingOneThread, exporting, exportingWithThreads);
        bool right;
        if (brokenFrameThreads) {
            right = !applyingWithThreads && (exportingWithThreads > 0) && (hasGrain ? (applyingOneThread > 0) : !applyingOneThread);
        } else {
            right = (applyingWithThreads > 0) && !applyingOneThread && !exporting;
        }
        if (!right) {
            std::printf("  FAIL: expected %s\n",
                        !brokenFrameThreads ? "decoders that apply the grain with frame threads only"
                        : hasGrain          ? "decoders that export the grain with frame threads, then one that applies it with 1 thread, and none that applies it with frame threads"
                                            : "decoders that export the grain with frame threads only");
            ++failures;
        }
    };
    auto clearOpens = [&]() {
        std::lock_guard<std::mutex> lock(gH264OpensMutex);
        gH264Opens.clear();
    };
    if (!brokenFrameThreads) {
        std::printf("  NOTE: the H.264 decoder of this FFmpeg (libavcodec %u.%u.%u) applies film grain right with frame threads: the H.264 cases with model 1 "
                    "check their frames, but cannot catch a regression of the decoding of the affected versions\n",
                    AV_VERSION_MAJOR(avcodec_version()), AV_VERSION_MINOR(avcodec_version()), AV_VERSION_MICRO(avcodec_version()));
    }
    if (!kCanRecordDecoderOpens) {
        std::printf("  SKIP: the threads of the H.264 decoders are not checked: no dlsym() on this platform to see their opens\n");
    }
    for (const Case& c : cases) {
        std::printf("  %s (%s%s, model %u%s, %s a colour description of its own in the film grain SEI%s)\n", c.file.c_str(), c.hevc ? "HEVC" : "H.264",
                    c.bFrames ? " with B-frames" : "", c.modelId, c.model1From ? " then 1" : "", c.ownColour ? "with" : "without",
                    (c.grainFrom == INT_MAX) ? "; no film grain" : c.grainFrom ? ("; from picture " + std::to_string(c.grainFrom) + " on").c_str() : "");
        const std::vector<bool> grainAt = framesWithFilmGrain(c.file);
        if (int(grainAt.size()) != c.frames()) {
            std::printf("  FAIL: %d frames with or without film grain decoded from %s, %d expected\n", int(grainAt.size()), c.file.c_str(), c.frames());
            ++failures;
            continue;
        }
        const int firstGrain = int(std::find(grainAt.begin(), grainAt.end(), true) - grainAt.begin()) + 1; // (frames() + 1: none)
        // (the H.264 decoders opened for the file with the switch on, and for its renders, without those of File Info
        // and Probe Film Grain, which have decoders of their own: see the checks below. The open of the file also opens
        // the 1-thread decoder of probeDecoderPixelFormat(), which applies the grain, but only for a stream of several
        // layers, which no case has: so a stream without film grain must get no decoder with 1 thread)
        clearOpens();
        setOverrideInt(&ctx, "applyFilmGrain", 1);
        setOverrideString(&ctx, kOfxImageEffectFileParamName, c.file);
        gRecordH264Opens = true;
        if (!ok(instanceChanged(p, inst, kOfxImageEffectFileParamName))) { std::printf("  FAIL: InstanceChanged (file)\n"); ++failures; }
        gRecordH264Opens = false;
        // (the frames of the file at the times 1 to frames(): the reader keeps the range of the previous file)
        setOverrideInt(&ctx, "firstFrame", 1);
        setOverrideInt(&ctx, "lastFrame", c.frames());
        setOverrideInt(&ctx, "timeOffset", 0);
        const std::string n = std::to_string(c.frames());
        if (firstGrain == 1) {
            press("fileInfo", "Film grain: first frame: H.274 grain" + (c.firstApplied ? applied : notApplied));
        } else {
            press("fileInfo", "Film grain: first frame: none (press Probe Film Grain to scan the stream)");
        }
        if (firstGrain > c.frames()) {
            press("probeFilmGrain", "Film grain: none in " + n + " frames");
        } else {
            press("probeFilmGrain", "Film grain: H.274 on frames " + std::to_string(firstGrain) + "-" + n + " of " + n + c.probe);
        }
        gRecordH264Opens = true;
        const std::vector<std::vector<float>> on = render(true, c.frames());
        gRecordH264Opens = false;
        const bool hasGrain = firstGrain <= c.frames();
        if (kCanRecordDecoderOpens && !c.hevc) {
            checkOpens(hasGrain);
        }
        const std::vector<std::vector<float>> off = render(false, c.frames());
        // (the frames with film grain, where FFmpeg synthesizes it: without B-frames, the pictures are in the order of
        // the frames, so model 1 from the frame after model1From)
        const auto applies = [&](int t) { return grainAt[size_t(t - 1)] && c.firstApplied && (!c.model1From || (t <= c.model1From)); };
        const auto largestDifference = [](const std::vector<float>& a, const std::vector<float>& b) {
            double maxDiff = 0.;
            for (size_t i = 0; i < a.size(); ++i) maxDiff = (std::max)(maxDiff, static_cast<double>(std::fabs(a[i] - b[i])));
            return maxDiff;
        };
        int wrongFrames = 0;
        for (int t = 1; t <= c.frames(); ++t) {
            const double maxDiff = largestDifference(on[size_t(t - 1)], off[size_t(t - 1)]);
            if (t == 1) {
                std::printf("  frame 1: largest difference between Apply Film Grain on and off: %g\n", maxDiff);
            }
            if ((maxDiff > 0.) != applies(t)) {
                if (++wrongFrames <= 3) {
                    std::printf("  FAIL: frame %d with Apply Film Grain on %s the frame with it off (largest difference %g), though the grain is%s applied there\n", t,
                                applies(t) ? "is" : "differs from", maxDiff, applies(t) ? "" : " not");
                }
                ++failures;
            }
        }
        if (wrongFrames) {
            std::printf("  FAIL: %d of %d frames\n", wrongFrames, c.frames());
        } else {
            std::printf("  frames 1-%d: Apply Film Grain changes the frames where the grain is applied, and only those\n", c.frames());
        }
        if (c.grainFrom && (c.grainFrom != INT_MAX)) {
            // A first request that seeks into the grain: frame 30, then frame 1, with the switch on, from a copy of the
            // file (a file that the reader has not opened: it keeps the decoders of the ones it has). On the affected
            // versions, the decoder restarts on 1 thread after that seek (FFmpegFile::decode()). Both frames must be
            // those rendered above from frame 1 on, and differ from the frames with the switch off where the grain is
            // applied, and only there.
            // (opens a copy of the file with that suffix, with the switch on; false if it can't be written)
            const auto openCopy = [&](const char* suffix) {
                const std::string copy = base(c) + suffix + (c.bFrames ? ".avi" : ".mkv");
                {
                    std::ifstream in(c.file, std::ios::binary);
                    std::ofstream outCopy(copy, std::ios::binary);
                    outCopy << in.rdbuf();
                    if (!in || !outCopy) {
                        std::printf("  FAIL: cannot copy %s to %s\n", c.file.c_str(), copy.c_str());
                        ++failures;
                        return false;
                    }
                }
                setOverrideInt(&ctx, "applyFilmGrain", 1);
                setOverrideString(&ctx, kOfxImageEffectFileParamName, copy);
                if (!ok(instanceChanged(p, inst, kOfxImageEffectFileParamName))) { std::printf("  FAIL: InstanceChanged (file)\n"); ++failures; }
                setOverrideInt(&ctx, "firstFrame", 1);
                setOverrideInt(&ctx, "lastFrame", c.frames());
                setOverrideInt(&ctx, "timeOffset", 0);
                return true;
            };
            clearOpens();
            gRecordH264Opens = true;
            if (!openCopy(".seek")) continue;
            const std::vector<int> times { 30, 1 };
            const std::vector<std::vector<float>> seekFirst = renderAt(true, times);
            gRecordH264Opens = false;
            if (kCanRecordDecoderOpens && !c.hevc) {
                checkOpens(hasGrain);
            }
            for (size_t k = 0; k < times.size(); ++k) {
                const int t = times[k];
                const double fromStart = largestDifference(seekFirst[k], on[size_t(t - 1)]);
                const double fromOff = largestDifference(seekFirst[k], off[size_t(t - 1)]);
                if ((fromStart > 0.) || ((fromOff > 0.) != applies(t))) {
                    std::printf("  FAIL: frame %d rendered %s, with Apply Film Grain on: largest difference %g from the frame rendered from frame 1 on, "
                                "%g from the frame with it off, though the grain is%s applied there\n",
                                t, k ? "after it" : "first", fromStart, fromOff, applies(t) ? "" : " not");
                    ++failures;
                } else {
                    std::printf("  frame %d rendered %s: the frame rendered from frame 1 on\n", t, k ? "after it" : "first");
                }
            }
            if (brokenFrameThreads && kCanRecordDecoderOpens && c.model1From == 0 && !c.firstApplied) {
                // The decoder that applies the grain with 1 thread fails to open (gFailH264ApplyingOneThread): frame 30,
                // which has grain, must fail with an error rather than come without its grain; frame 1, which has none,
                // is still the frame rendered from frame 1 on.
                gFailH264ApplyingOneThread = true;
                const bool opened = openCopy(".noreopen");
                {
                    std::lock_guard<std::mutex> lock(gMessagesMutex);
                    gMessages.clear();
                }
                float* fp = reinterpret_cast<float*>(out->buffer.data());
                const size_t nValues = static_cast<size_t>(W) * H * 3;
                fillUnwritten(fp, nValues);
                PropSet a30 = makeRenderInArgs(30., W, H);
                const OfxStatus st30 = opened ? p->mainEntry(kOfxImageEffectActionRender, EH(inst), PH(&a30), nullptr) : kOfxStatOK;
                std::string got;
                {
                    std::lock_guard<std::mutex> lock(gMessagesMutex);
                    got = gMessages;
                }
                const std::string expected = "cannot reopen the decoder to apply the film grain";
                if (opened && (ok(st30) || (got.find(expected) == std::string::npos))) {
                    std::printf("  FAIL: frame 30, when the decoder that applies the grain can't be opened: render status %d, expected a failure "
                                "with \"%s\" in:\n%s\n",
                                st30, expected.c_str(), got.c_str());
                    ++failures;
                } else if (opened) {
                    std::printf("  frame 30, when the decoder that applies the grain can't be opened: fails with \"%s\"\n", expected.c_str());
                }
                fillUnwritten(fp, nValues);
                PropSet a1 = makeRenderInArgs(1., W, H);
                const OfxStatus st1 = opened ? p->mainEntry(kOfxImageEffectActionRender, EH(inst), PH(&a1), nullptr) : kOfxStatFailed;
                if (opened && (!ok(st1) || (std::vector<float>(fp, fp + nValues) != on[0]))) {
                    std::printf("  FAIL: frame 1, after it: render status %d, or not the frame rendered from frame 1 on\n", st1);
                    ++failures;
                } else if (opened) {
                    std::printf("  frame 1, after it: the frame rendered from frame 1 on\n");
                }
                gFailH264ApplyingOneThread = false;
            }
        }
    }
    p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
    p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
    std::printf(failures ? "  FAIL\n" : "  PASS\n");
    return failures;
}

// Issue #291: the renders of the views of a stereo movie (one video stream per view) share the FFmpegFile of the
// instance, and ReadFFmpeg is kOfxImageEffectRenderFullySafe. ReadFFmpeg selected the stream of the view, then decoded
// it in a separate call: a concurrent render of the other view could select its own stream in between, and the render
// got the other view (or a mix of both streams). Also, the streams share the demuxer, which drops the packets of the
// other streams: a decode of a view after the other one, without a seek, missed packets (even on one thread). The
// ffmpeg CLI writes a movie with two matching video streams (MPEG-4, with B-frames), the second one the negative of the
// first; one instance renders every frame of each view on one thread (the references), then both views of each frame
// and a random order of frames and views on one thread, then on kThreads threads at once, in a random order of frames
// and views (with seeks): each render must give the reference of its view and frame, exactly. ThreadSanitizer
// (ofx_render_test_tsan) also reports the race.
int testReadFFmpegViewsConcurrent(const std::string& outFile)
{
    const int W = 64, H = 48, N = 20, kViews = 2, kThreads = 8, kRenders = 40;
    std::printf("==== ReadFFmpeg, a movie with one video stream per view: concurrent renders of both views get their own view (issue #291) ====\n");
    // (double quotes: also for cmd.exe, which std::system() uses on MS Windows)
    const std::string src = "testsrc2=s=" + std::to_string(W) + "x" + std::to_string(H) + ":r=25";
    const std::string cmd = "ffmpeg -y -loglevel error -f lavfi -i \"" + src + "\" -f lavfi -i \"" + src + ",negate\" -map 0:v -map 1:v -frames:v "
        + std::to_string(N) + " -c:v mpeg4 -q:v 2 -g 8 -bf 2 -pix_fmt yuv420p \"" + outFile + "\"";
    if (std::system(cmd.c_str()) != 0) { std::printf("  FAIL: %s\n", cmd.c_str()); return 1; }

    OfxPlugin* p = findPlugin("fr.inria.openfx.ReadFFmpeg");
    if (!p) { std::printf("  FAIL: ReadFFmpeg not found\n"); return 1; }
    const ViewCountGuard viewCount(2); // a stereo project (restored on return)
    Effect ctx;
    if (loadAndDescribe(p, ctx, ctx, kOfxImageEffectContextReader) != 0) { std::printf("  FAIL: load/describe\n"); return 1; }
    setOverrideString(&ctx, kOfxImageEffectFileParamName, outFile);
    int failures = 0;
    {
        Effect inst;
        inst.delegate = &ctx;
        setInstanceProps(inst, W, H, N, kOfxImageEffectContextReader);
        const OfxImageEffectHandle handle = EH(inst);
        if (!ok(p->mainEntry(kOfxActionCreateInstance, handle, nullptr, nullptr))) { std::printf("  FAIL: CreateInstance\n"); return 1; }
        instanceChanged(p, inst, kOfxImageEffectFileParamName);
        Clip* out = ctx.clips.count(kOfxImageEffectOutputClipName) ? ctx.clips[kOfxImageEffectOutputClipName] : nullptr;
        if (!out) { std::printf("  FAIL: no Output clip\n"); return 1; }
        out->connected = true;
        setupClipImage(out, W, H, kOfxImageComponentRGB, kOfxBitDepthFloat, true);
        { PropSet outArgs; if (!ok(p->mainEntry(kOfxImageEffectActionGetClipPreferences, handle, nullptr, PH(&outArgs)))) { std::printf("  FAIL: getClipPreferences\n"); return 1; } }
        const size_t nValues = (size_t)W * H * 3;
        // renders view v of frame t into img (an image of its own, see tThreadImage); kOfxStatOK if it succeeded
        auto render = [&](Clip& img, int t, int v) -> OfxStatus {
            float* fp = reinterpret_cast<float*>(img.buffer.data());
            fillUnwritten(fp, nValues);
            const ThreadImageGuard imageGuard(&img.image);
            PropSet a = makeRenderInArgs((double)t, W, H);
            pSetInt(PH(&a), kFnOfxImageEffectPropView, 0, v);
            return p->mainEntry(kOfxImageEffectActionRender, handle, PH(&a), nullptr);
        };
        // the references, rendered on this thread: every frame of view 0, then of view 1
        std::vector<std::vector<uint8_t>> refs((size_t)kViews * N);
        Clip img;
        setupClipImage(&img, W, H, kOfxImageComponentRGB, kOfxBitDepthFloat, true);
        for (int v = 0; v < kViews; ++v) {
            for (int t = 1; t <= N; ++t) {
                const OfxStatus st = render(img, t, v);
                if (!ok(st)) { std::printf("  FAIL: render of view %d, frame %d = %d\n", v, t, st); ++failures; }
                refs[(size_t)(t - 1) * kViews + v] = img.buffer;
            }
        }
        // view 1 is the negative of view 0 (within the Y'CbCr rounding): the views are their own streams
        int notNegative = 0, unwritten = 0;
        for (int t = 1; (t <= N) && !failures; ++t) {
            const float* v0 = reinterpret_cast<const float*>(refs[(size_t)(t - 1) * kViews].data());
            const float* v1 = reinterpret_cast<const float*>(refs[(size_t)(t - 1) * kViews + 1].data());
            double sum = 0., diff = 0.;
            for (size_t i = 0; i < nValues; ++i) {
                if (isUnwritten(v0 + i) || isUnwritten(v1 + i)) { ++unwritten; continue; }
                sum += std::fabs(v0[i] + v1[i] - 1.);
                diff += std::fabs(v0[i] - v1[i]);
            }
            if ((sum / nValues > 0.05) || (diff / nValues < 0.2)) {
                std::printf("  FAIL: frame %d: view 1 must be the negative of view 0 (mean |v0 + v1 - 1| = %.3f, mean |v0 - v1| = %.3f)\n", t, sum / nValues, diff / nValues);
                ++notNegative;
            }
        }
        if (unwritten) { std::printf("  FAIL: %d values not written by the references\n", unwritten); ++failures; }
        failures += notNegative;
        const bool refsOk = !failures; // (the other passes compare with the references)
        if (refsOk) {
            std::printf("  PASS: views 0 and 1 of %d frames, rendered on one thread: view 1 is the negative of view 0\n", N);
            // on one thread, both views of each frame, as a host renders a stereo movie, then a random order of frames
            // and views: the demuxer is shared by the streams, so a decode of a view after the other one (without a
            // seek) used to miss the packets that the other one read
            std::vector<std::pair<int, int>> order; // (frame, view)
            for (int t = 1; t <= N; ++t) {
                for (int v = 0; v < kViews; ++v) {
                    order.emplace_back(t, v);
                }
            }
            uint32_t seed = 4321u;
            auto next = [&seed]() { seed = seed * 1664525u + 1013904223u; return seed >> 8; }; // (a fixed sequence)
            for (int n = 0; n < 4 * kRenders; ++n) {
                order.emplace_back(1 + (int)(next() % N), (int)(next() % kViews));
            }
            int wrong = 0;
            for (size_t n = 0; n < order.size(); ++n) {
                const int t = order[n].first, v = order[n].second;
                if (!ok(render(img, t, v)) || (img.buffer != refs[(size_t)(t - 1) * kViews + v])) {
                    std::printf("  FAIL: one thread, render %zu: view %d of frame %d is wrong\n", n + 1, v, t);
                    ++wrong;
                }
            }
            if (wrong) {
                ++failures;
            } else {
                std::printf("  PASS: one thread, both views of each frame, then %d renders in a random order\n", 4 * kRenders);
            }
        }
        // the concurrent renders
        std::atomic<int> renderFailures(0), wrongView(0), wrongImage(0), started(0);
        std::vector<std::thread> threads;
        for (int k = 0; (k < kThreads) && refsOk; ++k) {
            threads.emplace_back([&, k]() {
                Clip img;
                setupClipImage(&img, W, H, kOfxImageComponentRGB, kOfxBitDepthFloat, true);
                uint32_t seed = 12345u + 977u * (uint32_t)k;
                auto next = [&seed]() { seed = seed * 1664525u + 1013904223u; return seed >> 8; }; // (a fixed sequence)
                ++started;
                while (started < kThreads) {
                    std::this_thread::yield();
                }
                for (int n = 0; n < kRenders; ++n) {
                    const int t = 1 + (int)(next() % N), v = (int)(next() % kViews);
                    if (!ok(render(img, t, v))) {
                        ++renderFailures;
                    } else if (img.buffer != refs[(size_t)(t - 1) * kViews + v]) {
                        ++(img.buffer == refs[(size_t)(t - 1) * kViews + (1 - v)] ? wrongView : wrongImage);
                    }
                }
            });
        }
        for (std::thread& th : threads) {
            th.join();
        }
        if (!threads.empty()) {
            std::printf("  %d threads x %d renders: %d failed, %d got the other view, %d another image\n", kThreads, kRenders, (int)renderFailures,
                        (int)wrongView, (int)wrongImage);
            if (renderFailures || wrongView || wrongImage) {
                std::printf("  FAIL: each concurrent render must give the image of its view and frame (issue #291)\n");
                ++failures;
            } else {
                std::printf("  PASS: each concurrent render gave the image of its view and frame\n");
            }
        }
        p->mainEntry(kOfxActionDestroyInstance, handle, nullptr, nullptr);
    }
    p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
    return failures;
}

// The streams of a movie are its views only if they match (CheckStreamPropertiesMatch()), and ReadFFmpeg sizes its
// decode buffer from the first stream. Two VP9 streams of the same size, the first one yuv420p and the second one
// yuv420p10le (the negative of the first), matched: the render of view 1 decoded 16-bit samples into the 8-bit buffer
// of the first stream (a heap overflow). The streams must decode to the same output pixel format: the second stream is
// not a view, and view 1 renders the first stream (an image that is not uniform, so not a black render) (PR #467).
int testReadFFmpegViewsPixelFormat(const std::string& outFile)
{
    const int W = 64, H = 48, N = 3;
    std::printf("==== ReadFFmpeg, a movie with a yuv420p and a yuv420p10le stream: they are not two views ====\n");
    // (the ffmpeg CLI writes the movie, and its FFmpeg build may differ from the one linked here)
    if (std::system("ffmpeg -hide_banner -loglevel quiet -f lavfi -i nullsrc=s=16x16 -frames:v 1 -c:v libvpx-vp9 -f null -") != 0) {
        std::printf("  SKIP: no libvpx-vp9 encoder in the ffmpeg CLI\n");
        return 0;
    }
    const std::string src = "testsrc2=s=" + std::to_string(W) + "x" + std::to_string(H) + ":r=25";
    const std::string cmd = "ffmpeg -y -loglevel error -f lavfi -i \"" + src + "\" -f lavfi -i \"" + src + ",negate\" -map 0:v -map 1:v -frames:v "
        + std::to_string(N) + " -c:v libvpx-vp9 -deadline realtime -pix_fmt:v:0 yuv420p -pix_fmt:v:1 yuv420p10le \"" + outFile + "\"";
    if (std::system(cmd.c_str()) != 0) { std::printf("  FAIL: %s\n", cmd.c_str()); return 1; }

    OfxPlugin* p = findPlugin("fr.inria.openfx.ReadFFmpeg");
    if (!p) { std::printf("  FAIL: ReadFFmpeg not found\n"); return 1; }
    const ViewCountGuard viewCount(2); // a stereo project (restored on return)
    Effect ctx;
    if (loadAndDescribe(p, ctx, ctx, kOfxImageEffectContextReader) != 0) { std::printf("  FAIL: load/describe\n"); return 1; }
    setOverrideString(&ctx, kOfxImageEffectFileParamName, outFile);
    int failures = 0;
    {
        Effect inst;
        inst.delegate = &ctx;
        setInstanceProps(inst, W, H, N, kOfxImageEffectContextReader);
        const OfxImageEffectHandle handle = EH(inst);
        if (!ok(p->mainEntry(kOfxActionCreateInstance, handle, nullptr, nullptr))) { std::printf("  FAIL: CreateInstance\n"); return 1; }
        instanceChanged(p, inst, kOfxImageEffectFileParamName);
        Clip* out = ctx.clips.count(kOfxImageEffectOutputClipName) ? ctx.clips[kOfxImageEffectOutputClipName] : nullptr;
        if (!out) { std::printf("  FAIL: no Output clip\n"); return 1; }
        out->connected = true;
        setupClipImage(out, W, H, kOfxImageComponentRGB, kOfxBitDepthFloat, true);
        { PropSet outArgs; if (!ok(p->mainEntry(kOfxImageEffectActionGetClipPreferences, handle, nullptr, PH(&outArgs)))) { std::printf("  FAIL: getClipPreferences\n"); return 1; } }
        Clip img;
        setupClipImage(&img, W, H, kOfxImageComponentRGB, kOfxBitDepthFloat, true);
        std::vector<uint8_t> views[2];
        for (int t = 1; t <= N; ++t) {
            for (int v = 0; v < 2; ++v) {
                const ThreadImageGuard imageGuard(&img.image);
                PropSet a = makeRenderInArgs((double)t, W, H);
                pSetInt(PH(&a), kFnOfxImageEffectPropView, 0, v);
                const OfxStatus st = p->mainEntry(kOfxImageEffectActionRender, handle, PH(&a), nullptr);
                if (!ok(st)) { std::printf("  FAIL: render of view %d, frame %d = %d\n", v, t, st); ++failures; }
                views[v] = img.buffer;
            }
            if (views[0] != views[1]) {
                std::printf("  FAIL: frame %d: view 1 must render the first stream, as view 0 (the yuv420p10le stream is not a view)\n", t);
                ++failures;
            }
            // the testsrc2 image, not a uniform (e.g. black) one
            const float* fp = reinterpret_cast<const float*>(views[0].data());
            const size_t nValues = (size_t)W * H * 3;
            float lo = fp[0], hi = fp[0];
            for (size_t i = 1; i < nValues; ++i) {
                lo = std::min(lo, fp[i]);
                hi = std::max(hi, fp[i]);
            }
            if (!(hi - lo > 0.25f)) {
                std::printf("  FAIL: frame %d: view 0 is uniform (values in [%g, %g]), not the test image\n", t, lo, hi);
                ++failures;
            }
        }
        p->mainEntry(kOfxActionDestroyInstance, handle, nullptr, nullptr);
    }
    p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
    if (!failures) {
        std::printf("  PASS: view 1 renders the first stream (%d frames)\n", N);
    }
    return failures;
}

// #458, POSIX only: DaVinci Resolve runs the plug-ins with umask 000. The files that the writers write (WriteOIIO's
// TIFF and tiled EXR, WritePFM's, WritePNG's if it is built, WriteFFmpeg's movie, whose mode is fixed after
// endSequenceRender) must not be writable by everyone: with umask 000 they are 0644 (as with umask 022), also when they
// replace an existing file of mode 0666 ("Overwrite" checked), and with umask 002 they keep 0664. An existing file of
// mode 0666 that a render keeps ("Overwrite" unchecked) keeps its mode. Exits with 77 (skipped) on MS Windows, which
// has no POSIX permissions.
int testWriterUmask(const std::string& outFile)
{
#ifdef _WIN32
    (void)outFile;
    std::printf("SKIP: no POSIX permissions on MS Windows\n");
    std::exit(77);
#else
    const int W = 64, H = 48, N = 2;
    std::printf("==== the writers, umask 000 and 002: the files they write are not writable by everyone (issue #458) ====\n");
    int failures = 0;
    const Expect expect { failures };
    auto modeOf = [](const std::string& file) {
        struct stat sb;
        return (::stat(file.c_str(), &sb) == 0) ? (int)(sb.st_mode & 07777) : -1;
    };
    // an existing file of mode 0666 (whatever the umask)
    auto makeExisting = [](const std::string& file) {
        std::FILE* f = std::fopen(file.c_str(), "wb");
        if (f) {
            std::fputs("old", f);
            std::fclose(f);
        }
        (void)::chmod(file.c_str(), 0666);
    };
    struct Case {
        const char* plugin;
        const char* ext;
        int tileSize; // the index of WriteOIIO's Tile Size option (0: Scan-Line Based)
    };
    std::vector<Case> cases = {
        { "fr.inria.openfx.WriteOIIO", "tif", 0 },
        { "fr.inria.openfx.WriteOIIO", "exr", 1 },
        { "fr.inria.openfx.WritePFM", "pfm", 0 },
        { "fr.inria.openfx.WriteFFmpeg", "mov", 0 },
    };
    if (findPlugin("fr.inria.openfx.WritePNG")) {
        cases.push_back({ "fr.inria.openfx.WritePNG", "png", 0 });
    } else {
        std::printf("  (no WritePNG in this build)\n");
    }
    const mode_t oldMask = ::umask(0);
    for (const mode_t mask : { (mode_t)0, (mode_t)002 }) {
        const int expected = (mask == 0) ? 0644 : 0664;
        for (const Case& c : cases) {
            for (const bool existing : { false, true }) {
                (void)::umask(mask);
                const std::string file = outFile + ".i458." + c.ext;
                std::remove(file.c_str());
                if (existing) makeExisting(file);
                WriterParams wp;
                if (c.tileSize) wp.ints.emplace_back("tileSize", c.tileSize);
                WriterSession s;
                if (s.create(file, W, H, N, wp, c.plugin)) { ++failures; continue; }
                const int failed = s.renderAll(N);
                const int mode = modeOf(file);
                char what[200];
                std::snprintf(what, sizeof(what), "umask %03o: %s writes %s%s with mode %04o (expected %04o)",
                              (unsigned)mask, c.plugin, c.ext, existing ? " over an existing 0666 file" : "",
                              (unsigned)mode, (unsigned)expected);
                expect(!failed && (mode == expected),
                       std::string(what) + (failed ? " (the render failed: \"" + persistentError() + "\")" : std::string()));
                std::remove(file.c_str());
            }
        }
    }
    {
        // an existing image file of mode 0666, which a render with "Overwrite" unchecked keeps: it keeps its mode
        (void)::umask(0);
        const std::string file = outFile + ".i458-existing.pfm";
        std::remove(file.c_str());
        makeExisting(file);
        WriterParams wp;
        wp.ints = { { "overwrite", 0 } };
        WriterSession s;
        if (s.create(file, W, H, 1, wp, "fr.inria.openfx.WritePFM")) { ++failures; }
        else {
            const int failed = s.renderAll(1);
            const int mode = modeOf(file);
            char what[160];
            std::snprintf(what, sizeof(what),
                          "umask 000: an existing file of mode 0666 that the render keeps (Overwrite unchecked) keeps it: %04o",
                          (unsigned)mode);
            expect(!failed && (mode == 0666), what);
        }
        std::remove(file.c_str());
    }
    (void)::umask(oldMask);
    if (!failures) std::printf("  PASS\n");
    return failures;
#endif
}

// #470: WriteFFmpeg with "Overwrite" unchecked. A new movie must be written: beginEncode() created the file, which
// renderFile() took for an existing one, so every frame was skipped and the render failed ("No frame was written").
// Rendering again (another image) to the same movie must fail in beginSequenceRender, with an error that says that the
// movie exists and "Overwrite" is unchecked, and leave the movie as it is; with "Overwrite" checked, the movie is
// written again.
int testWriterNoOverwrite(const std::string& outFile)
{
    const int W = 64, H = 48, N = 3;
    const std::string file = outFile + ".i470.mov";
    std::printf("==== WriteFFmpeg, Overwrite unchecked: a new movie is written, an existing one fails the render and is kept (issue #470) ====\n");
    std::remove(file.c_str());
    int failures = 0;
    const Expect expect { failures };
    // the first component (Y') of pixel (8, 8) of the first frame of the movie, or -1
    auto firstY = [&file]() {
        int w = 0, h = 0, depth = 0;
        std::vector<std::vector<int>> values;
        return (!probePixels(file, { { 8, 8 } }, &w, &h, &depth, &values) && !values.empty() && !values[0].empty()) ? values[0][0] : -1;
    };
    WriterParams wp;
    wp.ints = { { "overwrite", 0 } };
    std::string first;
    {
        WriterSession s;
        if (s.create(file, W, H, N, wp)) return 1;
        msgClear(nullptr);
        // a sequence render that begins while one is active fails, and the active one writes all its frames
        OfxStatus st = s.begin(N);
        const OfxStatus overlapping = s.begin(N);
        const std::string error = persistentError();
        // (no end for it: Natron 2.6 ends only the begins that succeeded, and an end with the active render's
        // arguments ends the active render, #507)
        expect(!ok(overlapping) && (error.find("Another render") != std::string::npos),
               "a sequence render that begins while one is active fails (" + std::to_string(overlapping) + ", \"" + error + "\")");
        msgClear(nullptr);
        int failed = ok(st) ? 0 : 1;
        for (int t = 1; t <= N; ++t) failed += ok(s.render(t)) ? 0 : 1;
        failed += ok(s.end(N)) ? 0 : 1;
        int nFrames = 0, nIFrames = 0;
        expect(!failed && !probeVideoFrames(file, &nFrames, &nIFrames) && (nFrames == N),
               "a new movie is written: " + std::to_string(nFrames) + " frames (error: \"" + persistentError() + "\")");
        first = fileContents(file);
    }
    const int y0 = firstY();
    if (first.empty()) { std::printf("  FAIL: no movie\n"); return failures + 1; }
    {
        WriterSession s;
        if (s.create(file, W, H, N, wp)) return failures + 1;
        // another image: opaque dark grey (the first one is the mid-grey of WriterSession, whose alpha is 0.5: WriteFFmpeg
        // unpremultiplies it to white, whatever the grey)
        float* pix = s.sourcePixels();
        for (size_t i = 0; i < (size_t)W * H; ++i) {
            pix[4 * i] = pix[4 * i + 1] = pix[4 * i + 2] = 0.25f;
            pix[4 * i + 3] = 1.f;
        }
        msgClear(nullptr);
        const OfxStatus st = s.begin(N);
        const std::string error = persistentError();
        s.end(N); // as a host does after a failed beginSequenceRender
        expect(!ok(st), "beginSequenceRender of the existing movie fails (" + std::to_string(st) + ")");
        expect(fileContents(file) == first, "the existing movie is unchanged");
        expect((error.find("exists") != std::string::npos) && (error.find("Overwrite") != std::string::npos),
               "the error says that the movie exists and Overwrite is unchecked: \"" + error + "\"");
        s.setInt("overwrite", 1);
        msgClear(nullptr);
        const int failedAgain = s.renderAll(N);
        const int y1 = firstY();
        expect(!failedAgain && (y1 >= 0) && (y1 != y0),
               "with Overwrite checked, the movie is written again, with the other image: Y' " + std::to_string(y1) + ", was " + std::to_string(y0)
                   + " (error: \"" + persistentError() + "\")");
    }
    std::remove(file.c_str());
    if (!failures) std::printf("  PASS\n");
    return failures;
}

// #507: a sequence render of a movie that begins while another one is active fails, and its endSequenceRender, if
// the host sends it (the OFX spec does not say; Natron 2.6 ends only the begins that succeeded), must not end the
// active render: it used to close the movie, whose next frames then failed. GenericWriter tells the ends apart by
// their arguments (render scale, interactive, and the frame range and step, which the Support library passes to
// endSequenceRender since NatronGitHub/openfx#443), and by the rejected begins it saw. An end that may be the active
// render's ends it, even if a rejected begin had the same arguments, so that the active movie always gets its trailer
// (maintainer decision, 2026-12-02). The hosts:
//   - "no end" (Natron 2.6): no end for the rejected begin, with the active render's arguments, at scale 0.5,
//     interactive, or with another frame range: the active render's own end must end it (an end taken for the
//     rejected begin's would leave the movie without its trailer, and the instance locked);
//   - "end": the rejected begin's end comes at once, at render scale 0.5 (writers render at scale 1 only), or with
//     another frame range (frames 1 to 2): it does nothing;
//   - "end that ends the active render": the rejected begin's end has the active render's arguments (scale 1, frames 1
//     to 3, or a host whose ends have no frame range and step, as before openfx#443): it ends the active render,
//     whose next frames then fail; the instance is not locked;
//   - "reverse": a begin at scale 0.5 is rejected while nothing is active, and its end comes after a new begin;
//   - "another end": a begin at scale 0.5 is rejected and ended, then the active render is ended at scale 0.5 (a
//     host whose end has other arguments than its begin, as test-writer-render-scale's): that end is its end.
// The active render must write all its frames (unless the rejected begin's end ended it), and the next render of the
// instance must work.
int testWriterOverlappingBeginEnd(const std::string& outFile)
{
    const int W = 64, H = 48, N = 3;
    const std::string file = outFile + ".i507.mov";
    std::printf("==== WriteFFmpeg: the end of a rejected begin does not end the active movie render (issue #507) ====\n");
    int failures = 0;
    const Expect expect { failures };
    struct Case {
        const char* name;
        double scale;     // the render scale of the rejected begin
        bool interactive; // kOfxPropIsInteractive of the rejected begin
        bool end;         // the host sends the end of the rejected begin
        bool reverse;     // rejected before the active render begins, ended after
        double endScale = 1.; // the render scale of the active render's end
        int rejectedLast = N; // the last frame of the rejected begin (its first one is 1)
        bool endsWithoutFrameRange = false; // no frame range and step in the ends
        bool endsActive = false; // the rejected begin's end has the active render's arguments: it ends that render
    };
    const Case cases[] = {
        { "overlapping, scale 1, no end", 1., false, false, false },
        { "overlapping, scale 1, then its end, which ends the active render", 1., false, true, false, 1., N, false, true },
        { "overlapping, scale 0.5, then its end", 0.5, false, true, false },
        { "overlapping, scale 0.5, no end", 0.5, false, false, false },
        { "overlapping, interactive, no end", 1., true, false, false },
        { "scale 0.5 while nothing is active, its end after a new begin", 0.5, false, true, true },
        { "overlapping, scale 0.5, then its end, and the active render's end at scale 0.5", 0.5, false, true, false, 0.5 },
        { "overlapping, frames 1 to 2, then its end", 1., false, true, false, 1., 2 },
        { "overlapping, frames 1 to 2, no end", 1., false, false, false, 1., 2 },
        { "overlapping, frames 1 to 2, no end, ends without frame range", 1., false, false, false, 1., 2, true },
        { "overlapping, scale 1, then its end, ends without frame range, which ends the active render", 1., false, true, false, 1., N, true, true },
        { "overlapping, frames 1 to 2, then its end, ends without frame range, which ends the active render", 1., false, true, false, 1., 2, true, true },
    };
    for (const Case& c : cases) {
        std::remove(file.c_str());
        WriterSession s;
        if (s.create(file, W, H, N, WriterParams())) return failures + 1;
        s.setEndWithoutFrameRange(c.endsWithoutFrameRange);
        msgClear(nullptr);
        OfxStatus st = kOfxStatOK, rejected = kOfxStatOK, rejectedEnd = kOfxStatOK;
        std::string error;
        auto reject = [&]() {
            s.setInteractive(c.interactive);
            rejected = s.begin(c.rejectedLast, c.scale);
            error = persistentError();
            s.setInteractive(false);
        };
        auto endRejected = [&]() {
            s.setInteractive(c.interactive);
            rejectedEnd = s.end(c.rejectedLast, c.scale);
            s.setInteractive(false);
        };
        if (c.reverse) {
            reject();
            st = s.begin(N);
            endRejected();
        } else {
            st = s.begin(N);
            reject();
            if (c.end) endRejected();
        }
        expect(ok(st) && !ok(rejected), std::string(c.name) + ": the begin is rejected (" + std::to_string(rejected) + ", \"" + error + "\")");
        msgClear(nullptr);
        int nFrames = 0, nIFrames = 0;
        if (c.endsActive) {
            expect(ok(rejectedEnd), std::string(c.name) + ": that end succeeds (" + std::to_string(rejectedEnd) + ")");
        } else {
            int failed = ok(rejectedEnd) ? 0 : 1;
            for (int t = 1; t <= N; ++t) failed += ok(s.render(t)) ? 0 : 1;
            failed += ok(s.end(N, c.endScale)) ? 0 : 1;
            expect(!failed && !probeVideoFrames(file, &nFrames, &nIFrames) && (nFrames == N),
                   std::string(c.name) + ": the active render writes the movie: " + std::to_string(nFrames) + " frames (error: \"" + persistentError() + "\")");
        }
        std::remove(file.c_str());
        msgClear(nullptr);
        const int failedAgain = s.renderAll(N);
        expect(!failedAgain && !probeVideoFrames(file, &nFrames, &nIFrames) && (nFrames == N),
               std::string(c.name) + ": the next render writes the movie: " + std::to_string(nFrames) + " frames");
    }
    std::remove(file.c_str());
    if (!failures) std::printf("  PASS\n");
    return failures;
}

// #237: the frame numbers in the messages of the readers and writers are the ones the host shows the user, the time
// plus the output clip's kOfxImageClipPropDisplayTimeOffset ("Plugins should add this value to internal OFX frame
// numbers when displayed in a plugin user interface", ofxImageEffect.h). With an offset of 1000:
//   - GenericReader: ReadFFmpeg's Frame Info button at time 3, with no file, says "no file at frame 1003";
//   - GenericWriter: WriteFFmpeg renders frame 1 after frames 1 to 3 of a movie, whose error names frames 1001 and
//     1003.
// With an offset of 1000000 (e.g. a timecode-based start frame), the frames are printed as integers ("1000001", not
// "1e+06"). Without the property (a host that doesn't set it), the frames are the times.
int testDisplayTimeOffset(const std::string& outFile)
{
    const int W = 64, H = 48, N = 3;
    std::printf("==== ReadFFmpeg and WriteFFmpeg: the frames in the messages include the display time offset (issue #237) ====\n");
    int failures = 0;
    const Expect expect { failures };
    for (const double offset : { 1000., 1000000., 0. }) {
        const bool withOffset = (offset != 0.);
        const std::string tag = withOffset ? "offset " + std::to_string((int)offset) + ": " : "no offset: ";
        auto frame = [offset](double t) { return std::to_string((int)(t + offset)); };
        {
            OfxPlugin* p = findPlugin("fr.inria.openfx.ReadFFmpeg");
            if (!p) { std::printf("  FAIL: ReadFFmpeg not found\n"); return failures + 1; }
            Effect ctx;
            if (loadAndDescribe(p, ctx, ctx, kOfxImageEffectContextReader) != 0) { std::printf("  FAIL: load/describe\n"); return failures + 1; }
            Effect inst;
            inst.delegate = &ctx;
            setInstanceProps(inst, W, H, N, kOfxImageEffectContextReader);
            if (!ok(p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr))) { std::printf("  FAIL: CreateInstance\n"); return failures + 1; }
            Clip* out = ctx.clips.count(kOfxImageEffectOutputClipName) ? ctx.clips[kOfxImageEffectOutputClipName] : nullptr;
            expect(out != nullptr, "ReadFFmpeg has an Output clip");
            if (out && withOffset) pSetDouble(PH(&out->props), kOfxImageClipPropDisplayTimeOffset, 0, offset);
            {
                std::lock_guard<std::mutex> lock(gMessagesMutex);
                gMessages.clear();
            }
            const OfxStatus st = instanceChanged(p, inst, "frameInfo", kOfxChangeUserEdited, kOfxTypeParameter, 3.);
            std::string got;
            {
                std::lock_guard<std::mutex> lock(gMessagesMutex);
                got = gMessages;
            }
            const std::string want = "no file at frame " + frame(3.) + ".";
            expect(ok(st) && (got.find(want) != std::string::npos), tag + "ReadFFmpeg's Frame Info at time 3 with no file says \"" + want + "\" (" + got + ")");
            p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
            p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
        }
        {
            const std::string file = outFile + ".i237.mov";
            const ScopedRemove removeFile({ file });
            WriterSession s;
            if (s.create(file, W, H, N, WriterParams())) return failures + 1;
            Clip* out = s.context().clips.count(kOfxImageEffectOutputClipName) ? s.context().clips[kOfxImageEffectOutputClipName] : nullptr;
            expect(out != nullptr, "WriteFFmpeg has an Output clip");
            if (out && withOffset) pSetDouble(PH(&out->props), kOfxImageClipPropDisplayTimeOffset, 0, offset);
            msgClear(nullptr);
            int failed = ok(s.begin(N)) ? 0 : 1;
            for (int t = 1; t <= N; ++t) failed += ok(s.render(t)) ? 0 : 1;
            expect(!failed, tag + "WriteFFmpeg renders frames 1 to 3 (error: \"" + persistentError() + "\")");
            const OfxStatus st = s.render(1.);
            const std::string error = persistentError();
            const std::string want = "Frame " + frame(1.) + " was rendered after frame " + frame(3.);
            expect(!ok(st) && (error.find(want) != std::string::npos), tag + "WriteFFmpeg's error for frame 1 after frame 3 says \"" + want + "\" (" + error + ")");
            s.end(N);
        }
    }
    if (!failures) std::printf("  PASS\n");
    return failures;
}

// #470: the one-sequence-render-at-a-time guard of GenericWriter is for movies only. A host renders the frames of a writer
// that is not sequential (the image writers) as sequence renders of one frame each, beginSequenceRender(t, t) and
// endSequenceRender around each render, and may render them concurrently, with no lock for a fully-safe plug-in (Natron:
// Engine/EffectInstanceRenderRoI.cpp). Two overlapping ones on one WritePFM instance must both succeed and write both files.
int testWriterImageOverlappingBegins(const std::string& outFile)
{
    const int W = 8, H = 4;
    std::printf("==== WritePFM, two overlapping one-frame sequence renders on one instance: both write their file (issue #470) ====\n");
    auto frameFile = [&outFile](double t) { return outFile + ".i470." + std::to_string((int)t) + ".pfm"; };
    std::remove(frameFile(1.).c_str());
    std::remove(frameFile(2.).c_str());
    int failures = 0;
    const Expect expect { failures };
    {
        WriterSession s;
        if (s.create(outFile + ".i470.#.pfm", W, H, 2, WriterParams(), "fr.inria.openfx.WritePFM")) return 1;
        // the file of each frame, as the host gives it (getValueAtTime)
        s.context().params[kOfxImageEffectFileParamName].stringAtTime = frameFile;
        msgClear(nullptr);
        const OfxStatus b1 = s.begin(1., 1., 1.);
        const OfxStatus b2 = s.begin(2., 2., 1.);
        const std::string beginError = persistentError();
        const OfxStatus r1 = s.render(1.);
        const OfxStatus r2 = s.render(2.);
        const OfxStatus e1 = s.end(1., 1., 1.);
        const OfxStatus e2 = s.end(2., 2., 1.);
        expect(ok(b1) && ok(b2), "both begins succeed (" + std::to_string(b1) + ", " + std::to_string(b2) + ", \"" + beginError + "\")");
        expect(ok(r1) && ok(r2) && ok(e1) && ok(e2), "both renders and ends succeed (" + std::to_string(r1) + ", " + std::to_string(r2) + ", " +
                                                         std::to_string(e1) + ", " + std::to_string(e2) + ", \"" + persistentError() + "\")");
        expect((fileSize(frameFile(1.)) > 0) && (fileSize(frameFile(2.)) > 0), "both files are written");
    }
    std::remove(frameFile(1.).c_str());
    std::remove(frameFile(2.).c_str());
    if (!failures) std::printf("  PASS\n");
    return failures;
}

// #470: the guard against overlapping sequence renders of a movie is released by endSequenceRender, whatever the file
// is then. The file param may change during a render: from out.mov to out.png (an image file for WriteFFmpeg), the end
// used to keep the guard, and every later sequence render of a movie on that instance failed with "Another render is
// currently active".
int testWriterFileChangeDuringRender(const std::string& outFile)
{
    const int W = 64, H = 48, N = 2;
    const std::string movie = outFile + ".i470fc.mov", image = outFile + ".i470fc.png";
    std::printf("==== WriteFFmpeg, the file changes from a movie to an image during a render: the next movie render begins (issue #470) ====\n");
    std::remove(movie.c_str());
    int failures = 0;
    const Expect expect { failures };
    {
        WriterSession s;
        if (s.create(movie, W, H, N, WriterParams())) return 1;
        msgClear(nullptr);
        OfxStatus st = s.begin(N);
        expect(ok(st), "begin on " + movie + " (" + std::to_string(st) + ")");
        s.setFilename(image);
        s.end(N);
        s.setFilename(movie);
        msgClear(nullptr);
        st = s.begin(N);
        const std::string error = persistentError();
        expect(ok(st), "after an end with the file changed to " + image + ", the next begin on the movie succeeds (" + std::to_string(st) + ", \"" + error + "\")");
        int failed = ok(st) ? 0 : 1;
        for (int t = 1; t <= N; ++t) failed += ok(s.render(t)) ? 0 : 1;
        failed += ok(s.end(N)) ? 0 : 1;
        int nFrames = 0, nIFrames = 0;
        expect(!failed && !probeVideoFrames(movie, &nFrames, &nIFrames) && (nFrames == N),
               "that render writes the movie: " + std::to_string(nFrames) + " frames (error: \"" + persistentError() + "\")");
    }
    std::remove(movie.c_str());
    std::remove(image.c_str());
    if (!failures) std::printf("  PASS\n");
    return failures;
}

// #460: WriteFFmpeg refused every sequence render with kOfxPropIsInteractive set ("a single frame render due to user
// interaction in a GUI", ofxImageEffect.h), which some hosts (Resolve, Fusion, Flame) also set for final renders. A
// render of several frames must write the movie; a single-frame interactive render (a viewer) is still refused.
int testWriteFFmpegInteractive(const std::string& outFile)
{
    const int W = 64, H = 48, N = 3;
    const std::string file = outFile + ".i460.mov";
    std::printf("==== WriteFFmpeg, kOfxPropIsInteractive set: a render of several frames writes the movie (issue #460) ====\n");
    std::remove(file.c_str());
    int failures = 0;
    const Expect expect { failures };
    {
        WriterSession s;
        if (s.create(file, W, H, N, WriterParams())) return 1;
        s.setInteractive(true);
        msgClear(nullptr);
        const int failed = s.renderAll(N);
        int nFrames = 0, nIFrames = 0;
        expect(!failed && !probeVideoFrames(file, &nFrames, &nIFrames) && (nFrames == N),
               "interactive, frames 1 to " + std::to_string(N) + ": the movie has " + std::to_string(nFrames) + " frames (error: \"" + persistentError() + "\")");
    }
    std::remove(file.c_str());
    {
        WriterSession s;
        if (s.create(file, W, H, 1, WriterParams())) return failures + 1;
        s.setInteractive(true);
        msgClear(nullptr);
        const OfxStatus st = s.begin(1., 1., 1.);
        const std::string error = persistentError();
        s.end(1., 1., 1.);
        expect(!ok(st) && (error.find("non-interactive") != std::string::npos) && (fileSize(file) < 0),
               "interactive, a single frame: refused, no file (" + std::to_string(st) + ", \"" + error + "\")");
    }
    std::remove(file.c_str());
    if (!failures) std::printf("  PASS\n");
    return failures;
}

// #457: GenericWriter's Input Premult (WritePFM) follows the premultiplication of the input when it is connected (a user
// edit of the Source clip), unless the user set it: some hosts connect the input of a loaded project with a user edit,
// which overwrote the saved value. The saved inputPremultSet param tells that the user set it. The Output Components
// are kept (#522: DEBUG builds set them from the input). WriteFFmpeg keeps the FPS of a loaded project (#521), and
// connecting its input clears the error of an earlier render (#548: WriteFFmpegPlugin::changedClip() did not call
// GenericWriterPlugin::changedClip(), whose clearPersistentMessage() Nuke needs to render again after an error).
int testWriterInputConnect(const std::string& outFile)
{
    const int W = 16, H = 8;
    const std::string file = outFile + ".i457.pfm";
    std::printf("==== WritePFM: connecting the input sets Input Premult, unless the user set it, and keeps the Output Components; WriteFFmpeg follows the input's FPS in a new instance, keeps a saved FPS, and clears an earlier error (issues #457, #522, #521, #548) ====\n");
    int failures = 0;
    const Expect expect { failures };
    // the user connects the Source clip, with premultiplication premult (Input Premult: 0 Opaque, 1 PreMultiplied,
    // 2 UnPreMultiplied)
    auto connect = [](WriterSession& s, const char* premult) {
        pSetString(PH(&s.source().props), kOfxImageEffectPropPreMultiplication, 0, premult);
        pSetDouble(PH(&s.source().props), kOfxImageEffectPropFrameRate, 0, 25.); // (read by changedClip())
        const OfxStatus st = s.instanceChanged(kOfxTypeClip, kOfxImageEffectSimpleSourceClipName);
        if (!ok(st)) std::printf("  instanceChanged(Source clip) = %d\n", st);
        return st;
    };
    auto premult = [](WriterSession& s) { return paramInt(&s.context().params["inputPremult"], 0); };
    {
        WriterSession s;
        if (s.create(file, W, H, 1, WriterParams(), "fr.inria.openfx.WritePFM")) return 1;
        expect(ok(connect(s, kOfxImageOpaque)) && (premult(s) == 0), "a new instance: the input sets it (" + std::to_string(premult(s)) + ")");
        expect(ok(connect(s, kOfxImagePreMultiplied)) && (premult(s) == 1), "another input: it follows (" + std::to_string(premult(s)) + ")");
        // the user sets it, then connects another input
        s.setInt("inputPremult", 2);
        s.instanceChanged(kOfxTypeParameter, "inputPremult");
        expect(ok(connect(s, kOfxImageOpaque)) && (premult(s) == 2), "set by the user, then an input is connected: kept (" + std::to_string(premult(s)) + ")");
    }
    {
        // a loaded project whose Input Premult the user set (saved inputPremultSet)
        WriterParams wp;
        wp.ints = { { "inputPremult", 2 }, { "inputPremultSet", 1 } };
        WriterSession s;
        if (s.create(file, W, H, 1, wp, "fr.inria.openfx.WritePFM")) {
            ++failures;
        } else {
            expect(ok(connect(s, kOfxImageOpaque)) && (premult(s) == 2), "a loaded project, set by the user: kept (" + std::to_string(premult(s)) + ")");
        }
    }
    {
        // #522: the Output Components of a loaded project (RGB) are kept when an RGBA input is connected: DEBUG builds
        // (test-writer-input-connect-debug) set them from the input
        WriterSession s;
        if (s.create(file, W, H, 1, WriterParams(), "fr.inria.openfx.WritePFM") || !s.setChoice("outputComponents", "RGB")) {
            ++failures;
        } else {
            const int rgb = choiceIndex(s.context(), "outputComponents", "RGB");
            const OfxStatus st = connect(s, kOfxImagePreMultiplied);
            const int comps = paramInt(&s.context().params["outputComponents"], 0);
            expect(ok(st) && (comps == rgb), "Output Components RGB, then an RGBA input is connected: kept (" + std::to_string(comps)
                       + ", RGB is " + std::to_string(rgb) + ")");
        }
    }
    {
        // #521: WriteFFmpeg, a loaded project with an FPS of 30: a 25 fps input connected with a user edit keeps it
        // (WriteFFmpeg's setOutputFrameRate(), which GenericWriterPlugin::changedClip() calls, keeps an FPS other than
        // the default: #548)
        const std::string mov = outFile + ".i521.mov";
        WriterParams wp;
        wp.doubles = { { "fps", 30. } };
        WriterSession s;
        if (s.create(mov, W, H, 1, wp)) {
            ++failures;
        } else {
            const OfxStatus st = connect(s, kOfxImageOpaque);
            const double fps = paramDouble(&s.context().params["fps"], 0);
            expect(ok(st) && (fps == 30.), "WriteFFmpeg, a loaded project with an FPS of 30, a 25 fps input is connected: kept (" + std::to_string(fps) + ")");
        }
        std::remove(mov.c_str());
    }
    {
        // #548: WriteFFmpeg, a render that failed (a single-frame interactive render, #460) leaves its error; connecting
        // the input clears it, and sets Input Premult, as for the other writers (WriteFFmpeg's own updatePixelFormat()
        // also refreshed the message before)
        const std::string mov = outFile + ".i548.mov";
        WriterSession s;
        if (s.create(mov, W, H, 1, WriterParams())) {
            ++failures;
        } else {
            msgClear(nullptr);
            s.setInteractive(true);
            const OfxStatus begin = s.begin(1., 1., 1.);
            s.end(1., 1., 1.);
            s.setInteractive(false);
            const std::string before = persistentError();
            const OfxStatus st = connect(s, kOfxImageOpaque);
            const std::string after = persistentError();
            expect(!ok(begin) && !before.empty(), "WriteFFmpeg, a single-frame interactive render fails with an error (\"" + before + "\")");
            expect(ok(st) && after.empty(), "WriteFFmpeg, then the input is connected: the error is cleared (\"" + after + "\")");
            // and, as for the other writers, the input sets Input Premult in a new instance (#457)
            const OfxStatus st2 = connect(s, kOfxImageUnPreMultiplied);
            expect(ok(st2) && (premult(s) == 2), "WriteFFmpeg, a new instance, an unpremultiplied input is connected: it sets Input Premult (" + std::to_string(premult(s)) + ")");
        }
        std::remove(mov.c_str());
    }
    {
        // #548: WriteFFmpeg's FPS on connect (a 25 fps input): a new instance follows the input, also a reconnection to
        // another input in the same session, but not a disconnection; an FPS that the user set (also to the default,
        // 24), or that a project saved with fpsSet, is kept
        const std::string mov = outFile + ".i548fps.mov";
        auto fps = [](WriterSession& s) { return paramDouble(&s.context().params["fps"], 0); };
        {
            WriterSession s;
            if (s.create(mov, W, H, 1, WriterParams())) {
                ++failures;
            } else {
                const OfxStatus st = connect(s, kOfxImageOpaque);
                expect(ok(st) && (fps(s) == 25.), "WriteFFmpeg, a new instance, a 25 fps input is connected: it follows (" + std::to_string(fps(s)) + ")");
                // reconnected to a 30 fps input in the same session: it follows again
                pSetDouble(PH(&s.source().props), kOfxImageEffectPropFrameRate, 0, 30.);
                const OfxStatus st30 = s.instanceChanged(kOfxTypeClip, kOfxImageEffectSimpleSourceClipName);
                expect(ok(st30) && (fps(s) == 30.), "WriteFFmpeg, then a 30 fps input is connected: it follows (" + std::to_string(fps(s)) + ")");
                // disconnected (a host may give a frame rate of 0 then): the FPS is kept
                pSetInt(PH(&s.source().props), kOfxImageClipPropConnected, 0, 0);
                pSetDouble(PH(&s.source().props), kOfxImageEffectPropFrameRate, 0, 0.);
                const OfxStatus stOff = s.instanceChanged(kOfxTypeClip, kOfxImageEffectSimpleSourceClipName);
                expect(ok(stOff) && (fps(s) == 30.), "WriteFFmpeg, then the input is disconnected: kept (" + std::to_string(fps(s)) + ")");
            }
        }
        {
            WriterSession s;
            if (s.create(mov, W, H, 1, WriterParams())) {
                ++failures;
            } else {
                s.setFps(24.);
                s.instanceChanged(kOfxTypeParameter, "fps"); // (a user edit)
                const OfxStatus st = connect(s, kOfxImageOpaque);
                expect(ok(st) && (fps(s) == 24.), "WriteFFmpeg, the user set the FPS to 24, a 25 fps input is connected: kept (" + std::to_string(fps(s)) + ")");
            }
        }
        {
            WriterParams wp;
            wp.ints = { { "fpsSet", 1 } };
            WriterSession s;
            if (s.create(mov, W, H, 1, wp)) {
                ++failures;
            } else {
                const OfxStatus st = connect(s, kOfxImageOpaque);
                expect(ok(st) && (fps(s) == 24.), "WriteFFmpeg, a loaded project with an FPS of 24 set by the user, a 25 fps input is connected: kept (" + std::to_string(fps(s)) + ")");
            }
        }
        std::remove(mov.c_str());
    }
    {
        // #548: the base's changedClip() clears the persistent message for any clip: a changedClip on the Output clip
        // (Natron 3 sends them) must keep WriteFFmpeg's settings error (an invalid Start Timecode), which its
        // _shownSettingsMessage used to hide until the text changed
        const std::string mov = outFile + ".i548msg.mov";
        WriterSession s;
        if (s.create(mov, W, H, 1, WriterParams())) {
            ++failures;
        } else {
            s.setString("startTimecode", "99:99:99:99");
            s.instanceChanged(kOfxTypeParameter, "startTimecode");
            const std::string before = persistentError();
            const OfxStatus st = s.instanceChanged(kOfxTypeClip, kOfxImageEffectOutputClipName);
            const std::string after = persistentError();
            expect(!before.empty(), "WriteFFmpeg, an invalid Start Timecode: an error (\"" + before + "\")");
            expect(ok(st) && (after == before), "WriteFFmpeg, then a changedClip on the Output clip: the error is still shown (\"" + after + "\")");
        }
        std::remove(mov.c_str());
    }
    if (!failures) std::printf("  PASS\n");
    return failures;
}

// #536: WriteOIIO hides Output Components while the output plane can not be found, e.g. before its input gives its
// planes. It showed it again after GenericWriter had read it as hidden, in the same getClipPreferences: that call then
// set neither the clip components nor the Process checkboxes from it, and the host does not call it again for a param
// that is shown (no value change). In a multi-planar host (dynamic choices), in the given context (Writer or General):
// a first getClipPreferences while the Source clip has no planes hides Output Components; once the Source clip has its
// Color plane (RGBA), a single getClipPreferences must show it, with the Process R, G and B checkboxes (Output
// Components is RGB), and ask for RGB on the Source and Output clips (in the Writer context, RGB or nothing: #538);
// the host then gives the images that it asks for, and the PNG file has 3 channels (not the 4 of the input).
int testWriteOIIOClipPreferencesAfterPlaneFound(const std::string& outFile, const char* context)
{
    const int W = 8, H = 4;
    const bool general = !std::strcmp(context, kOfxImageEffectContextGeneral);
    const std::string file = outFile + (general ? ".i536.general.png" : ".i536.writer.png");
    std::printf("==== WriteOIIO, %s context: the output plane is found, the same getClipPreferences sets the clips and the Process checkboxes from Output Components (issue #536) ====\n",
                general ? "General" : "Writer");
    std::remove(file.c_str());
    const ScopedRemove removeFile { file };
    OfxPlugin* p = findPlugin("fr.inria.openfx.WriteOIIO");
    if (!p) { std::printf("  FAIL: WriteOIIO not found\n"); return 1; }
    int failures = 0;
    const Expect expect { failures };
    Effect ctx;
    if (loadAndDescribe(p, ctx, ctx, context) != 0) { std::printf("  FAIL: load/describe\n"); return 1; }
    setOverrideString(&ctx, kOfxImageEffectFileParamName, file);
    const int rgb = choiceIndex(ctx, "outputComponents", "RGB");
    if ((rgb < 0) || !ctx.params.count(kNatronOfxParamOutputChannels)) {
        std::printf("  FAIL: no RGB Output Components (%d), or no output layer param (not a multi-planar host)\n", rgb);
        p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
        return 1;
    }
    setOverrideInt(&ctx, "outputComponents", rgb);
    Effect inst;
    inst.delegate = &ctx;
    setInstanceProps(inst, W, H, 1, context);
    if (!ok(p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr))) {
        std::printf("  FAIL: CreateInstance\n");
        p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
        return 1;
    }
    setDefaultCheckboxesSecret(ctx);
    Clip* src = ctx.clips[kOfxImageEffectSimpleSourceClipName];
    src->connected = true;
    setupClipImage(src, W, H, kOfxImageComponentRGBA, kOfxBitDepthFloat, true);
    Clip* dst = ctx.clips[kOfxImageEffectOutputClipName];
    setupClipImage(dst, W, H, kOfxImageComponentRGBA, kOfxBitDepthFloat, true);
    auto isSecret = [&ctx](const char* name) {
        int secret = 1;
        const auto it = ctx.params.find(name);
        return (it == ctx.params.end()) || (pGetInt(PH(it->second.props), kOfxParamPropSecret, 0, &secret) != kOfxStatOK) || secret;
    };
    // the components that the clip preferences ask for on the clip, or "" (not set)
    auto prefComponents = [](const PropSet& outArgs, const char* clip) {
        const auto it = outArgs.props.find(std::string("OfxImageClipPropComponents_") + clip);
        return ((it == outArgs.props.end()) || it->second.s.empty()) ? std::string() : it->second.s[0];
    };
    {
        // the Source clip has no planes yet (setupClipImage() gave it its Color plane, #540): the output plane is not
        // found
        src->props.props.erase(kFnOfxImageEffectPropComponentsPresent);
        PropSet outArgs;
        p->mainEntry(kOfxImageEffectActionGetClipPreferences, EH(inst), nullptr, PH(&outArgs));
        expect(isSecret("outputComponents"), "no plane: Output Components is hidden");
    }
    // the Source clip gives its Color plane; one getClipPreferences
    pSetString(PH(&src->props), kFnOfxImageEffectPropComponentsPresent, 0, kFnOfxImagePlaneColour);
    PropSet outArgs;
    p->mainEntry(kOfxImageEffectActionGetClipPreferences, EH(inst), nullptr, PH(&outArgs));
    expect(!isSecret("outputComponents"), "the plane is found: Output Components is shown");
    const bool boxes = !isSecret(kNatronOfxParamProcessR) && !isSecret(kNatronOfxParamProcessG) && !isSecret(kNatronOfxParamProcessB) && isSecret(kNatronOfxParamProcessA);
    expect(boxes, "in the same call, the Process R, G and B checkboxes are shown, and A is hidden");
    const std::string srcComps = prefComponents(outArgs, kOfxImageEffectSimpleSourceClipName);
    const std::string dstComps = prefComponents(outArgs, kOfxImageEffectOutputClipName);
    if (general) {
        expect((srcComps == kOfxImageComponentRGB) && (dstComps == kOfxImageComponentRGB),
               "in the same call, the clip preferences ask for RGB (Output Components) on the Source and Output clips (Source: \"" + srcComps + "\", Output: \"" + dstComps + "\")");
    } else {
        // (the spec does not let an effect remap the mandated clips in the Writer context, which GenericWriter does
        // for Natron, #538: RGB or nothing)
        auto rgbOrUnset = [](const std::string& comps) { return comps.empty() || (comps == kOfxImageComponentRGB); };
        expect(rgbOrUnset(srcComps) && rgbOrUnset(dstComps),
               "in the same call, the clip preferences ask for no other components than RGB (Output Components) on the Source and Output clips (Source: \"" + srcComps + "\", Output: \"" + dstComps + "\")");
    }
    // the host gives the images that the clip preferences ask for (the Source clip's components if not set)
    const char* const inComps = (srcComps == kOfxImageComponentRGB) ? kOfxImageComponentRGB : kOfxImageComponentRGBA;
    setupClipImage(src, W, H, inComps, kOfxBitDepthFloat, true); // (with its Color plane, #540)
    std::fill(reinterpret_cast<float*>(src->buffer.data()), reinterpret_cast<float*>(src->buffer.data()) + (size_t)W * H * componentCount(inComps), 0.5f);
    setupClipImage(dst, W, H, (dstComps == kOfxImageComponentRGB) ? kOfxImageComponentRGB : kOfxImageComponentRGBA, kOfxBitDepthFloat, true);
    PropSet a = makeRenderInArgs(1., W, H);
    const OfxStatus st = p->mainEntry(kOfxImageEffectActionRender, EH(inst), PH(&a), nullptr);
    p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
    p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
    OIIO::ImageSpec spec;
    const bool rendered = ok(st) && !readPixelsOIIO<unsigned char>(file, &spec).empty();
    expect(rendered && (spec.nchannels == 3), "the file has the 3 channels of Output Components RGB (render: " + std::to_string(st)
               + ", " + std::to_string(rendered ? spec.nchannels : 0) + " channels, error: \"" + persistentError() + "\")");
    return failures;
}

// WriteOIIO's output layer menu keeps a selected layer that its input loses (SupportExt's keepMissingOption), and the
// render fails with an error that names it, instead of writing another layer. In a multi-planar host (dynamic
// choices), General context, an EXR file, one instance; after each change of the Source clip's planes,
// getClipPreferences rebuilds the menu, and the test selects the same option again by its name, as Natron does:
// - the Source clip has the colour and depth planes, and depth is selected; the Source clip loses depth: the menu
//   still has depth, and the render fails with an error that names it, and writes no file;
// - with All Planes checked, the render of the kept depth succeeds;
// - the Source clip lists no planes at all (a host that doesn't list them): the render succeeds, as before;
// - depth comes back to the Source clip: the render succeeds again;
// - Color selected, and the Source clip goes from RGBA to RGB: the render succeeds (the colour plane has the same
//   option whatever its channels).
// (The host of the test gives the colour plane to every render, so only the success of the render and the file are
// checked, not the pixels of depth.)
int testWriteOIIOMissingOutputLayer(const std::string& outFile)
{
    const int W = 8, H = 4;
    const std::string file = outFile + ".missing_layer.exr";
    std::printf("==== WriteOIIO: the render fails when the input loses the selected output layer ====\n");
    std::remove(file.c_str());
    const ScopedRemove removeFile { file };
    OfxPlugin* p = findPlugin("fr.inria.openfx.WriteOIIO");
    if (!p) { std::printf("  FAIL: WriteOIIO not found\n"); return 1; }
    int failures = 0;
    const Expect expect { failures };
    Effect ctx;
    if (loadAndDescribe(p, ctx, ctx, kOfxImageEffectContextGeneral) != 0) { std::printf("  FAIL: load/describe\n"); return 1; }
    setOverrideString(&ctx, kOfxImageEffectFileParamName, file);
    if (!ctx.params.count(kNatronOfxParamOutputChannels)) {
        std::printf("  FAIL: no output layer param (not a multi-planar host)\n");
        p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
        return 1;
    }
    Effect inst;
    inst.delegate = &ctx;
    setInstanceProps(inst, W, H, 1, kOfxImageEffectContextGeneral);
    if (!ok(p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr))) {
        std::printf("  FAIL: CreateInstance\n");
        p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
        return 1;
    }
    setDefaultCheckboxesSecret(ctx);
    Clip* src = ctx.clips[kOfxImageEffectSimpleSourceClipName];
    src->connected = true;
    Clip* dst = ctx.clips[kOfxImageEffectOutputClipName];
    const std::string depthPlane = std::string(kNatronOfxImageComponentsPlaneName) + "depth" + kNatronOfxImageComponentsPlaneLabel + "depth"
        + kNatronOfxImageComponentsPlaneChannel + "Z";
    // the Source clip with the components comps and the planes planes (none: it lists no planes), then the menu
    // rebuilt by getClipPreferences, and the option whose label contains option selected again (false if it is not in
    // the menu)
    auto setSource = [&](const char* comps, const std::vector<const char*>& planes, const char* option) {
        setupClipImage(src, W, H, comps, kOfxBitDepthFloat, true);
        setupClipImage(dst, W, H, comps, kOfxBitDepthFloat, true);
        std::fill(reinterpret_cast<float*>(src->buffer.data()), reinterpret_cast<float*>(src->buffer.data()) + (size_t)W * H * componentCount(comps), 0.5f);
        if (planes.empty()) {
            src->props.props.erase(kFnOfxImageEffectPropComponentsPresent);
        } else {
            pSetStringN(PH(&src->props), kFnOfxImageEffectPropComponentsPresent, (int)planes.size(), planes.data());
        }
        PropSet outArgs;
        p->mainEntry(kOfxImageEffectActionGetClipPreferences, EH(inst), nullptr, PH(&outArgs));
        const int i = choiceIndex(ctx, kNatronOfxParamOutputChannels, option);
        if (i >= 0) setOverrideInt(&ctx, kNatronOfxParamOutputChannels, i);
        return i >= 0;
    };
    // one render; its status and error, and whether it wrote the file
    struct Rendered {
        OfxStatus status;
        std::string error;
        bool file;
    };
    auto render = [&]() {
        std::remove(file.c_str());
        PropSet a = makeRenderInArgs(1., W, H);
        Rendered r;
        r.status = p->mainEntry(kOfxImageEffectActionRender, EH(inst), PH(&a), nullptr);
        r.error = persistentError();
        std::FILE* f = std::fopen(file.c_str(), "rb");
        r.file = (f != nullptr);
        if (f) std::fclose(f);
        return r;
    };
    auto succeeds = [&](const std::string& what) {
        const Rendered r = render();
        expect(ok(r.status) && r.file, what + ": the render succeeds and writes the file (render: " + std::to_string(r.status) + ", error: \"" + r.error + "\")");
    };
    const std::vector<const char*> colourAndDepth { kFnOfxImagePlaneColour, depthPlane.c_str() };
    const std::vector<const char*> colourOnly { kFnOfxImagePlaneColour };
    expect(setSource(kOfxImageComponentRGBA, colourAndDepth, "depth"), "the Source clip has depth: the output layer menu lists it");
    const bool kept = setSource(kOfxImageComponentRGBA, colourOnly, "depth");
    expect(kept, "the Source clip lost depth: the output layer menu still has it");
    if (kept) {
        const Rendered r = render();
        expect(!ok(r.status) && (r.error.find("\"depth.Z\"") != std::string::npos) && (r.error.find("is not in the input") != std::string::npos),
               "the render fails with an error that names depth (render: " + std::to_string(r.status) + ", error: \"" + r.error + "\")");
        expect(!r.file, "no file is written");
        if (ctx.params.count("processAllPlanes")) { // (SupportExt kMultiPlaneProcessAllPlanesParam)
            setOverrideInt(&ctx, "processAllPlanes", 1);
            succeeds("All Planes checked, the kept depth selected");
            setOverrideInt(&ctx, "processAllPlanes", 0);
        } else {
            expect(false, "WriteOIIO has the All Planes param (processAllPlanes)");
        }
    }
    if (setSource(kOfxImageComponentRGBA, {}, "depth")) {
        succeeds("the Source clip lists no planes, depth selected");
    } else {
        expect(false, "the Source clip lists no planes: the output layer menu still has depth");
    }
    expect(setSource(kOfxImageComponentRGBA, colourAndDepth, "depth"), "depth is back: the output layer menu has it");
    succeeds("depth is back");
    expect(setSource(kOfxImageComponentRGBA, colourAndDepth, "Color"), "Color is in the output layer menu");
    expect(setSource(kOfxImageComponentRGB, colourOnly, "Color"), "the Source clip is RGB: Color is in the output layer menu");
    succeeds("Color selected, the Source clip from RGBA to RGB");
    p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
    p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
    if (!failures) std::printf("  PASS\n");
    return failures;
}

// WriteOIIO's output layer menu also keeps a selected layer that a loaded project or preset names while its input
// already lacks it. The menu is described with kNatronOfxParamPropChoiceKeepsMissingOption set to 1 (SupportExt's
// Factory::setChoiceKeepsMissingOption()), with which Natron, loading a saved option that is not among the described
// options (none, in a multi-planar host), appends it after them with its name as its label and selects it. In a
// multi-planar host (dynamic choices), General context, an EXR file: the host loads depth so, and the Source clip has
// only the colour plane; after getClipPreferences, which builds the menu, the menu still has depth, last, with the
// host's label, and the render fails with an error that names it and writes no file; when depth comes to the Source
// clip, the render succeeds. Only the check of the property depends on WriteOIIO's call of
// Factory::setChoiceKeepsMissingOption(): the test appends the saved option whether or not the property is set, so the
// other checks show the behaviour with a host that honours it.
int testWriteOIIOLoadedMissingOutputLayer(const std::string& outFile)
{
    const int W = 8, H = 4;
    const std::string file = outFile + ".loaded_missing_layer.exr";
    std::printf("==== WriteOIIO: a loaded output layer that the input lacks is kept, and the render fails ====\n");
    std::remove(file.c_str());
    const ScopedRemove removeFile { file };
    OfxPlugin* p = findPlugin("fr.inria.openfx.WriteOIIO");
    if (!p) { std::printf("  FAIL: WriteOIIO not found\n"); return 1; }
    int failures = 0;
    const Expect expect { failures };
    Effect ctx;
    if (loadAndDescribe(p, ctx, ctx, kOfxImageEffectContextGeneral) != 0) { std::printf("  FAIL: load/describe\n"); return 1; }
    setOverrideString(&ctx, kOfxImageEffectFileParamName, file);
    if (!ctx.params.count(kNatronOfxParamOutputChannels)) {
        std::printf("  FAIL: no output layer param (not a multi-planar host)\n");
        p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
        return 1;
    }
    PropSet* menu = ctx.params[kNatronOfxParamOutputChannels].props;
    {
        const auto k = menu->props.find(kNatronOfxParamPropChoiceKeepsMissingOption);
        expect((k != menu->props.end()) && (k->second.i == std::vector<int>{1}),
               "the output layer menu is described with kNatronOfxParamPropChoiceKeepsMissingOption = 1");
    }
    // the load: the described options, then the saved depth (its option name, as its label too), selected
    int nOptions = 0;
    pGetDimension(PH(menu), kOfxParamPropChoiceOption, &nOptions);
    menu->props[kOfxParamPropChoiceOption].s.resize(nOptions);
    menu->props[kOfxParamPropChoiceEnum].s.resize(nOptions);
    menu->props[kOfxParamPropChoiceOption].s.push_back("depth");
    menu->props[kOfxParamPropChoiceEnum].s.push_back("depth");
    setOverrideInt(&ctx, kNatronOfxParamOutputChannels, nOptions);
    Effect inst;
    inst.delegate = &ctx;
    setInstanceProps(inst, W, H, 1, kOfxImageEffectContextGeneral);
    if (!ok(p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr))) {
        std::printf("  FAIL: CreateInstance\n");
        p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
        return 1;
    }
    setDefaultCheckboxesSecret(ctx);
    Clip* src = ctx.clips[kOfxImageEffectSimpleSourceClipName];
    src->connected = true;
    Clip* dst = ctx.clips[kOfxImageEffectOutputClipName];
    const std::string depthPlane = std::string(kNatronOfxImageComponentsPlaneName) + "depth" + kNatronOfxImageComponentsPlaneLabel + "depth"
        + kNatronOfxImageComponentsPlaneChannel + "Z";
    // the Source clip with the given planes, the menu rebuilt by getClipPreferences, and depth selected again by its
    // name, as Natron does; whether the menu has it
    auto setSource = [&](const std::vector<const char*>& planes) {
        setupClipImage(src, W, H, kOfxImageComponentRGBA, kOfxBitDepthFloat, true);
        setupClipImage(dst, W, H, kOfxImageComponentRGBA, kOfxBitDepthFloat, true);
        std::fill(reinterpret_cast<float*>(src->buffer.data()), reinterpret_cast<float*>(src->buffer.data()) + (size_t)W * H * 4, 0.5f);
        pSetStringN(PH(&src->props), kFnOfxImageEffectPropComponentsPresent, (int)planes.size(), planes.data());
        PropSet outArgs;
        p->mainEntry(kOfxImageEffectActionGetClipPreferences, EH(inst), nullptr, PH(&outArgs));
        const std::vector<std::string>& names = menu->props[kOfxParamPropChoiceEnum].s;
        const auto it = std::find(names.begin(), names.end(), "depth");
        if (it == names.end()) return false;
        setOverrideInt(&ctx, kNatronOfxParamOutputChannels, (int)(it - names.begin()));
        return true;
    };
    auto render = [&](OfxStatus* status) {
        std::remove(file.c_str());
        PropSet a = makeRenderInArgs(1., W, H);
        *status = p->mainEntry(kOfxImageEffectActionRender, EH(inst), PH(&a), nullptr);
        std::FILE* f = std::fopen(file.c_str(), "rb");
        if (f) std::fclose(f);
        return f != nullptr;
    };
    const bool kept = setSource({ kFnOfxImagePlaneColour });
    expect(kept, "the loaded depth that the Source clip lacks: the output layer menu still has it");
    if (kept) {
        const std::vector<std::string>& labels = menu->props[kOfxParamPropChoiceOption].s;
        expect(!labels.empty() && (labels.back() == "depth") && (menu->props[kOfxParamPropChoiceEnum].s.back() == "depth"),
               "the kept depth is the last option, with the host's label (its name)");
        OfxStatus st = kOfxStatOK;
        const bool wrote = render(&st);
        const std::string error = persistentError();
        expect(!ok(st) && (error.find("\"depth\"") != std::string::npos) && (error.find("is not in the input") != std::string::npos),
               "the render fails with an error that names depth, by the host's label (render: " + std::to_string(st) + ", error: \"" + error + "\")");
        expect(!wrote, "no file is written");
    }
    expect(setSource({ kFnOfxImagePlaneColour, depthPlane.c_str() }), "depth comes to the Source clip: the output layer menu has it");
    {
        OfxStatus st = kOfxStatOK;
        const bool wrote = render(&st);
        expect(ok(st) && wrote, "depth is in the Source clip: the render succeeds and writes the file (render: " + std::to_string(st)
                   + ", error: \"" + persistentError() + "\")");
    }
    p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
    p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
    if (!failures) std::printf("  PASS\n");
    return failures;
}

// WriteOIIO's output layer menu keeps its Color option while its Source clip is disconnected. A disconnected clip may
// report no components (kOfxImageEffectPropComponents: "kOfxImageComponentNone (implying a clip is unconnected, not
// valid for an image)", ofxImageEffect.h), as Natron 2.6 does, while Natron 2.5.0 gave it the components of the clip
// preferences. The menu mapped its color plane with the Source clip's components, so it became the None plane: the
// Color option of a project saved at the default was missing, and the output plane could not be found. In a
// multi-planar host (dynamic choices), General context, an EXR file, the Source clip disconnected with None components
// and listing the colour plane: after getClipPreferences, which builds the menu, the menu has the colour plane under
// its option name (not "none"), labelled with the Output clip's channels (Color.RGB), or RGBA when the Output clip
// reports none either; with it selected, the output plane is found (Output Components is shown), and getClipComponents
// asks for the colour plane on the Output clip.
int testWriteOIIODisconnectedInputColor(const std::string& outFile)
{
    const int W = 8, H = 4;
    const std::string file = outFile + ".disconnected_color.exr";
    std::printf("==== WriteOIIO: the output layer menu keeps Color while the input is disconnected ====\n");
    std::remove(file.c_str());
    const ScopedRemove removeFile { file };
    OfxPlugin* p = findPlugin("fr.inria.openfx.WriteOIIO");
    if (!p) { std::printf("  FAIL: WriteOIIO not found\n"); return 1; }
    int failures = 0;
    const Expect expect { failures };
    Effect ctx;
    if (loadAndDescribe(p, ctx, ctx, kOfxImageEffectContextGeneral) != 0) { std::printf("  FAIL: load/describe\n"); return 1; }
    setOverrideString(&ctx, kOfxImageEffectFileParamName, file);
    if (!ctx.params.count(kNatronOfxParamOutputChannels)) {
        std::printf("  FAIL: no output layer param (not a multi-planar host)\n");
        p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
        return 1;
    }
    PropSet* menu = ctx.params[kNatronOfxParamOutputChannels].props;
    Effect inst;
    inst.delegate = &ctx;
    setInstanceProps(inst, W, H, 1, kOfxImageEffectContextGeneral);
    if (!ok(p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr))) {
        std::printf("  FAIL: CreateInstance\n");
        p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
        return 1;
    }
    setDefaultCheckboxesSecret(ctx);
    Clip* src = ctx.clips[kOfxImageEffectSimpleSourceClipName];
    Clip* dst = ctx.clips[kOfxImageEffectOutputClipName];
    for (const char* outComps : { kOfxImageComponentRGB, kOfxImageComponentNone }) {
        const bool none = !std::strcmp(outComps, kOfxImageComponentNone);
        const std::string what = std::string("Output ") + (none ? "None" : "RGB") + ": ";
        // the Source clip disconnected, with None components, listing the colour plane; the Output clip with outComps
        src->connected = false;
        setupClipImage(src, W, H, kOfxImageComponentRGBA, kOfxBitDepthFloat, true);
        pSetString(PH(&src->props), kOfxImageEffectPropComponents, 0, kOfxImageComponentNone);
        pSetString(PH(&src->props), kFnOfxImageEffectPropComponentsPresent, 0, kFnOfxImagePlaneColour);
        setupClipImage(dst, W, H, kOfxImageComponentRGBA, kOfxBitDepthFloat, true);
        pSetString(PH(&dst->props), kOfxImageEffectPropComponents, 0, outComps);
        PropSet outArgs;
        p->mainEntry(kOfxImageEffectActionGetClipPreferences, EH(inst), nullptr, PH(&outArgs));
        const std::vector<std::string>& names = menu->props[kOfxParamPropChoiceEnum].s;
        const std::vector<std::string>& labels = menu->props[kOfxParamPropChoiceOption].s;
        const auto it = std::find(names.begin(), names.end(), kFnOfxImagePlaneColour);
        const bool listed = (it != names.end()) && (std::find(names.begin(), names.end(), "none") == names.end());
        const std::string label = (it != names.end()) && ((size_t)(it - names.begin()) < labels.size()) ? labels[it - names.begin()] : std::string();
        expect(listed && (label == (none ? "Color.RGBA" : "Color.RGB")),
               what + "the output layer menu lists the colour plane, labelled with its channels, and not none (label: \"" + label + "\")");
        if (it == names.end()) continue;
        // Color selected, by the index of its option in the rebuilt menu (the second case, Output None, starts with Color
        // still selected from the first: the menu check reads the options, not the selection); the menu is rebuilt
        // with it selected
        setOverrideInt(&ctx, kNatronOfxParamOutputChannels, (int)(it - names.begin()));
        PropSet outArgs2;
        p->mainEntry(kOfxImageEffectActionGetClipPreferences, EH(inst), nullptr, PH(&outArgs2));
        int secret = 1;
        const auto oc = ctx.params.find("outputComponents");
        expect((oc != ctx.params.end()) && (pGetInt(PH(oc->second.props), kOfxParamPropSecret, 0, &secret) == kOfxStatOK) && !secret,
               what + "Color selected: the output plane is found, Output Components is shown");
        PropSet a;
        pSetDouble(PH(&a), kOfxPropTime, 0, 1.);
        pSetInt(PH(&a), kFnOfxImageEffectPropView, 0, 0);
        PropSet o;
        const OfxStatus st = p->mainEntry(kFnOfxImageEffectActionGetClipComponents, EH(inst), PH(&a), PH(&o));
        const std::string name = std::string(kFnOfxImageEffectActionGetClipComponentsPropString) + kOfxImageEffectOutputClipName;
        const char* plane = "";
        int n = 0;
        const bool got = (st == kOfxStatOK) && (pGetDimension(PH(&o), name.c_str(), &n) == kOfxStatOK) && (n == 1) && (pGetString(PH(&o), name.c_str(), 0, &plane) == kOfxStatOK);
        expect(got && !std::strcmp(plane, kFnOfxImagePlaneColour),
               what + "Color selected: getClipComponents asks for the colour plane on the Output clip (status " + std::to_string(st) + ", " + std::to_string(n) + " planes, \"" + plane + "\")");
    }
    p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
    p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
    if (!failures) std::printf("  PASS\n");
    return failures;
}

// WriteOIIO leaves Views as the host set it, except when the file name changes. Natron hides Views for a %v or %V view
// pattern in the file name after the instance is created (also by a project load) and after each change of the file
// name (Node::refreshViewsSelectorVisibility()); the plug-in cannot see the pattern, because Natron replaces it in
// the file name that the plug-in gets (KnobOutputFile::generateFileNameAtTime()). While Views is shown, at its default
// All, view 0 asks for every view and the other views for their own (GenericWriterPlugin::getFrameViewsNeeded()), but
// Natron renders each view of a %V file name separately: every view went into the file of view 0. Since #633, the first
// getClipPreferences of an instance, whose view list always counts as changed, showed Views again for an EXR file
// (Natron's WriteNodeViewsTest.LoadProjectWithViewPattern), and so did a change of the compression before.
// In a multi-planar host (dynamic choices, the Views param), with 2 views:
// - the host hides Views after CreateInstance: the first getClipPreferences, which fills the Views and Hero View
//   menus with the views, a change of the project's views (to 3), and a change of the compression keep it hidden,
//   and each view asks for its own input view;
// - a new EXR file name (without a view pattern: the host does not hide it again) shows it, a later getClipPreferences
//   keeps it shown (Views All: view 1 asks for its own input view, #742; Views main: both views ask for view main,
//   #757), and a TIFF file name hides it (TIFF holds one view per file).
int testWriteOIIOViewsHiddenByHost(const std::string& outFile)
{
    std::printf("==== WriteOIIO EXR: Views stays hidden by the host (a %%V view pattern) after getClipPreferences ====\n");
    const ViewCountGuard viewCount(2);
    OfxPlugin* p = findPlugin("fr.inria.openfx.WriteOIIO");
    if (!p) { std::printf("  FAIL: WriteOIIO not found\n"); return 1; }
    int failures = 0;
    const Expect expect { failures };
    Effect ctx;
    if (loadAndDescribe(p, ctx, ctx, kOfxImageEffectContextWriter) != 0) { std::printf("  FAIL: load/describe\n"); return 1; }
    if (!ctx.params.count("viewsSelector")) {
        std::printf("  FAIL: no Views param (not a multi-planar host)\n");
        p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
        return 1;
    }
    // the file name that Natron gives the plug-in for shot_%V.exr: the view replaced
    setOverrideString(&ctx, kOfxImageEffectFileParamName, outFile + ".views_main.exr");
    Effect inst;
    inst.delegate = &ctx;
    setInstanceProps(inst, 8, 4, 1, kOfxImageEffectContextWriter);
    if (!ok(p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr))) {
        std::printf("  FAIL: CreateInstance\n");
        p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
        return 1;
    }
    setDefaultCheckboxesSecret(ctx);
    OfxPropertySetHandle views = PH(ctx.params["viewsSelector"].props);
    auto viewsSecret = [views]() {
        int secret = 1;
        return (pGetInt(views, kOfxParamPropSecret, 0, &secret) != kOfxStatOK) || secret;
    };
    auto clipPreferences = [&]() {
        PropSet outArgs;
        p->mainEntry(kOfxImageEffectActionGetClipPreferences, EH(inst), nullptr, PH(&outArgs));
    };
    auto setFile = [&](const std::string& file) {
        setOverrideString(&ctx, kOfxImageEffectFileParamName, file);
        return ok(instanceChanged(p, inst, kOfxImageEffectFileParamName, kOfxChangeUserEdited, kOfxTypeParameter));
    };
    // the input views that the render of view asks for (kFnOfxImageEffectActionGetFrameViewsNeeded), as a string, e.g.
    // "1" or "0 1" ("" for none)
    auto viewsNeeded = [&](int view) {
        PropSet inArgs;
        pSetDouble(PH(&inArgs), kOfxPropTime, 0, 1.);
        pSetInt(PH(&inArgs), kFnOfxImageEffectPropView, 0, view);
        PropSet outArgs;
        p->mainEntry(kFnOfxImageEffectActionGetFrameViewsNeeded, EH(inst), PH(&inArgs), PH(&outArgs));
        // (min, max, view) triplets
        const auto it = outArgs.props.find(std::string("OfxImageClipPropFrameRangeView_") + kOfxImageEffectSimpleSourceClipName);
        std::string needed;
        for (size_t i = 2; (it != outArgs.props.end()) && (i < it->second.d.size()); i += 3) {
            needed += (needed.empty() ? "" : " ") + std::to_string((int)it->second.d[i]);
        }
        return needed;
    };
    expect(!viewsSecret(), "EXR: the plug-in shows Views at CreateInstance");
    pSetInt(views, kOfxParamPropSecret, 0, 1); // as Natron does after CreateInstance for a view pattern
    clipPreferences();
    expect(viewsSecret(), "the first getClipPreferences keeps Views hidden by the host");
    expect((choiceIndex(ctx, "viewsSelector", "All") == 0) && (choiceIndex(ctx, "viewsSelector", "right") == 2) && (choiceIndex(ctx, "heroView", "right") >= 0),
           "the first getClipPreferences fills the Views and Hero View menus with the views");
    std::string needed0 = viewsNeeded(0), needed1 = viewsNeeded(1);
    expect((needed0 == "0") && (needed1 == "1"), "each view asks for its own input view (view 0: \"" + needed0 + "\", view 1: \"" + needed1 + "\")");
    {
        // a view added to the project (restored to 2 views below)
        const std::vector<std::string> savedNames = gViewNames;
        gViewNames = { "main", "right", "center" };
        gViewCount = 3;
        clipPreferences();
        expect(viewsSecret(), "a change of the project's views keeps Views hidden by the host");
        expect(choiceIndex(ctx, "viewsSelector", "center") == 3, "the Views menu has the 3 views");
        const std::string needed2 = viewsNeeded(2);
        expect(needed2 == "2", "view 2 asks for its own input view (\"" + needed2 + "\")");
        gViewNames = savedNames;
        gViewCount = 2;
        clipPreferences();
    }
    expect(ok(instanceChanged(p, inst, "compression", kOfxChangeUserEdited, kOfxTypeParameter)) && viewsSecret(),
           "a change of the compression keeps Views hidden by the host");
    needed1 = viewsNeeded(1);
    expect(needed1 == "1", "view 1 still asks for its own input view (\"" + needed1 + "\")");
    expect(setFile(outFile + ".views.exr") && !viewsSecret(), "an EXR file name without a view pattern shows Views");
    clipPreferences();
    expect(!viewsSecret(), "getClipPreferences keeps Views shown");
    needed0 = viewsNeeded(0);
    needed1 = viewsNeeded(1);
    expect((needed0 == "0 1") && (needed1 == "1"), "Views All: view 0 asks for both views, view 1 for its own (view 0: \"" + needed0 + "\", view 1: \"" + needed1 + "\")");
    setOverrideInt(&ctx, "viewsSelector", choiceIndex(ctx, "viewsSelector", "main"));
    needed0 = viewsNeeded(0);
    needed1 = viewsNeeded(1);
    expect((needed0 == "0") && (needed1 == "0"), "Views main: both views ask for view main, which view 1 outputs (#757) (view 0: \"" + needed0 + "\", view 1: \"" + needed1 + "\")");
    setOverrideInt(&ctx, "viewsSelector", choiceIndex(ctx, "viewsSelector", "All"));
    expect(setFile(outFile + ".views.tif") && viewsSecret(), "a TIFF file name hides Views");
    p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
    p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
    return failures;
}

// #473: the writers fail render and beginSequenceRender with kOfxStatFailed and a persistent message, the failure that
// the spec lists for these actions ("kOfxStatFailed, something wrong, but no error code appropriate, plugin to post
// message", ofxImageEffect.h). They returned kOfxStatErrImageFormat or kOfxStatErrFormat, which are not listed.
// Also a reversed render window (#545).
// kOfxActionInstanceChanged too fails with kOfxStatFailed (ofxCore.h).
int testWriterStatusCodes(const std::string& outFile)
{
    std::printf("==== Writers: render and beginSequenceRender fail with kOfxStatFailed and an error message (issue #473) ====\n");
    int failures = 0;
    const Expect expect { failures };
    {
        // GenericWriter (WritePFM): a file extension that the writer does not support
        const std::string file = outFile + ".i473.xyz";
        WriterSession s;
        if (s.create(file, 8, 4, 1, WriterParams(), "fr.inria.openfx.WritePFM")) return 1;
        msgClear(nullptr);
        OfxStatus st = s.begin(1);
        std::string error = persistentError();
        expect((st == kOfxStatFailed) && (error.find("Unsupported file extension") != std::string::npos),
               "WritePFM, unsupported extension: beginSequenceRender = " + std::to_string(st) + " (kOfxStatFailed = "
                   + std::to_string(kOfxStatFailed) + "), error: \"" + error + "\"");
        s.end(1);
        msgClear(nullptr);
        st = s.render(1);
        error = persistentError();
        expect((st == kOfxStatFailed) && (error.find("Unsupported file extension") != std::string::npos),
               "WritePFM, unsupported extension: render = " + std::to_string(st) + ", error: \"" + error + "\"");
        // (a user edit: the message is sent, not persistent)
        {
            std::lock_guard<std::mutex> lock(gMessagesMutex);
            gMessages.clear();
        }
        st = s.instanceChanged(kOfxTypeParameter, kOfxImageEffectFileParamName);
        std::string messages;
        {
            std::lock_guard<std::mutex> lock(gMessagesMutex);
            messages = gMessages;
        }
        if (!messages.empty() && (messages.back() == '\n')) messages.pop_back();
        expect((st == kOfxStatFailed) && (messages.find("Unsupported file extension") != std::string::npos),
               "WritePFM, unsupported extension: instanceChanged on the file = " + std::to_string(st) + ", messages: \"" + messages + "\"");
        std::remove(file.c_str());
    }
    {
        // #545: a reversed render window (x1 > x2, then y1 > y2) fails with kOfxStatFailed and a message, and leaves no
        // file. GenericWriter did not check it: its buffer sizes were negative (a huge allocation, or a wrapped-around
        // size when both are reversed), and the encoder got bounds of a negative size.
        const std::string file = outFile + ".i545.pfm";
        const OfxRectI reversed[] = { { 7, 0, 1, 4 }, { 0, 3, 8, 1 }, { 7, 3, 1, 1 } };
        for (const OfxRectI& w : reversed) {
            std::remove(file.c_str());
            WriterSession s;
            if (s.create(file, 8, 4, 1, WriterParams(), "fr.inria.openfx.WritePFM")) return failures + 1;
            OfxStatus st = s.begin(1);
            msgClear(nullptr);
            st = ok(st) ? s.render(1, w) : st;
            const std::string error = persistentError();
            s.end(1);
            const bool noFile = !std::ifstream(file).good();
            expect((st == kOfxStatFailed) && (error.find("reversed") != std::string::npos) && noFile,
                   "WritePFM, reversed render window " + std::to_string(w.x1) + "," + std::to_string(w.y1) + ","
                       + std::to_string(w.x2) + "," + std::to_string(w.y2) + ": render = " + std::to_string(st)
                       + " (kOfxStatFailed = " + std::to_string(kOfxStatFailed) + "), error: \"" + error + "\", "
                       + (noFile ? "no file" : "a file was written"));
        }
        std::remove(file.c_str());
    }
    {
        // WriteFFmpeg: a frame whose pixel aspect ratio is not the one of the first frame
        const std::string file = outFile + ".i473.mov";
        std::remove(file.c_str());
        const int N = 2;
        WriterSession s;
        if (s.create(file, 16, 16, N, WriterParams())) return failures + 1;
        msgClear(nullptr);
        OfxStatus st = s.begin(N);
        expect(ok(st), "WriteFFmpeg: beginSequenceRender = " + std::to_string(st) + " (error: \"" + persistentError() + "\")");
        st = s.render(1);
        expect(ok(st), "WriteFFmpeg: render frame 1 = " + std::to_string(st) + " (error: \"" + persistentError() + "\")");
        // (the Format Type is Project Format by default: the project, 16x16 pixels at a PAR of 2)
        s.setProject({ 32., 16. }, { 0., 0. }, 2.);
        msgClear(nullptr);
        st = s.render(2);
        const std::string error = persistentError();
        expect((st == kOfxStatFailed) && (error.find("pixel aspect ratio") != std::string::npos),
               "WriteFFmpeg, frame 2 at another pixel aspect ratio: render = " + std::to_string(st) + ", error: \"" + error + "\"");
        s.end(N);
        std::remove(file.c_str());
    }
    if (!failures) std::printf("  PASS\n");
    return failures;
}

// #474: the test host's instanceChanged() brackets kOfxActionInstanceChanged with kOfxActionBeginInstanceChanged and
// kOfxActionEndInstanceChanged, with the same kOfxPropChangeReason ("are bracketed by a pair of
// kOfxActionBeginInstanceChanged and kOfxActionEndInstanceChanged actions", ofxCore.h), as a conforming host does. A
// plug-in that records the actions that it gets checks it.
std::vector<std::string> gRecordedActions;

OfxStatus recordAction(const char* action, const void* /*handle*/, OfxPropertySetHandle inArgs, OfxPropertySetHandle /*outArgs*/)
{
    const char* reason = nullptr;
    if (inArgs) {
        pGetString(inArgs, kOfxPropChangeReason, 0, &reason);
    }
    gRecordedActions.push_back(std::string(action) + (reason ? std::string(" ") + reason : std::string()));
    return kOfxStatOK;
}

int testHostInstanceChangedBracketing()
{
    std::printf("==== Test host: instanceChanged() is bracketed by Begin/EndInstanceChanged (issue #474) ====\n");
    OfxPlugin recorder = {};
    recorder.mainEntry = recordAction;
    Effect inst;
    gRecordedActions.clear();
    const OfxStatus st = instanceChanged(&recorder, inst, "param", kOfxChangePluginEdited);
    const std::vector<std::string> expected = {
        std::string(kOfxActionBeginInstanceChanged) + " " + kOfxChangePluginEdited,
        std::string(kOfxActionInstanceChanged) + " " + kOfxChangePluginEdited,
        std::string(kOfxActionEndInstanceChanged) + " " + kOfxChangePluginEdited,
    };
    std::string got;
    for (const std::string& a : gRecordedActions) got += (got.empty() ? "" : ", ") + a;
    const bool pass = ok(st) && (gRecordedActions == expected);
    std::printf("  %s: the actions, with their change reason: %s\n", pass ? "PASS" : "FAIL", got.c_str());
    return pass ? 0 : 1;
}


// The current persistent warning of the plug-in (gPersistentWarning), read under gMessagesMutex
std::string persistentWarning()
{
    std::lock_guard<std::mutex> lock(gMessagesMutex);
    return gPersistentWarning;
}

const char* fieldOrderName(AVFieldOrder f)
{
    switch (f) {
    case AV_FIELD_PROGRESSIVE: return "progressive";
    case AV_FIELD_TT: return "tt";
    case AV_FIELD_BB: return "bb";
    case AV_FIELD_TB: return "tb";
    case AV_FIELD_BT: return "bt";
    default: return "unknown";
    }
}

// #332, #314, #315: the DNxHD Codec Profiles with the Field Order (1080i), the thin-raster HDV sizes, and DNxHR 444
// Y'CbCr. Each movie must have the expected compression ID (CID, at offset 0x28 of the frame header, SMPTE ST
// 2019-1:2016 Table 8), interlacing (bit 7 of byte 0x2c is 0 for an interlaced frame, dnxhdenc.c:544 in FFmpeg n9.0.2),
// field order, size, pixel aspect ratio and pixel format; or beginSequenceRender must fail with a message that says
// why (DNxHR and the DNxHD 440x and 36 profiles have no interlaced CID, 720p is progressive).
struct DNxHDFieldsCase {
    const char* name;
    int profile;          // the index of the option of DNxHDCodecProfile
    int W, H;             // the input size
    int fieldOrder;       // the Field Order: 0 Progressive, 1 Top Field First, 2 Bottom Field First
    double fps;
    double par;           // the pixel aspect ratio of the input
    int cid;              // the expected CID, 0 if beginSequenceRender must fail
    const char* error;    // with cid 0: a text of the error
    int outW, outH;       // the expected size of the stream
    AVFieldOrder outField;
    const char* pixFmt;   // the expected pixel format, or nullptr
};
const DNxHDFieldsCase kDNxHDFieldsCases[] = {
    // #332: the 1080i CIDs (Avid's 1080i/59.94 at 29.97 fps, 1080i/50 at 25 fps)
    { "DNxHD 220x 1080i/59.94, Top Field First", 6, 1920, 1080, 1, 29.97, 1., 1241, nullptr, 1920, 1080, AV_FIELD_TB, "yuv422p10le" },
    { "DNxHD 220 1080i/50, Bottom Field First", 7, 1920, 1080, 2, 25., 1., 1243, nullptr, 1920, 1080, AV_FIELD_BT, "yuv422p" },
    { "DNxHD 145 1080i/50, Top Field First", 8, 1920, 1080, 1, 25., 1., 1242, nullptr, 1920, 1080, AV_FIELD_TB, "yuv422p" },
    { "DNxHD 440x 1080i: no interlaced CID", 5, 1920, 1080, 1, 29.97, 1., 0, "has no interlaced variant", 0, 0, AV_FIELD_UNKNOWN, nullptr },
    { "DNxHD 36 1080i: no interlaced CID", 9, 1920, 1080, 1, 25., 1., 0, "has no interlaced variant", 0, 0, AV_FIELD_UNKNOWN, nullptr },
    { "DNxHD 145 720 interlaced: 720p is progressive", 8, 1280, 720, 1, 29.97, 1., 0, "no interlaced 1280x720", 0, 0, AV_FIELD_UNKNOWN, nullptr },
    { "DNxHR HQ interlaced: no interlaced DNxHR", 2, 1920, 1080, 1, 25., 1., 0, "DNxHR has no interlaced profile", 0, 0, AV_FIELD_UNKNOWN, nullptr },
    { "DNxHD 145 1080p: progressive by default", 8, 1920, 1080, 0, 25., 1., 1237, nullptr, 1920, 1080, AV_FIELD_PROGRESSIVE, "yuv422p" },
    // #314: thin raster, written as is (not resized to 1920x1080), with the PAR of the input
    { "DNxHD 145 1440x1080p, PAR 4/3", 8, 1440, 1080, 0, 25., 4. / 3., 1259, nullptr, 1440, 1080, AV_FIELD_PROGRESSIVE, "yuv422p" },
    { "DNxHD 145 1440x1080i/59.94, PAR 4/3", 8, 1440, 1080, 1, 29.97, 4. / 3., 1244, nullptr, 1440, 1080, AV_FIELD_TB, "yuv422p" },
    { "DNxHD 145 960x720p, PAR 4/3", 8, 960, 720, 0, 23.976, 4. / 3., 1258, nullptr, 960, 720, AV_FIELD_PROGRESSIVE, "yuv422p" },
    // the other DNxHD profiles have no thin-raster CID: resized to 1920x1080, as before
    { "DNxHD 220 1440x1080p: resized to 1920x1080", 7, 1440, 1080, 0, 25., 1., 1238, nullptr, 1920, 1080, AV_FIELD_PROGRESSIVE, "yuv422p" },
    // #514: resized to 1920x1080, with the pixel aspect ratio that keeps the shape of the image: 1:1 for HDV (PAR
    // 4/3), 3:4 for PAL 4:3 (PAR 16/15)
    { "DNxHD 220 1440x1080p, PAR 4/3: resized to 1920x1080, square pixels", 7, 1440, 1080, 0, 25., 4. / 3., 1238, nullptr, 1920, 1080, AV_FIELD_PROGRESSIVE, "yuv422p" },
    { "DNxHD 36 720x576p, PAR 16/15: resized to 1920x1080, PAR 3/4", 9, 720, 576, 0, 25., 16. / 15., 1253, nullptr, 1920, 1080, AV_FIELD_PROGRESSIVE, "yuv422p" },
    // #315: DNxHR 444 as Y'CbCr 4:4:4 (new option), and DNxHR 444 still RGB
    { "DNxHR 444 Y'CbCr", 10, 1920, 1080, 0, 25., 1., 1270, nullptr, 1920, 1080, AV_FIELD_PROGRESSIVE, "yuv444p10le" },
    { "DNxHR 444 (RGB)", 0, 1920, 1080, 0, 25., 1., 1270, nullptr, 1920, 1080, AV_FIELD_PROGRESSIVE, "gbrp10le" },
};

int testDNxHDFieldsAndRasters(const std::string& outFile)
{
    const std::string file = outFile + ".i332.mov";
    const int N = 2;
    int failures = 0;
    for (const DNxHDFieldsCase& c : kDNxHDFieldsCases) {
        std::printf("  -- %s (%dx%d, Field Order %d, %g fps, PAR %g)\n", c.name, c.W, c.H, c.fieldOrder, c.fps, c.par);
        std::remove(file.c_str());
        WriterParams wp;
        wp.strings = { { "codecShortName", "dnxhd" } };
        wp.ints = { { "DNxHDCodecProfile", c.profile }, { "fieldOrder", c.fieldOrder } };
        wp.doubles = { { "fps", c.fps } };
        WriterSession s;
        if (s.create(file, c.W, c.H, N, wp)) { ++failures; continue; }
        if (c.par != 1.) {
            // the output format (Format Type Project, the default) is the project's: its size is in canonical
            // coordinates, W * PAR wide
            s.setProject(OfxPointD { c.W * c.par, (double)c.H }, OfxPointD { 0., 0. }, c.par);
            s.setSourcePar(c.par);
        }
        Expect expect { failures };
        if (c.cid == 0) {
            const OfxStatus st = s.begin(N);
            const std::string error = persistentError();
            s.end(N);
            expect(!ok(st) && (error.find(c.error) != std::string::npos),
                   std::string("beginSequenceRender fails with \"") + c.error + "\" (status " + std::to_string(st) + ", error \"" + error + "\")");
            continue;
        }
        if (s.renderAll(N)) { ++failures; continue; }
        StreamInfo v;
        if (probeStream(file, &v)) { ++failures; continue; }
        const std::vector<uint8_t>& h = v.firstPacket;
        const int cid = (h.size() >= 0x2d) ? (int)(((uint32_t)h[0x28] << 24) | ((uint32_t)h[0x29] << 16) | ((uint32_t)h[0x2a] << 8) | (uint32_t)h[0x2b]) : -1;
        const bool headerInterlaced = (h.size() >= 0x2d) && !(h[0x2c] & 0x80);
        expect(cid == c.cid, "CID " + std::to_string(cid) + ", expected " + std::to_string(c.cid));
        expect(headerInterlaced == (c.fieldOrder != 0), std::string("the frame header is ") + (headerInterlaced ? "interlaced" : "progressive"));
        // the field of the first coding unit (byte 5 of the frame header, dnxhdenc.c:534 in FFmpeg n9.0.2): 1 for a
        // progressive frame, 2 for the top field, 3 for the bottom field (the mov muxer writes no 'fiel' atom for
        // DNxHD, whose frame header has it, libavformat/movenc.c:2929-2936)
        const int field = (h.size() > 5) ? h[5] : -1;
        const int expectedField = (c.outField == AV_FIELD_TB) ? 2 : (c.outField == AV_FIELD_BT) ? 3 : 1;
        expect(field == expectedField, "the frame header starts with field " + std::to_string(field) + ", expected " + std::to_string(expectedField)
                   + " (" + fieldOrderName(c.outField) + ")");
        expect((v.width == c.outW) && (v.height == c.outH), "size " + std::to_string(v.width) + "x" + std::to_string(v.height) + ", expected "
                   + std::to_string(c.outW) + "x" + std::to_string(c.outH));
        // the shape of the image is kept when it is resized (#514): the input's PAR, times inW*outH/(outW*inH)
        const AVRational expectedSar = av_d2q(c.par * c.W * c.outH / ((double)c.outW * c.H), 255);
        const bool squarePixels = (v.sar.num == 0) || (v.sar.num == v.sar.den); // (0:1: unknown, i.e. square)
        expect((expectedSar.num == expectedSar.den) ? squarePixels : (av_cmp_q(v.sar, expectedSar) == 0), "sample aspect ratio " + std::to_string(v.sar.num) + ":" + std::to_string(v.sar.den) + ", expected "
                   + std::to_string(expectedSar.num) + ":" + std::to_string(expectedSar.den));
        if (c.pixFmt) expect(v.pixFmt == c.pixFmt, "pixel format " + v.pixFmt + ", expected " + c.pixFmt);
        if (c.profile == 10) {
            // Y'CbCr: the BT.709 matrix (setColorTags()), and the DNxHD Output Range (video by default)
            expect(v.space == AVCOL_SPC_BT709, std::string("color_space ") + av_color_space_name(v.space) + ", expected bt709");
            expect(v.range == AVCOL_RANGE_MPEG, std::string("color_range ") + av_color_range_name(v.range) + ", expected tv");
        }
    }
    std::remove(file.c_str());
    if (!failures) std::printf("  PASS\n");
    return failures;
}

// #332: the Field Order of the other encoders.
// - Encoders that code fields: ProRes 422 (prores_ks writes the interlace mode in its frame header, bits 2-3 of
//   frame_flags, at offset 12 after 'icpf' (SMPTE RDD 36), proresenc_kostya.c:781-782 in FFmpeg n9.0.2), libx264 (the
//   decoder reads interlaced pictures: AV_FRAME_FLAG_INTERLACED on the decoded frames).
// - Encoders that only store it in the container: v210, the field_order of the stream, which the mov muxer writes in
//   the 'fiel' atom.
// - Encoders that refuse the flags of field coding (mjpeg, h263p: "interlacing not supported by codec",
//   mpegvideo_enc.c:766-770): the movie is written, the stream is tagged (tb/bt, not the separated fields tt/bb), and a
//   warning says that the encoder can not code interlaced pictures.
// An interlaced input with a Field Order other than Progressive is written; an input whose field order differs from
// the Field Order gives a warning.
int testWriteFFmpegFieldOrder(const std::string& outFile)
{
    struct Case {
        const char* codec;
        int fieldOrder;
        AVFieldOrder expected;
        int proResInterlaceMode; // -1: not ProRes
        const char* sourceFieldOrder;
        bool decodedInterlaced; // the decoder reads interlaced pictures
        const char* warning;    // a text of the persistent warning after the render, or nullptr: no warning
        const char* ext = "mov"; // the container (AVI stores no field order: AV_FIELD_UNKNOWN is not checked)
    };
    const char* const tagOnly = "can not code interlaced pictures";
    const Case cases[] = {
        { "prores_ksapcn", 0, AV_FIELD_PROGRESSIVE, 0, kOfxImageFieldNone, false, nullptr },
        { "prores_ksapcn", 1, AV_FIELD_TB, 1, kOfxImageFieldNone, true, nullptr },
        { "prores_ksapcn", 2, AV_FIELD_BT, 2, kOfxImageFieldLower, true, nullptr },
        { "prores_ksapcn", 1, AV_FIELD_TB, 1, kOfxImageFieldLower, true, "The input is bottom field first" },
        { "v210", 1, AV_FIELD_TB, -1, kOfxImageFieldUpper, true, nullptr }, // (decoded frames marked from the fiel atom)
        { "libx264", 1, AV_FIELD_TB, -1, kOfxImageFieldNone, true, nullptr },
        { "libx264", 2, AV_FIELD_BT, -1, kOfxImageFieldNone, true, nullptr },
        { "mjpeg", 1, AV_FIELD_TB, -1, kOfxImageFieldNone, false, tagOnly },
        // (mpeg1video, which also refuses the flags, is not in the Codec menu: FFmpegFile.cpp's allowlist)
        { "h263p", 2, AV_FIELD_UNKNOWN, -1, kOfxImageFieldNone, false, tagOnly, "avi" },
    };
    const int N = 2;
    int failures = 0;
    Expect expect { failures };
    for (const Case& c : cases) {
        const std::string file = outFile + ".i332-fields." + c.ext;
        if (!avcodec_find_encoder_by_name(std::string(c.codec).compare(0, 9, "prores_ks") ? c.codec : "prores_ks")) {
            std::printf("SKIP: no %s encoder: its Field Order is not checked\n", c.codec);
            continue;
        }
        std::printf("  -- %s, Field Order %d, source field order %s\n", c.codec, c.fieldOrder, c.sourceFieldOrder);
        std::remove(file.c_str());
        WriterParams wp;
        wp.strings = { { "codecShortName", c.codec } };
        wp.ints = { { "fieldOrder", c.fieldOrder } };
        WriterSession s;
        if (s.create(file, 128, 96, N, wp)) { ++failures; continue; }
        s.setSourceFieldOrder(c.sourceFieldOrder);
        if (s.renderAll(N)) { ++failures; continue; }
        const std::string warning = persistentWarning();
        if (c.warning) {
            expect(warning.find(c.warning) != std::string::npos, std::string("the warning says \"") + c.warning + "\": \"" + warning + "\"");
        } else {
            expect(warning.empty(), "no warning (\"" + warning + "\")");
        }
        StreamInfo v;
        if (probeStream(file, &v)) { ++failures; continue; }
        // (the mov muxer writes no 'fiel' atom for H.264, whose bitstream has it, libavformat/movenc.c:2929-2936)
        if ((std::strcmp(c.codec, "libx264") != 0) && (c.expected != AV_FIELD_UNKNOWN)) {
            expect(v.fieldOrder == c.expected, std::string("field_order ") + fieldOrderName(v.fieldOrder) + ", expected " + fieldOrderName(c.expected));
        }
        expect(v.decodedInterlaced == c.decodedInterlaced, std::string("the decoded frames are ") + (v.decodedInterlaced ? "" : "not ") + "interlaced");
        if (c.proResInterlaceMode >= 0) {
            const char id[4] = { 'i', 'c', 'p', 'f' };
            const auto it = std::search(v.firstPacket.begin(), v.firstPacket.end(), id, id + 4);
            const int mode = (v.firstPacket.end() - it >= 4 + 13) ? ((*(it + 4 + 12) >> 2) & 3) : -1;
            expect(mode == c.proResInterlaceMode, "ProRes interlace mode " + std::to_string(mode) + ", expected " + std::to_string(c.proResInterlaceMode));
        }
    }
    {
        // the fields are converted apart (testWriteFFmpegFieldConversion()), so they must have the same number of lines,
        // and of chroma lines with 4:2:0: an odd height, or one that is not a multiple of 4 in 4:2:0, is refused
        struct LinesCase {
            int H;
            const char* error;
        };
        const LinesCase linesCases[] = { { 49, "must have an even number of lines" }, { 50, "a multiple of 4 with the yuv420p pixel format" } };
        for (const LinesCase& lc : linesCases) {
            std::printf("  -- rawvideo I420 in AVI, 64x%d, Top Field First: refused\n", lc.H);
            WriterParams wp;
            wp.strings = { { "codecShortName", "rawvideo" } };
            wp.ints = { { "fieldOrder", 1 }, { "prefPixelCoding", 0 } };
            const std::string file = outFile + ".i332-lines.avi";
            WriterSession s;
            if (s.create(file, 64, lc.H, 1, wp)) { ++failures; continue; }
            const OfxStatus st = s.begin(1);
            const std::string error = persistentError();
            s.end(1);
            expect(!ok(st) && (error.find(lc.error) != std::string::npos),
                   std::string("beginSequenceRender fails with \"") + lc.error + "\" (status " + std::to_string(st) + ", error \"" + error + "\")");
            std::remove(file.c_str());
        }
    }
    {
        // the errors that do not depend on the image size are shown when the Field Order changes, not only at render
        std::printf("  -- DNxHR HQ, then Field Order Top Field First: the error is shown at once\n");
        WriterParams wp;
        wp.strings = { { "codecShortName", "dnxhd" } };
        wp.ints = { { "DNxHDCodecProfile", 2 } };
        WriterSession s;
        if (!s.create(outFile + ".i332-fields.mov", 1920, 1080, 1, wp)) {
            s.setInt("fieldOrder", 1);
            s.instanceChanged(kOfxTypeParameter, "fieldOrder");
            expect(persistentError().find("DNxHR has no interlaced profile") != std::string::npos, "the error: \"" + persistentError() + "\"");
            s.setInt("fieldOrder", 0);
            s.instanceChanged(kOfxTypeParameter, "fieldOrder");
            expect(persistentError().empty(), "Progressive: no error (\"" + persistentError() + "\")");
        } else {
            ++failures;
        }
    }
    if (!failures) std::printf("  PASS\n");
    return failures;
}

// #332: an interlaced image is converted (and resized) field by field: the fields of an image whose even lines are red
// and odd lines blue (redBlue()) stay apart. With 4:2:0 chroma (rawvideo I420 in AVI, which is lossless), each chroma
// line has the colour of its field, not their mean (which a conversion of the whole frame gives, as the Progressive
// control shows). DNxHD 220 Bottom Field First resizes 720x576 to 1920x1080i (CID 1243), each field from 288 to 540
// lines: the lines still alternate between red and blue.
int testWriteFFmpegFieldConversion(const std::string& outFile)
{
    struct Case {
        const char* label;
        const char* ext;
        const char* codec;
        int W, H;
        int fieldOrder;
        int prefCoding; // Pref. Pixel Coding: 0 YUV420
        int profile;    // DNxHDCodecProfile, -1: none
        bool separate;  // the lines of the two fields keep their colours
    };
    const Case cases[] = {
        { "rawvideo I420 in AVI, Top Field First", "avi", "rawvideo", 64, 48, 1, 0, -1, true },
        { "rawvideo I420 in AVI, Progressive (control: the chroma of the fields is mixed)", "avi", "rawvideo", 64, 48, 0, 0, -1, false },
        { "DNxHD 220 720x576 Bottom Field First, resized to 1920x1080i", "mov", "dnxhd", 720, 576, 2, 1, 7, true },
    };
    int failures = 0;
    Expect expect { failures };
    for (const Case& c : cases) {
        std::printf("  -- %s\n", c.label);
        const std::string file = outFile + ".i332-convert." + c.ext;
        std::remove(file.c_str());
        WriterParams wp;
        wp.strings = { { "codecShortName", c.codec } };
        wp.ints = { { "fieldOrder", c.fieldOrder }, { "prefPixelCoding", c.prefCoding } };
        if (c.profile >= 0) wp.ints.push_back({ "DNxHDCodecProfile", c.profile });
        WriterSession s;
        if (s.create(file, c.W, c.H, 1, wp)) { ++failures; continue; }
        float* pix = s.sourcePixels();
        for (int r = 0; r < c.H; ++r) {
            for (int x = 0; x < c.W; ++x) redBlue(x, r, false, pix + ((size_t)r * c.W + x) * 4);
        }
        if (s.renderAll(1)) { ++failures; continue; }
        // the largest difference of Cr between two neighbouring chroma lines, in the middle of the image
        int maxDiff = -1;
        int cid = -1;
        decodeFrames(file, [&](const AVFrame* f, int) {
            const AVPixFmtDescriptor* d = av_pix_fmt_desc_get((AVPixelFormat)f->format);
            if (!d || (d->nb_components < 3) || (d->flags & AV_PIX_FMT_FLAG_RGB)) return;
            const int chromaH = AV_CEIL_RSHIFT(f->height, d->log2_chroma_h);
            const int x = AV_CEIL_RSHIFT(f->width, d->log2_chroma_w) / 2;
            auto cr = [&](int row) {
                const uint8_t* line = f->data[2] + (ptrdiff_t)row * f->linesize[2];
                return (d->comp[2].depth > 8) ? (int)reinterpret_cast<const uint16_t*>(line)[x] >> (d->comp[2].depth - 8) : (int)line[x];
            };
            for (int row = chromaH / 4; row < chromaH * 3 / 4; ++row) maxDiff = (std::max)(maxDiff, std::abs(cr(row + 1) - cr(row)));
        });
        if (c.profile >= 0) {
            StreamInfo v;
            if (!probeStream(file, &v) && (v.firstPacket.size() >= 0x2c)) {
                const std::vector<uint8_t>& h = v.firstPacket;
                cid = (int)(((uint32_t)h[0x28] << 24) | ((uint32_t)h[0x29] << 16) | ((uint32_t)h[0x2a] << 8) | (uint32_t)h[0x2b]);
            }
            expect(cid == 1243, "CID " + std::to_string(cid) + ", expected 1243");
        }
        // red and blue have Cr 240 and 110 in video range (8 bits): a field-separate conversion keeps a large
        // difference, a conversion of the whole frame gives their mean on every chroma line
        expect(c.separate ? (maxDiff > 80) : (maxDiff < 20), "the largest Cr difference between neighbouring chroma lines is " + std::to_string(maxDiff)
                   + (c.separate ? ", expected more than 80 (the fields are converted apart)" : ", expected less than 20 (the fields are mixed)"));
        std::remove(file.c_str());
    }
    if (!failures) std::printf("  PASS\n");
    return failures;
}

// #344, #340: the tags that WriteFFmpeg writes from FFmpeg's generic API, not from lists of encoder or muxer names:
// - the Codec menu labels start with the FourCC of the codec in QuickTime, or else in AVI (avformat_get_mov_video_tags(),
//   avformat_get_riff_video_tags());
// - every Y'CbCr stream is tagged with the range that swscale writes: video range for libx264 (it was unspecified),
//   and mpeg4 (both were unspecified), full range for mjpeg (the only range it declares, as before);
// - the Y'CbCr streams of every encoder get the NCLC metadata (Write NCLC), e.g. libx264 (only a list of encoders did:
//   ProRes, DNxHD, mjpeg, mpeg1video, mpeg4, v210), and JPEG gets the Rec. 601 matrix by its codec ID, at any size.
int testWriteFFmpegGenericTags(const std::string& outFile)
{
    int failures = 0;
    Expect expect { failures };
    {
        WriterSession s;
        if (s.create(outFile + ".i344.mov", 64, 48, 1, WriterParams())) return 1;
        const Effect& ctx = s.context();
        std::map<std::string, std::string> labels; // by encoder name
        const auto codec = ctx.params.find("codec");
        if (codec != ctx.params.end()) {
            const auto opt = codec->second.props->props.find(kOfxParamPropChoiceOption);
            for (size_t i = 0; (opt != codec->second.props->props.end()) && (i < opt->second.s.size()); ++i) {
                const std::string& label = opt->second.s[i];
                const size_t b = label.rfind(" [");
                if ((b != std::string::npos) && (label.back() == ']')) labels[label.substr(b + 2, label.size() - b - 3)] = label;
            }
        }
        // (the labels of the encoders of this FFmpeg build)
        const struct {
            const char* encoder;
            const char* prefix;
        } expected[] = {
            { "libx264", "avc1\t" }, { "mjpeg", "jpeg\tPhoto JPEG [mjpeg]" }, { "dnxhd", "AVdn\t" }, { "ffv1", "FFV1\t" },
            { "rawvideo", "raw \t" }, { "v210", "v210\t" }, { "mpeg4", "mp4v\t" }, { "png", "png \t" },
        };
        for (const auto& e : expected) {
            const auto it = labels.find(e.encoder);
            if (it == labels.end()) {
                std::printf("SKIP: no %s encoder in the Codec menu: its label is not checked\n", e.encoder);
                continue;
            }
            expect(it->second.compare(0, std::strlen(e.prefix), e.prefix) == 0, std::string("the label of ") + e.encoder + " starts with \"" + e.prefix + "\": \"" + it->second + "\"");
        }
        expect(labels.size() > 10, "the Codec menu has " + std::to_string(labels.size()) + " encoders with a label");
    }
    struct Case {
        const char* label;
        const char* ext;
        const char* codec;
        int W, H;
        AVColorRange range; // stored by the container (Matroska's Colour Range)
        bool nclc; // the stream has the NCLC metadata (Write NCLC checked; only Matroska stores them)
    };
    const Case cases[] = {
        { "libx264 in Matroska", "mkv", "libx264", 128, 96, AVCOL_RANGE_MPEG, true },
        { "mjpeg in Matroska, 1280x720", "mkv", "mjpeg", 1280, 720, AVCOL_RANGE_JPEG, true },
        { "mpeg4 in Matroska", "mkv", "mpeg4", 128, 96, AVCOL_RANGE_MPEG, false },
    };
    for (const Case& c : cases) {
        if (!avcodec_find_encoder_by_name(c.codec)) {
            std::printf("SKIP: no %s encoder: %s\n", c.codec, c.label);
            continue;
        }
        std::printf("  -- %s\n", c.label);
        const std::string file = outFile + ".i344." + c.ext;
        std::remove(file.c_str());
        WriterParams wp;
        wp.strings = { { "codecShortName", c.codec } };
        wp.ints = { { "writeNCLC", c.nclc ? 1 : 0 } };
        WriterSession s;
        if (s.create(file, c.W, c.H, 1, wp) || s.renderAll(1)) { ++failures; continue; }
        StreamInfo v;
        if (probeStream(file, &v)) { ++failures; continue; }
        expect(v.containerRange == c.range, std::string("the color_range of the container is ") + av_color_range_name(v.containerRange) + ", expected "
                   + av_color_range_name(c.range));
        // the SD matrix, and Rec. 601 for JPEG at any size (by its codec ID)
        expect((v.space == AVCOL_SPC_SMPTE170M) || (v.space == AVCOL_SPC_BT470BG), std::string("color_space ") + av_color_space_name(v.space) + ", expected Rec. 601");
        if (c.nclc) {
            const bool hasNclc = v.metadata.count("fn_matrix") || v.metadata.count("FN_MATRIX");
            expect(hasNclc, "the stream has the NCLC metadata (fn_matrix)");
        }
        std::remove(file.c_str());
    }
    if (!failures) std::printf("  PASS\n");
    return failures;
}

// The number of bytes of the video packets of file, or -1 if it can not be read
int64_t videoPacketBytes(const std::string& file)
{
    AVFormatContext* fmt = nullptr;
    if (avformat_open_input(&fmt, file.c_str(), nullptr, nullptr) < 0) return -1;
    int64_t bytes = -1;
    AVPacket* pkt = av_packet_alloc();
    const int si = (avformat_find_stream_info(fmt, nullptr) >= 0) ? av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0) : -1;
    if (si >= 0 && pkt) {
        bytes = 0;
        while (av_read_frame(fmt, pkt) >= 0) {
            if (pkt->stream_index == si) bytes += pkt->size;
            av_packet_unref(pkt);
        }
    }
    av_packet_free(&pkt);
    avformat_close_input(&fmt);
    return bytes;
}

// #335: the QuickTime sample description of WriteFFmpeg's movies.
// - The compressor name of the sample description is the QuickTime name of the codec (e.g. "Apple ProRes 422 HQ"):
//   the mov muxer writes the 'encoder' metadata of the stream there (libavformat/movenc.c:2737-2749 in FFmpeg n9.0.2),
//   which the mov demuxer reads back (mov.c:2853-2858). WriteFFmpeg set it on the file instead, where it replaced the
//   encoder name in the \251swr atom, and the compressor name was empty. The \251swr atom keeps the encoder name.
// - The name is also written in a fragmented movie, whose 'moov' atom is written with the header (movflags
//   frag_keyframe+empty_moov, movenc.c:8895-8897).
// - prores_videotoolbox gets the name of its profile (Codec Options profile=..., or auto), where it opens.
// - DNxHD has no alpha: with Alpha checked, the depth of the sample description is 24 (it was 32, movenc.c:2852-2856,
//   read back by mov.c:2871).
int testWriteFFmpegQuickTime(const std::string& outFile)
{
    int failures = 0;
    Expect expect { failures };
    struct NameCase {
        const char* label;
        const char* shortName; // codecShortName
        const char* encoder; // the FFmpeg encoder
        int dnxhdProfile; // DNxHDCodecProfile, or -1
        bool alpha; // Alpha checked
        const char* compressorName;
        const char* formatOptions; // Format Options
    };
    const NameCase names[] = {
        { "ProRes 422 HQ", "prores_ksapch", "prores_ks", -1, false, "Apple ProRes 422 HQ", "" },
        { "ProRes 4444, alpha", "prores_ksap4h", "prores_ks", -1, true, "Apple ProRes 4444", "" },
        { "ProRes 4444 XQ, fragmented", "prores_ksap4x", "prores_ks", -1, false, "Apple ProRes 4444 XQ", "movflags=frag_keyframe+empty_moov" },
        { "DNxHR HQ, alpha", "dnxhd", "dnxhd", 2, true, "DNxHR HQ", "" },
        { "Photo JPEG", "mjpeg", "mjpeg", -1, false, "Photo - JPEG", "" },
        { "PNG", "png", "png", -1, false, "PNG", "" },
    };
    for (const NameCase& c : names) {
        if (!avcodec_find_encoder_by_name(c.encoder)) {
            std::printf("SKIP: no %s encoder: %s\n", c.encoder, c.label);
            continue;
        }
        std::printf("  -- %s\n", c.label);
        const std::string file = outFile + ".i335.mov";
        WriterParams wp;
        wp.strings = { { "codecShortName", c.shortName }, { "formatOptions", c.formatOptions } };
        wp.ints = { { "enableAlpha", c.alpha ? 1 : 0 } };
        if (c.dnxhdProfile >= 0) wp.ints.push_back({ "DNxHDCodecProfile", c.dnxhdProfile });
        wp.pattern = c.alpha ? WriterParams::Pattern::eColorAlpha : WriterParams::Pattern::eColor;
        if (testWriteFFmpeg(file, 256, 120, 1, wp)) { ++failures; continue; }
        StreamInfo v;
        if (probeStream(file, &v)) { ++failures; continue; }
        const std::string name = v.metadata.count("encoder") ? v.metadata["encoder"] : "";
        const std::string software = v.formatMetadata.count("encoder") ? v.formatMetadata["encoder"] : "";
        expect(name == c.compressorName, std::string("the compressor name is \"") + name + "\", expected \"" + c.compressorName + "\"");
        expect(software == c.encoder, std::string("the \\251swr atom is \"") + software + "\", expected \"" + c.encoder + "\"");
        if (std::strcmp(c.encoder, "dnxhd") == 0) {
            expect(v.containerDepth == 24, "the depth of the sample description is " + std::to_string(v.containerDepth) + ", expected 24 (no alpha)");
        } else if (std::strcmp(c.encoder, "prores_ks") == 0) {
            const int depth = c.alpha ? 32 : 24;
            expect(v.containerDepth == depth, "the depth of the sample description is " + std::to_string(v.containerDepth) + ", expected " + std::to_string(depth));
        }
        std::remove(file.c_str());
    }

    // prores_videotoolbox (Apple's ProRes encoder, hardware or software) gets the name of its "profile" Codec Option,
    // or, for its default auto, of the profile that its pixel format gives (422 for the default opaque 4:2:2 Y'CbCr),
    // where it is in the Codec menu and opens on this computer (videoToolboxOpenOptions())
    const char* const vt = "prores_videotoolbox";
    const std::vector<std::string> menu = codecMenuShortNames(outFile, /*withHardware=*/true);
    const std::optional<std::string> vtBase = std::find(menu.begin(), menu.end(), std::string(vt)) == menu.end()
        ? std::nullopt
        : videoToolboxOpenOptions(avcodec_find_encoder_by_name(vt));
    if (!vtBase) {
        std::printf("SKIP: %s is not in the Codec menu, or does not open on this computer: its compressor names\n", vt);
    } else {
        struct VtCase {
            const char* profileOption; // in the Codec Options, or ""
            const char* compressorName;
            const char* tag; // the FourCC of the profile that the encoder wrote
        };
        const VtCase vtCases[] = { { "profile=hq", "Apple ProRes 422 HQ", "apch" }, { "profile=xq", "Apple ProRes 4444 XQ", "ap4x" }, { "", "Apple ProRes 422", "apcn" } };
        for (const VtCase& c : vtCases) {
            const std::string options = *vtBase + (vtBase->empty() || !*c.profileOption ? "" : " ") + c.profileOption;
            std::printf("  -- %s, Codec Options \"%s\"\n", vt, options.c_str());
            const std::string file = outFile + ".i335.vt.mov";
            WriterParams wp;
            wp.strings = { { "codecShortName", vt }, { "codecOptions", options } };
            wp.pattern = WriterParams::Pattern::eColor;
            if (testWriteFFmpeg(file, 256, 120, 1, wp)) { ++failures; continue; }
            StreamInfo v;
            if (probeStream(file, &v)) { ++failures; continue; }
            const std::string name = v.metadata.count("encoder") ? v.metadata["encoder"] : "";
            const std::string software = v.formatMetadata.count("encoder") ? v.formatMetadata["encoder"] : "";
            expect(name == c.compressorName, std::string("the compressor name is \"") + name + "\", expected \"" + c.compressorName + "\"");
            expect(software == vt, std::string("the \\251swr atom is \"") + software + "\", expected \"" + vt + "\"");
            expect(v.tag == c.tag, "the FourCC is " + v.tag + ", expected " + c.tag + " (the profile that the name says)");
            std::remove(file.c_str());
        }
    }
    if (!failures) std::printf("  PASS\n");
    return failures;
}

// #335: the ProRes profiles keep their own data rates (prores_ks's rate tables, n9.0.2
// libavcodec/proresenc_kostya_common.c:245-252): WriteFFmpeg set 8000 bits per macroblock for every profile, which
// made Proxy, LT and 422 several times larger than their rates, and 4444 as large as 4444 XQ. On a noisy picture (the
// encoder's rate control then sets the size), each profile is at least 1.25 times larger than the one before (with
// the ffmpeg CLI on noise at 1080p24, prores_ks writes 38, 86, 123, 186, 277 and 413 Mb/s, ratios of 1.43 or more;
// with 8000 bits per macroblock, 303, 752, 860, 994, 1300 and 1300 Mb/s).
// With alpha, prores_ks multiplies the rate of the profile by 20 (proresenc_kostya_common.c:250-252), so that its
// rate control stops at its lowest quantizer, and 4444 XQ is as large as 4444, as with the ffmpeg CLI. The alpha case
// measures it and prints a NOTE (not a failure, since CI installs a rolling FFmpeg); if the note says that 4444 XQ is
// now larger (by 5 % or more: with a fixed alpha budget, as in Natron's patched SDK FFmpeg, the noisy alpha leaves it
// about 1.12 times larger, not the 1.25 of the profiles without alpha), FFmpeg changed, and the comments of
// WriteFFmpeg.cpp and tests/README.md must say so.
int testWriteFFmpegProResRates(const std::string& outFile)
{
    int failures = 0;
    Expect expect { failures };
    if (!avcodec_find_encoder_by_name("prores_ks")) {
        std::printf("SKIP: no prores_ks encoder: the data rates of the ProRes profiles\n");
    } else {
        std::printf("  -- the data rates of the ProRes profiles, 1280x720, noisy picture\n");
        const char* const profiles[][2] = {
            { "prores_ksapco", "Proxy" }, { "prores_ksapcs", "LT" }, { "prores_ksapcn", "422" }, { "prores_ksapch", "HQ" },
            { "prores_ksap4h", "4444" }, { "prores_ksap4x", "4444 XQ" },
        };
        const int N = 2;
        int64_t previous = 0;
        const char* previousName = nullptr;
        for (const auto& prof : profiles) {
            const std::string file = outFile + ".i335.prores.mov";
            WriterParams wp;
            wp.strings = { { "codecShortName", prof[0] } };
            wp.pattern = WriterParams::Pattern::eNoisyColor;
            if (testWriteFFmpeg(file, 1280, 720, N, wp)) { ++failures; continue; }
            const int64_t bytes = videoPacketBytes(file);
            std::remove(file.c_str());
            const int64_t mbs = int64_t(1280 / 16) * (720 / 16) * N;
            std::printf("  ProRes %s: %lld bytes, %lld bits per macroblock\n", prof[1], (long long)bytes, (long long)(bytes * 8 / mbs));
            expect(bytes > 0, std::string("the video packets of the ProRes ") + prof[1] + " movie are read back");
            if (previousName && bytes > 0 && previous > 0) {
                expect(bytes >= previous * 5 / 4, std::string("ProRes ") + prof[1] + " is at least 1.25 times larger than " + previousName);
            }
            previous = bytes;
            previousName = prof[1];
        }

        std::printf("  -- ProRes 4444 and 4444 XQ with alpha, 1280x720, noisy picture and alpha\n");
        int64_t alphaBytes[2] = { 0, 0 };
        const char* const alphaProfiles[2] = { "prores_ksap4h", "prores_ksap4x" };
        for (int i = 0; i < 2; ++i) {
            const std::string file = outFile + ".i335.prores.mov";
            WriterParams wp;
            wp.strings = { { "codecShortName", alphaProfiles[i] } };
            wp.ints = { { "enableAlpha", 1 } };
            wp.pattern = WriterParams::Pattern::eNoisyColorAlpha;
            if (testWriteFFmpeg(file, 1280, 720, N, wp)) { ++failures; continue; }
            alphaBytes[i] = videoPacketBytes(file);
            std::remove(file.c_str());
            std::printf("  ProRes %s with alpha: %lld bytes\n", i ? "4444 XQ" : "4444", (long long)alphaBytes[i]);
            expect(alphaBytes[i] > 0, std::string("the video packets of the ProRes ") + (i ? "4444 XQ" : "4444") + " movie with alpha are read back");
        }
        if (alphaBytes[0] > 0 && alphaBytes[1] > 0) {
            // a note, not a failure: a change in FFmpeg must not fail an unrelated PR's CI (the weekly review reads it)
            if (alphaBytes[1] < alphaBytes[0] * 21 / 20) {
                std::printf("  NOTE: with alpha, ProRes 4444 XQ is not 5 %% larger than 4444 (prores_ks multiplies the rates by 20)\n");
            } else {
                std::printf("  NOTE: with alpha, ProRes 4444 XQ is now at least 5 %% larger than 4444: FFmpeg changed its alpha rate; "
                            "update the comments of WriteFFmpeg.cpp, tests/README.md and this test\n");
            }
        }
    }
    if (!failures) std::printf("  PASS\n");
    return failures;
}

// Sets (value not null) or removes the environment variable name of this process
void setTestEnv(const char* name, const char* value)
{
#ifdef _WIN32
    _putenv_s(name, value ? value : "");
#else
    if (value) {
        setenv(name, value, 1);
    } else {
        unsetenv(name);
    }
#endif
}

// #389, #330, #269, #255: the encoder settings that WriteFFmpeg corrects (Codec Options that FFmpeg's encoders accept
// but mishandle), and its warning about the timecode track of FFmpeg 9.1's mov muxer.
int testEncoderCorrections(const std::string& outFile)
{
    int failures = 0;
    auto warned = [](const char* text) { return gWarningAfterRender.find(text) != std::string::npos; };
    auto countFrames = [](const std::string& file) {
        int n = 0;
        decodeFrames(file, [&n](const AVFrame*, int) { ++n; });
        return n;
    };

    // #389: an encoder without AV_CODEC_CAP_DELAY loses the frames that it holds back for B-frames (libxvid: 1 packet
    // of 5 frames with bf=2); the mpegvideo encoders without it refuse B-frames (mjpeg: "B-frames not supported by
    // codec", which failed beginSequenceRender). WriteFFmpeg disables them, with a warning.
    for (const char* codec : { "libxvid", "mjpeg" }) {
        std::printf("==== WriteFFmpeg %s with bf=2 in Codec Options: every frame is written (issue #389) ====\n", codec);
        if (!avcodec_find_encoder_by_name(codec)) {
            std::printf("  SKIP: no %s encoder\n", codec);
            continue;
        }
        const int N = 5;
        // (AVI: libxvid writes "packed" B-frames, which it delays, outside of QuickTime-based formats, libxvid.c:678)
        const std::string file = outFile + "." + codec + ".avi";
        WriterParams wp;
        wp.strings = { { "codecShortName", codec }, { "codecOptions", "bf=2" } };
        wp.color = { 0.25f, 0.5f, 0.75f }; // (the same image in every frame: no scene change, which libxvid codes as keyframes)
        gWarningAfterRender.clear();
        int f = testWriteFFmpeg(file, 64, 48, N, wp);
        const int n = f ? 0 : countFrames(file);
        std::printf("  %d frames decoded (expected %d), warning \"%s\"\n", n, N, gWarningAfterRender.c_str());
        if (!f && (n != N)) { std::printf("  FAIL: frames lost\n"); ++f; }
        // (libxvid's codec reorders frames, AV_CODEC_PROP_REORDER: its warning says that frames would be lost)
        if (!f && !warned(std::string(codec) == "libxvid" ? "the last frames of a movie with B-frames would be lost" : "it cannot write B-frames")) {
            std::printf("  FAIL: no warning about the B-frames\n");
            ++f;
        }
        std::printf(f ? "  FAIL\n" : "  PASS\n");
        failures += f;
        std::remove(file.c_str());
    }

    // #330: a qmax above 256 in Codec Options made FFmpeg's dnxhd encoder abort on binary noise in DNxHR 444 (as #267
    // with its default qmax): it is reduced to 256, with a warning. The frames encode, or fail with "Cannot encode
    // frame". (Natron's FFmpeg port carries a local fix, not upstream yet, and does not abort.)
    {
        std::printf("==== WriteFFmpeg DNxHR 444, binary RGB noise, qmax=1000 in Codec Options: no abort (issue #330) ====\n");
        const std::string file = outFile + ".dnxhr444.mov";
        WriterParams wp;
        wp.strings = { { "codecShortName", "dnxhd" }, { "codecOptions", "qmax=1000" } };
        wp.ints = { { "DNxHDCodecProfile", 0 } }; // DNxHR 444
        wp.pattern = WriterParams::Pattern::eBinaryNoise;
        wp.allowEncodeFailure = true;
        gWarningAfterRender.clear();
        gMessages.clear();
        int f = testWriteFFmpeg(file, 256, 120, 2, wp);
        // (the warning is the persistent message after the render if every frame encodes, else a message of beginSequenceRender)
        if (!f && !warned("qmax=1000") && (gMessages.find("qmax=1000") == std::string::npos)) {
            std::printf("  FAIL: no warning about qmax\n");
            ++f;
        }
        std::printf(f ? "  FAIL\n" : "  PASS\n");
        failures += f;
        std::remove(file.c_str());
    }

    // #269: mbd=rd in 10 bits (DNxHR HQX) badly damages the image in FFmpeg's dnxhd encoder (or aborts, as #330, without
    // the upstream fix): it is ignored, with a warning. In 8 bits (DNxHR HQ), it is applied, without a warning.
    for (const int profile : { 1, 2 }) { // DNxHR HQX, DNxHR HQ
        const bool tenBits = (profile == 1);
        std::printf("==== WriteFFmpeg %s with mbd=rd in Codec Options: the image is intact (issue #269) ====\n", tenBits ? "DNxHR HQX" : "DNxHR HQ");
        const int W = 256, H = 120, N = 2;
        const std::string file = outFile + ".mbd.mov";
        WriterParams wp;
        wp.strings = { { "codecShortName", "dnxhd" }, { "codecOptions", "mbd=rd" } };
        wp.ints = { { "DNxHDCodecProfile", profile }, { "inputPremult", 2 } };
        wp.pattern = WriterParams::Pattern::eColor;
        gWarningAfterRender.clear();
        int f = testWriteFFmpeg(file, W, H, N, wp);
        std::vector<std::vector<float>> frames;
        if (!f && readFFmpegFrames(file, W, H, N, false, "Auto", &frames)) ++f;
        double maxErr = 0.;
        for (int t = 1; !f && (t <= N); ++t) {
            for (int y = 0; y < H; ++y) {
                for (int x = 0; x < W; ++x) {
                    float e[4];
                    colorPattern(x, H - 1 - y, t, W, H, false, e); // (frames are top-down)
                    for (int k = 0; k < 3; ++k) {
                        const double err = std::fabs((double)frames[t - 1][((size_t)y * W + x) * 3 + k] - (double)e[k]);
                        if (!(err <= maxErr)) maxErr = err;
                    }
                }
            }
        }
        const double tolerance = 0.05;
        std::printf("  max error %g (tolerance %g), warning \"%s\"\n", maxErr, tolerance, gWarningAfterRender.c_str());
        if (!f && !(maxErr <= tolerance)) { std::printf("  FAIL: the image is damaged\n"); ++f; }
        if (!f && (warned("mbd=rd") != tenBits)) { std::printf("  FAIL: %s warning about mbd=rd\n", tenBits ? "no" : "a"); ++f; }
        std::printf(f ? "  FAIL\n" : "  PASS\n");
        failures += f;
        std::remove(file.c_str());
    }

    // The Codec Options are applied before avcodec_open2() (openEncoder()): a private option of the encoder still applies
    // (prores_ks vendor=, the creator of the ProRes frame header, bytes 12-15 of each frame, after the frame size,
    // "icpf", the header size and the version), and a qmax of 1024 set by the user is reduced with a warning.
    {
        std::printf("==== WriteFFmpeg ProRes with vendor=abcd in Codec Options: the private option applies ====\n");
        const std::string file = outFile + ".vendor.mov";
        WriterParams wp;
        wp.strings = { { "codecShortName", "prores_ksapch" }, { "codecOptions", "vendor=abcd" } };
        int f = testWriteFFmpeg(file, 64, 48, 2, wp);
        StreamInfo si;
        if (!f && probeStream(file, &si)) ++f;
        const std::string vendor = (si.firstPacket.size() >= 16) ? std::string(si.firstPacket.begin() + 12, si.firstPacket.begin() + 16) : std::string();
        std::printf("  vendor \"%s\" (expected \"abcd\")\n", vendor.c_str());
        if (!f && (vendor != "abcd")) { std::printf("  FAIL: vendor= was not applied\n"); ++f; }
        std::printf(f ? "  FAIL\n" : "  PASS\n");
        failures += f;
        std::remove(file.c_str());
    }
    {
        std::printf("==== WriteFFmpeg DNxHR HQ with qmax=1024 in Codec Options: reduced, with a warning ====\n");
        const std::string file = outFile + ".qmax.mov";
        WriterParams wp;
        wp.strings = { { "codecShortName", "dnxhd" }, { "codecOptions", "qmax=1024" } };
        wp.ints = { { "DNxHDCodecProfile", 2 } }; // DNxHR HQ
        gWarningAfterRender.clear();
        int f = testWriteFFmpeg(file, 256, 120, 2, wp);
        if (!f && !warned("qmax=1024 in Codec Options is reduced to 256")) { std::printf("  FAIL: no warning about qmax\n"); ++f; }
        std::printf(f ? "  FAIL\n" : "  PASS\n");
        failures += f;
        std::remove(file.c_str());
    }

    // A refused render (here ProRes 422 at a width of 16n+1, #449) keeps the existing movie (with Overwrite): the file
    // is only removed once every check has passed.
    {
        std::printf("==== WriteFFmpeg ProRes 422 refused at 257x121 over an existing movie: the movie is kept (issue #449) ====\n");
        const std::string file = outFile + ".kept.mov";
        WriterParams first;
        first.strings = { { "codecShortName", "mjpeg" } };
        int f = testWriteFFmpeg(file, 257, 121, 2, first);
        std::error_code ec;
        const auto size = f ? 0 : std::filesystem::file_size(file, ec);
        WriterParams wp;
        wp.strings = { { "codecShortName", "prores_ksapch" } };
        wp.ints = { { "overwrite", 1 } };
        wp.expectBeginFailure = true;
        wp.keepOutFile = true;
        if (!f) f += testWriteFFmpeg(file, 257, 121, 2, wp);
        const auto after = std::filesystem::file_size(file, ec);
        std::printf("  the movie is %ju bytes before, %ju after the refused render\n", (uintmax_t)size, ec ? (uintmax_t)0 : (uintmax_t)after);
        if (!f && (ec || (after != size) || !size)) { std::printf("  FAIL: the existing movie was not kept\n"); ++f; }
        std::printf(f ? "  FAIL\n" : "  PASS\n");
        failures += f;
        std::remove(file.c_str());
    }

    // A movie is written to a temporary file next to the file, which replaces the file only once the movie is
    // complete: a render that fails after the checks of beginSequenceRender (here the muxer's init, which refuses a
    // Format Options value) or whose frames are all aborted keeps the existing movie, a complete render replaces it,
    // and no temporary file is left in the directory.
    {
        namespace fs = std::filesystem;
        const std::string file = outFile + ".replace.mov";
        const fs::path dir = fs::absolute(fs::path(file)).parent_path();
        const std::string stem = fs::path(file).stem().string();
        auto temporaryFiles = [&]() {
            int n = 0;
            std::error_code ec;
            for (const auto& e : fs::directory_iterator(dir, ec)) {
                const std::string name = e.path().filename().string();
                if ((name.compare(0, stem.size(), stem) == 0) && (name.find(".writing-") != std::string::npos)) ++n;
            }
            return n;
        };
        auto width = [&]() {
            StreamInfo si;
            return probeStream(file, &si) ? -1 : si.width;
        };
        std::printf("==== WriteFFmpeg over an existing movie: a failed or aborted render keeps it, a complete one replaces it ====\n");
        WriterParams first;
        first.strings = { { "codecShortName", "mjpeg" } };
        int f = testWriteFFmpeg(file, 64, 48, 2, first);
        WriterParams bad = first;
        bad.strings.push_back({ "formatOptions", "movflags=nosuchflag" }); // refused by avformat_init_output()
        bad.ints = { { "overwrite", 1 } };
        bad.expectBeginFailure = true;
        bad.keepOutFile = true;
        if (!f) f += testWriteFFmpeg(file, 96, 64, 2, bad);
        if (!f && (width() != 64)) { std::printf("  FAIL: the movie was not kept after a failed muxer init\n"); ++f; }
        WriterParams aborted = first;
        aborted.ints = { { "overwrite", 1 } };
        aborted.abortRenders = true;
        aborted.keepOutFile = true;
        if (!f) f += testWriteFFmpeg(file, 96, 64, 2, aborted);
        if (!f && (width() != 64)) { std::printf("  FAIL: the movie was not kept after an aborted render\n"); ++f; }
        WriterParams replace = first;
        replace.ints = { { "overwrite", 1 } };
        replace.keepOutFile = true;
        if (!f) f += testWriteFFmpeg(file, 96, 64, 2, replace);
        const int w = f ? -1 : width();
        std::printf("  width after the complete render %d (expected 96), %d temporary files left\n", w, temporaryFiles());
        if (!f && (w != 96)) { std::printf("  FAIL: the complete render did not replace the movie\n"); ++f; }
        if (temporaryFiles() != 0) { std::printf("  FAIL: a temporary file was left\n"); ++f; }
        std::printf(f ? "  FAIL\n" : "  PASS\n");
        failures += f;
        std::remove(file.c_str());
    }
#ifndef _WIN32
    // The complete movie can not replace the file (here a non-empty directory, as a Windows file that another program
    // has open): it is kept under its temporary name, which the error of endSequenceRender gives. (Not on MS Windows,
    // where beginSequenceRender refuses a directory, whyFileCanNotBeReplaced().)
    {
        namespace fs = std::filesystem;
        const std::string file = outFile + ".isdir.mov";
        std::error_code ec;
        fs::remove_all(file, ec);
        fs::create_directories(fs::path(file) / "x", ec);
        std::printf("==== WriteFFmpeg, the movie can not replace the file: it is kept, and the error names it ====\n");
        WriterParams wp;
        wp.strings = { { "codecShortName", "mjpeg" } };
        wp.ints = { { "overwrite", 1 } };
        wp.keepOutFile = true;
        wp.endErrorText = "The new movie is ";
        gMessages.clear();
        int f = testWriteFFmpeg(file, 64, 48, 2, wp);
        const std::string kept = movieBeingWritten(file);
        StreamInfo si;
        if (kept == file) {
            std::printf("  FAIL: the movie was not kept\n");
            ++f;
        } else if (probeStream(kept, &si) || (si.width != 64)) {
            std::printf("  FAIL: %s is not the movie\n", kept.c_str());
            ++f;
        } else if (gMessages.find(kept) == std::string::npos) {
            std::printf("  FAIL: the error does not name %s\n", kept.c_str());
            ++f;
        }
        std::printf(f ? "  FAIL\n" : "  PASS (%s)\n", kept.c_str());
        failures += f;
        if (kept != file) fs::remove(kept, ec);
        fs::remove_all(file, ec);
    }
    // A symbolic link whose target does not exist yet: the movie is written to its target, and the link is kept.
    {
        namespace fs = std::filesystem;
        const std::string link = outFile + ".link.mov";
        const std::string target = outFile + ".target.mov";
        std::error_code ec;
        fs::remove(link, ec);
        fs::remove(target, ec);
        fs::create_symlink(fs::path(target).filename(), link, ec);
        std::printf("==== WriteFFmpeg to a symbolic link whose target does not exist: the target is written ====\n");
        WriterParams wp;
        wp.strings = { { "codecShortName", "mjpeg" } };
        wp.keepOutFile = true;
        int f = ec ? 1 : testWriteFFmpeg(link, 64, 48, 2, wp);
        StreamInfo si;
        if (!f && !fs::is_symlink(fs::symlink_status(link, ec))) { std::printf("  FAIL: the link was replaced\n"); ++f; }
        if (!f && (probeStream(target, &si) || (si.width != 64))) { std::printf("  FAIL: the target is not the movie\n"); ++f; }
        std::printf(f ? "  FAIL\n" : "  PASS\n");
        failures += f;
        fs::remove(link, ec);
        fs::remove(target, ec);
    }
#endif

    // the timescale of the tmcd track of 119.88 fps in MJPEG, read back below (for the test of a long movie)
    int tmcdTimescale11988 = 0;
    // #255: the mov muxer of some FFmpeg releases writes the timecode track of a non-integer rate at the rounded rate
    // (FFmpeg 9.1: the rates that are not x/1001, e.g. 12.5 fps at 13; 8.0.4, 8.1.4 and 9.0.3: the same above a video
    // track timescale of 100000, e.g. 119.88 fps, 120000/1001, whose video timescale is 120000, at 120; Natron's patched
    // SDK FFmpeg: the rates whose numerator is above 100000 and denominator not 1001, e.g. 1000999/40000 at 25). The
    // releases before 9.1 copy the video track timescale, so that MPEG-4 part 2 at 119.88 fps (whose time base is
    // reduced to 342/40999) gets a tmcd track at the encoder's rate, 40999/342, which is right too (no drift).
    // WriteFFmpeg probes the muxer in use: the tmcd track of each movie is read back, and WriteFFmpeg must warn, naming
    // the rate of that track, exactly when it is neither the frame rate nor the encoder's rate. The cases cover these
    // rules: 25 and 23.976 fps, 12.5 fps with a video timescale of 12800 or 200000 (video_track_timescale in the Format
    // Options), 95.904 fps (96000), 119.88 fps (120000), 119.88 fps in MPEG-4 part 2, 12.5 fps in MP4, and 1000999/40000.
    {
        struct TimecodeCase {
            double fps;
            AVRational rate; // the frame rate of the video stream (frameRateFromFps())
            const char* codec = "mjpeg";
            const char* formatOptions = "";
            const char* ext = "mov";
            AVRational encoderRate = { 0, 1 }; // the encoder's rate (clipFrameRate()), if it is not rate
        };
        const char* vts = "video_track_timescale=200000";
        const TimecodeCase cases[] = {
            { 12.5, { 25, 2 } }, { 25., { 25, 1 } }, { 23.976, { 24000, 1001 } }, { 95.904, { 96000, 1001 } },
            { 119.88, { 120000, 1001 } }, { 12.5, { 25, 2 }, "mjpeg", vts }, { 119.88, { 120000, 1001 }, "mpeg4", "", "mov", { 40999, 342 } },
            { 12.5, { 25, 2 }, "mpeg4", "", "mp4" }, { 25.024975, { 1000999, 40000 } },
        };
        // a rate as the warning gives it: %g, or num/den where %g does not tell it from the other one
        auto rateString = [](AVRational r, AVRational other) {
            char str[64], otherStr[64];
            std::snprintf(str, sizeof(str), "%g", av_q2d(r));
            std::snprintf(otherStr, sizeof(otherStr), "%g", av_q2d(other));
            if (!std::strcmp(str, otherStr)) std::snprintf(str, sizeof(str), "%d/%d", r.num, r.den);
            return std::string(str);
        };
        int wrongTracks = 0;
        tmcdTimescale11988 = 0;
        for (const TimecodeCase& c : cases) {
            std::printf("==== WriteFFmpeg Start Timecode at %g fps, %s in %s%s%s: a warning exactly if the tmcd track is not at %d/%d (issue #255) ====\n", c.fps,
                        c.codec, c.ext, *c.formatOptions ? ", " : "", c.formatOptions, c.rate.num, c.rate.den);
            const std::string file = outFile + ".timecode." + c.ext;
            WriterParams wp;
            wp.strings = { { "codecShortName", c.codec }, { "startTimecode", "01:00:00:00" }, { "formatOptions", c.formatOptions } };
            wp.doubles = { { "fps", c.fps } };
            gWarningAfterRender.clear();
            int f = testWriteFFmpeg(file, 64, 48, 3, wp);
            std::printf("  warning \"%s\"\n", gWarningAfterRender.c_str());
            // (libavutil writes the frame number with 3 digits above 100 fps, n9.0.2 libavutil/timecode.c:124)
            if (!f) f += checkTimecode(file, (c.fps > 100.5) ? "01:00:00:000" : "01:00:00:00");
            if (!f) {
                const AVRational tmcd = tmcdTrackRate(file);
                const bool wrong = (av_cmp_q(tmcd, c.rate) != 0) && !(c.encoderRate.num && (av_cmp_q(tmcd, c.encoderRate) == 0));
                std::printf("  tmcd track at %d/%d: %s\n", tmcd.num, tmcd.den, wrong ? "wrong" : "right");
                if (tmcd.num <= 0) { std::printf("  FAIL: no tmcd track\n"); ++f; }
                wrongTracks += wrong;
                if ((c.fps == 119.88) && !std::strcmp(c.codec, "mjpeg")) tmcdTimescale11988 = tmcd.num;
                const std::string expected = "writes the timecode track at " + rateString(tmcd, c.rate) + " fps instead of " + rateString(c.rate, tmcd) + " fps";
                if (!f && (wrong ? !warned(expected.c_str()) : warned("writes the timecode track at"))) {
                    std::printf("  FAIL: %s\n", wrong ? "no warning (or another rate in it)" : "a warning about the timecode track");
                    ++f;
                }
            }
            std::printf(f ? "  FAIL\n" : "  PASS\n");
            failures += f;
            std::remove(file.c_str());
        }
        std::printf("  (this FFmpeg's muxer wrote %d of the %d tmcd tracks at a wrong rate)\n", wrongTracks, (int)std::size(cases));
    }

    // #255: the tmcd track is a single sample that lasts the whole movie, and the mov muxer aborts the process if it
    // lasts more than INT_MAX ticks of its timescale (n9.1 libavformat/movenc.c:1343): at 119.88 fps (a timescale of
    // 120000 and 1001 ticks per frame, in every release), past 2145218 frames (4.97 hours), with one second of margin.
    // timecodeTrackFits() decides it, at the boundary; then a render whose frame range (2200000 frames, of
    // which only 3 are rendered, so that the movie is not kept) is above it gets a warning that the timecode track is
    // left out (if this FFmpeg's tmcd timescale at 119.88 fps, read back above, makes it too long), and no abort.
    {
        std::printf("==== WriteFFmpeg Start Timecode, a movie longer than the tmcd track can be: no tmcd track (issue #255) ====\n");
        int f = 0;
        const AVRational ntsc120 = { 1001, 120000 };
        struct FitsCase {
            int64_t frames;
            AVRational frameDuration;
            int timescale;
            bool fits;
        };
        const FitsCase fitsCases[] = {
            { 2145218, ntsc120, 120000, true }, { 2145219, ntsc120, 120000, false }, { 1, ntsc120, 120000, true },
            { (int64_t)INT_MAX * 10, { 1, 25 }, 25, false }, { 1000000000, { 1, 25 }, 25, true },
            // (a copied MPEG-4 part 2 video timescale: 40999 ticks per second, 342 per frame)
            { 6279072, { 342, 40999 }, 40999, true }, { 6279073, { 342, 40999 }, 40999, false },
        };
        for (const FitsCase& c : fitsCases) {
            const bool fits = timecodeTrackFits(c.frames, c.frameDuration, c.timescale);
            std::printf("  %lld frames of %d/%d s at %d ticks/s (%lld ticks): %s\n", (long long)c.frames, c.frameDuration.num, c.frameDuration.den, c.timescale,
                        (long long)timecodeTrackTicks(c.frames, c.frameDuration, c.timescale), fits ? "fits" : "too long");
            if (fits != c.fits) { std::printf("  FAIL: expected %s\n", c.fits ? "fits" : "too long"); ++f; }
        }
        const std::string file = outFile + ".timecode-long.mov";
        WriterParams wp;
        wp.strings = { { "codecShortName", "mjpeg" }, { "startTimecode", "01:00:00:00" } };
        wp.doubles = { { "fps", 119.88 } };
        wp.beginLastFrame = 2200000.;
        wp.expectNoMovie = true;
        gWarningAfterBegin.clear();
        f += testWriteFFmpeg(file, 64, 48, 3, wp);
        std::printf("  warning after beginSequenceRender \"%s\"\n", gWarningAfterBegin.c_str());
        // (FFmpeg 8.0.4, 8.1.4 and 9.0.3 write 119.88 fps at a timescale of 120, which fits: no warning there)
        const bool leftOut = (tmcdTimescale11988 > 0) && !timecodeTrackFits(2200000, ntsc120, tmcdTimescale11988);
        std::printf("  tmcd timescale of 119.88 fps: %d, so the tmcd track %s\n", tmcdTimescale11988, leftOut ? "is left out" : "fits");
        if ((gWarningAfterBegin.find("No timecode track is written") == std::string::npos) == leftOut) {
            std::printf("  FAIL: %s warning that the timecode track is left out\n", leftOut ? "no" : "a");
            ++f;
        }
        std::printf(f ? "  FAIL\n" : "  PASS\n");
        failures += f;
        std::remove(file.c_str());
    }

    return failures;
}

// The persistent error of a ReadFFmpeg instance that renders the first frame of file (empty if it renders)
std::string readFFmpegOpenError(const std::string& file)
{
    OfxPlugin* p = findPlugin("fr.inria.openfx.ReadFFmpeg");
    if (!p) return "ReadFFmpeg not found";
    Effect ctx;
    if (loadAndDescribe(p, ctx, ctx, kOfxImageEffectContextReader) != 0) return "load/describe failed";
    setOverrideString(&ctx, kOfxImageEffectFileParamName, file);
    Effect inst;
    inst.delegate = &ctx;
    setInstanceProps(inst, 64, 48, 1, kOfxImageEffectContextReader);
    {
        std::lock_guard<std::mutex> lock(gMessagesMutex);
        gPersistentError.clear();
    }
    std::string error;
    if (ok(p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr))) {
        // ReadFFmpeg reports a file that does not open when it renders it
        instanceChanged(p, inst, kOfxImageEffectFileParamName);
        Clip* out = ctx.clips.count(kOfxImageEffectOutputClipName) ? ctx.clips[kOfxImageEffectOutputClipName] : nullptr;
        if (out) {
            out->connected = true;
            PropSet outArgs;
            p->mainEntry(kOfxImageEffectActionGetClipPreferences, EH(inst), nullptr, PH(&outArgs));
            // the components that the reader asks for (RGBA if it could not open the file)
            const auto comps = outArgs.props.find(std::string("OfxImageClipPropComponents_") + kOfxImageEffectOutputClipName);
            const bool rgb = (comps != outArgs.props.end()) && !comps->second.s.empty() && (comps->second.s[0] == kOfxImageComponentRGB);
            setupClipImage(out, 64, 48, rgb ? kOfxImageComponentRGB : kOfxImageComponentRGBA, kOfxBitDepthFloat, true);
            PropSet a = makeRenderInArgs(1., 64, 48);
            if (ok(p->mainEntry(kOfxImageEffectActionRender, EH(inst), PH(&a), nullptr))) error.clear();
            else error = persistentError();
        }
        p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
    } else {
        error = persistentError();
    }
    p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
    return error;
}

// #209: a refused codec/container combination says why, and where the codec can be written; a movie whose decoder is
// missing says it. The decoders named in $OFX_IO_TEST_HIDE_DECODERS are missing (see avcodec_find_decoder() above).
int testRefusalMessages(const std::string& outFile)
{
    int failures = 0;
    Expect expect { failures };
    struct Case {
        const char* label;
        const char* codec;
        const char* format; // the label text of the Container option
        const char* reason;
    };
    const Case cases[] = {
        { "rawvideo in MP4", "rawvideo", "[mp4]", "a rawvideo stream needs a container that can store its pixel format" },
        { "ffv1 in QuickTime", "ffv1", "[mov]", "the mov muxer can not store it" },
        { "mjpeg in MPEG-TS", "mjpeg", "[mpegts]", "the mpegts muxer does not tell which codecs it can store" },
    };
    for (const Case& c : cases) {
        if (!avcodec_find_encoder_by_name(c.codec)) {
            std::printf("SKIP: no %s encoder: %s\n", c.codec, c.label);
            continue;
        }
        std::printf("  -- %s\n", c.label);
        const std::string file = outFile + ".i209.mov";
        WriterParams wp;
        wp.strings = { { "codecShortName", c.codec } };
        wp.choicesAfterCreate = { { "format", c.format } };
        WriterSession s;
        if (s.create(file, 64, 48, 1, wp)) { ++failures; continue; }
        if (!s.setChoice("format", c.format)) { ++failures; continue; }
        s.instanceChanged(kOfxTypeParameter, "format");
        const std::string error = persistentError();
        expect(error.find(c.reason) != std::string::npos, std::string("the error says \"") + c.reason + "\": \"" + error + "\"");
        expect(error.find("It is supported in: ") != std::string::npos, "the error lists the containers that support the codec");
        const OfxStatus st = s.begin(1);
        s.end(1);
        expect(!ok(st) && (persistentError().find(c.reason) != std::string::npos), "beginSequenceRender fails with the same reason");
        std::remove(file.c_str());
    }
    {
        // the reader: a ProRes movie, whose decoder is hidden. On ELF systems the hiding also applies to libavformat
        // (see avcodec_find_decoder() above), whose avformat_find_stream_info() then can not tell the pixel format, as
        // with an FFmpeg build that has no prores decoder.
        std::printf("  -- ReadFFmpeg, a movie whose decoder is missing\n");
        const std::string file = outFile + ".i209-read.mov";
        if (!avcodec_find_encoder_by_name("prores_ks") || !avcodec_find_decoder(AV_CODEC_ID_PRORES)) {
            std::printf("SKIP: no prores_ks encoder or prores decoder: the missing-decoder message is not checked\n");
            if (!failures) std::printf("  PASS\n");
            return failures;
        }
        WriterSession s;
        if (s.create(file, 64, 48, 1, WriterParams()) || s.renderAll(1)) {
            std::printf("  FAIL: could not write the ProRes movie %s\n", file.c_str());
            return failures + 1;
        }
        setTestEnv("OFX_IO_TEST_HIDE_DECODERS", "prores");
        const std::string error = readFFmpegOpenError(file);
        setTestEnv("OFX_IO_TEST_HIDE_DECODERS", nullptr);
        expect(error.find("unsupported codec or format/codec combination: this FFmpeg build has no prores decoder") != std::string::npos,
               "ReadFFmpeg fails to open it, with the error \"... this FFmpeg build has no prores decoder\": \"" + error + "\"");
        std::remove(file.c_str());
    }
    if (!failures) std::printf("  PASS\n");
    return failures;
}

// The av_log() messages that FFmpeg's default callback would print (at AV_LOG_WARNING or below, the level that
// WriteFFmpeg sets), collected by a test (#149)
std::mutex gAvLogMutex;
std::string gAvLogPrinted;

void collectPrintedAvLog(void* avcl, int level, const char* fmt, va_list vl)
{
    if (level > AV_LOG_WARNING) return;
    char line[1024];
    int printPrefix = 1;
    av_log_format_line(avcl, level, fmt, vl, line, sizeof(line), &printPrefix);
    std::lock_guard<std::mutex> lock(gAvLogMutex);
    gAvLogPrinted += line;
}

// #149, the WriteFFmpeg alpha open-test follow-ups:
// - a warning when Alpha is checked but the pixel format has no alpha (ProRes 422, which has no alpha), none when it has
//   (ProRes 4444);
// - the persistent message is not set again when it did not change (it was, at each param change), but it is set again
//   after something else changed it (GenericWriterPlugin::changedParam(), which clears it, or a sequence render that
//   failed before beginEncode());
// - the open test of the encoder (libx265 with Alpha) prints nothing: neither FFmpeg's "Loaded libx265 does not support
//   alpha layer encoding" nor x265's own warnings ("x265 [warning]: Too few rows/columns, --wpp disabled").
int testWriteFFmpegAlphaFollowUps(const std::string& outFile)
{
    int failures = 0;
    Expect expect { failures };
    const char* const noAlpha = "which has no alpha channel: the alpha channel is dropped";
    {
        std::printf("  -- ProRes 422 HQ with Alpha: a warning; ProRes 4444: none\n");
        WriterParams wp;
        wp.strings = { { "codecShortName", "prores_ksapch" } };
        wp.ints = { { "enableAlpha", 1 } };
        WriterSession s;
        if (s.create(outFile + ".i149.mov", 64, 48, 1, wp)) return 1;
        s.instanceChanged(kOfxTypeParameter, "enableAlpha");
        expect(persistentWarning().find(noAlpha) != std::string::npos, "ProRes 422 HQ: \"" + persistentWarning() + "\"");

        // the same warning is not set again by params that do not change it (Bitrate, Pref. Bit Depth), on master it was
        // set at each change
        int sets = 0;
        static int* gSets = nullptr;
        gSets = &sets;
        gPersistentMessageHook = [](const char*) { ++*gSets; };
        for (const char* param : { "bitrateMbps", "bitrateMbps", "prefBitDepth", "fps" }) {
            s.instanceChanged(kOfxTypeParameter, param);
        }
        gPersistentMessageHook = nullptr;
        expect(sets == 0, "4 param changes that keep the warning set the persistent message " + std::to_string(sets) + " times, expected 0");
        expect(persistentWarning().find(noAlpha) != std::string::npos, "the warning is still shown");

        // a param of GenericWriterPlugin, which clears the message: the warning is set again
        s.instanceChanged(kOfxTypeParameter, "frameRange");
        expect(persistentWarning().find(noAlpha) != std::string::npos, "after a param that clears the message, the warning is shown again: \"" + persistentWarning() + "\"");

        // a sequence render that fails before beginEncode(): the file exists and Overwrite is unchecked
        {
            std::FILE* f = std::fopen((outFile + ".i149.mov").c_str(), "wb");
            if (f) std::fclose(f);
        }
        s.setInt("overwrite", 0);
        const OfxStatus st = s.begin(1);
        const std::string error = persistentError();
        s.end(1);
        expect(!ok(st) && (error.find("Overwrite") != std::string::npos), "a sequence render fails, Overwrite unchecked: \"" + error + "\"");
        s.setInt("overwrite", 1);
        s.instanceChanged(kOfxTypeParameter, "bitrateMbps");
        expect(persistentError().empty() && (persistentWarning().find(noAlpha) != std::string::npos),
               "then a param change shows the warning again, not the error of the render: error \"" + persistentError() + "\", warning \"" + persistentWarning() + "\"");
        std::remove((outFile + ".i149.mov").c_str());

        if (!s.setChoice("codec", "ap4h\t")) ++failures;
        s.instanceChanged(kOfxTypeParameter, "codec");
        expect(persistentWarning().find(noAlpha) == std::string::npos, "ProRes 4444: no warning (\"" + persistentWarning() + "\")");
    }
    if (avcodec_find_encoder_by_name("libx265")) {
        std::printf("  -- libx265 with Alpha: the open test prints nothing\n");
        WriterParams wp;
        wp.strings = { { "codecShortName", "libx265" } };
        WriterSession s;
        if (s.create(outFile + ".i149.mp4", 64, 48, 1, wp)) return failures + 1;
        {
            std::lock_guard<std::mutex> lock(gAvLogMutex);
            gAvLogPrinted.clear();
        }
        av_log_set_callback(collectPrintedAvLog);
        std::string x265Printed;
#ifndef _WIN32
        // x265 prints on stderr (its own logger): capture the file descriptor
        std::fflush(stderr);
        char path[] = "/tmp/ofx_render_test_stderr.XXXXXX";
        const int fd = mkstemp(path);
        const int saved = (fd >= 0) ? dup(2) : -1;
        if (saved >= 0) dup2(fd, 2);
#endif
        s.setInt("enableAlpha", 1);
        s.instanceChanged(kOfxTypeParameter, "enableAlpha");
#ifndef _WIN32
        std::fflush(stderr);
        if (saved >= 0) {
            dup2(saved, 2);
            close(saved);
        }
        if (fd >= 0) {
            std::ifstream in(path);
            std::string line;
            while (std::getline(in, line)) {
                if (line.compare(0, 5, "[ofx ") != 0) x265Printed += line + "\n"; // (not the messages of the test host)
            }
            close(fd);
            std::remove(path);
        }
#endif
        av_log_set_callback(av_log_default_callback);
        std::string avLog;
        {
            std::lock_guard<std::mutex> lock(gAvLogMutex);
            avLog = gAvLogPrinted;
        }
        expect(avLog.empty(), "no FFmpeg message printed by the open test: \"" + avLog + "\"");
        expect(x265Printed.empty(), "nothing printed on stderr by x265: \"" + x265Printed + "\"");
        std::printf("  warning: \"%s\"\n", persistentWarning().c_str());
    } else {
        std::printf("SKIP: no libx265 encoder: its open test is not checked\n");
    }
    if (!failures) std::printf("  PASS\n");
    return failures;
}


// #344 row 18: the rawvideo pixel formats of AVI and Matroska come from the muxers' own codec_tag tables (the RIFF
// table): FFmpeg::rawvideoPixelFormatsOfMuxer() (PixelFormat.cpp), which WriteFFmpeg's rawvideoPixelFormats() uses, and
// so does this test: the list is computed once, in one place.
// - Part A, the round-trip matrix: each format of the lists is written with libavformat's rawvideo encoder and muxer
//   (2 frames, 64x48, every component a different ramp over its whole depth), then demuxed and decoded by FFmpeg: the
//   decoded frames must have the same pixel format and exactly the same samples (av_read_image_line2(), whose
//   descriptors describe every format of the lists; not uyyvyy411, which swscale can not write and the lists leave
//   out), and ReadFFmpeg must render the file.
// - Part B, the selection grid: WriteFFmpeg with rawvideo in AVI and Matroska, for every Pref. Pixel Coding (YUV420,
//   YUV422, YUV444, RGB, XYZ), Bit Depth (8, 10, 12, 16) and Alpha: the pixel format it selects (kRawvideoGrid, which
//   also gives what WriteFFmpeg 1.4 selected, for the description), read back by ReadFFmpeg within the tolerance of its
//   coding (testUncompressed()), and the fallback warning exactly when the format does not fit the Pref. params.
// FFmpeg's readers are the only ones tested: VLC, QuickTime with Perian, Resolve and the others are not.

// the sample of component c at (x, y) of frame t: a different ramp per component and frame, over the whole depth
uint32_t rawvideoSample(const AVPixFmtDescriptor* d, int c, int x, int y, int t)
{
    const uint32_t max = (d->comp[c].depth >= 32) ? 0xffffffffu : ((1u << d->comp[c].depth) - 1);
    return (uint32_t)(((uint64_t)(x * 37 + y * 11 + c * 101 + t * 7) * 2654435761u) % ((uint64_t)max + 1));
}

// the rawvideo pixel formats of the muxer (without the AV_PIX_FMT_NONE terminator)
std::vector<AVPixelFormat> rawvideoFormatsOf(const char* muxer)
{
    std::vector<AVPixelFormat> formats = OFX::FFmpeg::rawvideoPixelFormatsOfMuxer(av_guess_format(muxer, nullptr, nullptr));
    if (!formats.empty()) formats.pop_back();
    return formats;
}

int testRawvideoRiffFormats(const std::string& outFile)
{
    int failures = 0;
    Expect expect { failures };
    const int W = 64, H = 48, N = 2;
    for (const char* ext : { "avi", "mkv" }) {
        const std::vector<AVPixelFormat> formats = rawvideoFormatsOf(std::string(ext) == "avi" ? "avi" : "matroska");
        std::string names;
        for (const AVPixelFormat pf : formats) names += std::string(names.empty() ? "" : " ") + av_get_pix_fmt_name(pf);
        std::printf("  -- %s: %d pixel formats: %s\n", ext, (int)formats.size(), names.c_str());
        expect(formats.size() > 2, "the list has more than I420 and UYVY");
        for (const AVPixelFormat pf : formats) {
            const AVPixFmtDescriptor* d = av_pix_fmt_desc_get(pf);
            const unsigned int rawTag = avcodec_pix_fmt_to_codec_tag(pf);
            const AVCodecTag* const riffTags[] = { avformat_get_riff_video_tags(), nullptr };
            // (BI_RGB: the muxer replaces a tag that is not a rawvideo FourCC of its tables by 0)
            const unsigned int tag = (rawTag && (av_codec_get_id(riffTags, rawTag) == AV_CODEC_ID_RAWVIDEO)) ? rawTag : 0;
            char tagName[AV_FOURCC_MAX_STRING_SIZE] = { 0 };
            av_fourcc_make_string(tagName, tag);
            const std::string file = outFile + ".i344-riff." + d->name + "." + ext;
            std::remove(file.c_str());
            auto sample = [d](int c, int x, int y, int t) { return rawvideoSample(d, c, x, y, t); };
            std::string why;
            if (writeLosslessVideo(file, AV_CODEC_ID_RAWVIDEO, pf, W, H, N, false, sample)) {
                why = "not written";
            } else {
                int frames = 0;
                const int decoded = decodeFrames(file, [&](const AVFrame* f, int index) {
                    ++frames;
                    if (!why.empty()) return;
                    if (f->format != pf) {
                        const char* name = av_get_pix_fmt_name((AVPixelFormat)f->format);
                        why = std::string("decoded as ") + (name ? name : "?");
                        return;
                    }
                    std::vector<uint32_t> line((size_t)W);
                    for (int c = 0; c < d->nb_components && why.empty(); ++c) {
                        const bool chroma = (c == 1 || c == 2) && (d->nb_components >= 3);
                        const int cw = chroma ? AV_CEIL_RSHIFT(W, d->log2_chroma_w) : W, ch = chroma ? AV_CEIL_RSHIFT(H, d->log2_chroma_h) : H;
                        for (int y = 0; y < ch && why.empty(); ++y) {
                            av_read_image_line2(line.data(), const_cast<const uint8_t**>(f->data), f->linesize, d, 0, y, c, cw, 0, 4);
                            for (int x = 0; x < cw; ++x) {
                                if (line[(size_t)x] != rawvideoSample(d, c, x, y, index + 1)) {
                                    why = "component " + std::to_string(c) + " differs at (" + std::to_string(x) + ", " + std::to_string(y) + ") of frame "
                                        + std::to_string(index + 1) + ": " + std::to_string(line[(size_t)x]) + " instead of "
                                        + std::to_string(rawvideoSample(d, c, x, y, index + 1));
                                    break;
                                }
                            }
                        }
                    }
                });
                if (why.empty() && (decoded || (frames != N))) why = "decoded " + std::to_string(frames) + " frames of " + std::to_string(N);
                if (why.empty()) {
                    const std::string readError = readFFmpegOpenError(file);
                    if (!readError.empty()) why = "ReadFFmpeg: " + readError;
                }
            }
            expect(why.empty(), std::string(d->name) + " (" + tagName + ") in " + ext + " round-trips exactly" + (why.empty() ? "" : ": " + why));
            std::remove(file.c_str());
        }
        expect(std::find(formats.begin(), formats.end(), AV_PIX_FMT_UYYVYY411) == formats.end(), "uyyvyy411, which swscale can not write, is left out");
    }
    if (!failures) std::printf("  PASS\n");
    return failures;
}

// The pixel format that WriteFFmpeg selects for rawvideo in AVI and Matroska, for each Pref. Pixel Coding (0 YUV420,
// 1 YUV422, 2 YUV444, 3 RGB, 4 XYZ), Bit Depth (0 8, 1 10, 2 12, 3 16) and Alpha, and what WriteFFmpeg 1.4 (before
// #344 row 18) selected.
struct RawvideoGridRow {
    int coding, depth;
    bool alpha;
    const char* avi;
    const char* avi14;
    const char* mkv;
    const char* mkv14;
};
const RawvideoGridRow kRawvideoGrid[] = {
    { 0, 0, false, "yuv420p", "yuv420p", "yuv420p", "yuv420p" },
    { 0, 0, true, "bgra", "bgra", "vuya", "uyvy422" },
    { 0, 1, false, "y210le", "yuv420p", "y210le", "yuv420p" },
    { 0, 1, true, "bgra", "bgra", "vuya", "uyvy422" },
    { 0, 2, false, "y216le", "yuv420p", "y216le", "yuv420p" },
    { 0, 2, true, "bgra", "bgra", "vuya", "uyvy422" },
    { 0, 3, false, "y216le", "yuv420p", "y216le", "yuv420p" },
    { 0, 3, true, "bgra", "bgra", "vuya", "uyvy422" },
    { 1, 0, false, "uyvy422", "uyvy422", "uyvy422", "uyvy422" },
    { 1, 0, true, "bgra", "bgra", "vuya", "uyvy422" },
    { 1, 1, false, "y210le", "uyvy422", "y210le", "uyvy422" },
    { 1, 1, true, "bgra", "bgra", "vuya", "uyvy422" },
    { 1, 2, false, "y216le", "uyvy422", "y216le", "uyvy422" },
    { 1, 2, true, "bgra", "bgra", "vuya", "uyvy422" },
    { 1, 3, false, "y216le", "uyvy422", "y216le", "uyvy422" },
    { 1, 3, true, "bgra", "bgra", "vuya", "uyvy422" },
    { 2, 0, false, "bgr24", "bgr24", "vyu444", "uyvy422" },
    { 2, 0, true, "bgra", "bgra", "vuya", "uyvy422" },
    { 2, 1, false, "v30xle", "bgr24", "v30xle", "uyvy422" },
    { 2, 1, true, "bgra", "bgra", "vuya", "uyvy422" },
    { 2, 2, false, "xv48le", "bgr24", "xv48le", "uyvy422" },
    { 2, 2, true, "bgra", "bgra", "vuya", "uyvy422" },
    { 2, 3, false, "xv48le", "bgr24", "xv48le", "uyvy422" },
    { 2, 3, true, "bgra", "bgra", "vuya", "uyvy422" },
    { 3, 0, false, "bgr24", "bgr24", "vyu444", "uyvy422" },
    { 3, 0, true, "bgra", "bgra", "rgba", "uyvy422" },
    { 3, 1, false, "bgr24", "bgr24", "v30xle", "uyvy422" },
    { 3, 1, true, "bgra", "bgra", "rgba", "uyvy422" },
    { 3, 2, false, "bgr24", "bgr24", "xv48le", "uyvy422" },
    { 3, 2, true, "bgra", "bgra", "rgba", "uyvy422" },
    { 3, 3, false, "bgr24", "bgr24", "xv48le", "uyvy422" },
    { 3, 3, true, "bgra", "bgra", "rgba", "uyvy422" },
    { 4, 0, false, "bgr24", "bgr24", "vyu444", "uyvy422" },
    { 4, 0, true, "bgra", "bgra", "rgba", "uyvy422" },
    { 4, 1, false, "v30xle", "bgr24", "v30xle", "uyvy422" },
    { 4, 1, true, "bgra", "bgra", "rgba", "uyvy422" },
    { 4, 2, false, "xv48le", "bgr24", "xv48le", "uyvy422" },
    { 4, 2, true, "bgra", "bgra", "rgba", "uyvy422" },
    { 4, 3, false, "xv48le", "bgr24", "xv48le", "uyvy422" },
    { 4, 3, true, "bgra", "bgra", "rgba", "uyvy422" },
};

int testRawvideoRiffSelection(const std::string& outFile)
{
    const int depths[] = { 8, 10, 12, 16 };
    const char* const codings[] = { "YUV420", "YUV422", "YUV444", "RGB", "XYZ" };
    const OFX::FFmpeg::PixelCodingEnum prefCodings[] = { OFX::FFmpeg::ePixelCodingYUV420, OFX::FFmpeg::ePixelCodingYUV422, OFX::FFmpeg::ePixelCodingYUV444,
                                                         OFX::FFmpeg::ePixelCodingRGB, OFX::FFmpeg::ePixelCodingXYZ };
    int failures = 0;
    int changed = 0;
    for (const RawvideoGridRow& row : kRawvideoGrid) {
        for (const bool avi : { true, false }) {
            const char* expected = avi ? row.avi : row.mkv;
            const char* before = avi ? row.avi14 : row.mkv14;
            const AVPixelFormat pf = av_get_pix_fmt(expected);
            const AVPixFmtDescriptor* d = av_pix_fmt_desc_get(pf);
            if (!d) {
                std::printf("  FAIL: unknown pixel format %s in the grid\n", expected);
                ++failures;
                continue;
            }
            // the tag that the muxer writes: the rawvideo FourCC, or BI_RGB (0) in AVI
            const AVCodecTag* const riffTags[] = { avformat_get_riff_video_tags(), nullptr };
            const unsigned int rawTag = avcodec_pix_fmt_to_codec_tag(pf);
            const unsigned int tag = (rawTag && (av_codec_get_id(riffTags, rawTag) == AV_CODEC_ID_RAWVIDEO)) ? rawTag : 0;
            static char tagNames[2][AV_FOURCC_MAX_STRING_SIZE];
            char* tagName = tagNames[avi ? 0 : 1];
            av_fourcc_make_string(tagName, tag);
            // the tolerance of its coding and depth (see the uncompressed cases of testUncompressed())
            const OFX::FFmpeg::PixelCodingEnum coding = OFX::FFmpeg::pixelFormatCoding(pf);
            const int depth = OFX::FFmpeg::pixelFormatBitDepth(pf);
            const double tol = (coding == OFX::FFmpeg::ePixelCodingRGB) ? 1e-4
                : (coding == OFX::FFmpeg::ePixelCodingYUV444) ? ((depth > 8) ? 1. / 255. : 2.5 / 255.)
                : (coding == OFX::FFmpeg::ePixelCodingYUV422) ? ((depth > 8) ? 2. / 255. : 3. / 255.)
                                                              : 5. / 255.;
            const std::string label = std::string("rawvideo ") + codings[row.coding] + " " + std::to_string(depths[row.depth]) + "-bit"
                + (row.alpha ? " + Alpha" : "") + " in " + (avi ? "AVI" : "Matroska") + ": " + expected
                + (std::strcmp(expected, before) ? std::string(" (1.4: ") + before + ")" : std::string(" (as in 1.4)"));
            if (std::strcmp(expected, before) != 0) ++changed;
            std::printf("==== %s ====\n", label.c_str());
            const UncompressedCase c { label.c_str(), avi ? "avi" : "mkv", "rawvideo", row.coding, row.depth, row.alpha, "rawvideo", tagName, expected, tol };
            const int f = testUncompressed(outFile + ".i344-grid." + (avi ? "avi" : "mkv"), c);
            failures += f;
            // the fallback warning (rawvideoFallbackMessage()) says when the format does not fit the Pref. params
            const bool fits = ((int)coding >= (int)prefCodings[row.coding]) && (depth >= depths[row.depth]) && (OFX::FFmpeg::pixelFormatAlpha(pf) || !row.alpha);
            const bool warned = gWarningAfterRender.find("rawvideo has no pixel format with") != std::string::npos;
            // the depth is reduced (e.g. Matroska with Alpha above 8 bits, 8-bit AYUV): the warning says it
            if (!f && (depth < depths[row.depth]) && (gWarningAfterRender.find("The bit depth is reduced from " + std::to_string(depths[row.depth]) + " to "
                                                                              + std::to_string(depth) + " bits") == std::string::npos)) {
                std::printf("  FAIL: the depth is reduced, and the warning does not say it (\"%s\")\n", gWarningAfterRender.c_str());
                ++failures;
            }
            if (!f && (fits == warned)) {
                std::printf("  FAIL: the format %s the Pref. params, and the warning is %s (\"%s\")\n", fits ? "fits" : "does not fit", warned ? "shown" : "not shown",
                            gWarningAfterRender.c_str());
                ++failures;
            }
        }
    }
    std::printf("  %d rows, %d of them differ from WriteFFmpeg 1.4\n", (int)(2 * (sizeof(kRawvideoGrid) / sizeof(kRawvideoGrid[0]))), changed);
    return failures;
}


} // namespace

int
main(int argc, char** argv)
{
    initHost();
    const std::string outFile = (argc > 1) ? argv[1] : "/tmp/iotest/ofx_render_out.mov";
    if ((argc > 2) && (std::string(argv[2]).compare(0, 2, "--") == 0)) {
        // a crash or a deadlock must not lose the output
        std::setvbuf(stdout, nullptr, _IONBF, 0);
        const std::string mode = argv[2];
        int failures = 0;
        if (mode == "--dnxhr444-noise") {
            failures = testDNxHR444Noise(outFile);
        } else if (mode == "--encoder-corrections") {
            failures = testEncoderCorrections(outFile);
        } else if (mode == "--begin-failure") {
            failures = testWriteFFmpegBeginFailures(outFile);
        } else if (mode == "--dnxhd-profiles") {
            std::printf("==== WriteFFmpeg DNxHD/DNxHR Codec Profiles, 1080p and 720p at 23.976 to 60 fps: the expected CID, or a clear error (issue #305) ====\n");
            failures = testDNxHDProfiles(outFile);
            std::printf("==== WriteFFmpeg DNxHR below 256x120 (FFmpeg's limit): a clear error; 256x120 encodes (issue #248) ====\n");
            failures += testDNxHRMinSize(outFile);
            std::printf("==== WriteFFmpeg DNxHD: 1080i with the Field Order (issue #332), thin raster 1440x1080 and 960x720 (issue #314), DNxHR 444 Y'CbCr (issue #315) ====\n");
            failures += testDNxHDFieldsAndRasters(outFile);
            std::printf("==== WriteFFmpeg DNxHR HQX and 444 hints: 10 bit (issue #135) ====\n");
            failures += testDNxHDProfileHints();
        } else if (mode == "--rawvideo-riff") {
            std::printf("==== WriteFFmpeg rawvideo in AVI and Matroska: the pixel formats of the RIFF table round-trip (issue #344) ====\n");
            failures = testRawvideoRiffFormats(outFile);
            std::printf("==== WriteFFmpeg rawvideo in AVI and Matroska: the pixel format of each Pref. Pixel Coding, Bit Depth and Alpha (issue #344) ====\n");
            failures += testRawvideoRiffSelection(outFile);
        } else if (mode == "--field-order") {
            std::printf("==== WriteFFmpeg Field Order: the field order of the movies, field coding or tags only, interlaced input (issue #332) ====\n");
            failures = testWriteFFmpegFieldOrder(outFile);
            std::printf("==== WriteFFmpeg: an interlaced image is converted and resized field by field (issue #332) ====\n");
            failures += testWriteFFmpegFieldConversion(outFile);
        } else if (mode == "--generic-tags") {
            std::printf("==== WriteFFmpeg: Codec menu FourCCs, Y'CbCr range and NCLC tags from FFmpeg's generic API (issues #344, #340) ====\n");
            failures = testWriteFFmpegGenericTags(outFile);
        } else if (mode == "--quicktime") {
            std::printf("==== WriteFFmpeg: QuickTime compressor names and DNxHD depth (issue #335) ====\n");
            failures = testWriteFFmpegQuickTime(outFile);
        } else if (mode == "--prores-rates") {
            std::printf("==== WriteFFmpeg: the ProRes profiles keep their data rates (issue #335) ====\n");
            failures = testWriteFFmpegProResRates(outFile);
        } else if (mode == "--refusal-messages") {
            std::printf("==== WriteFFmpeg and ReadFFmpeg: a refused codec says why (issue #209) ====\n");
            failures = testRefusalMessages(outFile);
        } else if (mode == "--webm-alpha") {
            std::printf("==== ReadFFmpeg: the alpha of VP9 in WebM, or a warning that it is read as opaque (issue #642) ====\n");
            failures = testReadFFmpegWebMAlpha(outFile);
        } else if (mode == "--alpha-follow-ups") {
            std::printf("==== WriteFFmpeg alpha: warning without alpha, message not set again, silent open test (issue #149) ====\n");
            failures = testWriteFFmpegAlphaFollowUps(outFile);
        } else if (mode == "--encode-failure") {
            failures = testWriteFFmpegEncodeFailures(outFile);
        } else if (mode == "--encode-failure-disk-full") {
            failures = testWriteFFmpegEncodeFailureDiskFull(outFile);
        } else if (mode == "--writer-disk-full") {
            // WritePFM first, in the default host: testWriteOIIODiskFull() makes the host multi-planar
            failures = testWritePFMDiskFull(outFile);
            failures += testWriteOIIODiskFull(outFile);
        } else if (mode == "--writeoiio-windows-metadata") {
            failures = testWriteOIIOClipToRoDWindows(outFile) + testWriteOIIONegativeFormatOffset(outFile) + testWriteOIIOFormatOffsetWindows(outFile)
                + testWriteOIIOPixelAspectRatio(outFile) + testWriteOIIOMetadata(outFile) + testWriteOIIOMetadataTimecode(outFile);
        } else if (mode == "--writeoiio-exr-features") {
            failures = testWriteOIIOEXRFeatures(outFile);
        } else if (mode == "--writeoiio-views-rod") {
            failures = testWriteOIIOViewsRoD(outFile) + testWriteOIIOViewsAllOutput(outFile) + testWriteOIIOSingleViewOutput(outFile)
                + testWriterClipToRoDVisibility(outFile);
        } else if (mode == "--writeoiio-files") {
            failures = testWriteOIIOFiles(outFile) + testWriteOIIOParamVisibility(outFile) + testWriteOIIOTiledPixels(outFile)
                + testWriteOIIOEXRZipFallback(outFile, "zstd") + testWriteOIIOEXRZipFallback(outFile, "lj2k") + testWriteOIIOPFMRows(outFile) + testWriteOIIOJpegXL(outFile)
                + testWriteOIIOTextures(outFile) + testWriteOIIOInteropColorSpace(outFile);
        } else if (mode == "--icc-profile") {
            failures = testICCProfile(outFile);
        } else if (mode == "--writer-remove-partial-file") {
            failures = testWriterRemovePartialFile(outFile);
        } else if (mode == "--premult-rule") {
            failures = testPremultRule(outFile);
        } else if (mode == "--writer-no-alpha-premult") {
            failures = testWriterNoAlphaPremult(outFile);
        } else if (mode == "--swscale-exact") {
            failures = testSwscaleExact(outFile);
        } else if (mode == "--param-change") {
            failures = testWriteFFmpegParamChangeDuringRender(outFile);
        } else if (mode == "--codec-edit-during-begin") {
            failures = testWriteFFmpegCodecEditDuringBegin(outFile);
        } else if (mode == "--codec-params") {
            failures = testWriteFFmpegCodecParams(outFile);
        } else if (mode == "--pixfmt-choice") {
            failures = testPixelFormatCoding() + testPixelFormatKeepingBitDepth() + testWriteFFmpegPixelFormatChoice(outFile) + testWriteFFmpegX265Formats(outFile);
        } else if (mode == "--selected-encoder") {
            failures = testWriteFFmpegSelectedEncoder(outFile);
        } else if (mode == "--missing-encoder") {
            failures = testWriteFFmpegMissingEncoder(outFile);
        } else if (mode == "--hardware-encoders") {
            failures = testWriteFFmpegHardwareEncoders(outFile);
        } else if (mode == "--encoder-platform-hints") {
            failures = testWriteFFmpegEncoderPlatformHints();
        } else if (mode == "--hardware-fallback") {
            failures = testWriteFFmpegHardwareFallback(outFile);
        } else if (mode == "--videotoolbox") {
            failures = testWriteFFmpegVideoToolbox(outFile);
        } else if (mode == "--format-from-filename") {
            failures = testWriteFFmpegFormatFromFilename(outFile);
        } else if (mode == "--usual-colorspaces") {
            failures = testUsualColorspaces(outFile) + testWritersResolveRoles(outFile);
        } else if (mode == "--destroy-closes-file") {
            failures = testReadFFmpegDestroyClosesFile(outFile);
        } else if (mode == "--writer-render-scale") {
            failures = testWriterRenderScale(outFile);
        } else if (mode == "--int-ranges") {
            failures = testWriterIntRanges(outFile);
        } else if (mode == "--pfm-read-errors") {
            failures = testReadPFMHeaderSize(outFile);
        } else if (mode == "--writer-umask") {
            failures = testWriterUmask(outFile);
        } else if (mode == "--writer-no-overwrite") {
            failures = testWriterNoOverwrite(outFile);
        } else if (mode == "--writer-overlapping-begin-end") {
            failures = testWriterOverlappingBeginEnd(outFile);
        } else if (mode == "--display-time-offset") {
            failures = testDisplayTimeOffset(outFile);
        } else if (mode == "--writer-sequence-guard") {
            failures = testWriterImageOverlappingBegins(outFile);
            failures += testWriterFileChangeDuringRender(outFile);
        } else if (mode == "--writeffmpeg-interactive") {
            failures = testWriteFFmpegInteractive(outFile);
        } else if (mode == "--writer-input-connect") {
            failures = testWriterInputConnect(outFile);
        } else if (mode == "--writeoiio-clip-prefs") {
            // a Natron-like host (this test runs by itself): WriteOIIO has the output layer param
            setMultiPlanarHost();
            failures = testWriteOIIOClipPreferencesAfterPlaneFound(outFile, kOfxImageEffectContextWriter)
                + testWriteOIIOClipPreferencesAfterPlaneFound(outFile, kOfxImageEffectContextGeneral) + testWriteOIIOMissingOutputLayer(outFile)
                + testWriteOIIOLoadedMissingOutputLayer(outFile) + testWriteOIIODisconnectedInputColor(outFile);
        } else if (mode == "--writeoiio-views-hidden") {
            // a Natron-like host (this test runs by itself): WriteOIIO has the Views param
            setMultiPlanarHost();
            failures = testWriteOIIOViewsHiddenByHost(outFile);
        } else if (mode == "--spec-statuses") {
            failures = testWriterStatusCodes(outFile) + testHostInstanceChangedBracketing();
        } else if (mode == "--readffmpeg-timecode") {
            failures = testReadFFmpegTimecode(outFile);
        } else if (mode == "--readffmpeg-info") {
            failures = testReadFFmpegInfo(outFile);
        } else if (mode == "--readffmpeg-film-grain") {
            failures = testReadFFmpegFilmGrain(outFile);
        } else if (mode == "--readffmpeg-film-grain-h274") {
            failures = testReadFFmpegFilmGrainH274(outFile);
        } else if (mode == "--views-concurrent") {
            failures = testReadFFmpegViewsConcurrent(outFile) + testReadFFmpegViewsPixelFormat(outFile + ".pixfmt.mkv");
        } else {
            std::printf("unknown option %s\n", mode.c_str());
            return 2;
        }
        std::printf(failures ? "FAILED: %d\n" : "ALL PASSED\n", failures);
        return failures ? 1 : 0;
    }
    const int W = 128, H = 128, N = 10;

    int failures = 0;
    // first, while the heap is fresh: the uninitialized dts of libx265 was more often garbage then (issue #217)
    std::printf("==== WriteFFmpeg libx265 MP4 at 128x96 with 1 or 2 frames, 20 times each: encodes (issue #217) ====\n");
    failures += testWriteFFmpegX265FewFrames(outFile + ".i217.mp4");
    std::printf("==== WriteFFmpeg render integration ====\n");
    failures += testWriteFFmpeg(outFile, W, H, N);
    std::printf("==== ReadFFmpeg render integration ====\n");
    failures += testReadFFmpeg(outFile, W, H, N);
    {
        // issue #134: frames outside of the movie, with each onMissingFrame option, and a frame inside of it that
        // can not be decoded, which is an error whatever onMissingFrame; issue #147: at render scale 0.5, ReadFFmpeg
        // decodes into a temporary buffer
        const struct {
            const char* title;
            bool rgba;
            bool truncated; // read a truncated copy of a movie written with fastStart
            bool halfScale;
        } cases[] = {
            { "ReadFFmpeg, frames outside of the movie, with each onMissingFrame option (issue #134)", false, false, false },
            { "same, RGBA output: Black is transparent black (issue #134)", true, false, false },
            { "same, RGBA output at render scale 0.5 (decoded into a temporary buffer): Black is transparent black (issue #147)", true, false, true },
            { "ReadFFmpeg, truncated movie: a frame that fails to decode is an error with each onMissingFrame option (issue #134)", true, true, false },
        };
        for (const auto& c : cases) {
            std::printf("==== %s ====\n", c.title);
            if (!c.truncated) {
                failures += testReadFFmpegMissingFrame(outFile, W, H, N, c.rgba, false, c.halfScale);
                continue;
            }
            WriterParams wp;
            wp.ints = { { "fastStart", 1 } };
            failures += testWriteFFmpeg(outFile + ".i134.mov", W, H, N, wp) || truncateMovie(outFile + ".i134.mov", outFile + ".i134trunc.mov") || testReadFFmpegMissingFrame(outFile + ".i134trunc.mov", W, H, N, c.rgba, true, c.halfScale);
        }
    }
    {
        // container round trips: WriteFFmpeg writes the movie, ReadFFmpeg reads every frame back.
        // - issue #339: H.264 and MPEG-2 with B-frames in AVI, which has no PTS;
        // - PR #138: Matroska stores timestamps in milliseconds, and at 24 fps every frame must still be decoded;
        // - issue #247: libaom-av1 gives each packet a duration of one frame in the codec time base, which was written
        //   as is: the last frame lasted one tick of the stream time base (1 ms in Matroska, where ReadFFmpeg then
        //   lost it). The movie must last N frames.
        const struct {
            const char* codec; // nullptr: the default codec
            const char* ext;
            double fps;        // 0: the default
            int bFrames;       // 0: the default
            bool checkDuration;
            bool probeMuxer;    // skip if the container does not take the encoder (the AVI rows must fail instead)
            const char* suffix; // of the output file
            const char* title;
        } cases[] = {
            { "libx264", "avi", 0., 3, false, false, ".i339.avi", "WriteFFmpeg avi, libx264 with B-frames, read back by ReadFFmpeg (issue #339)" },
            { "mpeg2video", "avi", 0., 3, false, false, ".i339.avi", "WriteFFmpeg avi, mpeg2video with B-frames, read back by ReadFFmpeg (issue #339)" },
            { nullptr, "mkv", 24., 0, false, false, ".24fps.mkv", "WriteFFmpeg + ReadFFmpeg, Matroska at 24 fps: every frame is decoded (PR #138)" },
            { "libaom-av1", "mkv", 24., 0, true, true, ".i247.mkv", "WriteFFmpeg + ReadFFmpeg, libaom-av1 in mkv at 24 fps: the movie lasts all of its frames, and every frame is decoded (issue #247)" },
            { "libaom-av1", "mp4", 24., 0, true, true, ".i247.mp4", "WriteFFmpeg + ReadFFmpeg, libaom-av1 in mp4 at 24 fps: the movie lasts all of its frames, and every frame is decoded (issue #247)" },
        };
        for (const auto& c : cases) {
            if (c.codec) {
                const AVCodec* enc = avcodec_find_encoder_by_name(c.codec);
                if (!enc) {
                    std::printf("SKIP: %s: no %s encoder\n", c.title, c.codec);
                    continue;
                }
                if (c.probeMuxer && !muxerTakesEncoder(c.ext, enc)) {
                    std::printf("SKIP: %s: %s does not take %s\n", c.title, c.ext, c.codec);
                    continue;
                }
            }
            WriterParams wp;
            if (c.codec) wp.strings = { { "codecShortName", c.codec } };
            if (c.fps > 0.) wp.doubles = { { "fps", c.fps } };
            if (c.bFrames) wp.ints = { { "bFrames", c.bFrames } };
            std::printf("==== %s ====\n", c.title);
            const std::string file = outFile + c.suffix;
            if (testWriteFFmpeg(file, W, H, N, wp)) {
                ++failures;
                std::remove(file.c_str());
                continue;
            }
            if (c.checkDuration) {
                const double duration = videoStreamDuration(file);
                const double expected = N / c.fps;
                if (std::fabs(duration - expected) > 0.5 / c.fps) {
                    std::printf("  FAIL: the movie lasts %g s, expected %g s\n", duration, expected);
                    ++failures;
                } else {
                    std::printf("  PASS (the movie lasts %g s)\n", duration);
                }
            }
            failures += testReadFFmpeg(file, W, H, N);
            std::remove(file.c_str());
        }
    }
    {
        // the view that a movie holds (WriteFFmpeg writes a single view):
        // - issue #116: view 0, whatever the order in which the host renders the views;
        // - issue #129: the view that beginSequenceRender names, whatever the order of the renders, or view 0 without
        //   a view (OFX 1.4). A beginSequenceRender that fails (here an interactive one) does not change the view of
        //   the active sequence render. If only another view is rendered, nothing is encoded and endSequenceRender
        //   must fail instead of leaving a movie without a video stream. No error when nothing was rendered (e.g. the
        //   render was cancelled before its first frame) or when the renders were aborted: WriteFFmpeg then keeps no
        //   movie, which would be incomplete.
        const struct {
            std::vector<int> views; // rendered for each frame, in this order
            int sequenceView;       // in beginSequenceRender; -1: none
            int interactiveBeginView;
            const char* endErrorText; // nullptr: endSequenceRender succeeds
            bool expectNoMovie;
            bool abortRenders;
            int readView; // the view that ReadFFmpeg must read back; -1: nothing is read back
            const char* file;
            const char* title;
        } cases[] = {
            { { 1, 0 }, 0, -1, nullptr, false, false, 0, ".i116.mov", "WriteFFmpeg, views rendered in reverse order: view 0 is encoded (issue #116)" },
            { { 0, 1 }, 0, -1, nullptr, false, false, 0, ".i116.mov", "WriteFFmpeg, views rendered in order: view 0 is encoded (issue #116)" },
            { { 0, 1 }, 1, -1, nullptr, false, false, 1, ".i129.mov", "WriteFFmpeg, beginSequenceRender for view 1, views 0 then 1 rendered: view 1 is encoded (issue #129)" },
            { { 0, 1 }, -1, -1, nullptr, false, false, 0, ".i129.mov", "WriteFFmpeg, beginSequenceRender without a view (OFX 1.4), views 0 then 1 rendered: view 0 is encoded (issue #129)" },
            { { 1, 0 }, 1, -1, nullptr, false, false, 1, ".i129.mov", "WriteFFmpeg, beginSequenceRender for view 1, views 1 then 0 rendered: view 1 is encoded (issue #129)" },
            { { 1, 0 }, -1, -1, nullptr, false, false, 0, ".i129.mov", "WriteFFmpeg, beginSequenceRender without a view (OFX 1.4), views 1 then 0 rendered: view 0 is encoded (issue #129)" },
            { { 1 }, 1, -1, nullptr, false, false, 1, ".i129.mov", "WriteFFmpeg, beginSequenceRender for view 1, only view 1 rendered: view 1 is encoded (issue #129)" },
            { { 0, 1 }, 1, 0, nullptr, false, false, 1, ".i129.mov", "WriteFFmpeg, beginSequenceRender for view 1, then an interactive one for view 0: view 1 is encoded (issue #129)" },
            { { 1 }, 0, -1, "No frame was written to the file", false, false, -1, ".i129.mov", "WriteFFmpeg, beginSequenceRender for view 0, only view 1 rendered: endSequenceRender fails (issue #129)" },
            { {}, 0, -1, nullptr, true, false, -1, ".i129.mov", "WriteFFmpeg, nothing rendered between beginSequenceRender and endSequenceRender: no error (issue #129)" },
            { { 0 }, 0, -1, nullptr, true, true, -1, ".i129.mov", "WriteFFmpeg, every render aborted: no error (issue #129)" },
        };
        for (const auto& c : cases) {
            WriterParams wp;
            wp.views = c.views;
            wp.sequenceView = c.sequenceView;
            wp.interactiveBeginView = c.interactiveBeginView;
            if (c.endErrorText) wp.endErrorText = c.endErrorText;
            wp.expectNoMovie = c.expectNoMovie;
            wp.abortRenders = c.abortRenders;
            std::printf("==== %s ====\n", c.title);
            const std::string file = outFile + c.file;
            failures += testWriteFFmpeg(file, W, H, N, wp) || ((c.readView >= 0) && testReadFFmpeg(file, W, H, N, /*negative=*/c.readView == 1));
        }
        std::remove((outFile + ".i129.mov").c_str());
    }
    {
        // the Start Timecode param: issue #78 (validation, and the timecode read back), issue #110 (the 255 fps limit
        // only applies when a tmcd track is written: mov and mp4 by default, or write_tmcd=1 in the Format Options;
        // drop-frame at 119.88 fps (SMPTE ST 12-3), and 47.952 and 95.904 fps, are written at x/1001 fps, and
        // libavutil writes the frame number with 3 digits above 100 fps)
        WriterParams mpeg4, mp4, noTmcd, gp3, gp3Tmcd;
        mpeg4.strings = { { "codecShortName", "mpeg4" } };
        mp4 = mpeg4;
        mp4.choicesAfterCreate = { { "format", "[mp4]" } };
        noTmcd = mpeg4;
        noTmcd.strings.push_back({ "formatOptions", "write_tmcd=0" });
        gp3 = mpeg4;
        gp3.choicesAfterCreate = { { "format", "[3gp]" } };
        gp3Tmcd = gp3;
        gp3Tmcd.strings.push_back({ "formatOptions", "write_tmcd=1" });
        const struct {
            const char* what;   // the container, and the params that base sets
            const char* suffix; // of the output file
            const char* tc;
            double fps;           // 0: the default
            const char* expected; // the timecode read back ("(none)": no tmcd track); nullptr: invalid, nothing written
            const WriterParams* base; // nullptr: the default codec (ProRes)
            int issue;
            int rateNum;    // if not 0: the video and the tmcd track are at rateNum/1001 fps
            double rateTol; // the relative tolerance on the video frame rate (checkFrameRate)
            int nFrames;    // if not 0: the number of frames that FFmpeg decodes
        } cases[] = {
            // what, suffix, tc, fps, expected, base, issue, then rateNum, rateTol, nFrames (0: not checked)
            { "mov", ".i78.mov", "1:02:03:04", 0., "01:02:03:04", nullptr, 78, 0, 0., 0 },
            { "mp4", ".i78.mp4", " 10:00:00:00 ", 0., "10:00:00:00", nullptr, 78, 0, 0., 0 },
            { "mov", ".i78.mov", "01:02:03:99", 0., nullptr, nullptr, 78, 0, 0., 0 },
            { "mov", ".i78.mov", "01:02:03", 0., nullptr, nullptr, 78, 0, 0., 0 },
            { "mov", ".i78.mov", "", 0., "(none)", nullptr, 78, 0, 0., 0 }, // no timecode track
            { "mov", ".i78.mov", "01:00:00;02", 29.97, "01:00:00;02", nullptr, 78, 0, 0., 0 }, // drop-frame
            { "mov", ".i78.mov", "01:01:00;00", 29.97, nullptr, nullptr, 78, 0, 0., 0 }, // dropped frame number
            { "mov", ".i78.mov", "01:00:00;02", 25., nullptr, nullptr, 78, 0, 0., 0 }, // drop-frame, not at 29.97 fps
            { "mov", ".i78.mov", "01:00:00;00", 30., nullptr, nullptr, 78, 0, 0., 0 }, // drop-frame needs 30000/1001, not 30/1
            { "mov", ".i78.mov", "01:00:00;04", 60., nullptr, nullptr, 78, 0, 0., 0 }, // nor 60/1
            { "mov", ".i78.mov", "01:01:00;01", 29.97, nullptr, nullptr, 78, 0, 0., 0 }, // frames 0-1 are skipped at minute 1
            { "mov", ".i78.mov", "01:10:00;00", 29.97, "01:10:00;00", nullptr, 78, 0, 0., 0 }, // but not at minute 10
            { "mov", ".i78.mov", "01:01:00;03", 59.94, nullptr, nullptr, 78, 0, 0., 0 }, // frames 0-3 are skipped at 59.94 fps
            { "mov", ".i78.mov", "01:01:00;04", 59.94, "01:01:00;04", nullptr, 78, 0, 0., 0 },
            { "mov", ".i78.mov", "01:00:00:24", 23.976, nullptr, nullptr, 78, 0, 0., 0 }, // frames 0-23 at 23.976 fps
            { "mov", ".i78.mov", "01:00:00:23", 23.976, "01:00:00:23", nullptr, 78, 0, 0., 0 },
            { "mov", ".i78.mov", "01:00:00:00", 300., nullptr, nullptr, 78, 0, 0., 0 }, // above 255 fps, with a tmcd track
            { "mov", ".i78.mov", "+1:02:03:04", 24., nullptr, nullptr, 78, 0, 0., 0 }, // digits only
            { "mov", ".i78.mov", "1: 2: 3: 4", 24., nullptr, nullptr, 78, 0, 0., 0 },
            { "mov", ".i78.mov", "01:02:03:04x", 24., nullptr, nullptr, 78, 0, 0., 0 },
            { "mov", ".i78.mov", "99999999999:00:00:00", 24., nullptr, nullptr, 78, 0, 0., 0 },
            { "mov", ".i78.mov", "100:00:00:00", 24., nullptr, nullptr, 78, 0, 0., 0 },
            { "mov", ".i78.mov", "24:00:00:00", 24., nullptr, nullptr, 78, 0, 0., 0 },
            { "mov (MPEG-4 part 2), write_tmcd=0", ".i78.mov", "01:00:00:00", 300., "(none)", &noTmcd, 110, 0, 0., 0 },
            { "3gp (MPEG-4 part 2)", ".i110.3gp", "01:00:00:00", 300., "(none)", &gp3, 110, 0, 0., 0 }, // no tmcd track
            { "3gp (MPEG-4 part 2), write_tmcd=1", ".i110.3gp", "01:00:00:00", 300., nullptr, &gp3Tmcd, 110, 0, 0., 0 },
            { "mp4 (MPEG-4 part 2)", ".i78.mp4", "01:00:00:00", 300., nullptr, &mp4, 110, 0, 0., 0 },
            { "3gp (MPEG-4 part 2), write_tmcd=1", ".i110.3gp", "01:02:03:04", 24., "01:02:03:04", &gp3Tmcd, 110, 0, 0., 0 },
            // the default codec (ProRes): MPEG-4 part 2 can not have a time base denominator above 65535
            { "mov", ".i110.mov", "01:00:00:00", 47.952, "01:00:00:00", nullptr, 110, 48000, 0., 0 },
            { "mov", ".i110.mov", "01:00:00:00", 95.904, "01:00:00:00", nullptr, 110, 96000, 0., 0 },
            { "mov", ".i110.mov", "01:01:00;08", 119.88011988011988, "01:01:00;008", nullptr, 110, 120000, 0., 0 }, // frames 0-7 are skipped
            // the last one at this name: the file is kept, e.g. for ffprobe
            { "mov", ".i110.mov", "01:00:00;00", 119.88, "01:00:00;000", nullptr, 110, 120000, 0., 0 },
            // MPEG-4 part 2 can not have a time base denominator above 65535: the frame rate of the video is
            // reduced, as the ffmpeg CLI does (40999/342 for 120000/1001), drop-frame is still valid, and the
            // tmcd track is at 120000/1001 with FFmpeg >= 9.1 (also non-drop-frame: with the reduced rate as the
            // stream's avg_frame_rate, FFmpeg 9.1 would write it at 120/1), or at 40999/342 with the releases that copy
            // the video track's timescale (the earlier ones, and 8.0.4, 8.1.4 and 9.0.3, since 40999 is at most 100000)
            { "mov (MPEG-4 part 2)", ".i110.mp4v.mov", "01:00:00;00", 119.88, "01:00:00;000", &mpeg4, 110, 120000, 1e-6, 3 },
            { "mov (MPEG-4 part 2)", ".i110.mp4v.mov", "01:00:00:00", 119.88, "01:00:00:000", &mpeg4, 110, 120000, 1e-6, 3 },
            { "mov", ".i78.mov", "01:01:00;07", 119.88, nullptr, nullptr, 110, 0, 0., 0 }, // dropped frame number
        };
        for (const auto& c : cases) {
            char rate[64], result[64];
            if (c.fps > 0.) {
                // %g, or %.17g where %g would round the rate (119.88011988011988 is 120000/1001, not 119.88)
                std::snprintf(rate, sizeof(rate), "%g", c.fps);
                if (std::strtod(rate, nullptr) != c.fps) std::snprintf(rate, sizeof(rate), "%.17g", c.fps);
                std::strncat(rate, " fps", sizeof(rate) - std::strlen(rate) - 1);
            } else {
                std::snprintf(rate, sizeof(rate), "the default frame rate");
            }
            if (!c.expected) {
                std::snprintf(result, sizeof(result), "invalid, nothing written");
            } else if (c.rateNum) {
                std::snprintf(result, sizeof(result), "valid, %d/1001 fps", c.rateNum);
            } else {
                std::snprintf(result, sizeof(result), "%s", std::strcmp(c.expected, "(none)") ? "valid" : "valid, no tmcd track");
            }
            std::printf("==== WriteFFmpeg %s, start timecode \"%s\" at %s: %s (issue #%d) ====\n", c.what, c.tc, rate, result, c.issue);
            const std::string file = outFile + c.suffix;
            const int f = testStartTimecode(file, c.tc, c.fps, c.expected, c.base ? *c.base : WriterParams());
            failures += f;
            if (f) continue;
            if (c.rateNum) failures += checkFrameRate(file, c.rateNum, 1001, c.rateTol);
            if (c.nFrames) {
                int n = 0, nI = 0;
                failures += probeVideoFrames(file, &n, &nI);
                std::printf("  decoded %d frames\n", n);
                if (n != c.nFrames) { std::printf("  FAIL: expected %d frames\n", c.nFrames); ++failures; }
            }
        }
        std::remove((outFile + ".i110.3gp").c_str());
    }
    std::printf("==== WriteFFmpeg, invalid start timecode reported when edited (issue #78) ====\n");
    failures += testStartTimecodeChangedParam(outFile + ".i78.mov");
    std::printf("==== WriteFFmpeg, Format \"Default\" guessed from the filename param before rendering (issue #110) ====\n");
    failures += testStartTimecodeDefaultFormat(outFile + ".i110.m4v", /*expectError=*/false);
    failures += testStartTimecodeDefaultFormat(outFile + ".i78.mov", /*expectError=*/true);
    std::printf("==== WriteFFmpeg, the persistent message shows all the errors in the settings (issue #110) ====\n");
    failures += testSettingsErrorsChangedParam(outFile + ".i78.mov");
    {
        // issue #79: GenericWriterPlugin::render with no input image (black of the render window, whatever the
        // R/G/B/A checkboxes; per the spec, also when its RoD overlaps), or with an input image whose bounds are
        // outside of, overlap or fill the render window; with the output clip connected, missing (the render fails),
        // or a render aborted by the host (nothing is written; for the overlapping and full images: issue #742)
        // no input image (WriteOIIO JPEG)
        const struct {
            const char* title;
            bool channelCheckboxes;
            bool overlappingRoD;
            bool outputConnected;
            bool aborted;
        } noInput[] = {
            // title,                                                                checkboxes, overlap, output, aborted
            { "WriteOIIO JPEG, input image outside of the render window (issue #79)", true, false, false, false },
            { "same, with hidden R/G/B/A checkboxes", false, false, false, false },
            { "WriteOIIO, no input image, output clip connected (#79)", true, false, true, false },
            { "WriteOIIO, no input image although its RoD overlaps: black, per the spec", true, true, false, false },
            { "WriteOIIO, no input image, render aborted: nothing written", true, false, false, true },
        };
        for (const auto& c : noInput) {
            std::printf("==== %s ====\n", c.title);
            failures += testWriteOIIONoInputImage(outFile + ".i79.jpg", 72, 128, c.channelCheckboxes, c.overlappingRoD, c.outputConnected, c.aborted);
        }
        // an input image outside of, overlapping or the size of the render window (WriteOIIO PNG)
        const struct {
            const char* title;
            bool aborted;
            bool outputMissing;
            SourceBounds bounds;
        } disjoint[] = {
            // title,                                                                aborted, output missing, bounds
            { "WriteOIIO PNG, input image bounds outside of the render window (issue #79)", false, false, SourceBounds::eDisjoint },
            { "same, render aborted (no output image): nothing written", true, false, SourceBounds::eDisjoint },
            { "same, no output image: the render fails, nothing written", false, true, SourceBounds::eDisjoint },
            { "WriteOIIO PNG, input image overlapping the render window, render aborted (no output image): no error, nothing written (issue #742)", true, false, SourceBounds::eOverlapping },
            { "WriteOIIO PNG, input image overlapping the render window, no output image: the render fails, nothing written", false, true, SourceBounds::eOverlapping },
            { "WriteOIIO PNG, input image the size of the render window, render aborted (no output image): no error, nothing written (issue #742)", true, false, SourceBounds::eRenderWindow },
            { "WriteOIIO PNG, input image the size of the render window, no output image: the render fails, nothing written", false, true, SourceBounds::eRenderWindow },
        };
        for (const auto& c : disjoint) {
            std::printf("==== %s ====\n", c.title);
            failures += testWriteOIIODisjointInputImage(outFile + ".i79.png", 72, 128, c.aborted, c.outputMissing, c.bounds);
        }
    }
    std::printf("==== WriteOIIO, no file name or an unwritable extension: no pending OpenImageIO error (issue #228) ====\n");
    failures += testWriteOIIONoPendingError("");
    failures += testWriteOIIONoPendingError(outFile + ".i228.notanimageformat");
    {
        // issue #90: GenericWriter packs the checked channels: G,B,A of an RGB source gives G, B, and the missing
        // alpha, which is opaque; an Alpha-only source with A checked gives a 1-channel image of the alpha
        const struct {
            const char* title;
            const char* suffix;
            const char* comps;
            float v[4];
            bool checked[4];
            int nChannels;
            int expected[4];
        } cases[] = {
            { "WriteOIIO PNG, RGB source, G/B/A checked (issue #90)", ".i90a.png", kOfxImageComponentRGB, { 0.2f, 0.5f, 0.8f, 0.f }, { false, true, true, true }, 3, { 128, 204, 255, 0 } },
            { "WriteOIIO PNG, Alpha source, A checked (issue #90)", ".i90b.png", kOfxImageComponentAlpha, { 0.7f, 0.f, 0.f, 0.f }, { false, false, false, true }, 1, { 179, 0, 0, 0 } },
        };
        for (const auto& c : cases) {
            std::printf("==== %s ====\n", c.title);
            failures += testWriteOIIOChannelSelection(outFile + c.suffix, 32, 16, c.comps, c.v, c.checked, c.nChannels, c.expected);
        }
    }
    // issue #90, in WriteFFmpeg: the start index of the packed channels (dstNCompsStartIndex of encode()) for an
    // Alpha source; a different function from the table above, because it reads the movie back with FFmpeg
    std::printf("==== WriteFFmpeg, Alpha source, A checked (issue #90) ====\n");
    failures += testWriteFFmpegAlphaSource(outFile + ".i90c.mov", 64, 48, 3);
    std::printf("==== WriteFFmpeg Codec Options and Format Options (issue #71) ====\n");
    failures += testWriteFFmpegOptions(outFile + ".i71.mp4", 64, 48, N);
    {
        // #135: ProRes 4444 and 4444 XQ are Y'CbCr 4:4:4 (SMPTE RDD 36), like the 422 profiles: they must be
        // tagged with the Y'CbCr matrix they were converted with (SD: SMPTE 170M), and are in limited range.
        // The primaries are those of the OCIO output colorspace (the default, rec709 in test.ocio), not those of
        // SD video (SMPTE C).
        // FFmpeg's prores decoder decodes the 4444 profiles to 12 bit, and the 422 profiles to 10 bit.
        const struct { const char* fourcc; const char* pixFmt; int bits; } cases[] = {
            { "ap4h", "yuv444p12le", 12 }, { "ap4x", "yuv444p12le", 12 }, { "apch", "yuv422p10le", 10 },
        };
        for (const auto& c : cases) {
            std::printf("==== WriteFFmpeg ProRes %s: Y'CbCr matrix and color tags (issue #135) ====\n", c.fourcc);
            WriterParams wp;
            wp.strings = { { "codecShortName", std::string("prores_ks") + c.fourcc } };
            ExpectedStream e;
            e.tag = c.fourcc;
            e.pixFmt = c.pixFmt;
            e.bitsPerRawSample = c.bits;
            e.space = AVCOL_SPC_SMPTE170M;
            e.primaries = AVCOL_PRI_BT709;
            e.trc = AVCOL_TRC_BT709;
            e.rangeNotFull = true;
            e.proResHeader = true;
            e.center = { 16 << (c.bits - 8), 235 << (c.bits - 8) };
            e.tolerance = 1 << (c.bits - 8);
            failures += testWriteFFmpegColor(outFile + ".i135.prores.mov", W, H, wp, e);
        }
    }
    {
        // #135: DNxHD/DNxHR Output Range: the levels written must be the ones the stream is tagged with
        // (full: 0-255 or 0-1023, video: 16-235 or 64-940), and HQX/444 are 10-bit. DNxHR 444 is written as
        // RGB (gbrp10), which is always full range.
        const struct { const char* label; int profile; bool full; int w, h; const char* pixFmt; int bits; int range; int black, white; } cases[] = {
            { "DNxHR HQ, full range", 2, true, 256, 144, "yuv422p", 8, AVCOL_RANGE_JPEG, 0, 255 },
            { "DNxHR HQ, video range", 2, false, 256, 144, "yuv422p", 8, AVCOL_RANGE_MPEG, 16, 235 },
            { "DNxHR HQX, full range", 1, true, 256, 144, "yuv422p10le", 10, AVCOL_RANGE_JPEG, 0, 1023 },
            { "DNxHR HQX, video range", 1, false, 256, 144, "yuv422p10le", 10, AVCOL_RANGE_MPEG, 64, 940 },
            { "DNxHR 444, full range", 0, true, 256, 144, "gbrp10le", 10, AVCOL_RANGE_JPEG, 0, 1023 },
            { "DNxHR 444, video range (RGB is full range)", 0, false, 256, 144, "gbrp10le", 10, AVCOL_RANGE_JPEG, 0, 1023 },
            { "DNxHD 220x 1080p, full range", 6, true, 1920, 1080, "yuv422p10le", 10, AVCOL_RANGE_JPEG, 0, 1023 },
        };
        for (const auto& c : cases) {
            std::printf("==== WriteFFmpeg %s: levels, range and bit depth (issue #135) ====\n", c.label);
            WriterParams wp;
            wp.strings = { { "codecShortName", "dnxhd" } };
            wp.ints = { { "DNxHDCodecProfile", c.profile }, { "DNxHDEncodeVideoRange", c.full ? 0 : 1 } };
            ExpectedStream e;
            e.pixFmt = c.pixFmt;
            e.bitsPerRawSample = c.bits;
            e.range = c.range;
            e.center = { c.black, c.white };
            e.tolerance = c.bits > 8 ? 4 : 1;
            failures += testWriteFFmpegColor(outFile + ".i135.dnxhd.mov", c.w, c.h, wp, e);
        }
    }

    {
        // The color tags and Y'CbCr matrix of WriteFFmpeg, and the ReadFFmpeg round trip (Auto matrix and range)
        const double k709[2] = { 0.2126, 0.0722 }, k601[2] = { 0.299, 0.114 }, k2020[2] = { 0.2627, 0.0593 };
        const ColorRoundTrip cases[] = {
            { "H.264, SD, rec709", "libx264", ".mp4", "rec709", 128, 96, AVCOL_SPC_SMPTE170M, AVCOL_PRI_BT709, AVCOL_TRC_BT709, false, k601[0], k601[1], 8, nullptr },
            { "H.264, 720p, rec709", "libx264", ".mp4", "rec709", 1280, 720, AVCOL_SPC_BT709, AVCOL_PRI_BT709, AVCOL_TRC_BT709, false, k709[0], k709[1], 8, nullptr },
            { "H.264, SD, Rec2020", "libx264", ".mov", "Rec2020", 128, 96, AVCOL_SPC_BT2020_NCL, AVCOL_PRI_BT2020, AVCOL_TRC_BT2020_12, false, k2020[0], k2020[1], 8, nullptr },
            { "H.264, SD, sRGB", "libx264", ".mp4", "sRGB", 128, 96, AVCOL_SPC_SMPTE170M, AVCOL_PRI_BT709, AVCOL_TRC_IEC61966_2_1, false, k601[0], k601[1], 8, nullptr },
            { "ProRes 4444, SD, Rec2020", "prores_ksap4h", ".mov", "Rec2020", 128, 96, AVCOL_SPC_BT2020_NCL, AVCOL_PRI_BT2020, AVCOL_TRC_BT709, true, k2020[0], k2020[1], 12, nullptr },
            { "ProRes 422 HQ, 720p, rec709", "prores_ksapch", ".mov", "rec709", 1280, 720, AVCOL_SPC_BT709, AVCOL_PRI_BT709, AVCOL_TRC_BT709, true, k709[0], k709[1], 10, nullptr },
            { "ProRes 422 HQ, SD, sRGB (unspecified transfer function in ProRes)", "prores_ksapch", ".mov", "sRGB", 128, 96, AVCOL_SPC_SMPTE170M, AVCOL_PRI_BT709, AVCOL_TRC_UNSPECIFIED, true, k601[0], k601[1], 10, nullptr },
            { "QuickTime Animation (RGB), sRGB", "qtrle", ".mov", "sRGB", 128, 96, AVCOL_SPC_RGB, AVCOL_PRI_BT709, AVCOL_TRC_IEC61966_2_1, false, -1., -1., 8, nullptr },
            // #222: linear colorspaces: linear transfer function, and the primaries of the name (ACES AP0 and AP1
            // have no ITU-T H.273 code); "linear" is the reference of nuke-default, with Rec.709 primaries
            { "H.264, SD, Linear sRGB / REC.709 D65", "libx264", ".mp4", "Linear sRGB / REC.709 D65", 128, 96, AVCOL_SPC_SMPTE170M, AVCOL_PRI_BT709, AVCOL_TRC_LINEAR, false, k601[0], k601[1], 8, nullptr },
            { "H.264, SD, lin_rec709_srgb", "libx264", ".mp4", "lin_rec709_srgb", 128, 96, AVCOL_SPC_SMPTE170M, AVCOL_PRI_BT709, AVCOL_TRC_LINEAR, false, k601[0], k601[1], 8, nullptr },
            { "H.264, SD, Linear Rec.2020", "libx264", ".mp4", "Linear Rec.2020", 128, 96, AVCOL_SPC_BT2020_NCL, AVCOL_PRI_BT2020, AVCOL_TRC_LINEAR, false, k2020[0], k2020[1], 8, nullptr },
            { "H.264, SD, Linear P3-D65", "libx264", ".mp4", "Linear P3-D65", 128, 96, AVCOL_SPC_SMPTE170M, AVCOL_PRI_SMPTE432, AVCOL_TRC_LINEAR, false, k601[0], k601[1], 8, nullptr },
            { "H.264, SD, ACES2065-1", "libx264", ".mp4", "ACES2065-1", 128, 96, AVCOL_SPC_SMPTE170M, AVCOL_PRI_UNSPECIFIED, AVCOL_TRC_LINEAR, false, k601[0], k601[1], 8, nullptr },
            { "H.264, SD, ACEScg", "libx264", ".mp4", "ACEScg", 128, 96, AVCOL_SPC_SMPTE170M, AVCOL_PRI_UNSPECIFIED, AVCOL_TRC_LINEAR, false, k601[0], k601[1], 8, nullptr },
            { "H.264, SD, linear", "libx264", ".mp4", "linear", 128, 96, AVCOL_SPC_SMPTE170M, AVCOL_PRI_BT709, AVCOL_TRC_LINEAR, false, k601[0], k601[1], 8, nullptr },
            // the default primaries of ProRes (setColorTags()) are only for the colorspaces that getColorInfo() does
            // not know; the linear transfer function is unspecified in ProRes (SMPTE RDD 36)
            { "ProRes 4444, SD, ACES2065-1", "prores_ksap4h", ".mov", "ACES2065-1", 128, 96, AVCOL_SPC_SMPTE170M, AVCOL_PRI_UNSPECIFIED, AVCOL_TRC_UNSPECIFIED, true, k601[0], k601[1], 12, nullptr },
            // a colorspace that getColorInfo() does not know still gets the default primaries and transfer function
            { "ProRes 422 HQ, SD, AlexaV3LogC (unknown: SMPTE 170M, BT.709)", "prores_ksapch", ".mov", "AlexaV3LogC", 128, 96, AVCOL_SPC_SMPTE170M, AVCOL_PRI_SMPTE170M, AVCOL_TRC_BT709, true, k601[0], k601[1], 10, nullptr },
            { "H.264 in Matroska, SD, sRGB: colorspace metadata", "libx264", ".mkv", "sRGB", 128, 96, AVCOL_SPC_SMPTE170M, AVCOL_PRI_BT709, AVCOL_TRC_IEC61966_2_1, false, k601[0], k601[1], 8, "sRGB" },
            { "H.264 in Matroska, SD, Gamma2.2: colorspace metadata", "libx264", ".mkv", "Gamma2.2", 128, 96, AVCOL_SPC_SMPTE170M, AVCOL_PRI_BT709, AVCOL_TRC_GAMMA22, false, k601[0], k601[1], 8, "Gamma2.2" },
            // DNxHD/DNxHR: FFmpeg's decoder takes the matrix of every frame from the frame header, where FFmpeg's
            // encoder always writes BT.709, so the BT.709 matrix, with the BT.2020 primaries and in SD too
            { "DNxHR HQX, 720p, Rec2020: BT.709 matrix", "dnxhd", ".mov", "Rec2020", 1280, 720, AVCOL_SPC_BT709, AVCOL_PRI_BT2020, -1, false, k709[0], k709[1], 10, nullptr, 1 },
            { "DNxHR HQ, 720p, Rec2020: BT.709 matrix", "dnxhd", ".mov", "Rec2020", 1280, 720, AVCOL_SPC_BT709, AVCOL_PRI_BT2020, -1, false, k709[0], k709[1], 8, nullptr, 2 },
            { "DNxHR HQ, SD, rec709: BT.709 matrix", "dnxhd", ".mov", "rec709", 256, 144, AVCOL_SPC_BT709, AVCOL_PRI_BT709, AVCOL_TRC_BT709, false, k709[0], k709[1], 8, nullptr, 2 },
            { "DNxHR 444 (RGB), 720p, Rec2020", "dnxhd", ".mov", "Rec2020", 1280, 720, AVCOL_SPC_RGB, AVCOL_PRI_BT2020, -1, false, -1., -1., 10, nullptr, 0 },
        };
        for (const auto& c : cases) {
            std::printf("==== WriteFFmpeg + ReadFFmpeg %s: color tags and Y'CbCr matrix ====\n", c.label);
            const std::string encoder = encoderOfShortName(c.codec);
            if (!avcodec_find_encoder_by_name(encoder.c_str())) {
                std::printf("  SKIP: no %s encoder\n", c.codec);
                continue;
            }
            failures += testWriteFFmpegColorRoundTrip(outFile + ".color", c);
        }
    }

    std::printf("==== WriteFFmpeg, frame rate of 0: the minimum bitrate tolerance is bitrate / 4 ====\n");
    failures += testBitrateToleranceFps0();

    std::printf("==== WriteFFmpeg, beginSequenceRender sets no param, the codecShortName param selects the codec (issue #398) ====\n");
    failures += testWriteFFmpegCodecNotSetInBegin(outFile + ".i398.mov", W, H, N);
    std::printf("==== WriteFFmpeg, a project saved with v308 at the Codec index of rawvideo: replaced on the main thread (issue #398) ====\n");
    failures += testWriteFFmpegMissingCodecAtRawvideoIndex(outFile + ".i398b.mov");
    std::printf("==== WriteFFmpeg, the file param names the open file through another path (issue #137) ====\n");
    failures += testWriteFFmpegSameFile(outFile + ".i137.mov", W, H, N);

    std::printf("==== WriteFFmpeg, the image gets smaller than the movie during the render: the rest of the frame is black ====\n");
    failures += testWriteFFmpegRoDChanged(outFile + ".rod.mov", W, H, N, 64, 32);
    {
        // 8-bit RGB intermediate buffer (the one above is 16-bit)
        WriterParams wp;
        wp.strings = { { "codecShortName", "mpeg4" } };
        std::printf("==== same, MPEG-4 (8 bit) ====\n");
        failures += testWriteFFmpegRoDChanged(outFile + ".rod.mov", W, H, N, 64, 32, wp);
    }
    std::printf("==== WriteFFmpeg, the image gets larger than the movie during the render: it is cropped ====\n");
    failures += testWriteFFmpegRoDChanged(outFile + ".rod.mov", W, H, N, 192, 160);

    std::printf("==== WriteFFmpeg, Fixed output format with a PAR of 0: the PAR is 1 ====\n");
    failures += testWriterFormatPar0();

    {
        // #170: uncompressed codecs. RGB is exact (the pattern is on the 8-bit grid). Y'CbCr: the rounding of 8-bit or
        // 10-bit video range (8 bits: Y' has 219 levels, Cb and Cr 224), plus the error of the 4:2:2 or 4:2:0 chroma
        // interpolation (measured on FFmpeg 8.0 and 9.0.2: 4:4:4 at most 2/255 in 8 bits and 0.5/255 in 10 bits, 4:2:2
        // 2/255 in 8 bits and 1.3/255 in 10 bits, 4:2:0 3/255, 4/255 at an odd width). The tolerances of 4:2:2 and
        // 4:2:0 were 6/255, 3/255 (10 bits) and 8/255 when ReadFFmpeg's conversion to 8-bit RGB had a bias, and
        // WriteFFmpeg point-sampled the chroma (#207: the errors were 5/255, 2.1/255 and 7/255). A wrong range would
        // give about 16/255 in black and white, and a wrong matrix more than 10/255 in the saturated corners of the
        // pattern.
        // With values on no grid (quant 0): 8-bit RGB rounds to the nearest of 255 levels (0.5/255), 16-bit RGB is exact
        // within 1e-4 (6.5/65535, much less than the 8-bit rounding).
        const double rgbTol = 1e-4, rgb8Tol = 0.5 / 255. + 1e-5, yuv8Tol = 2.5 / 255., yuv10Tol = 1. / 255., yuv422Tol = 3. / 255.,
                     yuv422p10Tol = 2. / 255., yuv420Tol = 5. / 255.;
        std::vector<UncompressedCase> cases = {
            { "v210 in QuickTime", "mov", "v210", 1, 1, false, "v210", "v210", "yuv422p10le", yuv422p10Tol },
            { "rawvideo 2vuy in QuickTime", "mov", "rawvideo", 1, 0, false, "rawvideo", "2vuy", "uyvy422", yuv422Tol },
            { "rawvideo raw RGB in QuickTime", "mov", "rawvideo", 3, 0, false, "rawvideo", "raw ", "rgb24", rgbTol },
            { "rawvideo raw ARGB in QuickTime", "mov", "rawvideo", 3, 0, true, "rawvideo", "raw ", "argb", rgbTol },
            // 16-bit RGB in QuickTime: b48r (rgb48be) is not written, since QuickTime reads it byte-swapped: 8-bit RGB,
            // with a warning (values on no grid)
            { "rawvideo RGB 16-bit in QuickTime: 8-bit raw RGB", "mov", "rawvideo", 3, 3, false, "rawvideo", "raw ", "rgb24", rgb8Tol,
              "rawvideo has no pixel format with RGB, 16 bits in the mov container", nullptr, 0 },
            { "rawvideo YUV420 8-bit in Matroska", "mkv", "rawvideo", 0, 0, false, "rawvideo", "I420", "yuv420p", yuv420Tol },
            { "rawvideo YUV422 8-bit in Matroska", "mkv", "rawvideo", 1, 0, false, "rawvideo", "UYVY", "uyvy422", yuv422Tol },
            { "rawvideo RGB 16-bit in NUT", "nut", "rawvideo", 3, 3, false, "rawvideo", "RGB0", "rgb48le", rgbTol }, // (48 is '0')
            { "rawvideo YUV422 8-bit in NUT", "nut", "rawvideo", 1, 0, false, "rawvideo", "Y42B", "yuv422p", yuv422Tol },
            { "rawvideo YUVA444 10-bit in NUT", "nut", "rawvideo", 2, 1, true, "rawvideo", "Y4[0][10]", "yuva444p10le", yuv10Tol },
            { "rawvideo RGBA 8-bit in NUT", "nut", "rawvideo", 3, 0, true, "rawvideo", "RGBA", "rgba", rgbTol },
            { "rawvideo BI_RGB in AVI", "avi", "rawvideo", 3, 0, false, "rawvideo", "[0][0][0][0]", "bgr24", rgbTol },
            { "rawvideo UYVY in AVI", "avi", "rawvideo", 1, 0, false, "rawvideo", "UYVY", "uyvy422", yuv422Tol },
        };
        // the mov muxer writes rawvideo with the v308, v408 and v410 tags
        cases.push_back({ "rawvideo v308 in QuickTime", "mov", "rawvideo", 2, 0, false, "rawvideo", "v308", "vyu444", yuv8Tol });
        cases.push_back({ "rawvideo v408 in QuickTime", "mov", "rawvideo", 2, 0, true, "rawvideo", "v408", "uyva", yuv8Tol });
        cases.push_back({ "rawvideo v410 in QuickTime", "mov", "rawvideo", 2, 1, false, "rawvideo", "v410", "v30xle", yuv10Tol });
        // a project saved with the v308 or v410 encoder: with FFmpeg 9, which removed them, rawvideo writes the same tag
        if (avcodec_find_encoder_by_name("v308")) {
            // the real encoders (FFmpeg 8), whose files the mov demuxer gives to rawvideo (libavformat/isom_tags.c:36-38
            // in n8.0)
            cases.push_back({ "v308 encoder in QuickTime", "mov", "v308", 1, 0, false, "rawvideo", "v308", "vyu444", yuv8Tol });
            cases.push_back({ "v410 encoder in QuickTime", "mov", "v410", 1, 0, false, "rawvideo", "v410", "v30xle", yuv10Tol });
        } else {
            // the warning stays after the render (GenericWriterPlugin::render() clears the persistent message)
            cases.push_back({ "saved v308 project, rawvideo in QuickTime", "mov", "v308", 1, 0, false, "rawvideo", "v308", "vyu444", yuv8Tol,
                              "the codec was replaced by rawvideo",
                              "with the v308 tag, as the v308 encoder did" });
            cases.push_back({ "saved v410 project, rawvideo in QuickTime", "mov", "v410", 1, 0, false, "rawvideo", "v410", "v30xle", yuv10Tol,
                              "the codec was replaced by rawvideo",
                              "In the mov container, rawvideo writes the v30xle pixel format with the v410 tag, as the v410 encoder did" });
            // Matroska has the 4:4:4 of the RIFF table (#344): v308, as the v308 encoder wrote (before, UYVY with a warning)
            cases.push_back({ "saved v308 project, rawvideo in Matroska", "mkv", "v308", 1, 0, false, "rawvideo", "v308", "vyu444", yuv8Tol,
                              "In the matroska container, rawvideo writes the vyu444 pixel format.",
                              "the codec was replaced by rawvideo" });
        }

        // Values on no grid (as in float, 10-bit and 16-bit images), which show a lower depth than expected (e.g.
        // 16-bit samples read byte-swapped, or written in 8 bits)
        cases.push_back({ "rawvideo RGB 16-bit in NUT, values on no grid", "nut", "rawvideo", 3, 3, false, "rawvideo", "RGB0", "rgb48le", rgbTol,
                          nullptr, nullptr, 0 });
        cases.push_back({ "rawvideo RGBA 16-bit in NUT, values on no grid", "nut", "rawvideo", 3, 3, true, "rawvideo", "RBA[64]", "rgba64le", rgbTol,
                          nullptr, nullptr, 0 });
        cases.push_back({ "rawvideo RGB 10-bit in QuickTime: 8-bit raw RGB", "mov", "rawvideo", 3, 1, false, "rawvideo", "raw ", "rgb24", rgb8Tol,
                          "rawvideo has no pixel format with RGB, 10 bits in the mov container", nullptr, 0 });
        cases.push_back({ "rawvideo raw ARGB 16-bit in QuickTime: 8-bit ARGB", "mov", "rawvideo", 3, 3, true, "rawvideo", "raw ", "argb", rgb8Tol,
                          "rawvideo has no pixel format with RGB, 16 bits and alpha in the mov container", nullptr, 0 });
        cases.push_back({ "v210 in QuickTime, values on no grid", "mov", "v210", 1, 1, false, "v210", "v210", "yuv422p10le", yuv422p10Tol,
                          nullptr, nullptr, 0 });
        cases.push_back({ "rawvideo YUVA444 10-bit in NUT, values on no grid", "nut", "rawvideo", 2, 1, true, "rawvideo", "Y4[0][10]", "yuva444p10le",
                          yuv10Tol, nullptr, nullptr, 0 });
        cases.push_back({ "rawvideo v410 in QuickTime, values on no grid", "mov", "rawvideo", 2, 1, false, "rawvideo", "v410", "v30xle", yuv10Tol,
                          nullptr, nullptr, 0 });
        // Y'CbCr with more than 10 bits in QuickTime: v410 (10-bit 4:4:4), with a warning
        cases.push_back({ "rawvideo YUV444 16-bit in QuickTime: v410", "mov", "rawvideo", 2, 3, false, "rawvideo", "v410", "v30xle", yuv10Tol,
                          "rawvideo has no pixel format with Y'CbCr 4:4:4, 16 bits in the mov container", nullptr, 0 });
        cases.push_back({ "rawvideo YUV422 12-bit in QuickTime: v410", "mov", "rawvideo", 1, 2, false, "rawvideo", "v410", "v30xle", yuv10Tol,
                          "rawvideo has no pixel format with Y'CbCr 4:2:2, 12 bits in the mov container", nullptr, 0 });

        // Odd widths (63x47)
        {
            std::vector<UncompressedCase> odd = {
                // the mov muxer pads the RGB24 rows to an even number of bytes, which FFmpeg and QuickTime do not read:
                // ARGB (opaque)
                { "rawvideo RGB in QuickTime, odd width: ARGB", "mov", "rawvideo", 3, 0, false, "rawvideo", "raw ", "argb", rgbTol },
                { "rawvideo raw ARGB in QuickTime, odd width", "mov", "rawvideo", 3, 0, true, "rawvideo", "raw ", "argb", rgbTol },
                { "rawvideo 2vuy in QuickTime, odd width", "mov", "rawvideo", 1, 0, false, "rawvideo", "2vuy", "uyvy422", yuv422Tol },
                // the v210 encoder needs an even width
                { "v210 in QuickTime, odd width: error", "mov", "v210", 1, 1, false, "v210", "v210", "yuv422p10le", yuv422p10Tol,
                  "the v210 encoder may need a width that is a multiple of 2 with the yuv422p10le pixel format" },
                { "rawvideo RGB 16-bit in NUT, odd width", "nut", "rawvideo", 3, 3, false, "rawvideo", "RGB0", "rgb48le", rgbTol },
                { "rawvideo YUV422 8-bit in NUT, odd width", "nut", "rawvideo", 1, 0, false, "rawvideo", "Y42B", "yuv422p", yuv422Tol },
                { "rawvideo YUVA444 10-bit in NUT, odd width", "nut", "rawvideo", 2, 1, true, "rawvideo", "Y4[0][10]", "yuva444p10le", yuv10Tol },
                { "rawvideo BI_RGB in AVI, odd width", "avi", "rawvideo", 3, 0, false, "rawvideo", "[0][0][0][0]", "bgr24", rgbTol },
                { "rawvideo BI_RGB BGRA in AVI, odd width", "avi", "rawvideo", 3, 0, true, "rawvideo", "[0][0][0][0]", "bgra", rgbTol },
                { "rawvideo UYVY in AVI, odd width", "avi", "rawvideo", 1, 0, false, "rawvideo", "UYVY", "uyvy422", yuv422Tol },
                { "rawvideo YUV420 8-bit in Matroska, odd width", "mkv", "rawvideo", 0, 0, false, "rawvideo", "I420", "yuv420p", yuv420Tol },
                { "rawvideo v410 in QuickTime, odd width", "mov", "rawvideo", 2, 1, false, "rawvideo", "v410", "v30xle", yuv10Tol },
                { "rawvideo v308 in QuickTime, odd width", "mov", "rawvideo", 2, 0, false, "rawvideo", "v308", "vyu444", yuv8Tol },
                { "rawvideo v408 in QuickTime, odd width", "mov", "rawvideo", 2, 0, true, "rawvideo", "v408", "uyva", yuv8Tol },
            };
            for (UncompressedCase c : odd) {
                c.W = 63;
                c.H = 47;
                c.expectBeginFailure = (std::string(c.codec) == "v210");
                cases.push_back(c);
            }
        }
        for (size_t i = 0; i < cases.size(); ++i) {
            std::printf("==== WriteFFmpeg %s, read back by ReadFFmpeg (issue #170) ====\n", cases[i].label);
            failures += testUncompressed(outFile + ".i170-" + std::to_string(i) + "." + cases[i].ext, cases[i]);
        }

        // A frame fails after a good one, while a warning is set (rawvideo RGB 16-bit in QuickTime writes 8-bit RGB):
        // endSequenceRender must not replace the error by the warning.
        const std::pair<const char*, bool> lateFailures[] = { { "another file from frame 2 (encode())", true },
                                                              { "the output image can not be fetched from frame 2 (render())", false } };
        for (const auto& lf : lateFailures) {
            std::printf("==== WriteFFmpeg rawvideo RGB 16-bit in QuickTime (warning), %s: the error stays (issue #170) ====\n", lf.first);
            WriterParams wp;
            wp.strings = { { "codecShortName", "rawvideo" } };
            wp.ints = { { "prefPixelCoding", 3 }, { "prefBitDepth", 3 } };
            wp.expectRenderFailure = true;
            if (lf.second) {
                wp.renderFile = outFile + ".i170-late-other.mov";
            } else {
                wp.outputFetchFails = true;
                wp.renderErrorText = "Output image could not be fetched";
            }
            gMessages.clear();
            const int f = testWriteFFmpeg(outFile + ".i170-late.mov", 64, 48, 3, wp);
            if (!f && (gMessages.find("rawvideo has no pixel format with RGB, 16 bits") == std::string::npos)) {
                std::printf("  FAIL: no fallback warning in:\n%s", gMessages.c_str());
                ++failures;
            }
            failures += f;
            std::remove((outFile + ".i170-late.mov").c_str());
            std::remove((outFile + ".i170-late-other.mov").c_str());
        }
    }

    {
        // a bitrate above 2147 Mbit/s (its conversion to int overflowed) and a PAR out of range from the host (its
        // conversion to int overflowed): found by -fsanitize=float-cast-overflow; the movie must be written (PR #183)
        WriterParams wp;
        // libx264 with CRF None uses the Bitrate param (FFmpeg's own encoders here use qscale instead); skipped without
        // libx264
        std::printf("==== WriteFFmpeg libx264, bitrate 3000 Mbit/s, source PAR 1e300: no out-of-range conversion ====\n");
        if (!avcodec_find_encoder_by_name("libx264")) {
            std::printf("  SKIP: no libx264 encoder\n");
        } else {
            wp.strings = { { "codecShortName", "libx264" } };
            wp.ints = { { "crf", 0 } }; // CRF None: the bitrate is used
            wp.doubles = { { "bitrateMbps", 3000. } };
            wp.inputPar = 1e300;
            failures += testWriteFFmpeg(outFile + ".bitrate.mp4", W, H, 3, wp);
            std::remove((outFile + ".bitrate.mp4").c_str());
        }
    }

    {
        // #208: odd sizes with chroma subsampling (257x121: DNxHR needs at least 256x120)
        const OddSizeCase cases[] = {
            { "libx264 4:2:0, odd width and height", "libx264", 257, 121, 0, -1, nullptr,
              "the libx264 encoder may need a width and a height that are multiples of 2" },
            { "libx264 4:2:0, odd height", "libx264", 258, 121, 0, -1, nullptr, "the libx264 encoder may need a height that is a multiple of 2" },
            { "libx264 4:2:2, odd width", "libx264", 257, 121, 1, -1, nullptr, "the libx264 encoder may need a width that is a multiple of 2" },
            { "libx264 4:4:4", "libx264", 257, 121, 2, -1, "yuv444p", nullptr },
            { "MPEG-4 4:2:0", "mpeg4", 257, 121, 0, -1, "yuv420p", nullptr },
            // 259, not 257: prores_ks rounds the chroma width down ("pwidth = avctx->width >> 1", FFmpeg n9.0.2
            // libavcodec/proresenc_kostya.c:363,593; n8.0.1 :581,812; n9.1 :367,601). get_slice_data() then repeats
            // the neighbour of the missing chroma sample (n9.0.2 :84-90), exact on flat content, except when the
            // missing column starts a new 8-sample chroma macroblock, i.e. width % 16 == 1 (257): that macroblock is
            // zeroed (:67-70), and the last pixel of each row decodes green: WriteFFmpeg refuses it (#449), but not
            // in ProRes 4444, which is 4:4:4.
            { "ProRes 422 HQ, odd width", "prores_ksapch", 259, 121, 1, -1, "yuv422p10le", nullptr },
            { "ProRes 422 HQ, width 16n+1", "prores_ksapch", 257, 121, 1, -1, nullptr,
              "FFmpeg's ProRes 422 encoder writes a wrong (green) last column when the width is a multiple of 16 plus 1" },
            { "ProRes 4444, width 16n+1", "prores_ksap4h", 257, 121, 1, -1, "yuv444p12le", nullptr }, // (as the decoder reads it)
            { "DNxHR HQ", "dnxhd", 257, 121, 1, 2, "yuv422p", nullptr },
        };
        for (const OddSizeCase& c : cases) {
            std::printf("==== WriteFFmpeg %s at %dx%d, read back by ReadFFmpeg (issue #208) ====\n", c.label, c.W, c.H);
            failures += testWriteOddSize(outFile + ".i208.mov", c);
        }
    }

    std::printf("Result: failures=%d\n", failures);
    std::printf(failures == 0 ? "PASS\n" : "FAIL\n");
    return failures == 0 ? 0 : 1;
}
