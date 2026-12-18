"""The cases of the OCIO parity tests (test_ocio_parity.py, ocio.py).

Each case renders ocio.INPUT through one node of the reference host and
through the plug-in of the same name, at its latest major version, with the
same configuration and params. Its fields:
- "name": the test id prefix;
- "config": the configuration (ocio.CONFIGS): "aces", the reference's ACES
  2.0 cg configuration (fn-nuke_cg-config-v3.0.0_aces-v2.0_ocio-v2.4),
  "nd", its nuke-default configuration, or "ctx", ocio.CTX_OCIO;
- "node" and "knobs": the reference's node class and its knobs, set in
  that order ([knob, value] pairs);
- "ours": (the plug-in identifier, its (param, value) pairs, as
  ocio_parity_render parses them), or None for a case that the plug-in
  can't set up, because it lacks the feature;
- "mask": the Mask input is connected to ocio.MASK (the reference's mask
  input, with its default mask channel, the mask's alpha);
- "error": both sides must fail to render (a missing file, an unknown
  name), and only that is checked;
- "nan": {check: (the ocio.NAMES of pixels, reason)}: the pixels where a
  value that is NaN on both sides passes, though the source pixel has no
  NaN in the check's channels (where it has one, a NaN on both sides
  always passes; anywhere else a NaN fails); at least one value of each
  listed pixel must be NaN on both sides;
- "known": {check: reason} for a known difference, a strict expected
  failure;
- "bound": {check: its twin's bound} for each known difference: the "<case>/
  <check>, bound" twin must pass with it (test_ocio_parity.py), or None for
  a difference without a twin: a case the plug-in can't set up, or one
  whose compared values all fail.

The checks: "rgb" (red, green and blue) and "alpha" of every case, "error"
for the "error" cases, and "rgba" for the cases that the plug-in can't set
up (which always fails: the plug-in that gets the feature gives the case
its "ours" side, and then the case gets "rgb" and "alpha"). The standard
tolerance, STANDARD, is relative above 1: the reference and the plug-ins
use different OpenColorIO libraries (the reference 2.4.2, ours 2.6 here),
whose CPU paths round differently; all the cases that match differ by less
than 4e-6 (measured at openfx-io 5c407ee8, reference host 17.1v3, macOS
arm64). A twin's bound has "tolerance" (relative above 1, as STANDARD),
optionally "exclude" (the ocio.NAMES of the pixels it leaves out, those
where one side is NaN, which no tolerance bounds, or about 1e16 and the
other 0), and "outliers" with "outlier_tolerance" (how many more values
may pass at that looser tolerance only).

The reference's features that the plug-ins lack are cases without "ours":
OCIODisplay's invert, saturation and Matte overlay channel view, the
working space of OCIOCDLTransform and OCIOFileTransform, and
OCIOLookTransform's ignore errors. Their sources are the reference's
docs, its node pages:
https://learn.foundry.com/nuke/content/reference_guide/color_nodes/ociodisplay.html
https://learn.foundry.com/nuke/content/reference_guide/color_nodes/ociocdltransform.html
https://learn.foundry.com/nuke/content/reference_guide/color_nodes/ociofiletransform.html
https://learn.foundry.com/nuke/content/reference_guide/color_nodes/ociolooktransform.html
(Matte overlay, which the OCIODisplay page doesn't list: its
channel_selector knob, which the reference script sets and reads back).

OpenColorIO 2 renders a LUT's nearest interpolation as linear (1D: the
OpenColorIO v2.6.0 source, src/OpenColorIO/ops/lut1d/Lut1DOpData.cpp:223;
3D: src/OpenColorIO/ops/lut3d/Lut3DOpData.cpp:293-301) and a 3D LUT's
best as tetrahedral (Lut3DOpData.cpp:293-295), on both sides: the
nearest and best cases check that the interpolation param and knob are
accepted and render as the library's, but can't tell them from linear
and tetrahedral.

The differences, measured at openfx-io 5c407ee8 with the reference host
17.1v3, black box (renders only), are in each case's "known" reason.
"""

import ocio

STANDARD = 1e-5

SDR = "ACES 2.0 - SDR 100 nits (Rec.709)"
CS, DI, CDL, FT, LC, LT, NT = ("fr.inria.openfx.OCIO" + s for s in (
    "ColorSpace", "Display", "CDLTransform", "FileTransform", "LogConvert",
    "LookTransform", "NamedTransform"))
SRGB = "sRGB Encoded Rec.709 (sRGB)"
# the grade of the CDL cases (also in ocio._CC, the .cc file)
GRADE = [["slope", [1.2, 1., .8]], ["offset", [.01, 0., -.02]],
         ["power", [1.1, 1., .9]], ["saturation", .8]]
OURS_GRADE = [("slope", "1.2,1,0.8"), ("offset", "0.01,0,-0.02"),
              ("power", "1.1,1,0.9"), ("saturation", "0.8")]
DATA = ocio.DATA


# The known differences (measured at openfx-io 5c407ee8 with the reference
# host 17.1v3 on macOS arm64, black box: the renders of these cases)
UNPREMULT = (
    "(Un)premult: the reference's unpremult leaves a pixel whose alpha is"
    " above 1 or not finite as it is (its output is then the plain"
    " conversion), while the plug-ins divide by any alpha above 0 (an"
    " infinite one as FLT_MAX) and give a NaN alpha the plain colour, which"
    " the premult then multiplies to 0 (SupportExt's ofxsUnPremult and"
    " ofxsPremult): the 14 values of the pixels of alpha 1.0001, 1.5, 2,"
    " NaN and inf differ, by at most 6.33 (relative)")
MIX_NAN = (
    "Mix: where the conversion gives a NaN (the NaN pixel), the reference's"
    " mix keeps the NaN, while the plug-ins' mix (SupportExt's"
    " ofxsMaskMix) gives 0; the other pixels match")
ALPHA_VIEW = (
    "Channel View A: the reference shows 0 at the first pixel of the row,"
    " whatever its value (a black-box run of two rows, one the other"
    " reversed, shows 0 at the first pixel, (0.5, 0.5, 0.5, 1) in one and"
    " (-1, -1, -1, 0.5) in the other, and their alpha at the other"
    " pixels), and 0 where the alpha is negative or NaN, where ours shows"
    " the alpha as it is; at the pixels whose red is infinite or NaN"
    " (alpha 1), the reference shows 0 and ours NaN (the output alpha is"
    " NaN on both sides): the 6 values of the pixels -1 (the first) and"
    " a-.5 differ by at most 1, and those of aNaN, inf and nan are 0 in the"
    " reference and NaN in ours")
DISPLAY_CLAMP = (
    "the reference's OCIODisplay clamps its output to 0 where it is negative"
    " or NaN, while the plug-in keeps the library's output: the 16 negative"
    " values differ by at most 1.0 (Display P3, Un-tone-mapped) and 0.69"
    " (ctx.ocio's v2), and the twin leaves out the pixels where ours is NaN"
    " or about -1e16 and the reference 0 (aNaN, aInf, inf, nan; aInf and"
    " inf for v2)")
INF_CDL = (
    "an infinite red gives NaN in red, green and blue on both sides, from"
    " the CDL's saturation, luma + saturation * (x - luma), where luma and x"
    " are infinite (the OpenColorIO v2.6.0 source,"
    " src/OpenColorIO/ops/cdl/CDLOpCPU.cpp:170 and 212-214)")
INF_GAMUT = (
    "an infinite red gives NaN in red, green and blue on both sides, from"
    " the look's ACES 1.3 Reference Gamut Compression, whose distance to"
    " the achromatic axis, (ach - x) / |ach| with ach the largest of red,"
    " green and blue, is NaN where ach is infinite (the OpenColorIO v2.6.0"
    " source, src/OpenColorIO/ops/fixedfunction/FixedFunctionOpCPU.cpp:984,"
    " 1033 and 1062)")
VIEW_ALPHA = (
    "an infinite or NaN red gives a NaN alpha on both sides: the plug-in's"
    " channel view is a 4x4 matrix (OCIO/OCIODisplay.cpp:556-564,"
    " OCIO::MatrixTransform::View), whose alpha row multiplies red by 0,"
    " and 0 times an infinite or NaN value is NaN (the same view without a"
    " channel selector, d_sdr, keeps alpha 1); the reference gives the same"
    " NaN alpha, black box (a logged run of its Channel View A)")
P3_ALPHA = (
    "an infinite or NaN red gives a NaN alpha on both sides, from the view"
    " itself: the reference's bundled PyOpenColorIO 2.4.2, run black box on"
    " the same display and view outside the node, gives it too")
NAN_CDL = {"rgb": (("inf",), INF_CDL)}
NAN_GAMUT = {"rgb": (("inf",), INF_GAMUT)}
NAN_VIEW = {"alpha": (("inf", "nan"), VIEW_ALPHA)}
DEFAULT_ROLE = (
    "%s's default colourspace is the config's reference role, which the"
    " ACES configuration doesn't have: the plug-in fails to render at its"
    " defaults, where the reference defaults to scene_linear (openfx-io#720,"
    " a decision for the maintainer): every value fails, so there is no"
    " twin")


def case(name, config, node, knobs, ours, **fields):
    """A case: see the module docstring."""
    c = {"name": name, "config": config, "node": node, "knobs": knobs,
         "ours": ours}
    c.update(fields)
    return c


def _cs(name, src, dst, knobs=(), params=(), config="aces", **fields):
    """An OCIOColorSpace case from src to dst."""
    return case(name, config, "OCIOColorSpace",
                [["in_colorspace", src], ["out_colorspace", dst]]
                + list(knobs),
                (CS, [("ocioInputSpace", src), ("ocioOutputSpace", dst)]
                 + list(params)), **fields)


def _display(name, src, display, view, knobs=(), params=(), config="aces",
             **fields):
    """An OCIODisplay case."""
    return case(name, config, "OCIODisplay",
                [["colorspace", src], ["display", display], ["view", view]]
                + list(knobs),
                (DI, [("ocioInputSpace", src), ("display", display),
                      ("view", view)] + list(params)), **fields)


def _look(name, src, dst, look, knobs=(), params=(), config="aces",
          **fields):
    """An OCIOLookTransform case (our Look Combination, not Single Look)."""
    return case(name, config, "OCIOLookTransform",
                [["in_colorspace", src], ["out_colorspace", dst],
                 ["look", look]] + list(knobs),
                (LT, [("ocioInputSpace", src), ("ocioOutputSpace", dst),
                      ("singleLook", "0"), ("lookCombination", look)]
                 + list(params)), **fields)


def _file(name, path, knobs=(), params=(), **fields):
    """An OCIOFileTransform case of a data file."""
    return case(name, "aces", "OCIOFileTransform",
                [["file", DATA + path]] + list(knobs),
                (FT, [("file", DATA + path)] + list(params)), **fields)


def _missing(name, config, node, knobs, feature, **fields):
    """A case that the plug-in can't set up: it lacks the feature."""
    return case(name, config, node, knobs, None,
                known={"rgba": "the plug-in has no %s (a feature of the"
                       " reference's node, its docs)" % feature},
                bound={"rgba": None}, **fields)


CASES = [
    # OCIOColorSpace
    _cs("cs_srgb", "ACEScg", SRGB),
    _cs("cs_cct", "ACEScg", "ACEScct"),
    _cs("cs_inv", "ACES2065-1", "Linear Rec.709 (sRGB)",
        [["reverse_transform", True]], [("ocioInverse", "1")]),
    _cs("cs_roles", "scene_linear", "compositing_log"),
    _cs("cs_display_cs", "ACEScg", "sRGB - Display"),
    _cs("cs_unpremult", "ACEScg", SRGB, [["unpremult", "alpha"]],
        [("premult", "1"), ("premultChannel", "3")],
        known={"rgb": UNPREMULT}, bound={"rgb": {
            "tolerance": STANDARD, "outliers": 14,
            "outlier_tolerance": 6.4}}),
    _cs("cs_mix", "ACEScg", SRGB, [["mix", .5]], [("mix", "0.5")],
        known={"rgb": MIX_NAN}, bound={"rgb": {
            "tolerance": STANDARD, "exclude": ("nan",)}}),
    _cs("cs_mask", "ACEScg", "ACEScct", mask=True),
    _cs("nd_cs_srgb", "linear", "sRGB", config="nd"),
    _cs("nd_cs_cineon", "linear", "Cineon", config="nd"),
    _cs("ctx_default", "lin", "shotcs", config="ctx", nan=NAN_CDL),
    _cs("ctx_cccid", "lin", "shotcs",
        [["key1", "CCCID"], ["value1", "shot2"]],
        [("key1", "CCCID"), ("value1", "shot2")], config="ctx",
        nan=NAN_CDL),
    _cs("ctx_shot", "lin", "shotcs",
        [["key1", "CCCID"], ["value1", "shot2"], ["key2", "SHOT"],
         ["value2", "other"]],
        [("key1", "CCCID"), ("value1", "shot2"), ("key2", "SHOT"),
         ("value2", "other")], config="ctx", nan=NAN_CDL),
    _cs("ctx_rev", "lin", "logc", [["reverse_transform", True]],
        [("ocioInverse", "1")], config="ctx"),
    _cs("cs_badname", "nosuchspace", "lin", config="ctx", error=True),
    # OCIODisplay
    _display("d_sdr", "ACEScg", "sRGB - Display", SDR),
    _display("d_gain_gamma", "ACEScg", "sRGB - Display", SDR,
             [["gain", 2.], ["gamma", 2.2]],
             [("gain", "2"), ("gamma", "2.2")]),
    _display("d_luma", "ACEScg", "sRGB - Display", SDR,
             [["channel_selector", "Luminance"]], [("channelSelector", "5")],
             nan=NAN_VIEW),
    _display("d_R", "ACEScg", "sRGB - Display", SDR,
             [["channel_selector", "R"]], [("channelSelector", "1")],
             nan=NAN_VIEW),
    _display("d_A", "ACEScg", "sRGB - Display", SDR,
             [["channel_selector", "A"]], [("channelSelector", "4")],
             nan=NAN_VIEW,
             known={"rgb": ALPHA_VIEW}, bound={"rgb": {
                 "tolerance": STANDARD, "exclude": ("aNaN", "inf", "nan"),
                 "outliers": 6, "outlier_tolerance": 1.001}}),
    _display("d_untonemapped_p3", "ACEScg", "Display P3 - Display",
             "Un-tone-mapped", nan={"alpha": (("inf", "nan"), P3_ALPHA)},
             known={"rgb": DISPLAY_CLAMP}, bound={"rgb": {
                 "tolerance": STANDARD,
                 "exclude": ("aNaN", "aInf", "inf", "nan"),
                 "outliers": 16, "outlier_tolerance": 1.001}}),
    _display("nd_d_srgb", "linear", "default", "sRGB", config="nd"),
    _display("d_ctx", "lin", "disp1", "v2",
             [["key1", "CCCID"], ["value1", "shot2"]],
             [("key1", "CCCID"), ("value1", "shot2")], config="ctx",
             known={"rgb": DISPLAY_CLAMP}, bound={"rgb": {
                 "tolerance": STANDARD, "exclude": ("aInf", "inf"),
                 "outliers": 16, "outlier_tolerance": .7}}),
    case("d_default", "aces", "OCIODisplay", [], (DI, []),
         known={"rgb": DEFAULT_ROLE % "OCIODisplay",
                "alpha": DEFAULT_ROLE % "OCIODisplay"},
         bound={"rgb": None, "alpha": None}),
    _missing("d_sat", "aces", "OCIODisplay",
             [["colorspace", "ACEScg"], ["display", "sRGB - Display"],
              ["view", SDR], ["saturation", .5]], "Saturation"),
    _missing("d_inv", "aces", "OCIODisplay",
             [["colorspace", "ACEScg"], ["display", "sRGB - Display"],
              ["view", SDR], ["invert", True]], "inverse direction"),
    _missing("d_matte", "aces", "OCIODisplay",
             [["colorspace", "ACEScg"], ["display", "sRGB - Display"],
              ["view", SDR], ["channel_selector", "Matte overlay"]],
             "Matte overlay channel view"),
    # OCIOCDLTransform
    case("cdl_fwd", "aces", "OCIOCDLTransform", GRADE, (CDL, OURS_GRADE),
         nan=NAN_CDL),
    case("cdl_inv", "aces", "OCIOCDLTransform", GRADE + [["invert", True]],
         (CDL, OURS_GRADE + [("direction", "1")])),
    case("cdl_file_cc", "aces", "OCIOCDLTransform",
         [["read_from_file", True], ["file", DATA + "grade.cc"]],
         (CDL, [("readFromFile", "1"), ("file", DATA + "grade.cc")]),
         nan=NAN_CDL),
    case("cdl_file_ccc", "aces", "OCIOCDLTransform",
         [["read_from_file", True], ["file", DATA + "grade.ccc"],
          ["cccid", "shot2"]],
         (CDL, [("readFromFile", "1"), ("file", DATA + "grade.ccc"),
                ("cccId", "shot2")]), nan=NAN_CDL),
    _missing("cdl_ws", "aces", "OCIOCDLTransform",
             GRADE + [["working_space", "ACEScct"]], "working space"),
    # OCIOFileTransform
    _file("ft_1d", "gamma1d.cube", params=[("interpolation", "1")]),
    _file("ft_1d_nearest", "gamma1d.cube", [["interpolation", "nearest"]],
          [("interpolation", "0")]),
    _file("ft_1d_inv", "gamma1d.cube", [["invert", True]],
          [("interpolation", "1"), ("direction", "1")]),
    _file("ft_3d_nearest", "twist3d.cube", [["interpolation", "nearest"]],
          [("interpolation", "0")]),
    _file("ft_3d_linear", "twist3d.cube", [["interpolation", "linear"]],
          [("interpolation", "1")]),
    _file("ft_3d_tetra", "twist3d.cube", [["interpolation", "tetrahedral"]],
          [("interpolation", "2")]),
    _file("ft_3d_best", "twist3d.cube", [["interpolation", "best"]],
          [("interpolation", "3")]),
    _file("ft_3d_inv", "twist3d.cube", [["invert", True]],
          [("interpolation", "1"), ("direction", "1")]),
    _file("ft_ccc", "grade.ccc", [["cccid", "shot2"]], [("cccId", "shot2")],
          nan=NAN_CDL),
    _missing("ft_ws", "aces", "OCIOFileTransform",
             [["file", DATA + "gamma1d.cube"], ["working_space", "ACEScct"]],
             "working space"),
    # OCIOLogConvert
    case("lc_lin2log", "aces", "OCIOLogConvert",
         [["operation", "lin to log"]], (LC, [("operation", "1")])),
    case("lc_log2lin", "aces", "OCIOLogConvert",
         [["operation", "log to lin"]], (LC, [("operation", "0")])),
    case("nd_lc_lin2log", "nd", "OCIOLogConvert",
         [["operation", "lin to log"]], (LC, [("operation", "1")])),
    case("nd_lc_log2lin", "nd", "OCIOLogConvert",
         [["operation", "log to lin"]], (LC, [("operation", "0")])),
    # OCIOLookTransform
    _look("lt_gc", "ACEScg", "ACEScg",
          "ACES 1.3 Reference Gamut Compression", nan=NAN_GAMUT),
    _look("lt_gc_inv", "ACEScg", "ACEScg",
          "ACES 1.3 Reference Gamut Compression", [["invert", True]],
          [("direction", "1")], nan=NAN_GAMUT),
    _look("lt_gc_srgb", "ACEScg", SRGB,
          "ACES 1.3 Reference Gamut Compression", nan=NAN_GAMUT),
    _look("lt_shot", "lin", "lin", "shotlook", config="ctx", nan=NAN_CDL),
    _look("lt_pm", "lin", "lin", "shotlook, -shotlook", config="ctx"),
    _look("lt_fallback", "lin", "lin", "missinglook | shotlook",
          config="ctx", nan=NAN_CDL),
    _look("lt_logc", "lin", "logc", "shotlook", config="ctx"),
    _look("lt_logc_inv", "lin", "logc", "shotlook", [["invert", True]],
          [("direction", "1")], config="ctx"),
    _look("lt_missing", "lin", "lin", "missinglook", config="ctx",
          error=True),
    _look("lt_unknown", "lin", "lin", "nosuchlook", config="ctx",
          error=True),
    case("lt_default", "aces", "OCIOLookTransform", [], (LT, []),
         known={"rgb": DEFAULT_ROLE % "OCIOLookTransform",
                "alpha": DEFAULT_ROLE % "OCIOLookTransform"},
         bound={"rgb": None, "alpha": None}),
    _missing("lt_ignore_errors", "ctx", "OCIOLookTransform",
             [["in_colorspace", "lin"], ["out_colorspace", "lin"],
              ["look", "missinglook"], ["ignore_errors", True]],
             "ignore errors"),
    # OCIONamedTransform
    case("nt_srgb", "aces", "OCIONamedTransform",
         [["named_transform", "sRGB - Curve"]],
         (NT, [("namedTransform", "sRGB - Curve")])),
]
