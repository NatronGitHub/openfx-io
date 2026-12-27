#!/usr/bin/env python3
"""Fits SeGrain's presets to the reference host's Grain node (#653).

SeGrain and the Grain node that its presets come from compute the same
grain, max(minimum, v + F (v m + b)), for a pixel value v, an intensity m
and a black b, but with different noises F: SeGrain uses SeExpr's FBM,
weaker and finer for the same size and intensity. So a preset copied as it
is gives other grain. This script renders each preset (and, with --cases,
each parity case) with the reference's Grain node, at its original
values, and fits SeGrain's sizes and intensities to the render with
SupportExt's grain fit (parity/grainfit.py, the numpy twin of
ofxsGrainFit.h; its method is in SupportExt's doc/film-grain.md):
- the sample: flat grey images of each level of LEVELS, at each seed of
  SEEDS (each rendered at frame 1), WIDTH x HEIGHT pixels, with Minimum -1
  so that no pixel is clamped (the grain is the same), measured level by
  level against the flat source, at the lags 1 to MAX_LAG;
- the model: SeGrain's noise on each channel's plane, SeExpr 2.11's
  FBM<3,1,false> (2 octaves, lacunarity 2, gain 0.5, the point moved by
  1234 between the octaves; a numpy port of its SeNoise.cpp with its
  gradient table, read from SeNoiseTables.h), at Rx(-a) Ry(-a) (X, Y, z),
  a = 45 irregularity degrees, z = 1 + (channel + 1) 134 + irregularity / 2
  (frame 1, SeGrain's default seed), no mix (Correlation 0; a preset with
  a Correlation, CORRELATIONS, gets its intensities divided by
  correlation_factor()), the black fixed at 0 (a preset has none);
- the fit: per channel, the size along x and y, the intensity, and a
  Gaussian blur of the grain (one for the three channels, 0 unless the
  sample identifies it), with the fit's flags. SeGrain has no blur: where
  the fit identifies one (a parity case whose grain the model fits less
  well), SeGrain's values are those of the fit without a blur, and the
  blur is reported.
The irregularity is not fitted (the fit uses the model's planes, at the
preset's irregularity). SeGrain's size is the geometric mean of the sizes
fitted along x and y. They differ: on SeGrain's planes, the reference's
grain fits wider along x than along y, by 10 % at irregularity 0.6 (Kodak
5248's red: x 3.553, y 3.227), 6 % at irregularity 0 and 14 % at 0.3 (the
large grain), but 24 % narrower at irregularity 2 (x 3.241, y 4.259). An
anisotropy whose sign flips with the irregularity comes from the
reference's noise lattice and plane, not from its grain, so SeGrain's
presets don't copy it (one size per channel, the same along x and y). A
channel that the fit flags below its limit (finer than the noise lets it
identify: its fitted sizes are then about 1.2 pixels) gets the smaller of
its original size and that geometric mean: in every preset, its original
size, a grain finer than the pixel grid, as the reference's.

Usage (from the repository root):
    REFHOST_RUN=... python3 tools/segrain_presets.py --work DIR
        [--tables DIR/SeNoiseTables.h] [--cases] [--reuse]
renders the reference into DIR (through SupportExt's parity/refhost.py:
$REFHOST_RUN names a program called as `$REFHOST_RUN SCRIPT.py LOG`, which
runs the script headless in the reference host's Python; a program with a
timeout of its own must allow REFERENCE_TIMEOUT), fits, and
prints the fitted presets as the rows of SeGrain.cpp's gPresets table,
then, with --cases, the sizes and intensity factors of the parity tests'
cases (the presets, then the others) as the lines of
tests/nuke/grain_cases.py's _FITTED. The fit of each channel (sizes along
x and y, the below-limit flags, the blur, its evidence and flags, the
residual) goes to stderr, and all of it to DIR/fit.json. --reuse keeps the
reference's renders already in DIR. It needs numpy and OpenImageIO's
Python module; the renders take about 2.6 GB, the whole run under 2
minutes.
"""

import argparse
import dataclasses
import json
import math
import os
import re
import sys

import numpy as np
import OpenImageIO as oiio

sys.path.insert(0, os.path.join(
    os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
    "SupportExt", "parity"))
import grainfit  # noqa: E402  pylint: disable=wrong-import-position  # pyright: ignore[reportMissingImports]
import refhost  # noqa: E402  pylint: disable=wrong-import-position  # pyright: ignore[reportMissingImports]

DESCRIPTION = "Fits SeGrain's presets to the reference host's Grain node."

# The original presets, in the reference Grain's units: name, sizes,
# irregularities, intensities, and the hint of the menu entry. A copy of
# SeGrain.cpp's gReferenceGrainPresets: keep the two equal. The first 6 are
# the presets of the reference's Grain2.gizmo; all 11 are those of Chad
# Buehler's Grain_CB gizmo, version 2.5 (a third party's copy, with no
# licence, of its Grain_CB_presets.txt, whose numeric values only are taken:
# https://github.com/throb/vfxpipe/tree/e5462dc3e56d9c21905b46939245946345f4ace3/nuke/gizmos/Draw),
# which uses Grain2's size and intensity but another noise, without
# Grain2's rotation: its last 5 are rendered here by Grain2 as they are
# (gReferenceGrainPresets' comment has the details). Its colorCorr column,
# 0 in every row, is not copied (version 1's presets set no Correlation).
PRESETS = (
    ("Kodak 5248", (3.30, 2.90, 2.50), (0.60, 0.60, 0.60), (0.42, 0.46, 0.85)),
    ("Kodak 5279", (2.70, 2.60, 2.40), (1.00, 0.76, 0.65), (0.37, 0.60, 1.65)),
    ("Kodak FX214", (1.87, 2.60, 2.44), (1.00, 0.76, 0.79),
     (0.41, 0.60, 1.80)),
    ("Kodak GT5274", (0.04, 0.10, 0.90), (0.90, 0.76, 0.81),
     (0.49, 0.50, 1.55)),
    ("Kodak 5217", (0.23, 1.20, 1.40), (0.60, 0.86, 0.60), (0.48, 0.42, 0.87)),
    ("Kodak 5218", (0.10, 1.60, 1.91), (0.60, 0.86, 0.73), (0.38, 0.17, 0.87)),
    ("Kodak 5219", (1.20, 1.40, 1.30), (1.20, 0.60, 0.90), (0.37, 0.31, 0.85)),
    ("Kodak 5201", (0.10, 1.00, 1.00), (0.60, 0.86, 0.73), (0.20, 0.24, 0.47)),
    ("Kodak 5213", (0.60, 0.80, 1.00), (0.70, 1.00, 0.30), (0.34, 0.38, 0.85),
     "Combine with Blur(R,size=1), Blur(G,size=1), Blur(B,size=1.1)"),
    ("Kodak 5245", (1.50, 1.00, 1.30), (0.60, 0.86, 3.43), (0.08, 0.12, 0.32),
     "Combine with Blur(G,size=1.2), Blur(B,size=1.15)"),
    ("Digital Noise", (1.70, 1.70, 1.70), (0.30, 0.30, 0.30),
     (0.15, 0.15, 0.15)),
)
# The Correlation of SeGrain 2's presets (0 for the others): Grain_CB's
# Digital Noise gangs the seeds of the three channels, the same grain in
# red, green and blue (gReferenceGrainPresets' comment). At Correlation 1,
# the three channels get the same grain only with the same intensity: such
# a preset gets the mean of its fitted intensities.
CORRELATIONS = {"Digital Noise": 1.}
# The weights of SeGrain's Correlation mix (SeGrain.cpp's kRec709)
REC709 = (0.2126, 0.7152, 0.0722)


def distinct_offsets(seeds, frame=1.):
    """Returns whether every channel's z offsets are distinct over seeds.

    A channel's z offset is frame + (channel + 1) seed, modulo
    REFERENCE_Z_PERIOD. Two seeds with the same offset render the same
    grain in that channel at irregularity 0.

    Args:
        seeds: the seeds of the presets.
        frame: the frame at which the offsets are compared.

    Returns:
        True if, in each of the three channels, no two seeds have the same
        z offset.
    """
    for k in (1, 2, 3):
        offsets = {(frame + k * seed) % REFERENCE_Z_PERIOD for seed in seeds}
        if len(offsets) != len(seeds):
            return False
    return True


def correlation_factor(correlation, channel):
    """Returns the standard deviation of a channel's grain at a Correlation.

    It is in units of the channel's own noise. SeGrain mixes the channel's
    noise n_c with the Rec. 709 luminance of the three,
    (1 - k) n_c + k sum(w_i n_i), whose noises are independent and, in a
    preset, of about the same strength.

    Args:
        correlation: SeGrain's Correlation, k, from 0 to 1.
        channel: the channel, 0 (red), 1 (green) or 2 (blue).

    Returns:
        The standard deviation of the mix, for noises of standard
        deviation 1.
    """
    own = 1. - correlation + correlation * REC709[channel]
    others = sum((correlation * w) ** 2
                 for i, w in enumerate(REC709) if i != channel)
    return math.sqrt(own * own + others)


def _cpp_double(value):
    """A double as the C++ tables write it: 1. for 1, 0.5 for 0.5."""
    text = "%g" % value
    return text if "." in text or "e" in text else text + "."


# The parity tests' cases that are not presets (tests/nuke/grain_cases.py;
# its "black" and "minimum" cases have the params of Kodak 5248): name,
# sizes, irregularities, intensities
CASES = (
    ("large grain", (10., 10., 10.), (.3, .3, .3), (.5, .5, .5)),
    ("irregularity 0", PRESETS[0][1], (0., 0., 0.), PRESETS[0][3]),
    ("irregularity 2", PRESETS[0][1], (2., 2., 2.), PRESETS[0][3]),
)
# The sample: 8 seeds of 1920x1080 pixels per entry, the largest image that
# the reference host's non-commercial mode renders, at one level. With Black
# 0 and Minimum -1, the grain at a level is that level times one pattern of
# the seed, so other levels add nothing: the seeds make the sample. The
# reference moves each channel's noise along z by frame + (channel + 1) seed,
# and its lattice has a period of 16 along z (at irregularity 0, a period of
# its grain): the seeds are 8 distinct values modulo 8, so that every
# channel's 8 offsets are distinct modulo 16 (distinct_offsets()).
LEVELS = (1.,)  # the grey levels of the sample
# the reference's seeds, each rendered at frame 1
SEEDS = (134., 7., 33., 59., 1000., 12., 21., 90.)
WIDTH, HEIGHT = 1920, 1080  # the rendered images, in pixels
MAX_LAG = 32  # the largest lag measured, in pixels (grainfit.BLUR_LAGS)
REFERENCE_TIMEOUT = 1800  # seconds, for all the renders (about 30 s)
# the reference's z period, along which its grain repeats at irregularity 0
REFERENCE_Z_PERIOD = 16
# SeGrain's noise plane: the frame and the seed of the model
MODEL_FRAME, MODEL_SEED = 1., 134.

# The reference's script: for each entry, its Grain node with the original
# knobs, on a Constant of each level, at each seed, written by a Write node
# (32-bit float OpenEXR, RGB). Every entry runs in the same three nodes: a
# Non-Commercial session allows only 10 node objects, and a deleted node
# still counts.
REFERENCE_SCRIPT = """\
import nuke

cfg = %r
nuke.addFormat("%%d %%d 1 GRAINFIT" %% (cfg["w"], cfg["h"]))
nuke.root()["format"].setValue("GRAINFIT")
constant = nuke.nodes.Constant(format="GRAINFIT")
grain = nuke.nodes.Grain2(inputs=[constant])
write = nuke.nodes.Write(file_type="exr", datatype="32 bit float", raw=True,
                         channels="rgb", inputs=[grain])
for entry in cfg["entries"]:
    for knob, value in sorted(entry["knobs"].items()):
        grain[knob].setValue(value)
    for level in cfg["levels"]:
        constant["color"].setValue([level, level, level, 1.])
        for seed in cfg["seeds"]:
            grain["seed"].setValue(seed)
            write["file"].setValue(entry["files"] %% (level, seed))
            nuke.execute(write, 1, 1)
print("DONE")
"""


# SeExpr 2.11's noise (SeNoise.cpp)

def load_seexpr_gradients(path):
    """NOISE_TABLES<3>::g, SeExpr's 514 3-D gradients, from SeNoiseTables.h."""
    with open(path, encoding="utf-8") as f:
        text = f.read()
    start = text.index("NOISE_TABLES<3>::g[514][3]={")
    body = text[start:text.index("};", start)].split("={", 1)[1]
    numbers = re.findall(
        r"[-+]?\d*\.\d+(?:[eE][-+]?\d+)?|[-+]?\d+(?:[eE][-+]?\d+)?", body)
    return np.array([float(v) for v in numbers]).reshape(-1, 3)


def _seexpr_hash(ix, iy, iz):
    """hashReduceChar<3>: a lattice point to a byte (SeNoise.cpp)."""
    m, c = np.uint32(1664525), np.uint32(1013904223)
    with np.errstate(over="ignore"):
        s = np.zeros(ix.shape, np.uint32)
        for k in (ix, iy, iz):
            s = s * m + k.astype(np.int64).astype(np.uint32) + c
        s ^= s >> np.uint32(11)
        s ^= (s << np.uint32(7)) & np.uint32(0x9d2c5680)
        s ^= (s << np.uint32(15)) & np.uint32(0xefc60000)
        s ^= s >> np.uint32(18)
    return ((((s & np.uint32(0xff0000)) >> np.uint32(4))
             + (s & np.uint32(0xff))) & np.uint32(0xff)).astype(np.int64)


def seexpr_noise(gradients, p):
    """SeExpr::Noise<3,1>: gradient noise, quintic fade, 0 on the lattice."""
    floor = [np.floor(v) for v in p]
    index = [v.astype(np.int64) for v in floor]
    frac = [v - f for v, f in zip(p, floor)]
    values = []
    for corner in range(8):
        o = [(corner >> k) & 1 for k in range(3)]
        g = gradients[_seexpr_hash(*[i + ok for i, ok in zip(index, o)])]
        values.append(sum(g[..., k] * (frac[k] - o[k]) for k in range(3)))
    fade = [t * t * t * (t * (6 * t - 15) + 10) for t in frac]
    for k in range(3):  # multilinear, dimension 0 first, as SeNoise.cpp
        step = 1 << k
        for i in range(0, 8, 2 * step):
            values[i] = (1 - fade[k]) * values[i] + fade[k] * values[i + step]
    return values[0]


def seexpr_fbm(gradients, p, octaves=2):
    """SeExpr::FBM<3,1,false>, lacunarity 2, gain 0.5 (SeGrain's)."""
    out, amplitude = 0., 1.
    for octave in range(octaves):
        out = out + amplitude * seexpr_noise(gradients, p)
        if octave + 1 < octaves:
            amplitude *= .5
            p = [v * 2. + 1234. for v in p]
    return out


def segrain_plane(gradients, irregularity, channel):
    """grainfit.PlaneStats of SeGrain's noise on the plane of a channel.

    The plane of SeGrain 2 (SupportExt's noisePlane()): Rx(-a) Ry(-a)
    (X, Y, z) in noise units, a = 45 irregularity degrees.
    Its C++ twin is SeGrain.cpp's segrainPlaneStats() (Analyze Sample's
    model), at the plane's own frame and seed.
    """
    a = math.radians(45. * irregularity)
    ca, sa = math.cos(a), math.sin(a)
    z = MODEL_FRAME + (channel + 1) * MODEL_SEED + irregularity / 2.

    def field(x, y):
        u1, z1 = ca * x - sa * z, sa * x + ca * z  # Ry(-a)
        return seexpr_fbm(gradients, [u1, ca * y + sa * z1, -sa * y + ca * z1])

    return grainfit.plane_stats(field)


# The reference's renders

def _slug(name):
    """A directory name for an entry."""
    return re.sub(r"[^A-Za-z0-9]+", "_", name).strip("_")


def _files(work, name):
    """The %-pattern (level, seed) of the reference's renders of an entry."""
    return os.path.join(work, _slug(name), "ref_%g_%g.exr")


def render_reference(entries, work, reuse):
    """Renders every entry at its original values with the reference's Grain.

    Raises:
        refhost.RefhostError: the reference failed.
    """
    config = []
    for name, sizes, irregularities, intensities, *_ in entries:
        files = _files(work, name)
        if reuse and all(os.path.exists(files % (level, seed))
                         for level in LEVELS for seed in SEEDS):
            continue
        os.makedirs(os.path.dirname(files), exist_ok=True)
        knobs = {"black": 0., "minimum": -1.}
        for c, channel in enumerate(("red", "green", "blue")):
            knobs["%s_size" % channel] = sizes[c]
            knobs["%s_i" % channel] = irregularities[c]
            knobs["%s_m" % channel] = intensities[c]
        config.append({"knobs": knobs, "files": files})
    if not config:
        return
    script = os.path.join(work, "ref_grainfit.py")
    with open(script, "w", encoding="utf-8") as f:
        f.write(REFERENCE_SCRIPT % {"w": WIDTH, "h": HEIGHT,
                                    "levels": list(LEVELS),
                                    "seeds": list(SEEDS), "entries": config})
    log = os.path.join(work, "ref_grainfit.log")
    status = refhost.run(script, log, REFERENCE_TIMEOUT)
    with open(log, encoding="utf-8", errors="replace") as f:
        done = "DONE" in f.read()
    if status != 0 or not done:
        raise refhost.RefhostError("the reference failed (exit status %d),"
                                   " see %s" % (status, log))


def read_rgb(path):
    """The RGB pixels of an image file, (h, w, 3) float32."""
    pixels = oiio.ImageBuf(path).get_pixels(oiio.FLOAT)
    if pixels is None or pixels.shape[:2] != (HEIGHT, WIDTH):
        raise ValueError("%s: not a %dx%d image" % (path, WIDTH, HEIGHT))
    return pixels[..., :3]


def measure(work, name):
    """grainfit.SampleStats of the reference's renders of an entry.

    Each level is measured against its flat source, its seeds (each
    rendered at frame 1) passed as the frames of grainfit.measure(); the
    levels make the bins.
    """
    options = grainfit.MeasureOptions(level_bins=1, max_lag=MAX_LAG)
    levels = []
    for level in LEVELS:
        frames = np.stack([read_rgb(_files(work, name) % (level, seed))
                           for seed in SEEDS])
        source = np.full(frames.shape[1:], level, np.float64)
        levels += grainfit.measure(frames, source, options).levels
    return grainfit.SampleStats(levels)


# The fit

def fit_entry(gradients, planes, work, entry):
    """Fits SeGrain to the reference's renders of an entry.

    Args:
        gradients: SeExpr's gradients.
        planes: a cache {(irregularity, channel): PlaneStats}.
        work: the work directory.
        entry: (name, sizes, irregularities, intensities[, hint]).

    Returns:
        {"sizes", "intensities", "factors": SeGrain's values, and the
        intensity over the original's; "fit": the fit's results}.
    """
    name, sizes, irregularities, intensities = entry[:4]
    for c in range(3):
        if (irregularities[c], c) not in planes:
            planes[irregularities[c], c] = segrain_plane(
                gradients, irregularities[c], c)
    model = grainfit.Model(
        planes=[planes[irregularities[c], c] for c in range(3)],
        has_mix=False)
    stats = measure(work, name)
    options = grainfit.FitOptions(fixed_black=0.)
    result = grainfit.fit(stats, model, options)
    blurred = result
    if result.blur_identified:
        # SeGrain has no blur: its values are those of the fit without one.
        result = grainfit.fit(stats, model, dataclasses.replace(
            options, identify_blur=False))
    out_sizes, out_intensities = [], []
    for c in range(3):
        size = math.sqrt(result.size_x[c] * result.size_y[c])
        if result.below_limit[c]:
            size = min(sizes[c], size)
        out_sizes.append(size)
        out_intensities.append(float(result.intensity[c]))
    return {
        "sizes": out_sizes,
        "intensities": out_intensities,
        "factors": [m / o for m, o in zip(out_intensities, intensities)],
        "fit": {
            "size_x": [float(v) for v in result.size_x],
            "size_y": [float(v) for v in result.size_y],
            "below_limit": [bool(v) for v in result.below_limit],
            "blur_sigma": float(blurred.blur_sigma),
            "blur_identified": bool(blurred.blur_identified),
            "blur_ambiguous": bool(blurred.blur_ambiguous),
            "blur_evidence": float(blurred.blur_evidence),
            "residual": float(result.residual),
            "blurred_residual": float(blurred.residual),
            "skew": [float(v) for v in result.skew],
        },
    }


def _tables_path(arg):
    """The path of SeExpr's SeNoiseTables.h.

    Args:
        arg: the --tables argument, or None to look in $SEEXPR_HOME and the
            usual prefixes.

    Returns:
        The path; exits with a message if it is not found.
    """
    if arg:
        return arg
    for prefix in (os.environ.get("SEEXPR_HOME"), "/opt/local", "/usr/local",
                   "/usr"):
        if prefix and os.path.exists(
                os.path.join(prefix, "include", "SeNoiseTables.h")):
            return os.path.join(prefix, "include", "SeNoiseTables.h")
    sys.exit("SeNoiseTables.h not found: use --tables or $SEEXPR_HOME")


def _log(entry, fitted):
    """The lines of stderr for an entry's fit."""
    fit = fitted["fit"]
    lines = ["%s: blur %.3f (identified %s, ambiguous %s, evidence %.1f),"
             " residual %.4f (with the blur %.4f)"
             % (entry[0], fit["blur_sigma"], fit["blur_identified"],
                fit["blur_ambiguous"], fit["blur_evidence"], fit["residual"],
                fit["blurred_residual"])]
    for c in range(3):
        lines.append(
            "  %s: size %g -> %.3f (x %.3f, y %.3f%s), intensity %g -> %.4f"
            " (x %.4f), skew %.3f"
            % ("rgb"[c], entry[1][c], fitted["sizes"][c], fit["size_x"][c],
               fit["size_y"][c], ", below the limit" if fit["below_limit"][c]
               else "", entry[3][c], fitted["intensities"][c],
               fitted["factors"][c], fit["skew"][c]))
    return "\n".join(lines)


def _fitted_line(name, sizes, factors):
    """A line of grain_cases.py's _FITTED: name: ((sizes), (factors))."""
    return '    "%s": ((%s), (%s)),' % (
        name, ", ".join("%.2f" % v for v in sizes),
        ", ".join("%.4f" % f for f in factors))


def main():
    """Renders, fits, and prints the presets (and, with --cases, the cases).

    The C rows of gPresets, and the _FITTED lines, go to stdout; the fit of
    each entry to stderr and to WORK/fit.json.
    """
    parser = argparse.ArgumentParser(description=DESCRIPTION)
    parser.add_argument("--work", required=True,
                        help="the directory of the reference's renders")
    parser.add_argument("--tables", help="SeExpr's SeNoiseTables.h")
    parser.add_argument("--cases", action="store_true",
                        help="also fit the parity tests' cases (CASES)")
    parser.add_argument("--reuse", action="store_true",
                        help="keep the reference's renders already in WORK")
    args = parser.parse_args()
    if not distinct_offsets(SEEDS):
        sys.exit("SEEDS: two seeds give a channel the same z offset")
    gradients = load_seexpr_gradients(_tables_path(args.tables))
    entries = PRESETS + (CASES if args.cases else ())
    os.makedirs(args.work, exist_ok=True)
    render_reference(entries, args.work, args.reuse)
    planes, results = {}, {}
    for entry in entries:
        results[entry[0]] = fit_entry(gradients, planes, args.work, entry)
        print(_log(entry, results[entry[0]]), file=sys.stderr, flush=True)
    with open(os.path.join(args.work, "fit.json"), "w",
              encoding="utf-8") as f:
        json.dump(results, f, indent=1)
    keys = ("red_size", "green_size", "blue_size", "red_i", "green_i",
            "blue_i", "red_m", "green_m", "blue_m")
    for name, _, irregularities, _, *hint in PRESETS:
        fitted = results[name]
        correlation = CORRELATIONS.get(name, 0.)
        intensities = [m / correlation_factor(correlation, c)
                       for c, m in enumerate(fitted["intensities"])]
        if correlation == 1.:
            intensities = [sum(intensities) / 3.] * 3
        values = (["%.2f" % s for s in fitted["sizes"]]
                  + ["%.2f" % i for i in irregularities]
                  + ["%.3f" % m for m in intensities])
        print("    { %s, /*label*/ \"%s\", /* hint*/ %s, /*colorCorr*/ %s },"
              % (", ".join("/*%s*/ %s" % kv for kv in zip(keys, values)),
                 name, '"%s"' % hint[0] if hint else "nullptr",
                 _cpp_double(correlation)))
    if args.cases:
        for name, _, _, intensities, *_ in PRESETS:
            # the presets as gPresets rounds them, without their Correlation
            # (the parity cases render them at Correlation 0)
            fitted = results[name]
            print(_fitted_line(
                name, [float("%.2f" % s) for s in fitted["sizes"]],
                [float("%.3f" % m) / o
                 for m, o in zip(fitted["intensities"], intensities)]))
        for name, *_ in CASES:
            print(_fitted_line(name, results[name]["sizes"],
                               results[name]["factors"]))


if __name__ == "__main__":
    main()
