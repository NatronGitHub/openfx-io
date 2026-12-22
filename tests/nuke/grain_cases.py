"""The cases of the SeGrain parity tests (test_grain_parity.py).

Each case renders flat grey images of a few brightness levels through
SeGrain and through the reference's Grain node (grain.py): the reference
with the case's parameters, SeGrain with the values fitted to the
reference's grain (_FITTED). Its fields:
- "name": the test id prefix;
- "levels": the grey levels of the inputs;
- "alpha": None for an opaque input (the grain unmasked), else the mask of
  an input whose alpha is grain.alpha_ramp(), from -0.5 to 1.5 along x:
  "alpha" (Apply Only Through Alpha, the reference's maskgrain) or
  "inverted" (and Invert Alpha, its maskinvert);
- "ofx": SeGrain's params, fitted, as hostDemo's -s name=value (the seed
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
  passes them. A bound None leaves the statistic out of the twin: a
  difference where every channel, level and seed differs and whose bound
  would not be tight (well above a tenth of the statistic's range: a
  correlation off by 0.4 to 1, a reference defect) stays a strict
  expected failure alone, and the twin still checks the check's other
  statistics;
- "own": {check: {statistic: limit}}, for a reference defect that
  SeGrain must not copy: the twin of the check also requires SeGrain's own
  value of the statistic to be within limit of 0 (in absolute value), at
  every channel, level and seed, so that copying the defect fails.

What was measured, with the reference host's current release, SeGrain
running its fitted presets (tools/segrain_presets.py) against the
reference's original values:
- the histogram, in every case: the intensity (sigma) matches, within
  1.4 % at every level, in every channel, at every irregularity, but where
  Minimum clamps the grain (4.5 % with Black at level 0, 2.7 % with
  Minimum), where the mean in standard deviations, the mean of each side
  divided by its sigma, is also off (0.042 and 0.024, past the tolerance);
  the shape doesn't: SeGrain's histogram is symmetric, where the
  reference's is skewed (its median is 0.03 sigma below its mean, and its
  1 % and 99 % quantiles are -2.20 and 2.42 sigma, SeGrain's -2.23 and
  2.23), but at irregularity 0, where the z plane of the reference's lattice
  has no skew;
- the spectrum: the size (the centroid of the spectrum) matches within
  1.1 % for Kodak 5248, 5279 and irregularity 0, and for the large grain
  (2.5 %, within its sampling spread), but not for the other presets (1.2
  to 3.6 %), nor at irregularity 2 (6.8 %) and for Black (2.8 %, at level
  0, where the output is clamped): the fit matches the reference's
  correlations between neighbouring pixels, not the centroid, which the
  other shape of SeGrain's spectrum moves; that shape differs by up to
  0.20 (L1), past the tolerance for every preset but Kodak 5248.
- the correlations: between the channels, they match (all near 0, within
  0.026); in time, the grain of one frame and that of the next are
  anticorrelated on both sides, but more in the reference, the more so the
  lower the irregularity: -0.06 against -0.04 at irregularity 0.6, -0.15
  to -0.22 against 0 to -0.03 at 0.3, past the tolerance in every preset
  case, the large grain, Black and Minimum (0.025 to 0.20), within it
  through the alpha mask (whose spread is larger) and at irregularity 2;
  16 frames apart, they match (within 0.022), but at irregularity 0,
  where the reference's grain flickers (-0.37) and repeats every 16 frames
  (correlation 1), and SeGrain's doesn't: reference defects, not copied.
These differences come from SeExpr's noise, which SeGrain keeps: they are
accepted under openfx-io#653's option (c), where SeGrain keeps SeExpr's
noise, its presets are fitted to the reference's grain, and the other
shape of the grain (its skew) is accepted.
With the alpha mask, the grain is weighted by the alpha clamped to [0, 1]
(or one minus it) on both sides, so these cases measure the same
differences as Kodak 5248's, on a grain that fades across the image.
SeGrain's Correlation has no reference knob, so no case changes it: the
"Digital Noise" case is the preset's grain at Correlation 0 and its fitted
intensity, 0.162, which SeGrain 2's preset gives at Correlation 1 with
0.216 (the same strength, tests/seexpr_test.cpp).
"""

# the params of SeGrain and the knobs of the reference's Grain node, in the
# same order: size, irregularity and intensity, each red, green and blue
_OFX_PARAMS = ("grainSize%s", "grainIrregularity%s", "grainIntensity%s")
_REF_KNOBS = ("%s_size", "%s_i", "%s_m")

# the reasons of the known differences, made of their parts
_ACCEPTED = ("accepted: SeGrain keeps SeExpr's noise, with its presets fitted"
             " to the reference's grain (openfx-io#653, option (c))")
_SKEW = ("SeGrain's grain is symmetric, the reference's skewed (99 % quantile"
         " 2.42 sigma, SeGrain's 2.23)")
_CLAMPED = ("where the output is clamped, the other shape also changes the"
            " clamped grain")
_SPECTRUM_SHAPE = ("SeGrain's spectrum (SeExpr's noise) has another shape"
                   " than the reference's")
_HISTOGRAM = "%s: %s" % (_SKEW, _ACCEPTED)
_HISTOGRAM_CLAMPED = ("%s; %s (its intensity, up to 4.5 %%, and so its mean"
                      " in standard deviations): %s"
                      % (_SKEW, _CLAMPED, _ACCEPTED))
_SPECTRUM = "%s: %s" % (_SPECTRUM_SHAPE, _ACCEPTED)
_TEMPORAL = ("the reference's noise lattice anticorrelates the grain of"
             " consecutive frames (its z neighbours), the more so the lower"
             " the irregularity (-0.06 at 0.6, -0.15 to -0.22 at 0.3),"
             " SeExpr's noise less (-0.04 at 0.6, 0 to -0.03 at 0.3): %s"
             % _ACCEPTED)
_FLICKER_REPEAT = ("at irregularity 0, the reference's grain flickers (-0.37"
                   " from one frame to the next) and repeats every 16 frames"
                   " (its lattice's period along z, correlation 1),"
                   " SeGrain's doesn't (0.01 to 0.02): reference defects, not"
                   " copied (openfx-io#653); every value differs by far"
                   " more than a tight bound, so the twin checks instead"
                   " that SeGrain's own correlations stay near 0")
_SPECTRUM_CLAMPED = "%s (its size, 2.8 %% at level 0): %s" % (_CLAMPED,
                                                              _ACCEPTED)


def _histogram_fitted(percent):
    """The reason of a histogram whose fitted intensity is percent % off."""
    return ("%s, and a fitted intensity is %.1f %% off, within the grain"
            " fit's accuracy: %s" % (_SKEW, percent, _ACCEPTED))


def _spectrum_fitted(percent):
    """The reason of a spectrum whose fitted size is percent % off."""
    return ("%s, and a fitted size, which matches the reference's"
            " correlations between neighbouring pixels, gives another"
            " centroid (size %.1f %% off): %s"
            % (_SPECTRUM_SHAPE, percent, _ACCEPTED))


def _spectrum_unfitted(percent):
    """The reason of a spectrum whose sizes below the fit's limit are off."""
    return ("%s, and the sizes near 1 pixel or less, finer than the grain"
            " fit's limit, keep their values (size %.1f %%): %s"
            % (_SPECTRUM_SHAPE, percent, _ACCEPTED))


def _case(name, levels, params, tolerance, bound, black=0., minimum=0.,
          reasons=None, alpha=None, fitted=None, own=None):
    """A case: its params on both sides, and its tolerances.

    Every param is set on both sides, also where it is the default: the
    reference's default red intensity is 0.416, where its Kodak 5248 preset
    is 0.42. The reference gets the params as they are, SeGrain the values
    fitted to the reference's grain (_FITTED): the sizes, and the factor of
    the intensities and of Black. Its sizes are 2-D, the width and the
    height, both the fitted size.

    Args:
        name: the test id prefix.
        levels: the grey levels of the inputs.
        params: (size, irregularity, intensity), each an (r, g, b) triple.
        tolerance: the standard tolerances.
        bound: the bounds of the known differences, {check: {statistic:
            tolerance}}: each check in it is a known difference
            (_HISTOGRAM, _SPECTRUM, _TEMPORAL); a tolerance None leaves
            the statistic out of the twin.
        black: Black, the same in r, g and b.
        minimum: Minimum, the same in r, g and b.
        reasons: {check: reason} of the known differences, where they are
            not _HISTOGRAM, _SPECTRUM and _TEMPORAL (the histogram,
            spectrum and correlation checks).
        alpha: the alpha mask: None, "alpha" or "inverted" (the case's
            "alpha").
        fitted: the key of the case's values in _FITTED (default: name).
        own: the limits of SeGrain's own values in the twins, {check:
            {statistic: limit}} (the case's "own"), each check a known
            difference.

    Returns:
        The case.
    """
    ofx, ref = {}, {}
    sizes, factors = _FITTED[fitted or name]
    ofx_params = (sizes, params[1],
                  [m * f for m, f in zip(params[2], factors)])
    for ofx_name, ref_name, values, ofx_values in zip(
            _OFX_PARAMS, _REF_KNOBS, params, ofx_params):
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
    if alpha not in (None, "alpha", "inverted"):
        raise ValueError("%s: alpha %r" % (name, alpha))
    ofx["maskGrain"] = "0" if alpha is None else "1"
    ofx["maskGrainInvert"] = "1" if alpha == "inverted" else "0"
    ref["maskgrain"] = alpha is not None
    ref["maskinvert"] = alpha == "inverted"
    reasons = dict({"histogram": _HISTOGRAM, "spectrum": _SPECTRUM,
                    "correlation": _TEMPORAL}, **(reasons or {}))
    own = own or {}
    if not set(own) <= set(bound):
        raise ValueError("%s: own limits of checks that are not known: %r"
                         % (name, sorted(set(own) - set(bound))))
    return {"name": name, "levels": levels, "alpha": alpha, "ofx": ofx,
            "ref": ref,
            "tolerance": tolerance,
            "known": {check: reasons[check] for check in bound},
            "bound": bound, "own": own}


def _tolerance(mean, intensity, shape, size, spectrum, channels, lag1,
               lag16):
    """The standard tolerances of a case (grain.STATISTICS)."""
    return {"mean": mean, "intensity": intensity, "shape": shape,
            "size": size, "spectrum": spectrum, "channels": channels,
            "lag 1": lag1, "lag 16": lag16}


# SeGrain's params of each case: its sizes, and the factors of its
# intensities and Black, fitted to the reference's renders by
# `tools/segrain_presets.py --cases` (#653; the presets are SeGrain's
# presets, rounded there)
_FITTED = {
    # the presets: SeGrain's (SeGrain.cpp's gPresets)
    "Kodak 5248": ((3.38, 2.97, 2.57), (1.2071, 1.2065, 1.2106)),
    "Kodak 5279": ((2.73, 2.65, 2.47), (1.2135, 1.2117, 1.2091)),
    "Kodak FX214": ((2.09, 2.65, 2.49), (1.0854, 1.2117, 1.2111)),
    "Kodak GT5274": ((0.04, 0.10, 0.90), (1.0816, 1.0840, 1.0806)),
    "Kodak 5217": ((0.23, 1.20, 1.49), (1.0792, 1.0762, 1.0828)),
    "Kodak 5218": ((0.10, 1.75, 2.19), (1.0789, 1.0765, 1.0816)),
    "Kodak 5219": ((1.20, 1.49, 1.33), (1.0784, 1.0774, 1.0812)),
    "Kodak 5201": ((0.10, 1.00, 1.00), (1.0800, 1.0792, 1.0830)),
    "Kodak 5213": ((0.60, 0.80, 1.00), (1.0794, 1.0868, 1.0824)),
    "Kodak 5245": ((1.63, 1.00, 1.30), (1.0750, 1.0750, 1.0844)),
    "Digital Noise": ((1.92, 1.93, 1.94), (1.0800, 1.0800, 1.0800)),
    # the other cases (the script's CASES)
    "large grain": ((10.16, 10.32, 10.31), (1.1986, 1.2119, 1.2074)),
    "irregularity 0": ((3.52, 3.09, 2.66), (1.4107, 1.4112, 1.4158)),
    "irregularity 2": ((3.72, 3.27, 2.83), (1.2807, 1.2823, 1.2873)),
}

LEVELS = (.1, .25, .5, 1.)
_5248 = ((3.3, 2.9, 2.5), (.6, .6, .6), (.42, .46, .85))
# The measured differences of each case are in the comments, as (mean,
# intensity, shape; size, spectrum; channels, lag 1, lag 16): those past the
# standard tolerance have a bound.
CASES = [
    # the default (the first preset): (0.007, 0.006, 0.190; 0.006, 0.047;
    # 0.005, 0.025, 0.013)
    _case("Kodak 5248", LEVELS, _5248,
          _tolerance(.022, .012, .038, .011, .056, .016, .018, .026),
          {"correlation": {"lag 1": .044},
           "histogram": {"shape": .23}}),
    # irregularities from 0.65 to 1: (0.006, 0.004, 0.196; 0.004, 0.107; 0.006,
    # 0.043, 0.005)
    _case("Kodak 5279", LEVELS,
          ((2.7, 2.6, 2.4), (1., .76, .65), (.37, .6, 1.65)),
          _tolerance(.023, .0077, .039, .0078, .045, .018, .017, .014),
          {"correlation": {"lag 1": .061},
           "histogram": {"shape": .24},
           "spectrum": {"spectrum": .16}}),
    # grain smaller than a pixel: (0.005, 0.004, 0.191; 0.027, 0.070; 0.005,
    # 0.036, 0.005)
    _case("Kodak GT5274", LEVELS,
          ((.04, .1, .9), (.9, .76, .81), (.49, .5, 1.55)),
          _tolerance(.0096, .007, .025, .0066, .038, .015, .012, .0067),
          {"correlation": {"lag 1": .048},
           "histogram": {"shape": .22},
           "spectrum": {"size": .034, "spectrum": .11}},
          reasons={"spectrum": _spectrum_unfitted(2.7)}),
    # large grain, low irregularity (fewer grains: a larger spread):
    # (0.027, 0.014, 0.218; 0.025, 0.075; 0.026, 0.172, 0.017)
    _case("large grain", LEVELS,
          ((10., 10., 10.), (.3, .3, .3), (.5, .5, .5)),
          _tolerance(.052, .044, .072, .065, .16, .056, .062, .047),
          {"correlation": {"lag 1": .24},
           "histogram": {"shape": .29}}),
    # a plane of both lattices (the reference's z plane has no skew): only
    # the reference's flicker and repeat every 16 frames, its defects,
    # which SeGrain must not copy (its own |lag 1| and |lag 16| measured
    # 0.011 to 0.023): (0.001, 0.011, 0.049; 0.011, 0.036; 0.008, 0.377,
    # 0.989)
    _case("irregularity 0", LEVELS, (_5248[0], (0., 0., 0.), _5248[2]),
          _tolerance(.005, .034, .063, .017, .07, .016, .034, .023),
          {"correlation": {"lag 1": None, "lag 16": None}},
          reasons={"correlation": _FLICKER_REPEAT},
          own={"correlation": {"lag 1": .05, "lag 16": .05}}),
    # another plane of both lattices, where the fit's residual is ten times
    # the presets': (0.000, 0.010, 0.282; 0.068, 0.204; 0.007, 0.048, 0.022)
    _case("irregularity 2", LEVELS, (_5248[0], (2., 2., 2.), _5248[2]),
          _tolerance(.005, .035, .099, .019, .21, .02, .13, .074),
          {"histogram": {"shape": .39},
           "spectrum": {"size": .088}},
          reasons={"spectrum": _spectrum_fitted(6.8)}),
    # Black adds grain everywhere, also at level 0, where the output is
    # clamped at Minimum (0), so the other shape also gives another clamped
    # grain: (0.042, 0.045, 0.206; 0.028, 0.053; 0.005, 0.025, 0.014)
    _case("black", (0., .5), _5248,
          _tolerance(.022, .015, .038, .012, .056, .016, .018, .026),
          {"correlation": {"lag 1": .044},
           "histogram": {"mean": .064, "intensity": .061, "shape": .25},
           "spectrum": {"size": .04}},
          black=.05, reasons={"histogram": _HISTOGRAM_CLAMPED,
                              "spectrum": _SPECTRUM_CLAMPED},
          fitted="Kodak 5248"),
    # Minimum clamps about a fifth of the grain at level 0.1, none at 0.5:
    # (0.024, 0.027, 0.196; 0.011, 0.047; 0.005, 0.025, 0.013)
    _case("minimum", (.1, .5), _5248,
          _tolerance(.022, .012, .038, .011, .056, .016, .018, .027),
          {"correlation": {"lag 1": .044},
           "histogram": {"mean": .046, "intensity": .04, "shape": .24}},
          minimum=.09, reasons={"histogram": _HISTOGRAM_CLAMPED},
          fitted="Kodak 5248"),
    # Kodak 5248 through the alpha mask (an alpha ramp from -0.5 to 1.5): a
    # quarter of the image has no grain, so a larger spread, and only the skew
    # of Kodak 5248: (0.008, 0.006, 0.205; 0.007, 0.060; 0.006, 0.023, 0.015)
    _case("alpha mask", (.25, 1.), _5248,
          _tolerance(.02, .015, .06, .014, .078, .022, .03, .023),
          {"histogram": {"shape": .27}},
          alpha="alpha", fitted="Kodak 5248"),
    # and with Invert Alpha: (0.006, 0.012, 0.203; 0.004, 0.051; 0.009, 0.025,
    # 0.011)
    _case("inverted alpha", (.25, 1.), _5248,
          _tolerance(.019, .026, .071, .015, .063, .019, .028, .028),
          {"histogram": {"shape": .28}},
          alpha="inverted", fitted="Kodak 5248"),
    # the other presets, in the order of gPresets: (0.006, 0.004, 0.205;
    # 0.035, 0.182; 0.008, 0.035, 0.004)
    _case("Kodak FX214", LEVELS,
          ((1.87, 2.6, 2.44), (1., .76, .79), (.41, .6, 1.8)),
          _tolerance(.017, .0068, .04, .0061, .053, .022, .0085, .014),
          {"correlation": {"lag 1": .044},
           "histogram": {"shape": .25},
           "spectrum": {"size": .041, "spectrum": .24}},
          reasons={"spectrum": _spectrum_fitted(3.5)}),
    # red below a pixel, green (1.2) below the fit's limit (its worst size
    # difference): (0.003, 0.006, 0.185; 0.012, 0.091; 0.004, 0.042, 0.006)
    _case("Kodak 5217", LEVELS,
          ((.23, 1.2, 1.4), (.6, .86, .6), (.48, .42, .87)),
          _tolerance(.0082, .0053, .033, .0058, .036, .0094, .012, .015),
          {"correlation": {"lag 1": .055},
           "histogram": {"intensity": .011, "shape": .22},
           "spectrum": {"size": .019, "spectrum": .13}},
          reasons={"histogram": _histogram_fitted(.6),
                   "spectrum": _spectrum_unfitted(1.2)}),
    # red below a pixel: (0.005, 0.007, 0.195; 0.035, 0.142; 0.004, 0.039,
    # 0.005)
    _case("Kodak 5218", LEVELS,
          ((.1, 1.6, 1.91), (.6, .86, .73), (.38, .17, .87)),
          _tolerance(.0097, .0075, .032, .005, .039, .0083, .0089, .0093),
          {"correlation": {"lag 1": .048},
           "histogram": {"shape": .23},
           "spectrum": {"size": .04, "spectrum": .19}},
          reasons={"spectrum": _spectrum_fitted(3.5)}),
    # red (1.2) below the fit's limit: (0.004, 0.007, 0.190; 0.020, 0.114;
    # 0.005, 0.037, 0.004)
    _case("Kodak 5219", LEVELS,
          ((1.2, 1.4, 1.3), (1.2, .6, .9), (.37, .31, .85)),
          _tolerance(.0084, .0072, .027, .0057, .041, .011, .0086, .009),
          {"correlation": {"lag 1": .046},
           "histogram": {"shape": .22},
           "spectrum": {"size": .026, "spectrum": .16}},
          reasons={"spectrum": _spectrum_unfitted(2.0)}),
    # every size below the fit's limit (red below a pixel, green and blue
    # 1): (0.003, 0.005, 0.195; 0.022, 0.061; 0.005, 0.039, 0.005)
    _case("Kodak 5201", LEVELS,
          ((.1, 1., 1.), (.6, .86, .73), (.2, .24, .47)),
          _tolerance(.0069, .0064, .039, .005, .041, .013, .012, .0099),
          {"correlation": {"lag 1": .051},
           "histogram": {"shape": .24},
           "spectrum": {"size": .028, "spectrum": .11}},
          reasons={"spectrum": _spectrum_unfitted(2.2)}),
    # every size below the fit's limit (0.6 to 1): (0.005, 0.006, 0.193;
    # 0.028, 0.072; 0.006, 0.197, 0.005)
    _case("Kodak 5213", LEVELS,
          ((.6, .8, 1.), (.7, 1., .3), (.34, .38, .85)),
          _tolerance(.01, .0054, .029, .0071, .039, .011, .013, .0081),
          {"correlation": {"lag 1": .21},
           "histogram": {"intensity": .012, "shape": .23},
           "spectrum": {"size": .036, "spectrum": .12}},
          reasons={"histogram": _histogram_fitted(.6),
                   "spectrum": _spectrum_unfitted(2.8)}),
    # green (1) and blue (1.3) below the fit's limit, blue irregularity
    # 3.43: (0.003, 0.008, 0.189; 0.022, 0.061; 0.004, 0.039, 0.005)
    _case("Kodak 5245", LEVELS,
          ((1.5, 1., 1.3), (.6, .86, 3.43), (.08, .12, .32)),
          _tolerance(.0055, .0078, .039, .005, .037, .012, .0075, .014),
          {"correlation": {"lag 1": .047},
           "histogram": {"intensity": .017, "shape": .23},
           "spectrum": {"size": .028, "spectrum": .098}},
          reasons={"histogram": _histogram_fitted(.8),
                   "spectrum": _spectrum_unfitted(2.2)}),
    # (0.006, 0.007, 0.189; 0.036, 0.083; 0.004, 0.202, 0.005)
    _case("Digital Noise", LEVELS,
          ((1.7, 1.7, 1.7), (.3, .3, .3), (.15, .15, .15)),
          _tolerance(.011, .014, .029, .013, .054, .0092, .0079, .013),
          {"correlation": {"lag 1": .21},
           "histogram": {"shape": .22},
           "spectrum": {"size": .05, "spectrum": .14}},
          reasons={"spectrum": _spectrum_fitted(3.6)}),
]
