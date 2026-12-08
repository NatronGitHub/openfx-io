"""The parity tests: a few checks per case of cases.py and scale.

At each scale (1, and the reference's proxy scales 1/2 and 1/4), ReadOIIO
must read a file as the tests/nuke reference does:
- bounds: the same output bounds, in pixels at that scale (rounded out for
  a size that doesn't halve exactly: an accepted difference, cases.py);
- level: the same stored level (samples.py: blue = level / 8), for the
  samples with these markers (level L at the scale 1/2^L for the
  "stored_levels" cases, an accepted difference, cases.py);
- components (the "channels" cases, at scale 1): ReadOIIO's output
  components are those of the reference's channels (Alpha for alpha only,
  RGB for colour channels, RGBA for colour and alpha);
- pixels: the same red, green and alpha (all four channels for the
  "channels" cases) where both images are defined (at proxy scales, for
  the "stored_levels" cases: all four channels of the file's MIP level,
  as OpenImageIO reads it)
  (for a data window smaller than the display window, at proxy scales: in
  the interior of the scaled data window);
- edge (the same windows, at proxy scales): the outer row and column of
  the scaled data window have alpha in (0, 1], and ReadOIIO's output is
  black outside that window.
A known difference is a strict expected failure (cases.py): a change that
fixes it makes the test fail as XPASS(strict), so the change must remove
the case's "known" entry.
"""

import math

import pytest

pytest.importorskip("numpy")
pytest.importorskip("OpenImageIO")

import cases  # noqa: E402  (after the skips above)
import harness  # noqa: E402
import samples  # noqa: E402


def _checks(case, scale):
    """The checks of a case at a scale."""
    checks = ["bounds", "pixels"]
    if case.get("channels") and scale == 1.:
        checks.append("components")
    if case.get("markers"):
        checks.append("level")
    if case.get("window") and scale != 1.:
        checks.append("edge")
    return checks


def _params():
    """The pytest parameters: (case, scale, check), with their marks."""
    params = []
    for case in cases.CASES:
        for scale in harness.SCALES:
            for check in _checks(case, scale):
                marks = [pytest.mark.reference]
                known = case.get("known", {}).get((check, scale))
                if known:
                    marks.append(pytest.mark.xfail(
                        strict=True, raises=AssertionError, reason=known))
                params.append(pytest.param(
                    case, scale, check, marks=marks,
                    id="%s/%g/%s" % (case["name"], scale, check)))
    return params


def _check_edge(ref, scale, ofx_image):
    """The edge of the scaled data window, and the black border around it.

    Every pixel of the outer row and column of the scaled data window has
    alpha in (0, 1] (it is partly or wholly covered), and every pixel of
    ReadOIIO's output outside that window is black (its border).
    """
    x1, y1, x2, y2 = harness.scaled_data_window(ref, scale)
    for y in range(y1, y2):
        for x in range(x1, x2):
            if x in (x1, x2 - 1) or y in (y1, y2 - 1):
                a = float(ofx_image.at(x, y)[3])
                assert 0. < a <= 1., (
                    "x=%d y=%d, on the edge of the scaled data window %r: "
                    "alpha %.6g" % (x, y, (x1, y1, x2, y2), a))
    bx1, by1, bx2, by2 = ofx_image.bounds
    for y in range(by1, by2):
        for x in range(bx1, bx2):
            if not (x1 <= x < x2 and y1 <= y < y2):
                assert not ofx_image.at(x, y).any(), (
                    "x=%d y=%d, outside the scaled data window %r: %r"
                    % (x, y, (x1, y1, x2, y2), ofx_image.at(x, y)))


@pytest.mark.parametrize("case,scale,check", _params())
def test_parity(case, scale, check, renderer):
    """ReadOIIO reads the case's file as the reference does, at scale."""
    tool = samples.missing_tool(case["sample"])
    if tool:
        pytest.skip("%s not found: set $%s or PATH" % (tool, tool.upper()))
    ref, ofx, levels = renderer.results(case)
    ref_image = ref["renders"]["%g" % scale]["image"]
    ofx_image = ofx[scale]
    assert ref_image is not None, "the reference rendered nothing"
    assert ofx_image is not None, "ReadOIIO rendered nothing"
    if check == "bounds":
        if scale in case.get("rounded_out", ()):
            expected = harness.rounded_out_bounds(ref, scale)
        else:
            expected = harness.reference_bounds(ref, scale)
        assert ofx_image.bounds == expected, (
            "bounds: expected %r (reference %r), ReadOIIO %r"
            % (expected, harness.reference_bounds(ref, scale),
               ofx_image.bounds))
    elif check == "level":
        ref_level = harness.stored_level(ref_image)
        ofx_level = harness.stored_level(ofx_image)
        if scale in levels:
            # (an accepted difference: ReadOIIO reads the stored level)
            expected = int(round(math.log2(1. / scale)))
            assert ofx_level == expected, (
                "stored level: expected %r (reference %r), ReadOIIO %r"
                % (expected, ref_level, ofx_level))
        else:
            assert ofx_level == ref_level, (
                "stored level: reference %r, ReadOIIO %r"
                % (ref_level, ofx_level))
    elif check == "edge":
        _check_edge(ref, scale, ofx_image)
    elif check == "components":
        expected = harness.reference_components(ref)
        assert ofx_image.comps == expected, (
            "components: reference %r (channels %r), ReadOIIO %r"
            % (expected, ref["default"]["channels"], ofx_image.comps))
    elif scale in levels:
        # (an accepted difference: ReadOIIO's pixels are the stored level's)
        worst, where = harness.compare_images(levels[scale], ofx_image,
                                              "rgba")
        assert worst <= case["tolerance"], (
            "max diff %.3g > %.3g with the stored level, at %s"
            % (worst, case["tolerance"], where))
    else:
        region = None
        if case.get("window") and scale != 1.:
            # the interior: the reference's edge weights are an accepted
            # difference (cases.py)
            x1, y1, x2, y2 = harness.scaled_data_window(ref, scale)
            region = (x1 + 1, y1 + 1, x2 - 1, y2 - 1)
        # (the samples of several channels have blue markers, compared by the
        # "level" check; the channels cases compare all four)
        worst, where = harness.compare_images(
            ref_image, ofx_image, "rgba" if case.get("channels") else "rga",
            region)
        assert worst <= case["tolerance"], (
            "max diff %.3g > %.3g at %s" % (worst, case["tolerance"], where))
