"""Renders SeGrain and the reference host's Grain, and the grain statistics.

Grain is random, so the two renders are never compared pixel by pixel:
the tests compare the statistics of the grain, the output minus the input,
per channel and per brightness level (openfx-io#653):
- its histogram: the mean and the standard deviation (the intensity), and
  the shape, the quantiles of the grain divided by its standard deviation;
- its power spectrum: the radial average of the squared modulus of its
  Fourier transform, normalised to a sum of 1. Its centroid, the mean
  spatial frequency, gives the grain size, and the L1 distance between
  two normalised spectra the difference of their shapes. Its integral is
  the variance (Parseval), already compared by the histogram.

Each case (grain_cases.py) renders, for each of its brightness levels, a
flat grey image of that level through SeGrain in openfx's hostDemo and
through the reference's Grain node (one reference process for all the
cases), with the same parameters, at each seed of SEEDS on each side. The
seeds of one side differ only by the sampling of the grain: their largest
difference is the case's sampling spread, which sets its standard
tolerances (grain_cases.py). Both sides scale one grain pattern by the
level, so the levels check that scaling, and the normalised statistics of
one channel and seed are the same at every level (but where the minimum
clamps the grain). Both sides are deterministic for a seed, so the
measured differences don't change from run to run.

The reference runs through SupportExt's parity/refhost.py: $REFHOST_RUN
names a program called as `$REFHOST_RUN SCRIPT.py LOG`, which runs the
script headless in the reference host's Python. hostDemo runs through
harness.run_hostdemo(), with $IO_TEST_WRAPPER.
"""

import json
import math
import os
import sys

import numpy as np

import grain_cases
import harness

sys.path.insert(0, os.path.join(
    os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(
        __file__)))), "SupportExt", "parity"))
import refhost  # noqa: E402  pylint: disable=wrong-import-position

PLUGIN = "net.sf.openfx.SeGrain"
# hostDemo's project size (PAL SD), which clips its render window
WIDTH, HEIGHT = 720, 576
SEEDS = (134., 7., 31., 1000.)  # SeGrain's default seed, then others
CHANNELS = "rgb"
# the ranks of the shape quantiles
RANKS = (.01, .05, .1, .25, .5, .75, .9, .95, .99)
# the radial frequency bins of the power spectrum, in cycles per pixel
SPECTRUM_BINS = np.linspace(0., .5, 33)
REFERENCE_TIMEOUT = 1200  # seconds, for all the cases
# the statistics of each check of the tests (deviations())
CHECKS = {"histogram": ("mean", "intensity", "shape"),
          "spectrum": ("size", "spectrum")}
STATISTICS = CHECKS["histogram"] + CHECKS["spectrum"]


def write_pfm(path, rgb):
    """Writes a colour PFM file of an array of rows from the bottom."""
    height, width, _ = rgb.shape
    with open(path, "wb") as f:
        f.write(b"PF\n%d %d\n-1\n" % (width, height))
        f.write(np.ascontiguousarray(rgb, "<f4").tobytes())


def grain_histogram(values):
    """The histogram statistics of one channel of grain.

    Args:
        values: the grain, an array.

    Returns:
        {"mean", "sigma", "quantiles"}: the quantiles at RANKS of the grain
        minus its mean, divided by sigma (0 for a zero sigma).
    """
    mean = float(values.mean())
    sigma = float(values.std())
    q = np.quantile(values, RANKS) - mean
    if sigma:
        q = q / sigma
    else:
        q = np.zeros_like(q)
    return {"mean": mean, "sigma": sigma, "quantiles": [float(v) for v in q]}


def grain_spectrum(values):
    """The normalised radial power spectrum of one channel of grain.

    Args:
        values: the grain, a 2D array.

    Returns:
        {"centroid", "spectrum"}: the mean radial frequency, in cycles per
        pixel, weighted by the power, and the power in each
        SPECTRUM_BINS ring, normalised to a sum of 1 (all 0 for a flat
        grain). The frequencies above 0.5 (the corners) are left out.
    """
    power = np.abs(np.fft.fft2(values - values.mean())) ** 2
    fy = np.fft.fftfreq(values.shape[0])[:, None]
    fx = np.fft.fftfreq(values.shape[1])[None, :]
    radius = np.hypot(fx, fy)
    inside = radius < SPECTRUM_BINS[-1]
    rings, _ = np.histogram(radius[inside], SPECTRUM_BINS,
                            weights=power[inside])
    total = float(rings.sum())
    if not total:
        return {"centroid": 0., "spectrum": [0.] * len(rings)}
    centroid = float((radius[inside] * power[inside]).sum()) / total
    return {"centroid": centroid,
            "spectrum": [float(v) for v in rings / total]}


def statistics(output, level):
    """The grain statistics of a render of a flat image of level.

    Args:
        output: the render, an array of rows (h, w, 3 or more).
        level: the grey level of the input.

    Returns:
        {channel: dict(grain_histogram(), **grain_spectrum())}.

    Raises:
        harness.CaseError: the render has a NaN or an infinite value (it
            would make every statistic NaN, and a NaN never compares as
            larger than a tolerance).
    """
    rgb = output[..., :len(CHANNELS)].astype(np.float64)
    if not np.isfinite(rgb).all():
        raise harness.CaseError("%d pixel values are not finite"
                                % int((~np.isfinite(rgb)).sum()))
    stats = {}
    for c, name in enumerate(CHANNELS):
        values = rgb[..., c] - level
        stats[name] = dict(grain_histogram(values), **grain_spectrum(values))
    return stats


def deviations(ref, ofx):
    """The differences between the statistics of a channel and level.

    Args:
        ref: the reference's statistics (statistics()[channel]).
        ofx: SeGrain's.

    Returns:
        {statistic: difference} for each of STATISTICS: inf for all where
        one side has grain and the other none, 0 for all but the mean (in
        absolute value) where neither has.
    """
    if not ref["sigma"] and not ofx["sigma"]:
        differences = dict.fromkeys(STATISTICS, 0.)
        differences["mean"] = abs(ofx["mean"] - ref["mean"])
        return differences
    if not ref["sigma"] or not ofx["sigma"]:
        return dict.fromkeys(STATISTICS, math.inf)
    return {
        "mean": abs(ofx["mean"] - ref["mean"]) / ref["sigma"],
        "intensity": abs(math.log(ofx["sigma"] / ref["sigma"])),
        "shape": max(abs(a - b) for a, b in zip(ofx["quantiles"],
                                                ref["quantiles"])),
        "size": abs(math.log(ofx["centroid"] / ref["centroid"])),
        "spectrum": sum(abs(a - b) for a, b in zip(ofx["spectrum"],
                                                   ref["spectrum"])),
    }


def run_segrain(hostdemo, plugin_path, case, level, seed, case_dir):
    """Renders a flat image of level through SeGrain in hostDemo.

    Args:
        hostdemo: openfx's hostDemo.
        plugin_path: the directory of IO.ofx.bundle.
        case: the case (grain_cases.py), whose "ofx" params are set.
        level: the grey level of the input.
        seed: SeGrain's seed.
        case_dir: the directory of the case.

    Returns:
        The output, an array of rows from the bottom (HEIGHT, WIDTH, 3).

    Raises:
        harness.CaseError: hostDemo failed, or rendered another size.
    """
    source = os.path.join(case_dir, "in_%g.pfm" % level)
    if not os.path.exists(source):
        write_pfm(source, np.full((HEIGHT, WIDTH, 3), level, np.float32))
    params = dict(case["ofx"], grainSeed="%g" % seed)
    args = ["-p", PLUGIN, "-c", "filter", "--views=main",
            "-i", "Source=file:%s" % source, "-i", "Mask=none"]
    for item in sorted(params.items()):
        args += ["-s", "%s=%s" % item]
    output = harness.run_hostdemo(hostdemo, plugin_path, args,
                                  "ofx_%g_%g" % (level, seed), case_dir)
    if output is None:
        raise harness.CaseError("SeGrain rendered nothing, in %s" % case_dir)
    pixels = harness.read_pfm(os.path.join(case_dir, output["files"][0]))
    if pixels.shape[:2] != (HEIGHT, WIDTH):
        raise harness.CaseError("SeGrain rendered %dx%d, not %dx%d"
                                % (pixels.shape[1], pixels.shape[0], WIDTH,
                                   HEIGHT))
    return pixels


# The script of the reference: for each case, the Grain node with the case's
# knobs, on a Constant of each level, at each seed, written by a Write node
# (32-bit float OpenEXR). Its config is written into the script, so that it
# takes no argument, and every case runs in the same three nodes: a
# Non-Commercial session allows only 10 node objects, and a deleted node
# still counts. Every case sets the same knobs (grain_cases._case()), so
# none keeps the value of the case before.
REFERENCE_SCRIPT = """\
import nuke

cfg = %r
nuke.addFormat("%%d %%d 1 GRAIN" %% (cfg["w"], cfg["h"]))
nuke.root()["format"].setValue("GRAIN")
constant = nuke.nodes.Constant(format="GRAIN")
grain = nuke.nodes.Grain2(inputs=[constant])
write = nuke.nodes.Write(file_type="exr", datatype="32 bit float", raw=True,
                         channels="rgba", inputs=[grain])
for case in cfg["cases"]:
    for knob, value in sorted(case["knobs"].items()):
        grain[knob].setValue(value)
    for level in case["levels"]:
        constant["color"].setValue([level, level, level, 1.])
        for seed in cfg["seeds"]:
            grain["seed"].setValue(seed)
            write["file"].setValue(case["files"] %% (level, seed))
            nuke.execute(write, 1, 1)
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
        {case name: {(level, seed): the output, an array of rows from the
        bottom (HEIGHT, WIDTH, 3)}}.

    Raises:
        harness.CaseError: the reference failed.
        ValueError: the cases don't all set the same knobs.
    """
    if len({frozenset(case["ref"]) for case in cases}) > 1:
        raise ValueError("the cases set different knobs of the reference's"
                         " Grain node, which they share")
    config = []
    for case in cases:
        files = os.path.join(_case_dir(case, work), "ref_%g_%g.exr")
        for level in case["levels"]:
            for seed in SEEDS:
                if os.path.exists(files % (level, seed)):
                    os.remove(files % (level, seed))
        config.append({"knobs": case["ref"], "levels": list(case["levels"]),
                       "files": files})
    script = os.path.join(work, "ref_grain.py")
    with open(script, "w") as f:
        f.write(REFERENCE_SCRIPT % {"w": WIDTH, "h": HEIGHT,
                                    "seeds": list(SEEDS), "cases": config})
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
                image = harness.read_exr(cfg["files"] % (level, seed))
                if image.bounds != (0, 0, WIDTH, HEIGHT):
                    raise harness.CaseError(
                        "the reference rendered the bounds %r, not %r"
                        % (image.bounds, (0, 0, WIDTH, HEIGHT)))
                renders[case["name"]][level, seed] = image.pixels[..., :3]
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

    Args:
        stats: run_case()'s statistics of the case.
        check: a key of CHECKS.

    Returns:
        (worst, spread): worst is {statistic: (the worst difference between
        the sides, where)}, over the channels, the levels and the seeds (the
        seed s of the reference with the seed s of SeGrain); spread is
        {statistic: the worst difference between two seeds of one side},
        the sampling spread.
    """
    worst = {k: (0., "nowhere") for k in CHECKS[check]}
    spread = dict.fromkeys(CHECKS[check], 0.)
    for level, ref_seeds in stats["ref"].items():
        ofx_seeds = stats["ofx"][level]
        for c in CHANNELS:
            for seed, ref, ofx in zip(SEEDS, ref_seeds, ofx_seeds):
                d = deviations(ref[c], ofx[c])
                for k in CHECKS[check]:
                    if d[k] > worst[k][0]:
                        worst[k] = (d[k], "%s at level %g, seed %g"
                                    % (c, level, seed))
            for side in (ref_seeds, ofx_seeds):
                for i, first in enumerate(side):
                    for second in side[i + 1:]:
                        d = deviations(first[c], second[c])
                        for k in CHECKS[check]:
                            spread[k] = max(spread[k], d[k])
    return worst, spread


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
