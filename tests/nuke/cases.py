"""The cases of the parity tests (test_reader_parity.py).

Each case reads one sample file (samples.py) with default params on both
sides. Its fields:
- "name": the test id prefix;
- "sample": the samples.SAMPLES file;
- "tolerance": the largest accepted difference of red, green and alpha
  (tiled 16-bit TIFF files: the reference reads them as multiples of 1/255,
  up to half a step, 1.96e-3, from ReadOIIO's 16-bit values; TIFF leaves a
  margin; striped ones are read exactly);
- "markers": the stored levels have their own blue (samples.py), so the
  "level" check says which one was read (not for maketx and exrmaketiled
  files, whose levels all have blue 0: the pixels show them instead);
- "rounded_out": the scales where it applies (here 1/4 only: at 1/2 the
  reference's box rounds out to ReadOIIO's bounds): an accepted
  difference (maintainer decision, 2026-12-03), for a size or a position
  that doesn't halve exactly (also the data window at 7,9 at 1/4, below):
  for 61x44, the reference's Read node box at a proxy scale is 30.5x22 at
  1/2 (31x22 rounded out) but 15x11 at 1/4, and ReadOIIO keeps
  GenericReader's bounds, the full-scale bounds times the scale, rounded
  out (31x22, 16x11), which hold every pixel of the scaled image; the
  bounds check then checks ReadOIIO's own bounds;
- "window": a data window smaller than the display window, with a
  one-pixel black border (Edge Pixels: Auto). At a proxy scale, ReadOIIO
  box-halves the bordered image, the same on every side (maintainer
  decision, 2026-12-03), while the reference weights some edge columns by
  the window's position (below): an accepted difference. So the "pixels"
  check compares the interior of the scaled data window only, and the
  "edge" check checks what the decision gives: edge alpha in (0, 1], and
  black outside the scaled data window;
- "stored_levels": at the proxy scales 1/2^L, ReadOIIO reads the file's
  own MIP level L, where the reference box-downscales level 0: an accepted
  difference (maintainer decision, 2026-12-08: ReadOIIO reads the MIP
  levels that OpenImageIO reports, openfx-io#73). Only for the files whose
  levels OpenImageIO reports as MIP levels (MIP-mapped OpenEXR, TIFF
  textures) and whose levels are exact halvings (128x96 here): not the
  61x44 versions (rounded sizes), the RIP-mapped file (OpenImageIO
  reports its levels at full size), the pyramid TIFF files without a
  texture format (their reduced pages are pages, not MIP levels) or the
  smaller data windows (their black border). So the "level" check expects
  level L, and the "pixels" check compares ReadOIIO's output with level L
  as OpenImageIO reads it from the file, instead of the reference;
- "known": {(check, scale): reason} for a known difference, a strict
  expected failure whose reason gives the maintainer's decision and what
  ReadOIIO does;
- "channels": a file of one channel, or of a channel and alpha: the
  "components" check, all four channels compared, and hostDemo supports
  RGB and Alpha outputs (else it maps them to RGBA);
- "raw": False: the reference reads the file in its default colour space
  (linear for OpenEXR) instead of raw, as a user does: in raw mode it
  leaves an OpenEXR Y channel in red only.

What the reference does with one channel (measured, raw mode in brackets
where it differs): A or alpha is alpha only; R, G or B is that channel
only; an OpenEXR Y is grey, R = G = B (red only); Y and A is grey and
alpha (red and alpha); R and A is red and alpha; the grey channel of a
TIFF, PNG or JPEG file is red only, also with a grey and alpha PNG (red and
alpha), and a single TIFF sample with ExtraSamples (OpenImageIO ignores
ExtraSamples there too, and names the channel Y); Z is depth.Z and another
name (mask, L) other.<name>, with no rgba channel. It can't read PGM or PBM
files ("no plugin named pgmReader"). ReadOIIO, which has no raw mode
(its colour conversion doesn't move channels), follows the default mode,
and decides by the channel name only (never the format): A or alpha is
Alpha, R, G or B RGB with that colour only, any other channel grey RGB,
also Y in every format (the "known" GREY and OTHER differences below),
a channel and alpha RGBA.

What the reference does (measured on these samples, no proxy file):
- it reads the first page of a TIFF file and the first level of an OpenEXR
  file, and shows no other page or level (no knob for them, only the rgba
  layer): reduced pages, maketx textures, MIP- and RIP-mapped OpenEXR
  files, and multi-page TIFF files whose pages halve but are not flagged
  reduced;
- at a proxy scale it never reads a stored level: it box-downscales level 0
  (ReadOIIO reads the stored MIP levels instead: "stored_levels");
- its Read node's box at a proxy scale is the full-scale box times the
  scale (61x44: 30.5x22 at 1/2), except at 1/4, where a size that doesn't
  divide is rounded down (15x11); the files that its Write node writes
  leave out a black outer row or column of that box (30x22 at 1/2, the
  data window without its border), so the bounds are taken from the Read
  node (decision: ReadOIIO keeps rounding them out);
- a data window smaller than the display window gets a one-pixel black
  border, as with ReadOIIO's Edge Pixels (Auto), at every scale: the Read
  node's box is 7,7-121,89 at full scale, 3.5,3.5-60.5,44.5 at 1/2 and
  1.5,1.5-30.5,22.5 at 1/4 (in pixels at that scale), which rounds out to
  ReadOIIO's bounds; at a proxy scale, the reference weights the edge
  columns of the data window by its position, and never the rows (measured,
  alpha of the edges; ReadOIIO's box halving in brackets):

  | window | scale | left | right | bottom, top |
  |--------|-------|------|-------|-------------|
  | 8,8    | 1/2   | 2/3 (1) | 1 (1) | 1 (1) |
  | 8,8    | 1/4   | 0.8 (1) | 1 (1) | 1 (1) |
  | 7,9    | 1/2   | 0.5 (0.5) | 0.5 (0.5) | 1 (0.5) |
  | 7,9    | 1/4   | - | 0.75 (0.75) | 1 (0.25-0.75) |

  At 1/4, the reference's box for the window at 7,9 is 4,4-122,90 in
  full-scale units (1,1-31,23 rounded out), one all-black column and row
  more than ReadOIIO's 1,1-30,22, whose pixels match: like the odd sizes,
  an accepted difference ("rounded_out").

Not tested here (measured once, see the PR):
- the layers (decision: only subimages with their own name or view are
  layers, as the reference shows PSD layers and no TIFF page): hostDemo
  reports the Output Layer param's value, not its options, so the ReadOIIO
  follow-up (openfx-io#578) tests the menu in C++, in reader_window_test.cpp
  (test-reader-window-multiplane);
- a TIFF whose reduced images are SubIFDs: OpenImageIO can't write SubIFDs,
  and it doesn't see them (ReadOIIO reads page 0, as the reference does);
- ICO and tiled 32-bit float TIFF files: the reference can't read them;
- PSD: it is a layers case (above), not a multi-resolution one;
- PGM and PBM: the reference can't read them (test-oiio-one-channel reads
  them with ReadOIIO);
- GIF: OpenImageIO may be built without a GIF reader (MacPorts' is), and an
  animated GIF's frames are frames in time for the reference, not levels.
"""

TIFF = 2.5e-3
EXACT = 1e-6
ALL_SCALES = (1., .5, .25)
GREY = ("decision 2026-12-04: a channel that OpenImageIO names Y is grey, "
        "R = G = B, in every format (also the only channel of a grey TIFF or "
        "PNG file); the reference reads a grey TIFF, PNG or JPEG file into "
        "red only, G and B 0")
OTHER = ("decision 2026-12-04: a channel of another layer (depth.Z, "
         "other.mask) is grey RGB, never Alpha: ReadOIIO must output a color "
         "plane; the reference has no rgba channel then, and its Write writes "
         "nothing")


def _known(reason, checks):
    """The "known" entries of the checks, at every scale."""
    return {(check, scale): reason for check in checks for scale in ALL_SCALES
            if check != "components" or scale == 1.}


CASES = [
    {"name": "pyramid", "sample": "pyramid.tif", "tolerance": TIFF,
     "markers": True},
    {"name": "pyramid_odd", "sample": "pyramid_odd.tif", "tolerance": TIFF,
     "markers": True, "rounded_out": (.25,)},
    {"name": "pyramid_striped", "sample": "pyramid_striped.tif",
     "tolerance": EXACT, "markers": True},
    {"name": "texture", "sample": "texture.tif", "tolerance": TIFF,
     "markers": True, "stored_levels": True},
    {"name": "texture_odd", "sample": "texture_odd.tif", "tolerance": TIFF,
     "markers": True, "rounded_out": (.25,)},
    {"name": "maketx", "sample": "maketx.tif", "tolerance": TIFF,
     "stored_levels": True},
    {"name": "maketx_odd", "sample": "maketx_odd.tif", "tolerance": TIFF,
     "rounded_out": (.25,)},
    {"name": "pages", "sample": "pages.tif", "tolerance": TIFF,
     "markers": True},
    {"name": "mip", "sample": "mip.exr", "tolerance": EXACT,
     "markers": True, "stored_levels": True},
    {"name": "mip_odd", "sample": "mip_odd.exr", "tolerance": EXACT,
     "markers": True, "rounded_out": (.25,)},
    {"name": "mip_exrmaketiled", "sample": "mip_exrmaketiled.exr",
     "tolerance": EXACT, "stored_levels": True},
    {"name": "rip", "sample": "rip.exr", "tolerance": EXACT},
    {"name": "onelevel", "sample": "onelevel.exr", "tolerance": EXACT,
     "markers": True},
    {"name": "mip_window", "sample": "mip_window.exr", "tolerance": EXACT,
     "markers": True, "window": True},
    {"name": "mip_window_7_9", "sample": "mip_window_7_9.exr",
     "tolerance": EXACT, "markers": True, "window": True,
     "rounded_out": (.25,)},
    # files of one channel, or of a channel and alpha ("channels")
    {"name": "one_Y", "sample": "one_Y.exr", "tolerance": EXACT,
     "channels": True, "raw": False},
    {"name": "one_R", "sample": "one_R.exr", "tolerance": EXACT,
     "channels": True, "raw": False},
    {"name": "one_G", "sample": "one_G.exr", "tolerance": EXACT,
     "channels": True, "raw": False},
    {"name": "one_B", "sample": "one_B.exr", "tolerance": EXACT,
     "channels": True, "raw": False},
    {"name": "one_A", "sample": "one_A.exr", "tolerance": EXACT,
     "channels": True, "raw": False},
    {"name": "one_Z", "sample": "one_Z.exr", "tolerance": EXACT,
     "channels": True, "raw": False,
     "known": _known(OTHER, ("bounds", "components", "pixels"))},
    {"name": "one_mask", "sample": "one_mask.exr", "tolerance": EXACT,
     "channels": True, "raw": False,
     "known": _known(OTHER, ("bounds", "components", "pixels"))},
    {"name": "grey_tif", "sample": "grey.tif", "tolerance": EXACT,
     "channels": True,
     "known": _known(GREY, ("pixels",))},
    {"name": "grey_png", "sample": "grey.png", "tolerance": EXACT,
     "channels": True,
     "known": _known(GREY, ("pixels",))},
    {"name": "grey16_png", "sample": "grey16.png", "tolerance": EXACT,
     "channels": True,
     "known": _known(GREY, ("pixels",))},
    {"name": "greyA_png", "sample": "greyA.png", "tolerance": EXACT,
     "channels": True,
     "known": _known(GREY, ("pixels",))},
    {"name": "YA", "sample": "YA.exr", "tolerance": EXACT, "channels": True,
     "raw": False},
    {"name": "RA", "sample": "RA.exr", "tolerance": EXACT, "channels": True,
     "raw": False},
]
