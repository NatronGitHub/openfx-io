"""Renders SeGrain and the reference host's Grain, and the grain statistics.

Grain is random, so the two renders are never compared pixel by pixel:
the tests compare the statistics of the grain, the output minus the input,
per channel and per brightness level (openfx-io#653), as SupportExt's
parity/grainstats.py measures and compares them:
- its histogram: the mean in standard deviations, the standard deviation
  (the intensity), and the shape, the quantiles of the grain minus its
  mean divided by its standard deviation;
- its power spectrum: the radial average of the squared modulus of its
  Fourier transform, normalised to a sum of 1. Its centroid, the mean
  spatial frequency, gives the grain size, and the L1 distance between
  two normalised spectra the difference of their shapes. Its integral is
  the variance (Parseval), already compared by the histogram;
- its correlations: between the channels (red and green, red and blue,
  green and blue), and in time, between the grain of a frame and that of
  the frame LAGS later in each channel (1 for flicker, 16 for a repeat
  every 16 frames, which the reference's lattice has at irregularity 0),
  each grainstats.pair_correlation().

Each case (grain_cases.py) renders, for each of its brightness levels, a
flat grey image of that level through SeGrain in openfx's hostDemo and
through the reference's Grain node (one reference process for all the
cases), with the same parameters, at each seed of SEEDS on each side, at
a frame and at the frames LAGS later (hostDemo's frames 0, 1 and 16, the
reference's 1, 2 and 17: both move the noise along z by the frame). The
image is opaque, except in the alpha-mask cases, whose alpha is
alpha_ramp() (read from the same float values on both sides). The seeds
of one side differ only by the sampling of the grain: their largest
difference is the case's sampling spread, which sets its standard
tolerances (grain_cases.py). Both sides scale one grain pattern by the
level, so the levels check that scaling, and the normalised statistics of
one channel and seed are the same at every level (but where the minimum
clamps the grain). Both sides are deterministic for a seed, so the
measured differences don't change from run to run.

The reference runs through SupportExt's parity/refhost.py: $REFHOST_RUN
names a program called as `$REFHOST_RUN SCRIPT.py LOG`, which runs the
script headless in the reference host's Python. hostDemo runs through
harness.run_hostdemo_frames(), with $IO_TEST_WRAPPER.
"""

import itertools
import json
import os

import numpy as np

import grain_cases
import harness  # (puts SupportExt/parity and ofxhost on sys.path)
import grainstats  # pylint: disable=wrong-import-order
from ofxhost import pfm  # pylint: disable=wrong-import-order
import refhost  # pylint: disable=wrong-import-order

PLUGIN = "net.sf.openfx.SeGrain"
# hostDemo's project size (PAL SD), which clips its render window
WIDTH, HEIGHT = 720, 576
# hostDemo's pixel aspect ratio (PAL SD: kPalPixelAspect in openfx's
# HostSupport/examples/hostDemoClipInstance.cpp). SeGrain 2 measures the
# grain width in square pixels, and the reference's Grain ignores the pixel
# aspect ratio: all the cases' renders of a 720x576 format at this PAR (this
# script with the format "720 576 1.0667 GRAIN" and its input files written
# at that PixelAspectRatio) were pixel for pixel those at PAR 1, measured
# with the reference host's current release. So run_segrain() multiplies
# SeGrain's widths by PAR: both sides then have the grain of PAR 1.
PAR = 768. / 720.
# SeGrain's default seed, then others. The reference moves each channel's
# noise along z by frame + (channel + 1) seed, with a period of 16 at
# irregularity 0: no two seeds are equal modulo 8, so that no channel gets
# the same grain at two seeds.
SEEDS = (134., 7., 33., 1000.)
# the lags of the temporal correlations, in frames (each seed is rendered
# at its frame and at these frames after it)
LAGS = (1, 16)
# the first frame of each side: hostDemo's time 0, the reference's frame 1
OFX_FRAME, REF_FRAME = 0, 1
CHANNELS = "rgb"
REFERENCE_TIMEOUT = 3600  # seconds, for all the cases
# the statistics of each check of the tests (measure())
CHECKS = {"histogram": ("mean", "intensity", "shape"),
          "spectrum": ("size", "spectrum"),
          "correlation": ("channels",) + tuple("lag %d" % lag
                                               for lag in LAGS)}
STATISTICS = CHECKS["histogram"] + CHECKS["spectrum"] + CHECKS["correlation"]
# the channel pairs of the "channels" correlation
PAIRS = ((0, 1), (0, 2), (1, 2))
# grainstats.compare()'s tolerances in measure(): no floor and twice the
# sampling spread, the largest difference between two seeds of one side
# (grainstats.sample_spread()). measure() uses compare() only for its
# differences; the tests' verdicts compare them with the cases' tolerances
# (grain_cases.py), not with compare()'s bound.
SPREAD = grainstats.SPREAD_TOLERANCES._replace(
    floors=dict.fromkeys(grainstats.STATISTICS, 0.), standard_errors=2.)


def write_pfm(path, pixels):
    """Writes a PFM file of an array of rows from the bottom: (h, w, 3)
    for a colour file ("PF"), (h, w) for a grey one ("Pf")."""
    pfm.write_pfm(path, pixels[::-1])


def write_exr(path, rgba):
    """Writes a 32-bit float RGBA OpenEXR file of an array of rows.

    Args:
        path: the file (an input of the reference).
        rgba: the pixels, (h, w, 4), rows from the bottom.
    """
    harness.write_exr(path, rgba[::-1])


def alpha_ramp():
    """The alpha of the alpha-mask cases' inputs, (HEIGHT, WIDTH) float32.

    It goes from -0.5 to 1.5 along x (at the pixel centres), the same in
    every row, so that the mask, the alpha clamped to [0, 1], is 0 on the
    first quarter of the image, a ramp on the middle half, and 1 on the
    last quarter.
    """
    x = (np.arange(WIDTH) + .5) / WIDTH
    return np.broadcast_to((2. * x - .5).astype(np.float32),
                           (HEIGHT, WIDTH)).copy()


def _sources(case, case_dir, level):
    """The input files of a level of a case, written if needed.

    Returns:
        (the PFM input of hostDemo's Source, file:...; the OpenEXR input of
        the reference, or None for a flat opaque image, its Constant).
    """
    source = os.path.join(case_dir, "in_%g.pfm" % level)
    if not os.path.exists(source):
        write_pfm(source, np.full((HEIGHT, WIDTH, 3), level, np.float32))
    if not case.get("alpha"):
        return source, None
    alpha = os.path.join(case_dir, "in_alpha.pfm")
    if not os.path.exists(alpha):
        write_pfm(alpha, alpha_ramp())
    reference = os.path.join(case_dir, "in_%g.exr" % level)
    if not os.path.exists(reference):
        write_exr(reference, np.dstack(
            [np.full((HEIGHT, WIDTH, 3), level, np.float32), alpha_ramp()]))
    return "%s+%s" % (source, alpha), reference


def statistics(outputs, level):
    """The grain statistics of the renders of a flat image of level.

    Args:
        outputs: the renders of a frame and of the frames LAGS later, each
            an array of rows (h, w, 3 or more).
        level: the grey level of the input.

    Returns:
        {channel: grainstats.grain_statistics() of its grain in the first
        frame, "correlation": {"channels": the correlations of PAIRS in the
        first frame, "lag <n>": the correlation of each channel's grain
        with its grain n frames later}}.

    Raises:
        harness.CaseError: a render has a NaN or an infinite value (it
            would make every statistic NaN, and a NaN never compares as
            larger than a tolerance). grainstats.grain_statistics() and
            pair_correlation() refuse one too, with a ValueError; this
            check makes it the case's error, with the count of such
            values, before either runs.
    """
    grains = []
    for output in outputs:
        rgb = output[..., :len(CHANNELS)].astype(np.float64)
        if not np.isfinite(rgb).all():
            raise harness.CaseError("%d pixel values are not finite"
                                    % int((~np.isfinite(rgb)).sum()))
        grains.append(rgb - level)
    first = grains[0]
    stats = {}
    for c, name in enumerate(CHANNELS):
        stats[name] = grainstats.grain_statistics(first[..., c])
    correlation = {"channels": [
        grainstats.pair_correlation(first[..., i], first[..., j])
        for i, j in PAIRS]}
    for lag, later in zip(LAGS, grains[1:]):
        correlation["lag %d" % lag] = [
            grainstats.pair_correlation(first[..., c], later[..., c])
            for c in range(len(CHANNELS))]
    stats["correlation"] = correlation
    return stats


def run_segrain(hostdemo, plugin_path, case, level, seed, case_dir):
    """Renders a flat image of level through SeGrain in hostDemo.

    It renders OFX_FRAME and the frames LAGS after it, in one run.

    Args:
        hostdemo: openfx's hostDemo.
        plugin_path: the directory of IO.ofx.bundle.
        case: the case (grain_cases.py), whose "ofx" params are set.
        level: the grey level of the input.
        seed: SeGrain's seed.
        case_dir: the directory of the case.

    Returns:
        The output of each frame, arrays of rows from the bottom (HEIGHT,
        WIDTH, 3).

    Raises:
        harness.CaseError: hostDemo failed, or rendered another size.
    """
    source, _ = _sources(case, case_dir, level)
    params = dict(case["ofx"], grainSeed="%g" % seed)
    for name, value in list(params.items()):
        if name.startswith("grainSize") and name != "grainSizeAll":
            if "," not in value:
                raise harness.CaseError("%s: %s=%s is not a width,height"
                                        % (case["name"], name, value))
            width, height = value.split(",")
            params[name] = "%.17g,%s" % (float(width) * PAR, height)
    args = ["-p", PLUGIN, "-c", "filter", "--views=main",
            "-i", "Source=file:%s" % source, "-i", "Mask=none"]
    for item in sorted(params.items()):
        args += ["-s", "%s=%s" % item]
    frames = (OFX_FRAME,) + tuple(OFX_FRAME + lag for lag in LAGS)
    outputs = harness.run_hostdemo_frames(hostdemo, plugin_path, args,
                                          "ofx_%g_%g" % (level, seed),
                                          case_dir, frames)
    renders = []
    for output in outputs:
        if output is None:
            raise harness.CaseError("SeGrain rendered nothing, in %s"
                                    % case_dir)
        pixels = harness.read_pfm(os.path.join(case_dir, output["files"][0]))
        if pixels.shape[:2] != (HEIGHT, WIDTH):
            raise harness.CaseError("SeGrain rendered %dx%d, not %dx%d"
                                    % (pixels.shape[1], pixels.shape[0],
                                       WIDTH, HEIGHT))
        renders.append(pixels)
    return renders


# The script of the reference: for each case, the Grain node with the case's
# knobs, on a Constant of each level (or, in the alpha-mask cases, a Read
# node of its input file), at each seed and frame, written by a Write node
# (32-bit float OpenEXR). Its config is written into the script, so that it
# takes no argument, and every case runs in the same four nodes: a
# Non-Commercial session allows only 10 node objects, and a deleted node
# still counts.
# Every case sets the same knobs (grain_cases._case()), so none keeps the
# value of the case before.
REFERENCE_SCRIPT = """\
import nuke

cfg = %r
nuke.addFormat("%%d %%d 1 GRAIN" %% (cfg["w"], cfg["h"]))
nuke.root()["format"].setValue("GRAIN")
constant = nuke.nodes.Constant(format="GRAIN")
read = None
grain = nuke.nodes.Grain2(inputs=[constant])
write = nuke.nodes.Write(file_type="exr", datatype="32 bit float", raw=True,
                         channels="rgba", inputs=[grain])
for case in cfg["cases"]:
    for knob, value in sorted(case["knobs"].items()):
        grain[knob].setValue(value)
    for level, source in zip(case["levels"], case["sources"]):
        if source:
            if read is None:
                read = nuke.nodes.Read(raw=True)
            read["file"].setValue(source)
            grain.setInput(0, read)
        else:
            constant["color"].setValue([level, level, level, 1.])
            grain.setInput(0, constant)
        for seed in cfg["seeds"]:
            grain["seed"].setValue(seed)
            for frame in cfg["frames"]:
                write["file"].setValue(case["files"] %% (level, seed, frame))
                nuke.execute(write, frame, frame)
print("DONE")
"""


def _case_dir(case, work):
    """The work directory of a case, in work (made if needed)."""
    case_dir = os.path.join(work, harness.case_slug(case))
    os.makedirs(case_dir, exist_ok=True)
    return case_dir


def run_reference(cases, work):
    """Renders every level and seed of the cases with the reference's Grain.

    Args:
        cases: the cases (grain_cases.py), whose "ref" knobs are set.
        work: the work directory (the script, its log, and a directory per
            case for the images).

    Returns:
        {case name: {(level, seed): the outputs of REF_FRAME and of the
        frames LAGS after it, arrays of rows from the bottom (HEIGHT, WIDTH,
        3)}}.

    Raises:
        harness.CaseError: the reference failed.
        ValueError: the cases don't all set the same knobs.
    """
    if len({frozenset(case["ref"]) for case in cases}) > 1:
        raise ValueError("the cases set different knobs of the reference's"
                         " Grain node, which they share")
    frames = (REF_FRAME,) + tuple(REF_FRAME + lag for lag in LAGS)
    config = []
    for case in cases:
        case_dir = _case_dir(case, work)
        files = os.path.join(case_dir, "ref_%g_%g_%d.exr")
        # the reference's input file of each level, or None (a Constant)
        sources = []
        for level in case["levels"]:
            sources.append(_sources(case, case_dir, level)[1])
            for seed in SEEDS:
                for frame in frames:
                    if os.path.exists(files % (level, seed, frame)):
                        os.remove(files % (level, seed, frame))
        config.append({"knobs": case["ref"], "levels": list(case["levels"]),
                       "files": files, "sources": sources})
    script = os.path.join(work, "ref_grain.py")
    with open(script, "w") as f:
        f.write(REFERENCE_SCRIPT % {"w": WIDTH, "h": HEIGHT,
                                    "seeds": list(SEEDS),
                                    "frames": list(frames),
                                    "cases": config})
    log = os.path.join(work, "ref_grain.log")
    try:
        status = refhost.run(script, log, REFERENCE_TIMEOUT)
    except refhost.RefhostError as ex:
        raise harness.CaseError(str(ex)) from ex
    done = False
    if os.path.exists(log):
        with open(log, encoding="utf-8", errors="replace") as f:
            done = "DONE" in f.read()
    if status != 0 or not done:
        raise harness.CaseError("the reference failed (exit status %d), see"
                                " %s" % (status, log))
    renders = {}
    for case, cfg in zip(cases, config):
        renders[case["name"]] = {}
        for level in case["levels"]:
            for seed in SEEDS:
                outputs = []
                for frame in frames:
                    image = harness.read_exr(cfg["files"]
                                             % (level, seed, frame))
                    if image.bounds != (0, 0, WIDTH, HEIGHT):
                        raise harness.CaseError(
                            "the reference rendered the bounds %r, not %r"
                            % (image.bounds, (0, 0, WIDTH, HEIGHT)))
                    outputs.append(image.pixels[..., :3])
                renders[case["name"]][level, seed] = outputs
    return renders


def run_case(hostdemo, plugin_path, case, ref, work):
    """Renders a case with SeGrain and measures both sides' statistics.

    Args:
        hostdemo: openfx's hostDemo.
        plugin_path: the directory of IO.ofx.bundle.
        case: the case (grain_cases.py).
        ref: the reference's renders of the case (run_reference()[name]).
        work: the work directory.

    Returns:
        {"ref" or "ofx": {level: [statistics() of each seed of SEEDS]}}.
    """
    case_dir = _case_dir(case, work)
    stats = {"ref": {}, "ofx": {}}
    for level in case["levels"]:
        stats["ref"][level] = [statistics(ref[level, s], level)
                               for s in SEEDS]
        stats["ofx"][level] = [
            statistics(run_segrain(hostdemo, plugin_path, case, level, s,
                                   case_dir), level)
            for s in SEEDS]
    with open(os.path.join(case_dir, "statistics.json"), "w") as f:
        json.dump({side: {"%g" % k: v for k, v in levels.items()}
                   for side, levels in stats.items()}, f, indent=1)
    return stats


def measure(stats, check):
    """The worst differences of the statistics of a check, over a case.

    Each channel and level compares the seed s of the reference with the
    seed s of SeGrain (grainstats.compare(), paired, with SPREAD), one pair
    at a time, for the worst difference and its seed; the spread is
    grainstats.sample_spread() of all the seeds of both sides.

    Args:
        stats: run_case()'s statistics of the case.
        check: a key of CHECKS.

    Returns:
        (worst, spread): worst is {statistic: (the worst difference between
        the sides, where)}, over the channels, the levels and the seeds;
        spread is {statistic: the worst difference between two seeds of one
        side}, the sampling spread. Grain is flat for a standard deviation
        below grainstats.FLAT (1e-9): a flat sample differs by inf from one
        with grain, and makes the spread 0; where neither has grain, only
        the mean is compared, in absolute value.
    """
    if check == "correlation":
        return _measure_correlation(stats)
    worst = {k: (0., "nowhere") for k in CHECKS[check]}
    spread = dict.fromkeys(CHECKS[check], 0.)
    for level, ref_seeds in stats["ref"].items():
        ofx_seeds = stats["ofx"][level]
        for c in CHANNELS:
            ref = [s[c] for s in ref_seeds]
            ofx = [s[c] for s in ofx_seeds]
            # one seed pair at a time, for where the worst is: with one
            # sample a side, the difference is that pair's
            for seed, r, o in zip(SEEDS, ref, ofx):
                for result in grainstats.compare([r], [o], SPREAD,
                                                 CHECKS[check], paired=True):
                    k = result.statistic
                    # (compare() returns only the mean where neither side
                    # has grain, which the spectrum check doesn't have)
                    if k in worst and result.difference > worst[k][0]:
                        worst[k] = (result.difference,
                                    "%s at level %g, seed %g"
                                    % (c, level, seed))
            # all the seeds, for the spread
            for k in CHECKS[check]:
                spread[k] = max(spread[k],
                                grainstats.sample_spread((ref, ofx), k))
    return worst, spread


def _correlation_names():
    """{statistic: the names of its values} of CHECKS["correlation"]."""
    names = {"channels": [CHANNELS[i] + CHANNELS[j] for i, j in PAIRS]}
    for lag in LAGS:
        names["lag %d" % lag] = list(CHANNELS)
    return names


def _measure_correlation(stats):
    """measure() of the correlations: their absolute differences.

    Each level compares each correlation of the seed s of the reference
    with that of the seed s of SeGrain; the spread of a correlation is the
    largest difference between two seeds of one side.
    """
    names = _correlation_names()
    worst = {k: (0., "nowhere") for k in CHECKS["correlation"]}
    spread = dict.fromkeys(CHECKS["correlation"], 0.)
    for level, ref_seeds in stats["ref"].items():
        ofx_seeds = stats["ofx"][level]
        for k in CHECKS["correlation"]:
            ref = [s["correlation"][k] for s in ref_seeds]
            ofx = [s["correlation"][k] for s in ofx_seeds]
            for seed, r, o in zip(SEEDS, ref, ofx):
                for name, a, b in zip(names[k], r, o):
                    if abs(a - b) > worst[k][0]:
                        worst[k] = (abs(a - b),
                                    "%s at level %g, seed %g (reference"
                                    " %.3f, SeGrain %.3f)"
                                    % (name, level, seed, a, b))
            for side in (ref, ofx):
                for a, b in itertools.combinations(side, 2):
                    spread[k] = max(spread[k], max(
                        abs(x - y) for x, y in zip(a, b)))
    return worst, spread


def own_worst(stats, statistic):
    """SeGrain's largest absolute value of a correlation, over a case.

    Args:
        stats: run_case()'s statistics of the case.
        statistic: a statistic of CHECKS["correlation"].

    Returns:
        (the largest absolute value of SeGrain's correlation, where), over
        the channels (or channel pairs), the levels and the seeds.
    """
    names = _correlation_names()[statistic]
    worst = (0., "nowhere")
    for level, seeds in stats["ofx"].items():
        for seed, s in zip(SEEDS, seeds):
            for name, value in zip(names, s["correlation"][statistic]):
                if abs(value) > worst[0]:
                    worst = (abs(value), "%s at level %g, seed %g"
                             % (name, level, seed))
    return worst


class GrainRenderer:
    """Renders the cases of one session: the reference once, for them all."""

    def __init__(self, hostdemo, plugin_path, work):
        self.hostdemo = hostdemo
        self.plugin_path = plugin_path
        self.work = work
        # the reference's renders (grain.run_reference()), or its CaseError
        self._reference = None
        # case name -> run_case()'s result, or its CaseError
        self._results = {}

    def statistics(self, case):
        """run_case()'s statistics of a case.

        Raises:
            harness.CaseError: the case could not be run (also for the next
                tests of the case, without running it again).
        """
        if self._reference is None:
            try:
                self._reference = run_reference(grain_cases.CASES, self.work)
            except harness.CaseError as ex:
                self._reference = ex
        if isinstance(self._reference, harness.CaseError):
            raise self._reference
        name = case["name"]
        if name not in self._results:
            try:
                self._results[name] = run_case(
                    self.hostdemo, self.plugin_path, case,
                    self._reference[name], self.work)
            except harness.CaseError as ex:
                self._results[name] = ex
        result = self._results[name]
        if isinstance(result, harness.CaseError):
            raise result
        return result
