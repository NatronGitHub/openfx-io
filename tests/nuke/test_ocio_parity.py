"""The OCIO parity tests: the OCIO plug-ins render as the reference's nodes.

For each case of ocio_cases.py, the plug-in (at its latest major version)
must render the source row (ocio.INPUT) as the reference host's OCIO node of
the same name with the same configuration and params, within the standard
tolerance (ocio_cases.STANDARD, relative above 1):
- rgb: red, green and blue;
- alpha: alpha;
- error (the cases whose node can't render, e.g. a missing look file): both
  sides fail;
- rgba (the cases that the plug-in can't set up): always fails.
A known difference is a strict expected failure, and its twin, "<case>/
<check>, bound", must pass at the case's bound (ocio_cases.py): a change
that fixes a difference makes the first fail as XPASS(strict), so the
change must remove the check from the case's "known" and "bound", and a
change that moves it updates the bound.
"""

import pytest

pytest.importorskip("numpy")
pytest.importorskip("OpenImageIO")

import harness  # noqa: E402  (after the skips above)
import ocio  # noqa: E402
import ocio_cases  # noqa: E402


def checks(case):
    """The checks of a case."""
    if case.get("error"):
        return ("error",)
    if case["ours"] is None:
        return ("rgba",)
    return ("rgb", "alpha")


def _params():
    """The pytest parameters: (case, check, twin), with their marks."""
    params = []
    names = set()
    for case in ocio_cases.CASES:
        if case["name"] in names:
            raise ValueError("two cases named %s" % case["name"])
        names.add(case["name"])
        known = case.get("known", {})
        bound = case.get("bound", {})
        if set(known) != set(bound) or not set(known) <= set(checks(case)):
            raise ValueError("%s: every known difference needs its bound (or"
                             " None), and only those of its checks %r: known"
                             " %r, bound %r" % (case["name"], checks(case),
                                                sorted(known), sorted(bound)))
        for check, (pixels, reason) in case.get("nan", {}).items():
            if (check not in checks(case) or not reason or not pixels
                    or not set(pixels) <= set(ocio.NAMES)):
                raise ValueError("%s: bad \"nan\" of %s: %r" % (
                    case["name"], check, (pixels, reason)))
        for check in checks(case):
            marks = [pytest.mark.reference]
            if check in known:
                marks.append(pytest.mark.xfail(
                    strict=True, raises=AssertionError, reason=known[check]))
            params.append(pytest.param(
                case, check, False, marks=marks,
                id="%s/%s" % (case["name"], check)))
            if bound.get(check) is not None:
                params.append(pytest.param(
                    case, check, True, marks=[pytest.mark.reference],
                    id="%s/%s, bound" % (case["name"], check)))
    return params


@pytest.mark.parametrize("case,check,twin", _params())
def test_ocio_parity(case, check, twin, ocio_renderer):
    """The plug-in renders the case as the reference (or within its bound)."""
    ref, ours = ocio_renderer.results(case)
    if ref["knobs"]:
        # (not an AssertionError: a broken case is never an expected failure)
        raise harness.CaseError("the reference's knobs that didn't take their"
                                " value (knob, set, got): %r" % ref["knobs"])
    if ref["broken"]:
        raise harness.CaseError("the reference's render is broken: "
                                + ref["broken"])
    assert ours is not None, "the plug-in can't set up the case"
    assert not ours["missing"], ("the plug-in lacks the params %r"
                                 % ours["missing"])
    if check == "error":
        assert ref["error"], "the reference rendered without an error"
        assert ours["status"] != 0, "the plug-in rendered without an error"
        return
    if ref["error"]:
        raise harness.CaseError("the reference failed to render")
    assert ours["status"] == 0, ("the plug-in failed to render (status %d):"
                                 " %s" % (ours["status"], ours["error"]))
    channels = {"rgb": "rgb", "alpha": "a"}[check]
    nan = case.get("nan", {}).get(check, ((), None))[0]
    if twin:
        bound = case["bound"][check]
        failed = ocio.compare(ref["px"], ours["px"], channels,
                              bound["tolerance"], bound.get("outliers", 0),
                              bound.get("outlier_tolerance"),
                              bound.get("exclude", ()), nan)
    else:
        failed = ocio.compare(ref["px"], ours["px"], channels,
                              ocio_cases.STANDARD, nan=nan)
    assert not failed, "%d values differ: %s" % (len(failed),
                                                 "; ".join(failed))
