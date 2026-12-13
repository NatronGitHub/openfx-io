"""The cases of the SeGrain parity tests (test_grain_parity.py).

Each case renders flat grey images of a few brightness levels through
SeGrain and through the reference's Grain node, with the same parameters
(grain.py). Its fields:
- "name": the test id prefix;
- "levels": the grey levels of the inputs;
- "ofx": SeGrain's params, as hostDemo's -s name=value (the seed is set by
  grain.py);
- "ref": the knobs of the reference's Grain node, {knob: value} (the seed
  is set by grain.py);
- "tolerance": {statistic: tolerance}, the standard tolerances of the case
  (grain.STATISTICS): twice its sampling spread, the largest difference
  between two seeds of one side (grain.measure()), rounded up to two
  significant digits, and at least 0.005;
- "known": {check: reason} for a known difference, a strict expected
  failure at the standard tolerances;
- "bound": {check: {statistic: tolerance}}, the twin of each known
  difference: a test that must pass at these tolerances (the others stay
  standard), each set just above the largest difference measured on the
  case (that difference plus the standard tolerance, rounded up to two
  significant digits), so that an accepted difference that grows still
  fails. Every "known" check has its twin. The bounds are on the absolute
  differences, so a change that brings SeGrain closer to the reference
  passes them.

What was measured, with the reference host's current release:
- the histogram, in every case: SeGrain's grain is weaker, its sigma 0.70
  to 0.93 times the reference's, at every level and in every channel (0.83
  with the presets' irregularities, 0.70 with irregularity 0, 0.78 with 2,
  0.92 for grain smaller than a pixel), and its histogram is symmetric,
  where the reference's is skewed: its median is 0.03 sigma below its
  mean, and its tail is longer above (its 1 % and 99 % quantiles are -2.20
  and 2.42 sigma, SeGrain's -2.23 and 2.23). The reference's irregularity
  changes its intensity and grain size; SeGrain's rotates its noise
  lattice, which changes its statistics only near 0 (from 0.3 to 1.2,
  they move by less than the spread);
- the spectrum, in every case but the large grain, whose 4.4 % is within
  its larger spread (fewer grains), but in the same direction: SeGrain's
  grain is smaller, its spectrum centroid up to 5.6 %
  higher (about 1.5 % with the presets, 5.6 % with irregularity 0, 4 % at
  level 0 with black), and the shape of its spectrum differs by up to 0.18
  (L1).
SeGrain's Correlation has no reference knob, so no case changes it.
"""

# the params of SeGrain and the knobs of the reference's Grain node, in the
# same order: size, irregularity and intensity, each red, green and blue
_OFX_PARAMS = ("grainSize%s", "grainIrregularity%s", "grainIntensity%s")
_REF_KNOBS = ("%s_size", "%s_i", "%s_m")

_HISTOGRAM = ("SeGrain's grain is weaker (sigma 0.70 to 0.93 times the"
              " reference's) and symmetric, the reference's skewed (99 %"
              " quantile 2.42 sigma, SeGrain's 2.23) (openfx-io#653)")
_SPECTRUM = ("SeGrain's grain is smaller (spectrum centroid up to 5.6 %"
             " higher) (openfx-io#653)")


def _case(name, levels, params, tolerance, bound, black=0., minimum=0.):
    """A case: its params on both sides, and its tolerances.

    Every param is set on both sides, also where it is the default: the
    reference's default red intensity is 0.416, where its Kodak 5248 preset
    and SeGrain's default (that preset) are 0.42.

    Args:
        name: the test id prefix.
        levels: the grey levels of the inputs.
        params: (size, irregularity, intensity), each an (r, g, b) triple.
        tolerance: the standard tolerances.
        bound: the bounds of the known differences, {check: {statistic:
            tolerance}}: each check in it is a known difference
            (_HISTOGRAM, _SPECTRUM).
        black: Black, the same in r, g and b.
        minimum: Minimum, the same in r, g and b.

    Returns:
        The case.
    """
    ofx, ref = {}, {}
    for ofx_name, ref_name, values in zip(_OFX_PARAMS, _REF_KNOBS, params):
        for channel, value in zip(("Red", "Green", "Blue"), values):
            ofx[ofx_name % channel] = "%g" % value
            ref[ref_name % channel.lower()] = value
    ofx["grainBlack"] = ",".join(["%g" % black] * 3)
    ofx["grainMinimum"] = ",".join(["%g" % minimum] * 3)
    ref["black"] = black
    ref["minimum"] = minimum
    reasons = {"histogram": _HISTOGRAM, "spectrum": _SPECTRUM}
    return {"name": name, "levels": levels, "ofx": ofx, "ref": ref,
            "tolerance": tolerance,
            "known": {check: reasons[check] for check in bound},
            "bound": bound}


def _tolerance(mean, intensity, shape, size, spectrum):
    """The standard tolerances of a case (grain.STATISTICS)."""
    return {"mean": mean, "intensity": intensity, "shape": shape,
            "size": size, "spectrum": spectrum}


LEVELS = (.1, .25, .5, 1.)
_5248 = ((3.3, 2.9, 2.5), (.6, .6, .6), (.42, .46, .85))
# The measured differences of each case are in the comments, as (mean,
# intensity, shape; size, spectrum): those past the standard tolerance have
# a bound.
CASES = [
    # the default (the first preset): (0.0074, 0.193, 0.201; 0.017, 0.043)
    _case("Kodak 5248", LEVELS, _5248,
          _tolerance(.023, .0095, .027, .011, .056),
          {"histogram": {"intensity": .21, "shape": .23},
           "spectrum": {"size": .028}}),
    # irregularities from 0.65 to 1: (0.0072, 0.192, 0.203; 0.016, 0.105)
    _case("Kodak 5279", LEVELS,
          ((2.7, 2.6, 2.4), (1., .76, .65), (.37, .6, 1.65)),
          _tolerance(.023, .0077, .039, .0053, .045),
          {"histogram": {"intensity": .2, "shape": .25},
           "spectrum": {"size": .022, "spectrum": .15}}),
    # grain smaller than a pixel: (0.0033, 0.083, 0.187; 0.025, 0.059)
    _case("Kodak GT5274", LEVELS,
          ((.04, .1, .9), (.9, .76, .81), (.49, .5, 1.55)),
          _tolerance(.0082, .007, .025, .005, .038),
          {"histogram": {"intensity": .09, "shape": .22},
           "spectrum": {"size": .03, "spectrum": .097}}),
    # large grain, low irregularity (fewer grains: a larger spread):
    # (0.023, 0.208, 0.204; 0.044, 0.095)
    _case("large grain", LEVELS,
          ((10., 10., 10.), (.3, .3, .3), (.5, .5, .5)),
          _tolerance(.032, .037, .07, .045, .14),
          {"histogram": {"intensity": .25, "shape": .28}}),
    # (0.0003, 0.371, 0.053; 0.062, 0.159)
    _case("irregularity 0", LEVELS, (_5248[0], (0., 0., 0.), _5248[2]),
          _tolerance(.005, .034, .063, .017, .07),
          {"histogram": {"intensity": .41},
           "spectrum": {"size": .079, "spectrum": .23}}),
    # (0.0004, 0.260, 0.282; 0.037, 0.182)
    _case("irregularity 2", LEVELS, (_5248[0], (2., 2., 2.), _5248[2]),
          _tolerance(.005, .035, .099, .019, .21),
          {"histogram": {"intensity": .3, "shape": .39},
           "spectrum": {"size": .057}}),
    # Black adds grain everywhere, also at level 0, where the output is
    # clamped at Minimum (0), so the weaker grain also has a lower mean:
    # (0.109, 0.233, 0.212; 0.039, 0.070)
    _case("black", (0., .5), _5248,
          _tolerance(.023, .011, .035, .012, .056),
          {"histogram": {"mean": .14, "intensity": .25, "shape": .25},
           "spectrum": {"size": .051, "spectrum": .13}},
          black=.05),
    # Minimum clamps about a fifth of the grain at level 0.1, none at 0.5:
    # (0.072, 0.193, 0.276; 0.020, 0.044)
    _case("minimum", (.1, .5), _5248,
          _tolerance(.023, .0095, .029, .011, .056),
          {"histogram": {"mean": .095, "intensity": .21, "shape": .31},
           "spectrum": {"size": .032}},
          minimum=.09),
]
