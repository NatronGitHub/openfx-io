"""The SeGrain parity tests: the statistics of the grain (grain.py).

For each case of grain_cases.py, SeGrain's grain must have the statistics
of the reference's Grain node, at every brightness level of the case, in
red, green and blue:
- histogram: the same mean (in standard deviations), intensity (standard
  deviation) and shape (the normalised quantiles);
- spectrum: the same grain size (the centroid of the power spectrum) and
  spectrum shape (the normalised radial power spectrum);
- correlation: the same correlations between the channels, and between
  the grain of a frame and that of the frames 1 and 16 later.
Each check is one test, whose differences must stay within the case's
standard tolerances (its "tolerance": twice its sampling spread). A known
difference is a strict expected failure (grain_cases.py), and its twin,
"<case>/<check>, bound", must pass at the case's bound: a change that
fixes a difference makes the first fail as XPASS(strict), so the change
must remove the check from the case's bounds, and a change that moves it
updates the bound. A twin leaves out the statistics whose bound is None
(a difference that every value has, a strict expected failure alone), and
checks the case's "own" limits: SeGrain's own values of a reference
defect it must not copy.
"""

import pytest

pytest.importorskip("numpy")
pytest.importorskip("OpenImageIO")

import grain  # noqa: E402  (after the skips above)
import grain_cases  # noqa: E402


def _params():
    """The pytest parameters: (case, check, twin), with their marks."""
    params = []
    for case in grain_cases.CASES:
        known = case.get("known", {})
        bound = case.get("bound", {})
        if set(case["tolerance"]) != set(grain.STATISTICS):
            raise ValueError("%s: the tolerance needs %r"
                             % (case["name"], grain.STATISTICS))
        if set(known) != set(bound):
            raise ValueError("%s: every known difference needs its bound, and"
                             " only those: known %r, bound %r"
                             % (case["name"], sorted(known), sorted(bound)))
        for check in grain.CHECKS:
            marks = [pytest.mark.reference]
            if check in known:
                marks.append(pytest.mark.xfail(
                    strict=True, raises=AssertionError, reason=known[check]))
            params.append(pytest.param(
                case, check, False, marks=marks,
                id="%s/%s" % (case["name"], check)))
            if check in bound:
                params.append(pytest.param(
                    case, check, True, marks=[pytest.mark.reference],
                    id="%s/%s, bound" % (case["name"], check)))
    return params


@pytest.mark.parametrize("case,check,twin", _params())
def test_grain_parity(case, check, twin, grain_renderer):
    """SeGrain's grain has the reference's statistics (or the bound's)."""
    stats = grain_renderer.statistics(case)
    worst, spread = grain.measure(stats, check)
    tolerances = dict(case["tolerance"])
    if twin:
        tolerances.update(case["bound"][check])
    failed = ["%s %.3g > %.3g (%s)" % (k, d, tolerances[k], where)
              for k, (d, where) in sorted(worst.items())
              if tolerances[k] is not None and not d <= tolerances[k]]
    if twin:
        for k, limit in sorted(case["own"].get(check, {}).items()):
            value, where = grain.own_worst(stats, k)
            if not value <= limit:
                failed.append("SeGrain's own %s %.3g > %.3g (%s)"
                              % (k, value, limit, where))
    assert not failed, (
        "%s: %s; the spread between the seeds of one side: %s"
        % (check, ", ".join(failed),
           ", ".join("%s %.3g" % kv for kv in sorted(spread.items()))))
