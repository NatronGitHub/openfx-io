"""The cases of the SeGrain parity tests (test_grain_parity.py).

Each case renders flat grey images of a few brightness levels through
SeGrain and through the reference's Grain node (grain.py): the reference
with the case's parameters, SeGrain with their mapping to its noise
(_MAPPED). Its fields:
- "name": the test id prefix;
- "levels": the grey levels of the inputs;
- "ofx": SeGrain's params, mapped, as hostDemo's -s name=value (the seed
  is set by grain.py);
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

What was measured, with the reference host's current release, SeGrain
running its mapped presets (tools/segrain_presets.py) against the
reference's original values:
- the histogram, in every case: the intensity (sigma) matches, within 1.3 %
  at every level, in every channel, at every irregularity, but where
  Minimum clamps the grain (4 % with Black at level 0, 2.4 % with
  Minimum); the shape doesn't: SeGrain's histogram is symmetric, where the
  reference's is skewed (its median is 0.03 sigma below its mean, and its
  1 % and 99 % quantiles are -2.20 and 2.42 sigma, SeGrain's -2.23 and
  2.23), but at irregularity 0, where the z plane of the reference's lattice
  has no skew;
- the spectrum: the size matches (within 1.1 %) but for Kodak GT5274 (2.7
  %, its sub-pixel sizes are not mapped) and Black (2.6 %, at level 0,
  where the output is clamped), and the shape of the spectrum differs by up
  to 0.17 (L1), past the tolerance for Kodak 5279 and GT5274.
These differences come from SeExpr's noise, which SeGrain keeps: they are
accepted under openfx-io#653's option (c), where SeGrain keeps SeExpr's
noise, its presets are mapped to match the reference's standard deviation
and size, and the other shape of the grain (its skew) is accepted.
SeGrain's Correlation has no reference knob, so no case changes it.
"""

# the params of SeGrain and the knobs of the reference's Grain node, in the
# same order: size, irregularity and intensity, each red, green and blue
_OFX_PARAMS = ("grainSize%s", "grainIrregularity%s", "grainIntensity%s")
_REF_KNOBS = ("%s_size", "%s_i", "%s_m")

# the reasons of the known differences, made of their parts
_ACCEPTED = ("accepted: SeGrain keeps SeExpr's noise, with its presets mapped"
             " to the reference's standard deviation and size"
             " (openfx-io#653, option (c))")
_SKEW = ("SeGrain's grain is symmetric, the reference's skewed (99 % quantile"
         " 2.42 sigma, SeGrain's 2.23)")
_CLAMPED = ("where the output is clamped, the other shape also changes the"
            " clamped grain")
_SPECTRUM_SHAPE = ("SeGrain's spectrum (SeExpr's noise) has another shape"
                   " than the reference's")
_HISTOGRAM = "%s: %s" % (_SKEW, _ACCEPTED)
_HISTOGRAM_CLAMPED = "%s; %s (its intensity, up to 4 %%): %s" % (
    _SKEW, _CLAMPED, _ACCEPTED)
_SPECTRUM = "%s: %s" % (_SPECTRUM_SHAPE, _ACCEPTED)
_SPECTRUM_UNMAPPED = ("%s, and the sub-pixel sizes, which can't be mapped,"
                      " keep their values (size 2.7 %%): %s"
                      % (_SPECTRUM_SHAPE, _ACCEPTED))
_SPECTRUM_CLAMPED = "%s (its size, 2.6 %% at level 0): %s" % (_CLAMPED,
                                                              _ACCEPTED)


def _case(name, levels, params, tolerance, bound, black=0., minimum=0.,
          reasons=None):
    """A case: its params on both sides, and its tolerances.

    Every param is set on both sides, also where it is the default: the
    reference's default red intensity is 0.416, where its Kodak 5248 preset
    is 0.42. The reference gets the params as they are, SeGrain their
    mapping to its noise (_MAPPED): the sizes, and the factor of the
    intensities and of Black. Its sizes are 2-D, the width and the height,
    both the mapped size.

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
        reasons: {check: reason} of the known differences, where they are
            not _HISTOGRAM and _SPECTRUM.

    Returns:
        The case.
    """
    ofx, ref = {}, {}
    sizes, factors = _MAPPED[name]
    mapped = (sizes, params[1], [m * f for m, f in zip(params[2], factors)])
    for ofx_name, ref_name, values, ofx_values in zip(
            _OFX_PARAMS, _REF_KNOBS, params, mapped):
        for channel, value, ofx_value in zip(("Red", "Green", "Blue"), values,
                                             ofx_values):
            ofx[ofx_name % channel] = "%g" % ofx_value
            ref[ref_name % channel.lower()] = value
    for channel in ("Red", "Green", "Blue"):
        size = ofx["grainSize%s" % channel]
        ofx["grainSize%s" % channel] = "%s,%s" % (size, size)
    ofx["grainBlack"] = ",".join("%g" % (black * f) for f in factors)
    ofx["grainMinimum"] = ",".join(["%g" % minimum] * 3)
    ref["black"] = black
    ref["minimum"] = minimum
    reasons = dict({"histogram": _HISTOGRAM, "spectrum": _SPECTRUM},
                   **(reasons or {}))
    return {"name": name, "levels": levels, "ofx": ofx, "ref": ref,
            "tolerance": tolerance,
            "known": {check: reasons[check] for check in bound},
            "bound": bound}


def _tolerance(mean, intensity, shape, size, spectrum):
    """The standard tolerances of a case (grain.STATISTICS)."""
    return {"mean": mean, "intensity": intensity, "shape": shape,
            "size": size, "spectrum": spectrum}


# SeGrain's params of each case: its sizes, and the factors of its
# intensities and Black, mapped from the reference's by
# `tools/segrain_presets.py --cases` (#653; the presets are SeGrain's
# presets, rounded there)
_MAPPED = {
    # the presets: SeGrain's (SeGrain.cpp's gPresets)
    "Kodak 5248": ((3.39, 2.98, 2.57), (1.2147, 1.2118, 1.2150)),
    "Kodak 5279": ((2.73, 2.66, 2.47), (1.2138, 1.2135, 1.2107)),
    "Kodak GT5274": ((.04, .10, .90), (1.0856, 1.0847, 1.0830)),
    # the other cases (the script's CASES)
    "large grain": ((10.41, 10.36, 10.39), (1.2196, 1.2095, 1.2115)),
    "irregularity 0": ((3.54, 3.11, 2.68), (1.4082, 1.4051, 1.4103)),
    "irregularity 2": ((3.45, 3.02, 2.60), (1.2855, 1.2849, 1.2796)),
    # Kodak 5248's params
    "black": ((3.39, 2.98, 2.57), (1.2147, 1.2118, 1.2150)),
    "minimum": ((3.39, 2.98, 2.57), (1.2147, 1.2118, 1.2150)),
}

LEVELS = (.1, .25, .5, 1.)
_5248 = ((3.3, 2.9, 2.5), (.6, .6, .6), (.42, .46, .85))
# The measured differences of each case are in the comments, as (mean,
# intensity, shape; size, spectrum): those past the standard tolerance have
# a bound.
CASES = [
    # the default (the first preset): (0.006, 0.007, 0.196; 0.009, 0.050)
    _case("Kodak 5248", LEVELS, _5248,
          _tolerance(.023, .0095, .027, .011, .056),
          {"histogram": {"shape": .23}}),
    # irregularities from 0.65 to 1: (0.006, 0.005, 0.196; 0.004, 0.107)
    _case("Kodak 5279", LEVELS,
          ((2.7, 2.6, 2.4), (1., .76, .65), (.37, .6, 1.65)),
          _tolerance(.023, .0077, .039, .0053, .045),
          {"histogram": {"shape": .24},
           "spectrum": {"spectrum": .16}}),
    # grain smaller than a pixel: (0.005, 0.005, 0.191; 0.027, 0.070)
    _case("Kodak GT5274", LEVELS,
          ((.04, .1, .9), (.9, .76, .81), (.49, .5, 1.55)),
          _tolerance(.0082, .007, .025, .005, .038),
          {"histogram": {"shape": .22},
           "spectrum": {"size": .032, "spectrum": .11}},
          reasons={"spectrum": _SPECTRUM_UNMAPPED}),
    # large grain, low irregularity (fewer grains: a larger spread):
    # (0.025, 0.012, 0.229; 0.022, 0.081)
    _case("large grain", LEVELS,
          ((10., 10., 10.), (.3, .3, .3), (.5, .5, .5)),
          _tolerance(.032, .037, .07, .045, .14),
          {"histogram": {"shape": .3}}),
    # a plane of both lattices (the reference's z plane has no skew): no
    # known difference: (0.000, 0.013, 0.048; 0.009, 0.037)
    _case("irregularity 0", LEVELS, (_5248[0], (0., 0., 0.), _5248[2]),
          _tolerance(.005, .034, .063, .017, .07),
          {}),
    # (0.000, 0.013, 0.280; 0.005, 0.168)
    _case("irregularity 2", LEVELS, (_5248[0], (2., 2., 2.), _5248[2]),
          _tolerance(.005, .035, .099, .019, .21),
          {"histogram": {"shape": .38}}),
    # Black adds grain everywhere, also at level 0, where the output is
    # clamped at Minimum (0), so the other shape also gives another clamped
    # grain: (0.021, 0.041, 0.207; 0.026, 0.052)
    _case("black", (0., .5), _5248,
          _tolerance(.023, .011, .035, .012, .056),
          {"histogram": {"intensity": .052, "shape": .25},
           "spectrum": {"size": .038}},
          black=.05, reasons={"histogram": _HISTOGRAM_CLAMPED,
                              "spectrum": _SPECTRUM_CLAMPED}),
    # Minimum clamps about a fifth of the grain at level 0.1, none at 0.5:
    # (0.019, 0.024, 0.196; 0.011, 0.050)
    _case("minimum", (.1, .5), _5248,
          _tolerance(.023, .0095, .029, .011, .056),
          {"histogram": {"intensity": .034, "shape": .23}},
          minimum=.09, reasons={"histogram": _HISTOGRAM_CLAMPED}),
]
