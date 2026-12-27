"""Renders the sample files with ReadOIIO and with the reference host.

Each case (cases.py) reads one sample file (samples.py) with the reference
host's Read node, headless (one process per case: a Non-Commercial session
allows only 10 node objects), and with ReadOIIO in openfx's hostDemo, at
full scale and at proxy scales. The tests then
compare, at each scale, the output bounds (pixels at that scale, from the
bottom left), the stored level the pixels come from, and the pixels. The
layers that each side offers are not compared here: hostDemo's report has
the value of ReadOIIO's Output Layer param, not its options.

The reference renders a scale s with the root proxy mode on, proxy type
"scale", proxy scale s and no proxy file; hostDemo with --scale s.

The reference runs through SupportExt's parity/refhost.py: $REFHOST_RUN
names a program called as `$REFHOST_RUN SCRIPT.py LOG`, which runs the
script headless in the reference host's Python, without the user's init
files and plug-in path (e.g. the host's --safe), so that the reference has
only its own knob defaults. $IO_TEST_WRAPPER, if set, is a command (e.g.
natron-lldb.sh) that runs hostDemo: `$IO_TEST_WRAPPER program args...`.

Generic parts (run_command) follow openfx-misc's tests/nuke/harness.py;
PFM files are read and written by openfx's HostSupport/examples/python
ofxhost.pfm.
"""

import json
import math
import os
import re
import subprocess
import sys

import numpy as np
import OpenImageIO as oiio

import samples

_ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(
    __file__))))
sys.path.insert(0, os.path.join(_ROOT, "SupportExt", "parity"))
# (after SupportExt/parity, before site-packages: the pinned submodule's
# ofxhost, not an installed ofxhost wheel)
sys.path.insert(1, os.path.join(_ROOT, "openfx", "HostSupport", "examples",
                                "python"))
import refhost  # noqa: E402  pylint: disable=wrong-import-position
from ofxhost import pfm  # noqa: E402  pylint: disable=wrong-import-position

READER = "fr.inria.openfx.ReadOIIO"
SCALES = (1., .5, .25)
REFERENCE_TIMEOUT = 300  # seconds, per case (and check_reference())
HOSTDEMO_TIMEOUT = 120  # seconds, per render
TERM_GRACE = 10  # seconds between SIGTERM and SIGKILL, after a timeout
CHANNEL_INDEX = {"r": 0, "g": 1, "b": 2, "a": 3}
# ReadOIIO's OpenColorIO config: its colour spaces are identities, as the
# reference's raw reads (a user's $OCIO would convert the pixels)
TEST_OCIO = os.path.join(os.path.dirname(os.path.dirname(
    os.path.abspath(__file__))), "test.ocio")


class CaseError(Exception):
    """A case could not be run (the reference or hostDemo failed)."""


class ReferenceUnavailable(CaseError):
    """The reference host cannot run (not given, or not signed in)."""


def case_slug(case):
    """A file-name-safe version of the case name."""
    return re.sub(r"[^A-Za-z0-9]+", "_", case["name"])


def wrapped(command):
    """The hostDemo command, run by $IO_TEST_WRAPPER if it is set."""
    wrapper = os.environ.get("IO_TEST_WRAPPER")
    return [wrapper] + command if wrapper else command


def run_command(command, log, timeout, **kwargs):
    """Runs a command with its output in the file log; returns its status.

    A command that times out gets SIGTERM, and SIGKILL only if it is still
    running TERM_GRACE seconds later.

    Raises:
        CaseError: the command could not be run, or timed out.
    """
    try:
        with open(log, "w") as out:
            process = subprocess.Popen(command, stdin=subprocess.DEVNULL,
                                       stdout=out, stderr=subprocess.STDOUT,
                                       **kwargs)
            try:
                return process.wait(timeout)
            except subprocess.TimeoutExpired as ex:
                process.terminate()
                try:
                    process.wait(TERM_GRACE)
                except subprocess.TimeoutExpired:
                    process.kill()  # (a last resort: it ignored SIGTERM)
                    process.wait()
                raise CaseError("%s timed out, see %s"
                                % (command[0], log)) from ex
    except OSError as ex:
        raise CaseError("cannot run %s: %s" % (command[0], ex)) from ex


def read_pfm(path):
    """Reads a PFM file into an array of rows from the bottom.

    The array is (h, w, comps). openfx's ofxhost.pfm.read_pfm() returns
    rows from the top.
    """
    pixels = pfm.read_pfm(path)[::-1]
    return pixels if pixels.ndim == 3 else pixels[..., np.newaxis]


class Image:
    """An RGBA float image and its bounds, in pixels from the bottom left.

    `pixels` is an array of rows from the bottom, (y2 - y1, x2 - x1, 4).
    `comps` is the components of the image ("RGBA", "RGB" or "Alpha"): of
    ReadOIIO's output, or those that the reference's Read node channels map
    to (reference_components()).
    """

    def __init__(self, bounds, pixels, comps=None):
        self.bounds = tuple(int(v) for v in bounds)
        self.pixels = pixels
        self.comps = comps

    def at(self, x, y):
        """The RGBA pixel at (x, y), 0 outside the bounds."""
        x1, y1, x2, y2 = self.bounds
        if x1 <= x < x2 and y1 <= y < y2:
            return self.pixels[y - y1, x - x1]
        return np.zeros(4, np.float32)


def read_exr(path):
    """Reads an image that the reference wrote (OpenEXR, RGBA float).

    Its data window is its bounds, in a display window at (0, 0) whose
    height is the format's: rows go from the top in the file.
    """
    img = oiio.ImageInput.open(path)
    if img is None:
        raise CaseError("cannot read %s: %s" % (path, oiio.geterror()))
    try:
        spec = img.spec()
        data = img.read_image(oiio.FLOAT)
    finally:
        img.close()
    names = list(spec.channelnames)
    pixels = np.zeros((spec.height, spec.width, 4), np.float32)
    for c, name in enumerate(("R", "G", "B", "A")):
        if name in names:
            pixels[..., c] = data[..., names.index(name)]
    top = spec.full_y + spec.full_height
    bounds = (spec.x, top - (spec.y + spec.height), spec.x + spec.width,
              top - spec.y)
    return Image(bounds, pixels[::-1])


def write_exr(path, pixels, channels=("R", "G", "B", "A")):
    """Writes a 32-bit float OpenEXR file (an input of the reference).

    Args:
        path: the file.
        pixels: the pixels, an array of rows from the top, (h, w, channels).
        channels: the channel names.

    Raises:
        CaseError: the file can't be written.
    """
    height, width = pixels.shape[:2]
    spec = oiio.ImageSpec(width, height, len(channels), oiio.FLOAT)
    spec.channelnames = tuple(channels)
    out = oiio.ImageOutput.create(path)
    if out is None:
        raise CaseError("cannot write %s: %s" % (path, oiio.geterror()))
    try:
        if not (out.open(path, spec)
                and out.write_image(np.ascontiguousarray(pixels,
                                                         np.float32))):
            raise CaseError("cannot write %s: %s" % (path, out.geterror()))
    finally:
        out.close()


# The script of the reference, run by run_reference() after a line that sets
# ARGS = [FILE, OUTDIR, (--not-raw,) SCALE...] (refhost.run() gives a script
# no command-line arguments): a Read node of FILE, made as the user would
# (createNode, then the file as typed), raw (no colour conversion; with
# --not-raw, its default colour space, linear for an OpenEXR file: its raw
# mode also leaves a luminance channel in red only, where the default mode
# makes it grey), written to OpenEXR at each scale by a Write node. ref.json
# gets, at each scale, the Read node's channels, format and bounding box, and
# the image file.
REFERENCE_SCRIPT = """\
import json
import os

import nuke

path, outdir, scales = ARGS[0], ARGS[1], ARGS[2:]  # (ARGS: the line above)
raw = scales[:1] != ["--not-raw"]
if not raw:
    scales = scales[1:]
root = nuke.root()
read = nuke.createNode("Read", inpanel=False)
read["file"].fromUserText(path)


def state(node):
    f = node.format()
    b = node.bbox()
    return {"channels": node.channels(), "error": node.hasError(),
            "format": [f.width(), f.height(), f.pixelAspect()],
            "bbox": [b.x(), b.y(), b.x() + b.w(), b.y() + b.h()]}


result = {"knobs": {k: v.toScript() for k, v in read.knobs().items()},
          "default": state(read), "renders": {}}
read["raw"].setValue(raw)
write = nuke.nodes.Write(inputs=[read])
write["file_type"].setValue("exr")
write["raw"].setValue(True)
write["channels"].setValue("rgba")
write["datatype"].setValue("32 bit float")
first = int(read["first"].value())
for scale in scales:
    s = float(scale)
    root["proxy"].setValue(s != 1.)
    root["proxy_type"].setValue("scale")
    root["proxy_scale"].setValue(s)
    out = os.path.join(outdir, "ref_s%s.exr" % scale)
    write["file"].setValue(out)
    write["proxy"].setValue(out)  # the file written in proxy mode
    render = state(read)
    try:
        nuke.execute(write, first, first)
        render["file"] = out if os.path.exists(out) else None
    except RuntimeError as ex:
        render["file"] = None
        render["exception"] = str(ex)
    result["renders"][scale] = render
root["proxy"].setValue(False)
with open(os.path.join(outdir, "ref.json"), "w") as f:
    json.dump(result, f, indent=1, sort_keys=True)
"""


def run_script(script, text, log, timeout):
    """Writes text to the file script and runs it in the reference.

    Returns:
        The exit status of refhost.run().

    Raises:
        ReferenceUnavailable: $REFHOST_RUN is not set.
        CaseError: the wrapper ignored SIGTERM after the timeout.
    """
    if not os.environ.get("REFHOST_RUN"):
        raise ReferenceUnavailable(
            "no reference host: set $REFHOST_RUN (SupportExt's"
            " parity/refhost.py)")
    with open(script, "w", encoding="utf-8") as f:
        f.write(text)
    try:
        return refhost.run(script, log, timeout)
    except refhost.RefhostError as ex:
        raise CaseError(str(ex)) from ex


def check_reference(work):
    """Raises ReferenceUnavailable unless the reference renders a node."""
    result = os.path.join(work, "check_reference.json")
    if os.path.exists(result):
        os.remove(result)
    log = os.path.join(work, "check_reference.log")
    try:
        status = run_script(
            os.path.join(work, "check_reference.py"),
            "import json\nimport nuke\n"
            "c = nuke.nodes.Constant(color=0.5)\n"
            "with open(%r, 'w') as f:\n"
            "    json.dump(c.sample('rgba.red', 0.5, 0.5), f)\n" % result,
            log, REFERENCE_TIMEOUT)
    except CaseError as ex:
        raise ReferenceUnavailable(str(ex)) from ex
    if status != 0 or not os.path.exists(result):
        raise ReferenceUnavailable(
            "$REFHOST_RUN (%s) failed (exit status %d, see %s): sign in"
            " (Non-Commercial is enough)"
            % (os.environ["REFHOST_RUN"], status, log))


def run_reference(path, case_dir, raw=True):
    """Reads path with the reference at every scale (raw: REFERENCE_SCRIPT).

    Returns:
        The ref.json dict, with each render's "image" (an Image, or None).
    """
    result_path = os.path.join(case_dir, "ref.json")
    if os.path.exists(result_path):
        os.remove(result_path)
    log = os.path.join(case_dir, "ref.log")
    args = ([path, case_dir] + ([] if raw else ["--not-raw"])
            + ["%g" % s for s in SCALES])
    status = run_script(os.path.join(case_dir, "ref.py"),
                        "ARGS = %r\n%s" % (args, REFERENCE_SCRIPT), log,
                        REFERENCE_TIMEOUT)
    if status != 0 or not os.path.exists(result_path):
        raise CaseError("the reference failed (exit status %d), see %s"
                        % (status, log))
    with open(result_path) as f:
        result = json.load(f)
    for render in result["renders"].values():
        render["image"] = (read_exr(render["file"]) if render.get("file")
                           else None)
    return result


def run_hostdemo(hostdemo, plugin_path, args, name, case_dir, env=None):
    """Renders one frame with hostDemo, as 32-bit float PFM files.

    Args:
        hostdemo: openfx's hostDemo.
        plugin_path: the directory of IO.ofx.bundle ($OFX_PLUGIN_PATH).
        args: hostDemo's other arguments (the plug-in, its context, inputs,
            params...).
        name: the prefix of the files it writes in case_dir (its report,
            log and images); its old files are removed first.
        case_dir: the directory of the case, where hostDemo runs.
        env: more environment variables, or None.

    Returns:
        The "output" of the first render in hostDemo's report (its
        "bounds", "comps" and "files", in case_dir), or None if it rendered
        nothing.

    Raises:
        CaseError: hostDemo failed.
    """
    return run_hostdemo_frames(hostdemo, plugin_path, args, name, case_dir,
                               (0,), env)[0]


def run_hostdemo_frames(hostdemo, plugin_path, args, name, case_dir, frames,
                        env=None):
    """Renders frames with hostDemo, as 32-bit float PFM files.

    As run_hostdemo(), at each time of frames (distinct numbers), in one
    hostDemo run.

    Returns:
        The "output" of each render of hostDemo's report, in the order of
        frames, each None if it rendered nothing.

    Raises:
        CaseError: hostDemo failed, or didn't render each frame once.
    """
    for old in os.listdir(case_dir):
        if old.startswith(name + "."):
            os.remove(os.path.join(case_dir, old))
    command = wrapped([
        hostdemo, "--no-std-paths", "--no-cache", "--quiet",
        "-d", "float", "--format", "pfm",
        "--frames", ",".join("%g" % f for f in frames),
        "--report", name + ".json", "-o", name] + list(args))
    environment = dict(os.environ, OFX_PLUGIN_PATH=plugin_path)
    environment.update(env or {})
    log = os.path.join(case_dir, name + ".log")
    status = run_command(command, log, HOSTDEMO_TIMEOUT, cwd=case_dir,
                         env=environment)
    report_path = os.path.join(case_dir, name + ".json")
    if status != 0 or not os.path.exists(report_path):
        raise CaseError("hostDemo failed (exit status %d), see %s"
                        % (status, log))
    with open(report_path) as f:
        report = json.load(f)
    renders = report.get("renders") or []
    if len(frames) == 1:
        # (one frame: its render, whatever its time)
        renders = renders[:1] or [{}]
    else:
        by_time = {r.get("time"): r for r in renders}
        if len(by_time) != len(renders) or set(by_time) != set(frames):
            raise CaseError("hostDemo rendered the times %r, not %r, see %s"
                            % ([r.get("time") for r in renders],
                               list(frames), log))
        renders = [by_time[f] for f in frames]
    outputs = []
    for render in renders:
        output = render.get("output")
        outputs.append(output if output and output.get("files") else None)
    return outputs


def run_reader(hostdemo, plugin_path, path, scale, case_dir,
               all_components=False):
    """Reads path with ReadOIIO in hostDemo at a render scale.

    all_components: the host supports RGB and Alpha images too, so that the
    output has ReadOIIO's own components (else hostDemo maps them to RGBA).

    Returns:
        Its Image, or None if it rendered nothing.
    """
    output = run_hostdemo(
        hostdemo, plugin_path,
        ["-p", READER, "-c", "general", "--scale", "%g" % scale,
         "-s", "filename=%s" % path]
        + (["--components", "rgba,rgb,alpha"] if all_components else []),
        "ofx_s%g" % scale, case_dir, {"OCIO": TEST_OCIO})
    if output is None:
        return None
    x1, y1, x2, y2 = output["bounds"]
    color = read_pfm(os.path.join(case_dir, output["files"][0]))
    pixels = np.zeros((y2 - y1, x2 - x1, 4), np.float32)
    if output.get("comps") == "Alpha":
        # (an Alpha image is one "Pf" file: alpha, no color)
        pixels[..., 3] = color[..., 0]
    else:
        pixels[..., :3] = color[..., :3]
    if len(output["files"]) > 1:
        pixels[..., 3] = read_pfm(os.path.join(
            case_dir, output["files"][1]))[..., 0]
    return Image((x1, y1, x2, y2), pixels, output.get("comps"))


def reference_components(ref):
    """The OFX components of the reference's Read node, from its channels.

    The channels of the rgba layer that it has: alpha only is "Alpha", red,
    green or blue (some or all) and alpha "RGBA", red, green or blue without
    alpha "RGB"; None if it has none of them (e.g. depth.Z only).
    """
    channels = set(ref["default"]["channels"])
    color = channels & {"rgba.red", "rgba.green", "rgba.blue"}
    if not color:
        return "Alpha" if "rgba.alpha" in channels else None
    return "RGBA" if "rgba.alpha" in channels else "RGB"


def intersection(a, b):
    """The intersection of two bounds (x1, y1, x2, y2); None if empty."""
    x1, y1 = max(a[0], b[0]), max(a[1], b[1])
    x2, y2 = min(a[2], b[2]), min(a[3], b[3])
    return (x1, y1, x2, y2) if x1 < x2 and y1 < y2 else None


def compare_images(ref, ofx, channels, region=None):
    """The largest difference in channels where both images are defined.

    The bounds are checked by their own test; pixels outside the
    intersection of the bounds (and of region, if given) are not compared
    here.

    Returns:
        (worst, where): the largest absolute difference (inf for a NaN on
        one side only, or for an empty intersection), and a description of
        the worst pixel.
    """
    box = intersection(ref.bounds, ofx.bounds)
    if box is not None and region is not None:
        box = intersection(box, region)
    if box is None:
        return math.inf, ("nothing to compare: the intersection of the "
                          "reference's bounds %r, ReadOIIO's %r and the "
                          "compared region %r is empty"
                          % (ref.bounds, ofx.bounds, region))
    x1, y1, x2, y2 = box
    worst, where = 0., "no pixel"
    for y in range(y1, y2):
        for x in range(x1, x2):
            r, o = ref.at(x, y), ofx.at(x, y)
            for c in channels:
                a, b = float(r[CHANNEL_INDEX[c]]), float(o[CHANNEL_INDEX[c]])
                if math.isnan(a) and math.isnan(b):
                    continue
                d = (math.inf if math.isnan(a) or math.isnan(b)
                     else abs(a - b))
                if d > worst:
                    worst = d
                    where = ("x=%d y=%d %s: reference %.6g, ReadOIIO %.6g"
                             % (x, y, c, a, b))
    return worst, where


def reference_bounds(ref, scale):
    """The reference's output bounds at a scale, in pixels at that scale.

    They are the Read node's bounding box, which it reports in full-scale
    units also in proxy mode, times the scale, rounded out. (The files that
    its Write node writes leave out a black outer row or column of that
    box, e.g. the one-pixel border of a smaller data window, so they are
    not used for the bounds.)
    """
    x1, y1, x2, y2 = ref["renders"]["%g" % scale]["bbox"]
    return (math.floor(x1 * scale), math.floor(y1 * scale),
            math.ceil(x2 * scale), math.ceil(y2 * scale))


def scaled_data_window(ref, scale):
    """The data window of a case with a one-pixel black border, at a scale.

    It is the reference's full-scale Read node box without its border,
    times the scale, rounded out (cases.py: "window").
    """
    x1, y1, x2, y2 = reference_bounds(ref, 1.)
    return (math.floor((x1 + 1) * scale), math.floor((y1 + 1) * scale),
            math.ceil((x2 - 1) * scale), math.ceil((y2 - 1) * scale))


def rounded_out_bounds(ref, scale):
    """The reference's full-scale bounds times scale, rounded out.

    These are the bounds that GenericReader gives at that scale (cases.py:
    "rounded_out").
    """
    x1, y1, x2, y2 = reference_bounds(ref, 1.)
    return (math.floor(x1 * scale), math.floor(y1 * scale),
            math.ceil(x2 * scale), math.ceil(y2 * scale))


def stored_level(image):
    """The stored level an image was made from (samples.py: blue = L / 8).

    It is read from the median blue; None for an empty image.
    """
    if image is None or not image.pixels.size:
        return None
    return int(round(float(np.median(image.pixels[..., 2])) * 8.))


def read_stored_level(path, scale):
    """The MIP level of a sample file at a proxy scale, as an Image.

    The level L = log2(1 / scale) of the first subimage, as OpenImageIO
    reads it (cases.py: "stored_levels"), placed where ReadOIIO puts it: its
    top-left pixel at level 0's, divided by 2^L (OFX pixels at that scale,
    from the bottom left, as the other Images).

    Args:
        path: the sample file.
        scale: the proxy scale, 1/2^L with L > 0.

    Returns:
        The level, as an Image.

    Raises:
        CaseError: the file can't be read, or has no level L that is exactly
            level 0 halved L times.
    """
    level = int(round(math.log2(1. / scale)))
    img = oiio.ImageInput.open(path)
    if img is None:
        raise CaseError("cannot read %s: %s" % (path, oiio.geterror()))
    try:
        top = img.spec()
        spec = img.spec_dimensions(0, level)
        data = img.read_image(0, level, 0, spec.nchannels, oiio.FLOAT)
        if (data is None or spec.width * 2 ** level != top.width
                or spec.height * 2 ** level != top.height):
            raise CaseError("%s has no MIP level %d: %s"
                            % (path, level, img.geterror()))
        names = list(top.channelnames)
    finally:
        img.close()
    pixels = np.zeros((spec.height, spec.width, 4), np.float32)
    for c, name in enumerate(("R", "G", "B", "A")):
        if name in names:
            pixels[..., c] = data[..., names.index(name)]
    x1 = top.x // 2 ** level
    y2 = (top.full_y + top.full_height - top.y) // 2 ** level
    bounds = (x1, y2 - spec.height, x1 + spec.width, y2)
    return Image(bounds, pixels[::-1])


def run_case(hostdemo, plugin_path, case, work):
    """Renders a case with the reference and with ReadOIIO.

    Returns:
        (the reference's result, {scale: ReadOIIO's Image or None},
        {proxy scale: the file's stored level, read_stored_level()} for the
        "stored_levels" cases, else {}).
    """
    case_dir = os.path.join(work, case_slug(case))
    os.makedirs(case_dir, exist_ok=True)
    try:
        path = samples.write_sample(case["sample"], work)
    except (OSError, RuntimeError, subprocess.SubprocessError) as ex:
        raise CaseError("cannot write %s: %s" % (case["sample"], ex)) from ex
    ofx = {s: run_reader(hostdemo, plugin_path, path, s, case_dir,
                         all_components=case.get("channels", False))
           for s in SCALES}
    levels = ({s: read_stored_level(path, s) for s in SCALES if s != 1.}
              if case.get("stored_levels") else {})
    ref = run_reference(path, case_dir, raw=case.get("raw", True))
    return ref, ofx, levels
