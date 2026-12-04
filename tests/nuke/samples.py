"""The sample files of the parity tests (cases.py).

The multi-resolution files:

They are written at test time, with OpenImageIO's Python module and, for
some, maketx or exrmaketiled, so that no binary file is committed. Every
image is RGBA, float in OpenEXR files and 16-bit in TIFF files (the
reference refuses tiled 32-bit float TIFF files: "can not handle images
with 32-bit samples"). The levels (MIP levels, reduced pages) that this
module writes can be told apart by their pixels:
- red: a ramp in x, (x + 0.5) / width, at every level;
- green: a 2x2 checker at level 0, box-filtered at the other levels (0.5 at
  1/4 scale and below, for an even size);
- blue: the level (or page) index L, as L / 8, so a render at scale 1/2^L
  says which stored level it was made from: L / 8 if it is the level, 0 if
  it is level 0 downscaled by the reader;
- alpha: 1.
maketx (Lanczos filter) and exrmaketiled (its default filter) make their
own levels from level 0: their blue is 0, and their levels differ from a
box downscale of level 0, which the pixels show (in green, for these
images: up to 0.25 at 1/2 and 0.02 at 1/4 for maketx, 0.375 and 0.031 for
exrmaketiled).
"""

import os
import shutil
import subprocess

import numpy as np
import OpenImageIO as oiio

EVEN = (128, 96)
ODD = (61, 44)  # the levels round down: 30x22, 15x11, 7x5, 3x2, 1x1
TILE = 32
TOOL_TIMEOUT = 120  # seconds


def level0(width, height):
    """Level 0, rows from the top of the image (as OpenImageIO stores them)."""
    y, x = np.mgrid[0:height, 0:width]
    img = np.zeros((height, width, 4), np.float32)
    img[..., 0] = (x + .5) / width
    img[..., 1] = ((x // 2 + y // 2) % 2).astype(np.float32)
    img[..., 3] = 1.
    return img


def level_sizes(width, height):
    """The sizes of the levels, halved and rounded down to 1x1."""
    sizes = [(width, height)]
    while width > 1 or height > 1:
        width, height = max(1, width // 2), max(1, height // 2)
        sizes.append((width, height))
    return sizes


def levels(width, height, count=None):
    """The levels: level 0 box-resized to each size, blue = L / 8."""
    base = level0(width, height)
    source = oiio.ImageBuf(base)
    result = []
    for index, (w, h) in enumerate(level_sizes(width, height)):
        if count is not None and index >= count:
            break
        if index == 0:
            img = base.copy()
        else:
            dst = oiio.ImageBuf(oiio.ImageSpec(w, h, 4, "float"))
            oiio.ImageBufAlgo.resize(dst, source, filtername="box")
            img = dst.get_pixels(oiio.FLOAT).copy()
        img[..., 2] = index / 8.
        result.append(img)
    return result


def _write(path, images, mode="subimage", tile=TILE, attributes=None,
           reduced_attributes=None, origin=None, display=None):
    """Writes images as the subimages or MIP levels of one file.

    Args:
        path: the file (its extension chooses the format).
        images: float RGBA arrays, rows from the top.
        mode: "subimage" (each image is a subimage: TIFF pages) or "mip"
            (MIP levels of a tiled OpenEXR file).
        tile: the tile size, or None for scanlines (strips).
        attributes: spec attributes of every image.
        reduced_attributes: spec attributes of the images after the first.
        origin: the data window origin (x, y) of every image.
        display: the display window (x, y, width, height) of every image.
    """
    depth = "uint16" if path.endswith(".tif") else "float"
    out = oiio.ImageOutput.create(path)
    if out is None:
        raise RuntimeError("%s: %s" % (path, oiio.geterror()))
    for index, img in enumerate(images):
        height, width = img.shape[:2]
        spec = oiio.ImageSpec(width, height, 4, depth)
        if tile:
            spec.tile_width = spec.tile_height = tile
        for key, value in (attributes or {}).items():
            spec.attribute(key, value)
        if index:
            for key, value in (reduced_attributes or {}).items():
                spec.attribute(key, value)
        if origin:
            spec.x, spec.y = origin
        if display:
            (spec.full_x, spec.full_y, spec.full_width,
             spec.full_height) = display
        if index == 0:
            ok = out.open(path, spec)
        else:
            ok = out.open(path, spec, "AppendMIPLevel" if mode == "mip"
                          else "AppendSubimage")
        if not ok:
            raise RuntimeError("%s: %s" % (path, out.geterror()))
        if depth == "uint16":
            img = (np.clip(img, 0., 1.) * 65535. + .5).astype(np.uint16)
        if not out.write_image(img):
            raise RuntimeError("%s: %s" % (path, out.geterror()))
    out.close()


TEXTURE = {"textureformat": "Plain Texture"}
REDUCED = {"tiff:subfiletype": 1}  # NewSubfileType: reduced-resolution image


def _run(command):
    """Runs a tool, quietly; raises CalledProcessError if it fails."""
    subprocess.run(command, check=True, stdout=subprocess.DEVNULL,
                   stderr=subprocess.STDOUT, timeout=TOOL_TIMEOUT)


def _pyramid(size, tile=TILE):
    def write(path):
        _write(path, levels(*size), tile=tile, reduced_attributes=REDUCED)
    return write


def _texture(size):
    def write(path):
        _write(path, levels(*size), attributes=TEXTURE,
               reduced_attributes=REDUCED)
    return write


def _pages(size, count):
    def write(path):
        _write(path, levels(*size, count=count))
    return write


def _one_level(size):
    def write(path):
        _write(path, levels(*size, count=1))
    return write


def _exr_mip(size, origin=None, display=None):
    def write(path):
        _write(path, levels(*size), mode="mip", attributes=TEXTURE,
               origin=origin, display=display)
    return write


def _maketx(size):
    """A MIP-mapped TIFF texture, made by maketx with a Lanczos filter."""
    def write(path):
        source = path + ".level0.tif"
        _write(source, levels(*size, count=1), tile=None)
        try:
            _run([find_tool("maketx"), source, "--filter", "lanczos3",
                  "--tile", str(TILE), str(TILE), "-o", path])
        finally:
            os.remove(source)
    return write


def _exrmaketiled(size, level_mode):
    """A tiled OpenEXR file made by exrmaketiled (-m MIP, -r RIP levels)."""
    def write(path):
        source = path + ".level0.exr"
        _write(source, levels(*size, count=1), tile=None)
        try:
            _run([find_tool("exrmaketiled"), level_mode, "-t", str(TILE),
                  str(TILE), source, path])
        finally:
            os.remove(source)
    return write


CHANNELS_SIZE = (16, 8)


def _channels(names, alpha=None, depth=None):
    """A file of one channel, or of a channel and alpha, named names.

    The first channel is a ramp in x, (x + 0.5) / width; the alpha channel
    (if alpha is its value) is constant. 16-bit striped TIFF, 8-bit PNG and
    PNM, half float OpenEXR (by the extension), unless depth is given.
    """
    def write(path):
        width, height = CHANNELS_SIZE
        ext = os.path.splitext(path)[1]
        fmt = depth or {".tif": "uint16", ".exr": "half"}.get(ext, "uint8")
        spec = oiio.ImageSpec(width, height, len(names), fmt)
        spec.channelnames = tuple(names)
        spec.alpha_channel = len(names) - 1 if alpha is not None else -1
        img = np.zeros((height, width, len(names)), np.float32)
        img[..., 0] = (np.arange(width, dtype=np.float32) + .5) / width
        if alpha is not None:
            img[..., -1] = alpha
        out = oiio.ImageOutput.create(path)
        if (out is None or not out.open(path, spec)
                or not out.write_image(img) or not out.close()):
            raise RuntimeError("%s: %s" % (path, out.geterror() if out
                                           else oiio.geterror()))
    return write


# name -> (writer(path), the tool it needs or None, description)
SAMPLES = {
    "pyramid.tif": (_pyramid(EVEN), None,
                    "tiled TIFF, pages 1+ flagged reduced (NewSubfileType 1)"),
    "pyramid_odd.tif": (_pyramid(ODD), None, "the same, 61x44"),
    "pyramid_striped.tif": (_pyramid(EVEN, tile=None), None,
                            "striped TIFF, pages 1+ flagged reduced"),
    "texture.tif": (_texture(EVEN), None,
                    "TIFF texture (texture format tag, reduced pages)"),
    "texture_odd.tif": (_texture(ODD), None, "the same, 61x44"),
    "maketx.tif": (_maketx(EVEN), "maketx", "maketx texture (Lanczos)"),
    "maketx_odd.tif": (_maketx(ODD), "maketx", "the same, 61x44"),
    "pages.tif": (_pages(EVEN, 4), None,
                  "multi-page TIFF whose pages halve, not flagged reduced"),
    "mip.exr": (_exr_mip(EVEN), None, "tiled MIP-mapped OpenEXR"),
    "mip_odd.exr": (_exr_mip(ODD), None, "the same, 61x44"),
    "mip_exrmaketiled.exr": (_exrmaketiled(EVEN, "-m"), "exrmaketiled",
                             "MIP-mapped OpenEXR made by exrmaketiled"),
    "rip.exr": (_exrmaketiled(EVEN, "-r"), "exrmaketiled",
                "RIP-mapped OpenEXR made by exrmaketiled"),
    "onelevel.exr": (_one_level(EVEN), None, "tiled one-level OpenEXR"),
    "mip_window.exr": (_exr_mip((112, 80), origin=(8, 8),
                                display=(0, 0) + EVEN), None,
                       "tiled MIP-mapped OpenEXR, 112x80 data window at 8,8"
                       " in a 128x96 display window"),
    "mip_window_7_9.exr": (_exr_mip((112, 80), origin=(7, 9),
                                    display=(0, 0) + EVEN), None,
                           "the same, its data window at 7,9 (odd, from the"
                           " top left)"),
    # one channel, or a channel and alpha (cases.py: "channels")
    "one_Y.exr": (_channels(["Y"]), None, "OpenEXR, Y (luminance)"),
    "one_R.exr": (_channels(["R"]), None, "OpenEXR, R"),
    "one_G.exr": (_channels(["G"]), None, "OpenEXR, G"),
    "one_B.exr": (_channels(["B"]), None, "OpenEXR, B"),
    "one_A.exr": (_channels(["A"]), None, "OpenEXR, A"),
    "one_Z.exr": (_channels(["Z"]), None, "OpenEXR, Z (depth)"),
    "one_mask.exr": (_channels(["mask"]), None, "OpenEXR, a channel mask"),
    "grey.tif": (_channels(["Y"]), None, "grey 16-bit striped TIFF"),
    "grey.png": (_channels(["Y"]), None, "grey 8-bit PNG"),
    "grey16.png": (_channels(["Y"], depth="uint16"), None, "grey 16-bit PNG"),
    "greyA.png": (_channels(["Y", "A"], alpha=1.), None,
                  "grey and alpha 8-bit PNG (opaque: the reference doesn't"
                  " premultiply a PNG file, ReadOIIO does)"),
    "YA.exr": (_channels(["Y", "A"], alpha=.5), None, "OpenEXR, Y and A"),
    "RA.exr": (_channels(["R", "A"], alpha=.5), None, "OpenEXR, R and A"),
}


def find_tool(name):
    """The path of a tool: $MAKETX or $EXRMAKETILED, else in PATH; or None."""
    return os.environ.get(name.upper()) or shutil.which(name)


def missing_tool(name):
    """The tool that a sample needs and that is not found, or None."""
    tool = SAMPLES[name][1]
    return tool if tool and not find_tool(tool) else None


def write_sample(name, directory):
    """Writes the sample `name` in directory, and returns its path.

    It is written again at every call (it takes milliseconds), through a
    temporary file, so a kept directory (--keep) never holds an old or a
    partly written sample.
    """
    path = os.path.join(directory, name)
    base, ext = os.path.splitext(path)
    temporary = base + ".tmp" + ext  # (the extension chooses the format)
    SAMPLES[name][0](temporary)
    os.replace(temporary, path)
    return path
