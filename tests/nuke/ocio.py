"""Renders the OCIO plug-ins and the reference host's OCIO nodes on one row.

Each case (ocio_cases.py) renders the same source, one row of RGBA float
pixels (INPUT: a grey ramp from -1 to 16, colour patches, alphas from -0.5
to 2, a large value, an infinite and a NaN value), through one of
openfx-io's OCIO plug-ins and through the reference host's node of the same
name, with the same configuration and params, and the tests compare the
output pixels.

Our side runs ocio_parity_render (tests/nuke/ocio_parity_render.cpp, built
by tests/CMakeLists.txt), which links the plug-in sources with the tests'
in-process host (tests/ofx_test_host.h): one run per configuration, with
the configuration in $OCIO, the default of every plug-in's OCIO Config File
param. $IO_TEST_WRAPPER, if set, runs it (e.g. natron-lldb.sh).

The reference runs through SupportExt's parity/refhost.py: $REFHOST_RUN
names a program called as `$REFHOST_RUN SCRIPT.py LOG`, which runs the
script headless in the reference host's Python (harness.py). The script
sets the project's OCIO configuration (root colorManagement OCIO, a custom
configuration file), reads the source with a raw Read node, and samples
each case's node at the pixel centres. A Non-Commercial session allows only
10 node objects (a deleted node still counts), so the cases run in batches
of BATCH, one process each.

The configurations (CONFIGS) are the reference's own ACES 2.0 cg
configuration and its nuke-default configuration, found in its
installation by the reference script (the same files then go to our side),
and ctx.ocio, written by write_data() with the LUT and CDL files of the
cases, for the context variables and looks.
"""

import inspect
import json
import math
import os

import numpy as np

import harness

INF = float("inf")
NAN = float("nan")
# the source pixels: (name, (r, g, b, a))
INPUT = (
    ("-1", (-1., -1., -1., 1.)), ("-.5", (-.5, -.5, -.5, 1.)),
    ("-.1", (-.1, -.1, -.1, 1.)), ("0", (0., 0., 0., 1.)),
    (".01", (.01, .01, .01, 1.)), (".05", (.05, .05, .05, 1.)),
    (".18", (.18, .18, .18, 1.)), (".5", (.5, .5, .5, 1.)),
    (".8", (.8, .8, .8, 1.)), ("1", (1., 1., 1., 1.)),
    ("1.5", (1.5, 1.5, 1.5, 1.)), ("4", (4., 4., 4., 1.)),
    ("16", (16., 16., 16., 1.)), ("red", (.8, .2, .1, 1.)),
    ("blue", (.1, .5, .9, 1.)), ("green", (.2, .9, .3, 1.)),
    ("big", (100., 50., 10., 1.)), ("neg", (-.2, .5, 1.2, 1.)),
    ("a.5", (.4, .2, .1, .5)), ("a.25", (.9, .9, .1, .25)),
    ("a0", (.3, .3, .3, 0.)), ("a-.5", (.4, .2, .1, -.5)),
    ("a1e-6", (.4, .2, .1, 1e-6)), ("a.9999", (.4, .2, .1, .9999)),
    ("a1.0001", (.4, .2, .1, 1.0001)), ("a1.5", (.4, .2, .1, 1.5)),
    ("a2", (.02, .6, .3, 2.)), ("-1a.5", (-1., -1., -1., .5)),
    ("aNaN", (.4, .2, .1, NAN)), ("aInf", (.4, .2, .1, INF)),
    ("inf", (INF, .5, .5, 1.)), ("nan", (NAN, .5, .5, 1.)),
)
NAMES = tuple(name for name, _ in INPUT)
WIDTH = len(INPUT)
# the mask of the cases with "mask": a ramp from -0.25 to 1.25
MASK = tuple(-.25 + 1.5 * x / (WIDTH - 1) for x in range(WIDTH))
CHANNELS = "rgba"
# the directory of the LUT and CDL files (write_data()) in a knob or param
# value of a case: with_data() replaces it with the absolute path
DATA = "@DATA@/"
# the cases of one reference process: the Read nodes of the source and the
# mask, and a node per case, within the 10 node objects of a session
BATCH = 7
REFERENCE_TIMEOUT = 300  # seconds, per batch
RENDER_TIMEOUT = 300  # seconds, per configuration
# the reference's configuration files of CONFIGS, by name: in its
# installation's OCIOConfigs/configs (find_shipped()), a .ocio file or a
# directory with a config.ocio
SHIPPED = {"aces": "fn-nuke_cg-config-v3.0.0_aces-v2.0_ocio-v2.4",
           "nd": "nuke-default"}
CONFIGS = ("aces", "nd", "ctx")

# ctx.ocio: context variables (SHOT, CCCID, with their defaults), looks (one
# whose file is missing) and two displays whose views use them (search_path
# is the data directory, written in by write_data())
CTX_OCIO = """\
ocio_profile_version: 2
search_path: "%s"
strictparsing: true
environment: {SHOT: grade, CCCID: shot1}
roles: {default: lin, reference: lin, scene_linear: lin, compositing_log: logc,
        color_timing: logc, data: raw}
displays:
  disp1:
    - !<View> {name: v1, colorspace: lin}
    - !<View> {name: v2, colorspace: shotcs}
  disp2:
    - !<View> {name: v3, colorspace: logc}
    - !<View> {name: v1, colorspace: logc}
active_displays: []
active_views: []
looks:
  - !<Look> {name: shotlook, process_space: lin,
             transform: !<FileTransform> {src: grade.ccc, cccid: "${CCCID}"}}
  - !<Look> {name: missinglook, process_space: lin,
             transform: !<FileTransform> {src: nosuchfile.cc}}
colorspaces:
  - !<ColorSpace> {name: lin, family: a, bitdepth: 32f}
  - !<ColorSpace> {name: raw, family: a, bitdepth: 32f, isdata: true}
  - !<ColorSpace> {name: logc, family: b, bitdepth: 32f,
                   from_scene_reference: !<LogAffineTransform> {
                     base: 2, log_side_slope: 0.1, log_side_offset: 0.5}}
  - !<ColorSpace> {name: shotcs, family: b, bitdepth: 32f,
                   from_scene_reference: !<FileTransform> {
                     src: "${SHOT}.ccc", cccid: "${CCCID}"}}
"""

# an ASC CDL correction (a .cc file; with its id and slope changed, the
# second one of a .ccc file)
_CC = """\
<ColorCorrection id="%s">
 <SOPNode><Slope>%s</Slope><Offset>0.01 0 -0.02</Offset>\
<Power>1.1 1 0.9</Power></SOPNode>
 <SatNode><Saturation>0.8</Saturation></SatNode>
</ColorCorrection>
"""


def _ccc(second_slope):
    """A .ccc file: shot1 (the .cc file's grade), and shot2 with that slope."""
    return ("<ColorCorrectionCollection>\n" + _CC % ("shot1", "1.2 1 0.8")
            + _CC % ("shot2", second_slope) + "</ColorCorrectionCollection>\n")


def write_data(data):
    """Writes the source, the mask, the LUT, CDL and ctx.ocio files in data.

    The source and the mask are input.exr and mask.exr (OpenEXR, for the
    reference's Read nodes) and input.txt and mask.txt (the numbers, for
    ocio_parity_render). The LUTs: gamma1d.cube, a 17-entry 1D LUT of
    x^(1/2.2), and twist3d.cube, a 5x5x5 3D LUT of a non-linear twist (so
    that linear and tetrahedral interpolations differ).
    """
    os.makedirs(data, exist_ok=True)
    harness.write_exr(os.path.join(data, "input.exr"),
                      np.array([[p for _, p in INPUT]]), ("R", "G", "B", "A"))
    harness.write_exr(os.path.join(data, "mask.exr"),
                      np.array([[(m,) for m in MASK]]), ("A",))
    gamma = ['TITLE "gamma"\nLUT_1D_SIZE 17\n']
    for i in range(17):
        v = (i / 16.) ** (1 / 2.2)
        gamma.append("%.6f %.6f %.6f\n" % (v, v, v))
    size = 5
    twist = ['TITLE "twist"\nLUT_3D_SIZE %d\n' % size]
    for b in range(size):
        for g in range(size):
            for r in range(size):
                rr, gg, bb = (v / (size - 1.) for v in (r, g, b))
                y = .3 * rr + .6 * gg + .1 * bb
                twist.append("%.6f %.6f %.6f\n"
                             % ((.5 * rr + .5 * gg * gg) ** 1.2,
                                (.7 * gg + .3 * bb * rr) ** .8,
                                min(1., y * .5 + bb * bb * .6)))
    files = {
        "input.txt": "".join(" ".join(repr(float(v)) for v in p) + "\n"
                             for _, p in INPUT),
        "mask.txt": "\n".join(repr(m) for m in MASK) + "\n",
        "gamma1d.cube": "".join(gamma),
        "twist3d.cube": "".join(twist),
        "grade.cc": _CC % ("shot1", "1.2 1 0.8"),
        "grade.ccc": _ccc("0.5 0.6 0.7"),
        "other.ccc": _ccc("2 2 2"),
        "ctx.ocio": CTX_OCIO % data,
    }
    for name, text in files.items():
        with open(os.path.join(data, name), "w", encoding="utf-8") as f:
            f.write(text)


def find_shipped(exe_path, name, depth=4):
    """Finds a configuration file that the reference host ships.

    It assumes no install layout. It tries the two places that have a
    source, then looks below the executable's directory:
    - <install_dir>/plugins/OCIOConfigs/configs/, which the reference's
      docs give ("Using OCIO Config Files",
      https://learn.foundry.com/nuke/17.1/content/comp_environment/configuring_nuke/using_ocio_config_files.html),
      where <install_dir> is the executable's directory;
    - Contents/Resources/OCIOConfigs/configs, where its macOS bundle has
      them (a listing of the installed 17.1v3 bundle), next to
      Contents/MacOS, the executable's directory;
    - then any OCIOConfigs/configs at most depth levels below the
      executable's directory, in sorted order.
    The only place outside the executable's directory is that Resources
    directory of the bundle, so another installed version is never found.
    It runs in the reference's Python too
    (REFERENCE_SCRIPT has its source), so it uses only os.

    Args:
        exe_path: the reference's executable (nuke.EXE_PATH).
        name: the configuration: a name.ocio file, or a name directory with a
            config.ocio.
        depth: how many levels below the executable's directory the last
            step looks.

    Returns:
        The configuration file's path.

    Raises:
        RuntimeError: no such configuration; the message lists the paths
            tried.
    """
    exe_dir = os.path.dirname(os.path.abspath(exe_path))

    def candidates():
        yield os.path.join(exe_dir, "plugins", "OCIOConfigs", "configs")
        yield os.path.join(os.path.dirname(exe_dir), "Resources",
                           "OCIOConfigs", "configs")
        top = exe_dir.rstrip(os.sep).count(os.sep)
        for root, subdirs, _ in os.walk(exe_dir):
            subdirs.sort()
            if root.count(os.sep) - top >= depth:
                subdirs[:] = []
            if (os.path.basename(root) == "configs" and os.path.basename(
                    os.path.dirname(root)) == "OCIOConfigs"):
                yield root

    tried = []
    for d in candidates():
        for path in (os.path.join(d, name + ".ocio"),
                     os.path.join(d, name, "config.ocio")):
            if path in tried:
                continue
            if os.path.isfile(path):
                return path
            tried.append(path)
    raise RuntimeError("no OCIO configuration %s, tried %s and every"
                       " OCIOConfigs/configs up to %d levels below %s"
                       % (name, ", ".join(tried), depth, exe_dir))


# The script of the reference, after a line that sets ARGS (refhost.run()
# gives a script no arguments): {"config": the configuration file, or None
# to find SHIPPED[name] in the installation, "name", "input", "mask",
# "out", "cases": [[id, node class, [[knob, value]...], mask?]...]}. It
# writes out: {"config": the file, "cases": {id: {"px": the pixels as
# repr() strings, "error": hasError(), "knobs": the knobs that didn't take
# their value}}}.
REFERENCE_SCRIPT = """\
import json
import os

import nuke


""" + inspect.getsource(find_shipped) + """

def same(got, value):
    # (a float knob returns the nearest double of a value set as a float)
    if isinstance(value, list):
        return len(got) == len(value) and all(map(same, got, value))
    if isinstance(value, float) and isinstance(got, (int, float)):
        return abs(got - value) <= 1e-6 * max(1., abs(value))
    return got == value


config = ARGS["config"] or find_shipped(nuke.EXE_PATH, ARGS["name"])
root = nuke.root()
root["colorManagement"].setValue("OCIO")
root["OCIO_config"].setValue("custom")
root["customOCIOConfigPath"].setValue(config)
read = nuke.nodes.Read(file=ARGS["input"])
read["raw"].setValue(True)
mask = None
result = {"config": config, "cases": {}}
for name, cls, knobs, use_mask in ARGS["cases"]:
    node = getattr(nuke.nodes, cls)()
    node.setInput(0, read)
    if use_mask:
        if mask is None:
            mask = nuke.nodes.Read(file=ARGS["mask"])
            mask["raw"].setValue(True)
        node.setInput(1, mask)
    wrong = []
    for knob, value in knobs:
        node[knob].setValue(value)
    for knob, value in knobs:
        if isinstance(value, list):
            got = [node[knob].value(i) for i in range(len(value))]
        else:
            got = node[knob].value()
        if not same(got, value):
            wrong.append([knob, repr(value), repr(got)])
    px = [[repr(node.sample(c, x + .5, .5))
           for c in ("rgba.red", "rgba.green", "rgba.blue", "rgba.alpha")]
          for x in range(ARGS["width"])]
    result["cases"][name] = {"px": px, "error": bool(node.hasError()),
                             "knobs": wrong}
with open(ARGS["out"], "w", encoding="utf-8") as f:
    json.dump(result, f, indent=1, sort_keys=True)
print("DONE")
"""


def _value(text):
    """A pixel value of a JSON result (None for an unwritten one)."""
    return None if text == "unwritten" else float(text)


def run_reference(cases, config, data, work):
    """Renders the reference's cases of one configuration, in batches.

    Args:
        cases: the cases (ocio_cases.py) of the configuration.
        config: the configuration's name (CONFIGS).
        data: the directory of write_data().
        work: where the scripts, logs and results go.

    Returns:
        (the configuration file, {case name: {"px": [[r, g, b, a]...],
        "error": bool, "knobs": the knobs that didn't take their value, as
        [knob, set, got], "broken": why the case can't be compared, or
        None}}).

    Raises:
        harness.CaseError: a batch failed.
    """
    config_file = os.path.join(data, "ctx.ocio") if config == "ctx" else None
    results = {}
    # (after a node that fails, the reference renders the nodes made after it
    # in the same session black, so the "error" cases get batches of their
    # own, and a case that fails elsewhere breaks the rest of its batch)
    batches = []
    for errors in (False, True):
        some = [c for c in cases if bool(c.get("error")) == errors]
        batches += [some[i:i + BATCH] for i in range(0, len(some), BATCH)]
    for index, batch in enumerate(batches):
        stem = os.path.join(work, "ref_%s_%d" % (config, index))
        args = {"config": config_file, "name": SHIPPED.get(config),
                "input": os.path.join(data, "input.exr"),
                "mask": os.path.join(data, "mask.exr"), "width": WIDTH,
                "out": stem + ".json",
                "cases": [[c["name"], c["node"], c["knobs"],
                           bool(c.get("mask"))] for c in batch]}
        if os.path.exists(args["out"]):
            os.remove(args["out"])
        status = harness.run_script(
            stem + ".py", "ARGS = %r\n%s" % (args, REFERENCE_SCRIPT),
            stem + ".log", REFERENCE_TIMEOUT)
        if status != 0 or not os.path.exists(args["out"]):
            raise harness.CaseError("the reference failed (exit status %d),"
                                    " see %s.log" % (status, stem))
        with open(args["out"], encoding="utf-8") as f:
            result = json.load(f)
        broken = None
        for c in batch:
            case = result["cases"][c["name"]]
            results[c["name"]] = {"px": [[float(v) for v in p]
                                         for p in case["px"]],
                                  "error": case["error"],
                                  "knobs": case["knobs"], "broken": broken}
            if case["error"] and not c.get("error") and broken is None:
                broken = ("after %s, which failed in the same reference"
                          " session (%s.log)" % (c["name"], stem))
    return result["config"], results


def run_ours(program, cases, config_path, data, work, name):
    """Renders our side of the cases of one configuration.

    Args:
        program: ocio_parity_render.
        cases: the cases with an "ours" side.
        config_path: the configuration file ($OCIO).
        data: the directory of write_data().
        work: where the case file, log and result go.
        name: their file names' stem.

    Returns:
        {case name: {"status": the OFX status, "missing": the params the
        plug-in lacks, "error": its message, "px": [[r, g, b, a]...]}}.

    Raises:
        harness.CaseError: the program failed.
    """
    lines = []
    for case in cases:
        plugin, params = case["ours"]
        fields = [case["name"], plugin] + ["%s=%s" % kv for kv in params]
        if case.get("mask"):
            fields.append("@mask=" + os.path.join(data, "mask.txt"))
        lines.append("\t".join(fields))
    stem = os.path.join(work, name)
    with open(stem + ".tsv", "w", encoding="utf-8") as f:
        f.write("\n".join(lines) + "\n")
    if os.path.exists(stem + ".json"):
        os.remove(stem + ".json")
    status = harness.run_command(
        harness.wrapped([program, os.path.join(data, "input.txt"),
                         stem + ".tsv", stem + ".json"]),
        stem + ".log", RENDER_TIMEOUT, cwd=data,
        env=dict(os.environ, OCIO=config_path))
    if status != 0 or not os.path.exists(stem + ".json"):
        raise harness.CaseError("%s failed (exit status %d), see %s.log"
                                % (program, status, stem))
    with open(stem + ".json", encoding="utf-8") as f:
        result = json.load(f)
    for case in result.values():
        case["px"] = [[_value(v) for v in p] for p in case["px"]]
    return result


def with_data(case, data):
    """The case with DATA in its knob and param values replaced by data."""

    def sub(value):
        return (value.replace(DATA, data + "/") if isinstance(value, str)
                else value)

    c = dict(case, knobs=[[k, sub(v)] for k, v in case["knobs"]])
    if case.get("ours"):
        plugin, params = case["ours"]
        c["ours"] = (plugin, [(k, sub(v)) for k, v in params])
    return c


class OcioRenderer:
    """Renders every case of a session once, on both sides (conftest.py)."""

    def __init__(self, program, work, cases):
        self.program = program
        self.work = work
        self.cases = cases
        # {case name: (reference, ours or None), or the harness.CaseError of
        # its configuration}
        self._results = None
        self._error = None  # the harness.CaseError that every case raises

    def fail_all(self, error):
        """Makes every case fail with error, a harness.CaseError."""
        self._error = error

    def results(self, case):
        """The reference's and our results of a case.

        Returns:
            (the reference's, ours, or None if the case has no "ours").

        Raises:
            harness.CaseError: the renders of its configuration failed.
        """
        if self._results is None and self._error is None:
            try:
                self._results = self._run()
            except harness.CaseError as ex:
                self._error = ex
        result = self._error or self._results[case["name"]]
        if isinstance(result, harness.CaseError):
            # (a new exception per test: one instance raised again would
            # carry the frames of every earlier test)
            raise type(result)(str(result))
        return result

    def _run(self):
        data = os.path.join(self.work, "data")
        try:
            write_data(data)
        except OSError as ex:
            raise harness.CaseError("cannot write the data: %s" % ex) from ex
        results = {}
        for config in CONFIGS:
            cases = [with_data(c, data) for c in self.cases
                     if c["config"] == config]
            if not cases:
                continue
            try:
                config_file, ref = run_reference(cases, config, data,
                                                 self.work)
                mine = [c for c in cases if c.get("ours")]
                ours = (run_ours(self.program, mine, config_file, data,
                                 self.work, "ours_" + config)
                        if mine else {})
            except harness.ReferenceUnavailable:
                raise
            except harness.CaseError as ex:
                for case in cases:
                    results[case["name"]] = ex
                continue
            for case in cases:
                results[case["name"]] = (ref[case["name"]],
                                         ours.get(case["name"]))
        return results


def source_nan(name, channels):
    """Whether the source pixel name has a NaN in channels ("rgb", "a")."""
    pixel = INPUT[NAMES.index(name)][1]
    return any(math.isnan(pixel[CHANNELS.index(c)]) for c in channels)


def differs(ref, ours, tolerance, nan=False):
    """Whether two values differ beyond tolerance, relative above 1.

    |ref - ours| > tolerance * max(1, |ref|). A NaN differs from every
    value, a NaN included unless nan is true; an infinite value equals only
    the same one; an unwritten value (None) differs.
    """
    if ours is None:
        return True
    if math.isnan(ref) or math.isnan(ours):
        return not (nan and math.isnan(ref) and math.isnan(ours))
    if math.isinf(ref) or math.isinf(ours):
        return ref != ours
    return abs(ref - ours) > tolerance * max(1., abs(ref))


def compare(ref, ours, channels, tolerance, outliers=0,
            outlier_tolerance=None, exclude=(), nan=()):
    """The values of channels that differ beyond tolerance.

    A NaN on both sides passes only at a pixel whose source has a NaN in
    channels (source_nan()), or one of nan; then at least one of its values
    must be NaN on both sides (else nan is stale).

    Args:
        ref: the reference's pixels, [[r, g, b, a]...].
        ours: our pixels, as ref (None for an unwritten value).
        channels: the compared channels ("rgb", "a").
        tolerance: differs()'s tolerance.
        outliers: how many values may differ beyond tolerance, if each is
            within outlier_tolerance (a NaN on one side never is).
        outlier_tolerance: their tolerance (None: no outliers).
        exclude: the names (NAMES) of the pixels left out.
        nan: the names of the other pixels where NaN on both sides passes.

    Returns:
        The descriptions of the values that fail ([] if none does).
    """
    failed, extra = [], []
    for x, (r, o) in enumerate(zip(ref, ours, strict=True)):
        name = NAMES[x]
        if name in exclude:
            continue
        nan_ok = name in nan or source_nan(name, channels)
        both_nan = False
        for c in channels:
            k = CHANNELS.index(c)
            both_nan = both_nan or (o[k] is not None and math.isnan(r[k])
                                    and math.isnan(o[k]))
            if not differs(r[k], o[k], tolerance, nan_ok):
                continue
            where = "%s.%s: reference %.7g, ours %s" % (
                name, c, r[k], "unwritten" if o[k] is None
                else "%.7g" % o[k])
            if (outlier_tolerance is not None
                    and not differs(r[k], o[k], outlier_tolerance, nan_ok)):
                extra.append(where)
            else:
                failed.append(where)
        if name in nan and not both_nan:
            failed.append("%s: in the case's \"nan\", but none of its values"
                          " is NaN on both sides" % name)
    if len(extra) > outliers:
        failed.extend(extra)
    return failed
