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
- "ours": the plug-in identifier and its (param, value) pairs, as
  ocio_parity_render parses them;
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
  a difference without a twin, one whose compared values all fail.

The checks: "rgb" (red, green and blue) and "alpha" of every case, and
"error" for the "error" cases. The standard
tolerance, STANDARD, is relative above 1: the reference and the plug-ins
use different OpenColorIO libraries (the reference 2.4.2, ours 2.6 here),
whose CPU paths round differently; all the cases that match differ by less
than 4e-6 (measured at openfx-io 5c407ee8, reference host 17.1v3, macOS
arm64). A twin's bound has "tolerance" (relative above 1, as STANDARD),
optionally "exclude" (the ocio.NAMES of the pixels it leaves out, those
where one side is NaN, which no tolerance bounds, or about 1e16 and the
other 0), and "outliers" with "outlier_tolerance" (how many more values
may pass at that looser tolerance only).

The cases d_sat, d_inv, d_matte, cdl_ws, ft_ws and lt_ignore_errors are
the reference's features that the plug-ins follow (OCIODisplay's invert,
saturation and Matte overlay channel view, the working space of
OCIOCDLTransform and OCIOFileTransform, and OCIOLookTransform's ignore
errors), from the reference's docs, its node pages:
https://learn.foundry.com/nuke/content/reference_guide/color_nodes/ociodisplay.html
https://learn.foundry.com/nuke/content/reference_guide/color_nodes/ociocdltransform.html
https://learn.foundry.com/nuke/content/reference_guide/color_nodes/ociofiletransform.html
https://learn.foundry.com/nuke/content/reference_guide/color_nodes/ociolooktransform.html
(Matte overlay, which the OCIODisplay page doesn't list: its
channel_selector knob, which the reference script sets and reads back;
the plug-in follows the open-source OCIODisplay node of OpenColorIO
1.1.1's Nuke plug-ins, src/nuke/OCIODisplay/OCIODisplay.cpp:442-451).
A run of the reference host found the differences of d_inv (the
libraries) and d_matte (the reference's first pixel), and the NaN alphas
of d_sat; cdl_ws, ft_ws and lt_ignore_errors match.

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
    " channel view is a 4x4 matrix (OCIO::MatrixTransform::View, in the"
    " channel view of OCIODisplayPlugin::getProcessor() in"
    " OCIO/OCIODisplay.cpp), whose alpha row multiplies red by 0,"
    " and 0 times an infinite or NaN value is NaN (the same view without a"
    " channel selector, d_sdr, keeps alpha 1); the reference gives the same"
    " NaN alpha, black box (a logged run of its Channel View A)")
P3_ALPHA = (
    "an infinite or NaN red gives a NaN alpha on both sides, from the view"
    " itself: the reference's bundled PyOpenColorIO 2.4.2, run black box on"
    " the same display and view outside the node, gives it too")
# (the cases of the reference's features, measured with the reference host
# 17.1v3 on macOS arm64, black box: the renders of these cases, and its
# bundled PyOpenColorIO for INVERSE_PEAK)
SAT_ALPHA = (
    "an infinite or NaN red gives a NaN alpha on both sides: the plug-in's"
    " saturation is a 4x4 matrix (OCIO::MatrixTransform::Sat), whose alpha"
    " row multiplies red by 0, and 0 times an infinite or NaN value is NaN;"
    " the reference gives the same NaN alpha, black box")
INVERSE_PEAK = (
    "the inverse of the display view at and above the display's peak (the"
    " pixels 1, 1.5, 4, 16 and big, whose colour is 1 or more): the"
    " reference gives (127.9997, 127.9996, 127.9996), the plug-in"
    " (127.947, 128.0146, 128.0019); the reference's bundled"
    " PyOpenColorIO 2.4.2 gives the reference's values outside the node,"
    " and OpenColorIO 2.6.0 the plug-in's (DisplayViewTransform inverse,"
    " black box): a difference of the libraries, the 15 values within"
    " 4.2e-4 (relative)")
MATTE_FIRST_PIXEL = (
    "Channel View Matte overlay: the reference shows 0 at the first pixel"
    " of the row (-1, whose display colour is 0), where the overlay gives"
    " 0.5 in red, as its Channel View A does (ALPHA_VIEW); the other values"
    " match")
MATTE_NAN = (
    "a NaN alpha gives a NaN colour on both sides: the overlay mixes the"
    " colour with red by half the alpha")
NAN_CDL = {"rgb": (("inf",), INF_CDL)}
NAN_GAMUT = {"rgb": (("inf",), INF_GAMUT)}
NAN_VIEW = {"alpha": (("inf", "nan"), VIEW_ALPHA)}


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


CASES = [
    # OCIOColorSpace
    _cs("cs_srgb", "ACEScg", SRGB),
    _cs("cs_cct", "ACEScg", "ACEScct"),
    _cs("cs_inv", "ACES2065-1", "Linear Rec.709 (sRGB)",
        [["reverse_transform", True]], [("ocioInverse", "1")]),
    _cs("cs_roles", "scene_linear", "compositing_log"),
    _cs("cs_display_cs", "ACEScg", "sRGB - Display"),
    # (Un)premult: the plug-ins' Reference rule (SupportExt's PremultRuleEnum)
    # is the reference's: black where the alpha (1 - alpha with Invert, the
    # reference's invert_unpremult) is 0 or less, the plain conversion where
    # it is 1 or more, infinite or NaN, and the alpha unchanged. (The
    # reference's OCIODisplay has no (un)premult, so the plug-in's follows
    # this rule, not a measured parity, and isn't a case here.)
    _cs("cs_unpremult", "ACEScg", SRGB, [["unpremult", "alpha"]],
        [("premult", "1"), ("premultChannel", "3")]),
    _cs("cs_invert_unpremult", "ACEScg", SRGB,
        [["unpremult", "alpha"], ["invert_unpremult", True]],
        [("premult", "1"), ("premultChannel", "3"), ("premultInvert", "1")]),
    # an identity transform with (un)premult: the source, every pixel as it
    # is (alpha 0 or less, infinite and NaN included), with and without
    # invert_unpremult
    _cs("cs_identity_unpremult", "ACEScg", "ACEScg", [["unpremult", "alpha"]],
        [("premult", "1"), ("premultChannel", "3")]),
    _cs("cs_identity_invert_unpremult", "ACEScg", "ACEScg",
        [["unpremult", "alpha"], ["invert_unpremult", True]],
        [("premult", "1"), ("premultChannel", "3"), ("premultInvert", "1")]),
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
    # (the defaults: the role scene_linear, as the reference, openfx-io#720)
    case("d_default", "aces", "OCIODisplay", [], (DI, [])),
    _display("d_sat", "ACEScg", "sRGB - Display", SDR, [["saturation", .5]],
             [("saturation", "0.5")],
             nan={"alpha": (("inf", "nan"), SAT_ALPHA)}),
    _display("d_inv", "ACEScg", "sRGB - Display", SDR, [["invert", True]],
             [("direction", "1")],
             known={"rgb": INVERSE_PEAK}, bound={"rgb": {
                 "tolerance": STANDARD, "outliers": 15,
                 "outlier_tolerance": 4.2e-4}}),
    _display("d_matte", "ACEScg", "sRGB - Display", SDR,
             [["channel_selector", "Matte overlay"]],
             [("channelSelector", "6")],
             nan={"rgb": (("aNaN",), MATTE_NAN)},
             known={"rgb": MATTE_FIRST_PIXEL}, bound={"rgb": {
                 "tolerance": STANDARD, "outliers": 1,
                 "outlier_tolerance": .501}}),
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
    # (the working space: GenericOCIO's input colorspace param)
    case("cdl_ws", "aces", "OCIOCDLTransform",
         GRADE + [["working_space", "ACEScct"]],
         (CDL, OURS_GRADE + [("ocioInputSpace", "ACEScct")])),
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
    _file("ft_ws", "gamma1d.cube", [["working_space", "ACEScct"]],
          [("interpolation", "1"), ("ocioInputSpace", "ACEScct")]),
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
         nan=NAN_GAMUT),
    _look("lt_ignore_errors", "lin", "lin", "missinglook",
          [["ignore_errors", True]], [("ignoreErrors", "1")], config="ctx"),
    # OCIONamedTransform
    case("nt_srgb", "aces", "OCIONamedTransform",
         [["named_transform", "sRGB - Curve"]],
         (NT, [("namedTransform", "sRGB - Curve")])),
]
