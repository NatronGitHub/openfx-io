#!/usr/bin/env python3
"""Maps grain presets from the reference Grain's units to SeGrain's (#653).

SeGrain and the Grain node that its presets come from compute the same
grain, max(minimum, v + F (v m + b)), for a pixel value v, an intensity m
and a black b, but with different noises F: SeGrain uses SeExpr's FBM,
weaker and finer for the same size and intensity. So a preset copied as it
is gives other grain. This script finds, for each channel of a preset, the
SeGrain size and intensity whose grain has the same standard deviation and
the same size (the centroid of its power spectrum, as tests/nuke/grain.py
measures it) as the reference's with the original values. The
irregularity is not mapped.

Both noises are sampled as the plug-ins do, at the integer pixel (x, y), at
Rx(-a) Ry(-a) (x / size, y / size, z), a = 45 irregularity degrees, z = 1 +
(channel + 1) seed + irregularity / 2 (frame 1), over the parity tests'
seeds:
- SeGrain: SeExpr 2.11's FBM<3,1,false> (2 octaves, lacunarity 2, gain
  0.5, the point moved by 1234 between the octaves), a numpy port of its
  SeNoise.cpp with its gradient table, read from SeNoiseTables.h;
- the reference: a statistical model of its Noise node, the noise of
  SupportExt's ofxsNoise.h with its period of 16 along z (gradient noise
  with the cubic fade, the 16 gradients of Perlin's improved noise, the z
  lattice coordinate added to the hash of x and y, so that z neighbours
  take consecutive gradients), (fBm + 1) / 2 with 2 octaves cut to 1 when
  the size is 2 pixels or less (its "nyquist" knob). ofxsNoise.h's
  "measured" notes give where this model comes from: black-box renders of
  the reference's Noise node, not its code. Its knob values are those of
  the reference's Grain2.gizmo (shipped in readable form), and the order
  of the rotations and the sampling at the pixel were measured on its
  renders by tests/nuke/grain_probe.py. Against the reference's renders of
  the parity cases (tests/nuke/grain.py's statistics), the model gives its
  standard deviation within 1 % and its spectrum centroid within 1 %. Its
  hash is its own: its statistics are the reference's, its pixels are
  not.

The standard deviation of the grain is proportional to the intensity, so
the intensity (and black) is multiplied by the ratio of the noises'
standard deviations at the mapped size. The size is found by a fixed-point
iteration on the centroid, which is about inversely proportional to the
size. Sizes below MIN_SIZE pixels are kept: their grain is finer than the
pixel grid, so its centroid can't be measured (it is the grid's), and only
their intensity is mapped. So are the sizes whose centroid the search can't
match within CENTROID_TOLERANCE: around 1 pixel, where the reference
computes one octave and SeGrain two, SeGrain's centroid (its second
octave, aliased) is largest at a size of about 1 pixel, where it hardly
changes with the size: the search's fixed-point step, which assumes a
centroid inversely proportional to the size, moves the size by only 2 to
4 % a step there, and stalls within ITERATIONS; and some of the reference's
centroids there (Kodak 5219's red, 5213's blue) are above SeGrain's
largest, so that no size matches them.

Usage (from the repository root):
    python3 tools/segrain_presets.py [--tables DIR/SeNoiseTables.h]
        [--cases]
prints the mapped presets as the rows of SeGrain.cpp's gPresets table,
then, with --cases, the mapped sizes and intensity factors of the parity
tests' cases, the presets (each preset is a case) then the others, as
the lines of tests/nuke/grain_cases.py's _MAPPED.
It needs numpy, and takes a few minutes.
"""

import argparse
import functools
import math
import os
import re
import sys

import numpy as np

# The original presets, in the reference Grain's units: name, sizes,
# irregularities, intensities, and the hint of the menu entry. A copy of
# SeGrain.cpp's gReferenceGrainPresets: keep the two equal.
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
# The parity tests' cases that are not presets (tests/nuke/grain_cases.py;
# its "black" and "minimum" cases have the params of Kodak 5248): name,
# sizes, irregularities, intensities
CASES = (
    ("large grain", (10., 10., 10.), (.3, .3, .3), (.5, .5, .5)),
    ("irregularity 0", PRESETS[0][1], (0., 0., 0.), PRESETS[0][3]),
    ("irregularity 2", PRESETS[0][1], (2., 2., 2.), PRESETS[0][3]),
)
SEEDS = (134., 7., 31., 1000.)  # the parity tests' seeds (grain.py)
FRAME = 1.
WIDTH = HEIGHT = 512  # the measured image, in pixels
MIN_SIZE = .7  # pixels: smaller sizes are kept
ITERATIONS = 4  # of the size search
# the largest relative difference of the centroids after the search: past
# it, the size can't be matched, and is kept
CENTROID_TOLERANCE = .01
SPECTRUM_MAX = .5  # cycles per pixel: the centroid's band (grain.py)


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


# The reference's noise (a statistical model, see the module's docstring)

# SupportExt's ofxsNoise.h (kGradients3, hash32) with NoisePeriod{{0, 0, 16}},
# which has the reference's noise statistics
_REF_GRADIENTS = np.array(
    [(1, 1, 0), (-1, 1, 0), (1, -1, 0), (-1, -1, 0), (1, 0, 1), (-1, 0, 1),
     (0, 1, 1), (0, -1, 1), (1, 0, -1), (-1, 0, -1), (0, 1, -1), (0, -1, -1),
     (1, 1, 0), (-1, 1, 0), (0, -1, 1), (0, -1, -1)], float)


def _hash32(v, seed):
    """ofxsNoise.h's hash32(): lowbias32 of v ^ seed (uint32 arrays)."""
    with np.errstate(over="ignore"):
        v = v ^ seed
        v ^= v >> np.uint32(16)
        v *= np.uint32(0x7feb352d)
        v ^= v >> np.uint32(15)
        v *= np.uint32(0x846ca68b)
        v ^= v >> np.uint32(16)
    return v


def reference_noise(p):
    """Gradient noise on the reference's lattice: cubic fade, z added.

    ofxsNoise.h's noise<3, 1> with a period of 16 along z: the gradient of a
    corner is kGradients3[(hash32(x, hash32(y)) + z mod 16) & 15], so that
    the corners next to each other along z take consecutive gradients.
    """
    floor = [np.floor(v) for v in p]
    index = [v.astype(np.int64) for v in floor]
    frac = [v - f for v, f in zip(p, floor)]
    fade = [t * t * (3 - 2 * t) for t in frac]
    out = 0.
    for corner in range(8):
        o = [(corner >> k) & 1 for k in range(3)]
        cx, cy, cz = [i + ok for i, ok in zip(index, o)]
        h = _hash32(cy.astype(np.uint32), np.uint32(0))
        h = _hash32(cx.astype(np.uint32), h)
        with np.errstate(over="ignore"):
            h = h + (cz % 16).astype(np.uint32)
        g = _REF_GRADIENTS[(h & np.uint32(15)).astype(np.int64)]
        value = sum(g[..., k] * (frac[k] - o[k]) for k in range(3))
        weight = 1.
        for k in range(3):
            weight = weight * (fade[k] if o[k] else 1 - fade[k])
        out = out + weight * value
    return out


def reference_octaves(size, octaves=2):
    """The reference Noise's octaves with "nyquist" on: 1 for size <= 2."""
    if size <= 0.:
        return 1
    return max(1, min(octaves, int(math.ceil(math.log2(size / 2.))) + 1))


def reference_fbm(p, octaves):
    """The reference's fBm (2A - 1 of its Noise node), gain 0.5."""
    out, amplitude = 0., 1.
    for octave in range(octaves):
        out = out + amplitude * reference_noise(p)
        amplitude *= .5
        p = [v * 2. for v in p]
    return out


# The grain of one channel, and its statistics

def plane(size, irregularity, channel, seed):
    """The noise coordinates of the pixels: Rx(-a) Ry(-a) (x/s, y/s, z)."""
    y, x = np.mgrid[0:HEIGHT, 0:WIDTH].astype(float)
    z = FRAME + (channel + 1) * seed + irregularity / 2.
    a = math.radians(45. * irregularity)
    ca, sa = math.cos(a), math.sin(a)
    u, v = x / size, y / size
    u1, z1 = ca * u - sa * z, sa * u + ca * z  # Ry(-a)
    return [u1, ca * v + sa * z1, -sa * v + ca * z1]  # Rx(-a)


def statistics(field):
    """(standard deviation, spectrum centroid in cycles per pixel)."""
    field = field - field.mean()
    power = np.abs(np.fft.fft2(field)) ** 2
    fy = np.fft.fftfreq(field.shape[0])[:, None]
    fx = np.fft.fftfreq(field.shape[1])[None, :]
    radius = np.hypot(fx, fy)
    inside = radius < SPECTRUM_MAX
    centroid = float((radius[inside] * power[inside]).sum()
                     / power[inside].sum())
    return float(field.std()), centroid


def mean_statistics(noise, size, irregularity, channel):
    """statistics() averaged over SEEDS (variances and centroids)."""
    results = [statistics(noise(plane(size, irregularity, channel, seed)))
               for seed in SEEDS]
    sigma = math.sqrt(sum(s * s for s, _ in results) / len(results))
    return sigma, sum(c for _, c in results) / len(results)


def map_channel(gradients, size, irregularity, channel):
    """SeGrain's size, and the factor of the intensity, for one channel.

    Returns:
        (size, factor, the reference's (sigma, centroid), SeGrain's).
    """
    ref = mean_statistics(
        lambda p: reference_fbm(p, reference_octaves(size)),
        size, irregularity, channel)
    segrain = functools.partial(seexpr_fbm, gradients)
    unmapped = mean_statistics(segrain, size, irregularity, channel)
    mapped, ours = size, unmapped
    if size >= MIN_SIZE:
        for _ in range(ITERATIONS):
            mapped *= ours[1] / ref[1]
            ours = mean_statistics(segrain, mapped, irregularity, channel)
        if abs(ours[1] / ref[1] - 1.) > CENTROID_TOLERANCE:
            mapped, ours = size, unmapped
    return mapped, ref[0] / ours[0], ref, ours


def map_preset(gradients, sizes, irregularities, intensities):
    """The mapped (sizes, intensity factors) of a preset, and a log."""
    mapped, factors, log = [], [], []
    for channel in range(3):
        size, factor, ref, ours = map_channel(
            gradients, sizes[channel], irregularities[channel], channel)
        mapped.append(size)
        factors.append(factor)
        log.append("%s: size %g -> %.3f, intensity %g x %.4f = %.4f"
                   " (reference sigma %.4f centroid %.4f; SeGrain %.4f %.4f)"
                   % ("rgb"[channel], sizes[channel], size,
                      intensities[channel], factor,
                      intensities[channel] * factor, ref[0], ref[1], ours[0],
                      ours[1]))
    return mapped, factors, log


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


def _mapped_line(name, mapped, factors):
    """A line of grain_cases.py's _MAPPED: name: ((sizes), (factors))."""
    return '    "%s": ((%s), (%s)),' % (
        name, ", ".join("%.2f" % v for v in mapped),
        ", ".join("%.4f" % f for f in factors))


def main():
    """Maps the presets (and, with --cases, the parity cases), prints them.

    The C rows of gPresets, and the _MAPPED lines, go to stdout; the
    statistics of each channel, to stderr.
    """
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--tables", help="SeExpr's SeNoiseTables.h")
    parser.add_argument("--cases", action="store_true",
                        help="also map the parity tests' cases (CASES)")
    args = parser.parse_args()
    gradients = load_seexpr_gradients(_tables_path(args.tables))
    rows, case_lines = [], []
    for name, sizes, irregularities, intensities, *hint in PRESETS:
        mapped, factors, log = map_preset(gradients, sizes, irregularities,
                                          intensities)
        print("// %s:\n//   %s" % (name, "\n//   ".join(log)),
              file=sys.stderr, flush=True)
        values = (["%.2f" % s for s in mapped]
                  + ["%.2f" % i for i in irregularities]
                  + ["%.3f" % (m * f) for m, f in zip(intensities, factors)])
        rows.append((name, values, '"%s"' % hint[0] if hint else "nullptr"))
        # the sizes as gPresets rounds them
        case_lines.append(_mapped_line(
            name, [float("%.2f" % s) for s in mapped], factors))
    keys = ("red_size", "green_size", "blue_size", "red_i", "green_i",
            "blue_i", "red_m", "green_m", "blue_m")
    for name, values, hint in rows:
        print("    { %s, /*label*/ \"%s\", /* hint*/ %s }," % (", ".join(
            "/*%s*/ %s" % kv for kv in zip(keys, values)), name, hint))
    if args.cases:
        for line in case_lines:
            print(line)
        for name, sizes, irregularities, intensities in CASES:
            mapped, factors, log = map_preset(gradients, sizes,
                                              irregularities, intensities)
            print("# %s:\n#   %s" % (name, "\n#   ".join(log)),
                  file=sys.stderr, flush=True)
            print(_mapped_line(name, mapped, factors))


if __name__ == "__main__":
    main()
