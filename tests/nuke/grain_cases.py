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
  Minimum), where the mean in standard deviations, the mean of each side
  divided by its sigma, is also off (0.042 and 0.025, past the tolerance);
  the shape doesn't: SeGrain's histogram is symmetric, where the
  reference's is skewed (its median is 0.03 sigma below its mean, and its
  1 % and 99 % quantiles are -2.20 and 2.42 sigma, SeGrain's -2.23 and
  2.23), but at irregularity 0, where the z plane of the reference's lattice
  has no skew;
- the spectrum: the size matches (within 1.1 %, past the tolerance for
  Kodak 5217, 0.7 %, and 2.2 % for the large grain, within its sampling
  spread) but for the presets with sizes near 1 pixel or less
  that are not mapped (Kodak GT5274, 5219, 5201, 5213 and 5245: 2.0 to
  2.8 %) and Black (2.6 %, at level 0, where the output is clamped), and
  the shape of the spectrum differs by up to 0.17 (L1), past the tolerance
  for every preset but Kodak 5248.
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
_HISTOGRAM_CLAMPED = ("%s; %s (its intensity, up to 4 %%, and so its mean"
                      " in standard deviations): %s"
                      % (_SKEW, _CLAMPED, _ACCEPTED))
_SPECTRUM = "%s: %s" % (_SPECTRUM_SHAPE, _ACCEPTED)
_SPECTRUM_CLAMPED = "%s (its size, 2.6 %% at level 0): %s" % (_CLAMPED,
                                                              _ACCEPTED)


def _spectrum_model(percent):
    """The reason of a spectrum whose mapped size is percent % off."""
    return ("%s, and a mapped size is %.1f %% off, within the 1 %% accuracy"
            " of the mapping's model of the reference's noise: %s"
            % (_SPECTRUM_SHAPE, percent, _ACCEPTED))


def _spectrum_unmapped(percent):
    """The reason of a spectrum whose unmapped sizes are percent % off."""
    return ("%s, and the sizes near 1 pixel or less, which can't be mapped,"
            " keep their values (size %.1f %%): %s"
            % (_SPECTRUM_SHAPE, percent, _ACCEPTED))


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
    "Kodak FX214": ((1.99, 2.66, 2.49), (1.0859, 1.2135, 1.2116)),
    "Kodak GT5274": ((0.04, 0.10, 0.90), (1.0856, 1.0847, 1.0830)),
    "Kodak 5217": ((0.23, 1.24, 1.46), (1.0847, 1.0853, 1.0847)),
    "Kodak 5218": ((0.10, 1.68, 2.08), (1.0848, 1.0837, 1.0850)),
    "Kodak 5219": ((1.20, 1.46, 1.34), (1.0841, 1.0853, 1.0839)),
    "Kodak 5201": ((0.10, 1.00, 1.00), (1.0848, 1.0854, 1.0838)),
    "Kodak 5213": ((0.60, 0.80, 1.00), (1.0834, 1.0846, 1.0846)),
    "Kodak 5245": ((1.57, 1.00, 1.31), (1.0840, 1.0854, 1.0864)),
    "Digital Noise": ((1.83, 1.83, 1.83), (1.0869, 1.0828, 1.0844)),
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
          _tolerance(.022, .012, .034, .012, .056),
          {"histogram": {"shape": .24}}),
    # irregularities from 0.65 to 1: (0.006, 0.005, 0.196; 0.004, 0.107)
    _case("Kodak 5279", LEVELS,
          ((2.7, 2.6, 2.4), (1., .76, .65), (.37, .6, 1.65)),
          _tolerance(.023, .0077, .039, .0078, .046),
          {"histogram": {"shape": .24},
           "spectrum": {"spectrum": .16}}),
    # grain smaller than a pixel: (0.005, 0.005, 0.191; 0.027, 0.070)
    _case("Kodak GT5274", LEVELS,
          ((.04, .1, .9), (.9, .76, .81), (.49, .5, 1.55)),
          _tolerance(.0096, .007, .025, .0066, .038),
          {"histogram": {"shape": .22},
           "spectrum": {"size": .034, "spectrum": .11}},
          reasons={"spectrum": _spectrum_unmapped(2.7)}),
    # large grain, low irregularity (fewer grains: a larger spread):
    # (0.025, 0.012, 0.229; 0.022, 0.081)
    _case("large grain", LEVELS,
          ((10., 10., 10.), (.3, .3, .3), (.5, .5, .5)),
          _tolerance(.046, .044, .069, .067, .17),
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
    # grain: (0.042, 0.041, 0.207; 0.026, 0.052)
    _case("black", (0., .5), _5248,
          _tolerance(.022, .016, .035, .012, .056),
          {"histogram": {"mean": .064, "intensity": .057, "shape": .25},
           "spectrum": {"size": .038}},
          black=.05, reasons={"histogram": _HISTOGRAM_CLAMPED,
                              "spectrum": _SPECTRUM_CLAMPED}),
    # Minimum clamps about a fifth of the grain at level 0.1, none at 0.5:
    # (0.025, 0.024, 0.196; 0.011, 0.050)
    _case("minimum", (.1, .5), _5248,
          _tolerance(.022, .012, .034, .012, .056),
          {"histogram": {"mean": .047, "intensity": .037, "shape": .24}},
          minimum=.09, reasons={"histogram": _HISTOGRAM_CLAMPED}),
    # the other presets, in the order of gPresets: (0.006, 0.005, 0.205;
    # 0.003, 0.142)
    _case("Kodak FX214", LEVELS,
          ((1.87, 2.6, 2.44), (1., .76, .79), (.41, .6, 1.8)),
          _tolerance(.017, .0068, .04, .0061, .053),
          {"histogram": {"shape": .25},
           "spectrum": {"spectrum": .2}}),
    # red below a pixel: (0.003, 0.004, 0.185; 0.007, 0.092)
    _case("Kodak 5217", LEVELS,
          ((.23, 1.2, 1.4), (.6, .86, .6), (.48, .42, .87)),
          _tolerance(.0082, .0054, .027, .0058, .037),
          {"histogram": {"shape": .22},
           "spectrum": {"size": .014, "spectrum": .13}},
          reasons={"spectrum": _spectrum_model(.7)}),
    # red below a pixel: (0.004, 0.005, 0.195; 0.003, 0.102)
    _case("Kodak 5218", LEVELS,
          ((.1, 1.6, 1.91), (.6, .86, .73), (.38, .17, .87)),
          _tolerance(.0097, .0075, .039, .005, .041),
          {"histogram": {"shape": .24},
           "spectrum": {"spectrum": .15}}),
    # red (1.2) not size-mapped: (0.004, 0.005, 0.190; 0.020, 0.114)
    _case("Kodak 5219", LEVELS,
          ((1.2, 1.4, 1.3), (1.2, .6, .9), (.37, .31, .85)),
          _tolerance(.0084, .0072, .027, .0057, .041),
          {"histogram": {"shape": .22},
           "spectrum": {"size": .026, "spectrum": .16}},
          reasons={"spectrum": _spectrum_unmapped(2.0)}),
    # no size mapped (red below a pixel, green and blue 1): (0.003, 0.005,
    # 0.195; 0.022, 0.061)
    _case("Kodak 5201", LEVELS,
          ((.1, 1., 1.), (.6, .86, .73), (.2, .24, .47)),
          _tolerance(.0069, .0064, .039, .005, .041),
          {"histogram": {"shape": .24},
           "spectrum": {"size": .028, "spectrum": .11}},
          reasons={"spectrum": _spectrum_unmapped(2.2)}),
    # no size mapped (0.6 to 1): (0.005, 0.004, 0.193; 0.028, 0.072)
    _case("Kodak 5213", LEVELS,
          ((.6, .8, 1.), (.7, 1., .3), (.34, .38, .85)),
          _tolerance(.01, .0054, .029, .0071, .039),
          {"histogram": {"shape": .23},
           "spectrum": {"size": .036, "spectrum": .12}},
          reasons={"spectrum": _spectrum_unmapped(2.8)}),
    # green (1) not size-mapped, blue irregularity 3.43: (0.003, 0.005,
    # 0.184; 0.022, 0.061)
    _case("Kodak 5245", LEVELS,
          ((1.5, 1., 1.3), (.6, .86, 3.43), (.08, .12, .32)),
          _tolerance(.0078, .0076, .039, .005, .037),
          {"histogram": {"shape": .23},
           "spectrum": {"size": .028, "spectrum": .098}},
          reasons={"spectrum": _spectrum_unmapped(2.2)}),
    # (0.005, 0.005, 0.187; 0.004, 0.048)
    _case("Digital Noise", LEVELS,
          ((1.7, 1.7, 1.7), (.3, .3, .3), (.15, .15, .15)),
          _tolerance(.0098, .0068, .023, .014, .045),
          {"histogram": {"shape": .21},
           "spectrum": {"spectrum": .093}}),
]
