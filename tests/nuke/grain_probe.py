#!/usr/bin/env python3
"""Measures, on the reference's renders, what SeGrain 2 takes from its Grain.

The reference's Grain is a gizmo (Grain2.gizmo, which ships in readable
form): one Noise node per channel with size {w h}, xrotate = yrotate =
45 * irregularity, zoffset = frame + k * seed + irregularity / 2 and 2
octaves, a MergeExpression that adds the grain, and a Copy masked by the
input's alpha behind a Switch on its "maskgrain" knob. What the gizmo
doesn't say, how the Noise node samples its noise and how the mask weighs
the grain, this script measures on black-box renders (no other source):

1. the alpha mask: the Grain of a constant image whose alpha is 0, 0.25, 1,
   1.5 or -0.5, with maskgrain and maskinvert off and on. The weight of the
   grain is the least-squares factor between the grain with and without
   the mask. Expected (SeGrain's Apply Only Through Alpha and Invert Alpha):
   the alpha clamped to [0, 1], or one minus it, with the alpha passed
   through. What it does with an RGB input and maskgrain on (it fails to
   render) is printed, for information only: SeGrain doesn't take it.
2. the sampling position: the Grain at irregularity 0, size 4 and an integer
   zoffset, where every sample at a pixel (4i, 4j) is a lattice point of the
   gradient noise, whose value is 0 there. Expected (SeGrain samples the
   pixel (x, y), not its centre): a grain of 0 at those pixels.
3. the order of the rotations: a Noise node (1 octave) at xrotate = yrotate
   = 27 degrees, for each candidate inverse transform R of the sample point.
   The noise lattice repeats every 16 along z (SupportExt's ofxsNoise.h,
   "measured" notes), so moving zoffset by 16 R[2][2] and sizing the axes so
   that the same move is a shift of 32 pixels gives the same image, shifted,
   for the right R only. Expected: a correlation of 1 for Rx(-a) Ry(-a), and
   about 0 for the other orders and signs.

Run it on its own, with $REFHOST_RUN set (SupportExt's parity/refhost.py):
    python3 grain_probe.py "$(mktemp -d /tmp/ff9/grain_probe.XXXXXX)"
(a work directory under /tmp/ff9; without one, a new temporary directory).
It prints the measurements and ends with "PASS" when each is as expected.
"""

import math
import os
import sys
import tempfile

import numpy as np

import harness

sys.path.insert(0, os.path.join(
    os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(
        __file__)))), "SupportExt", "parity"))
import grainstats  # noqa: E402  pylint: disable=wrong-import-position  # pyright: ignore[reportMissingImports]
import refhost  # noqa: E402  pylint: disable=wrong-import-position  # pyright: ignore[reportMissingImports]

ALPHAS = (0., .25, 1., 1.5, -.5)
ANGLE = 27.  # degrees, the rotations of the order probe
SHIFT = 32.  # pixels, the shift of the lattice period along each axis
Z1 = .37  # the zoffset of the first image of the order probe
TIMEOUT = 600  # seconds

# The script of the reference. cfg is written into it, so that it takes no
# argument. It uses 5 node objects (a Non-Commercial session allows 10).
REFERENCE_SCRIPT = """\
import os
import nuke

cfg = %r
nuke.addFormat("64 64 1 PROBE64")
nuke.addFormat("256 256 1 PROBE256")
nuke.root()["format"].setValue("PROBE64")
write = nuke.nodes.Write(file_type="exr", datatype="32 bit float", raw=True,
                         channels="rgba")


def render(node, name):
    write.setInput(0, node)
    write["file"].setValue(os.path.join(cfg["out"], name + ".exr"))
    nuke.execute(write, 1, 1)


# 1. the alpha mask
const = nuke.nodes.Constant(format="PROBE64", channels="rgba")
grain = nuke.nodes.Grain2(inputs=[const])
for a in cfg["alphas"]:
    const["color"].setValue([.5, .5, .5, a])
    render(const, "mask_a%%g_in" %% a)
    for mg in (0, 1):
        for inv in (0, 1):
            grain["maskgrain"].setValue(bool(mg))
            grain["maskinvert"].setValue(bool(inv))
            render(grain, "mask_a%%g_mg%%d_inv%%d" %% (a, mg, inv))
const_rgb = nuke.nodes.Constant(format="PROBE64", channels="rgb")
const_rgb["color"].setValue([.5, .5, .5, 0.])
grain.setInput(0, const_rgb)
grain["maskinvert"].setValue(False)
for mg in (0, 1):
    grain["maskgrain"].setValue(bool(mg))
    try:
        render(grain, "mask_rgb_mg%%d" %% mg)
        print("RGB maskgrain %%d: rendered" %% mg)
    except RuntimeError as ex:
        print("RGB maskgrain %%d: error %%s" %% (mg, ex))

# 2. the sampling position
grain.setInput(0, const)
const["color"].setValue([.5, .5, .5, 1.])
grain["maskgrain"].setValue(False)
for c in ("red", "green", "blue"):
    grain[c + "_size"].setValue(4.)
    grain[c + "_i"].setValue(0.)
render(grain, "sampling_i0_s4")

# 3. the order of the rotations
nuke.root()["format"].setValue("PROBE256")
noise = nuke.nodes.Noise()
noise["replace"].setValue(True)
noise["octaves"].setValue(1)
noise["gamma"].setValue(1.)
noise["xrotate"].setValue(cfg["angle"])
noise["yrotate"].setValue(cfg["angle"])
for cand in cfg["candidates"]:
    noise["size"].setValue(cand["size"][0], 0)
    noise["size"].setValue(cand["size"][1], 1)
    for tag, z in (("z1", cfg["z1"]), ("z2", cand["z2"])):
        noise["zoffset"].setValue(z)
        render(noise, "rot_%%s_%%s" %% (cand["name"], tag))
print("DONE")
"""


def _rx(t):
    c, s = math.cos(t), math.sin(t)
    return np.array([[1., 0., 0.], [0., c, -s], [0., s, c]])


def _ry(t):
    c, s = math.cos(t), math.sin(t)
    return np.array([[c, 0., s], [0., 1., 0.], [-s, 0., c]])


def candidates():
    """The candidate inverse transforms of the order probe.

    Returns:
        [{"name", "size", "z2", "shift"}]: the sizes (x, y) that make a move
        of 16 along R's z a shift of SHIFT pixels, the second zoffset, and
        that shift (dx, dy) in pixels, from the bottom left.
    """
    a = math.radians(ANGLE)
    result = []
    for name, m in (("Rx(-a) Ry(-a)", _rx(-a) @ _ry(-a)),
                    ("Ry(-a) Rx(-a)", _ry(-a) @ _rx(-a)),
                    ("Rx(a) Ry(a)", _rx(a) @ _ry(a)),
                    ("Ry(a) Rx(a)", _ry(a) @ _rx(a))):
        # the rotated z axis in (x / size x, y / size y, z), as floats: the
        # config is written into the reference's script by repr(), and
        # numpy 2 writes its scalars as np.float64(...)
        r = [float(v) for v in m[2]]
        size = (SHIFT / (16. * abs(r[0])), SHIFT / (16. * abs(r[1])))
        result.append({
            "name": name.replace(" ", "").replace("(", "").replace(")", ""),
            "label": name,
            "size": size,
            "z2": Z1 + 16. * r[2],
            "shift": (int(round(-16. * size[0] * r[0])),
                      int(round(-16. * size[1] * r[1])))})
    return result


def _read(out, name):
    """The pixels of a render, rows from the bottom (h, w, 4)."""
    return harness.read_exr(os.path.join(out, name + ".exr")).pixels.astype(
        np.float64)


def _correlation(a, b, dx, dy):
    """The correlation of b(x, y) and a(x + dx, y + dy) where both exist
    (grainstats.pair_correlation() of the overlapping parts)."""
    h, w = a.shape
    return grainstats.pair_correlation(
        a[max(0, dy):h + min(0, dy), max(0, dx):w + min(0, dx)],
        b[max(0, -dy):h + min(0, -dy), max(0, -dx):w + min(0, -dx)])


def analyse(out, log_text, cands):
    """Prints the measurements and returns whether each is as expected."""
    ok = True
    print("1. the alpha mask: the weight of the grain")
    for a in ALPHAS:
        source = _read(out, "mask_a%g_in" % a)
        grain = (_read(out, "mask_a%g_mg0_inv0" % a) - source)[..., :3]
        for mg in (0, 1):
            for inv in (0, 1):
                o = _read(out, "mask_a%g_mg%d_inv%d" % (a, mg, inv))
                d = (o - source)[..., :3]
                k = float((d * grain).sum() / (grain * grain).sum())
                resid = float(np.abs(d - k * grain).max())
                alpha = min(max(a, 0.), 1.)
                want = (1. - alpha if inv else alpha) if mg else 1.
                good = (abs(k - want) < 1e-4 and resid < 1e-5
                        and float(np.abs(o[..., 3] - a).max()) < 1e-6)
                ok = ok and good
                print("  alpha %5g maskgrain %d maskinvert %d: weight %.4f"
                      " (expected %.4f, residual %.2g), output alpha %g%s"
                      % (a, mg, inv, k, want, resid, o[..., 3].mean(),
                         "" if good else "  UNEXPECTED"))
    # information only (not in ok): a defect of the reference, which SeGrain
    # doesn't reproduce (it takes an RGB input as opaque)
    for line in log_text.splitlines():
        if line.startswith("RGB maskgrain"):
            print("  (information) RGB input, %s" % line[len("RGB "):])

    print("2. the sampling position (irregularity 0, size 4)")
    g = _read(out, "sampling_i0_s4")[..., :3] - .5
    at_lattice = float(np.abs(g[::4, ::4]).max())
    elsewhere = float(np.abs(g).mean())
    good = at_lattice < 1e-6 < elsewhere
    ok = ok and good
    print("  |grain| at the pixels (4i, 4j): largest %.3g; everywhere: mean"
          " %.3g%s" % (at_lattice, elsewhere, "" if good else "  UNEXPECTED"))

    print("3. the order of the rotations (%g degrees, a lattice period of 16"
          " along z as a shift of %g pixels)" % (ANGLE, SHIFT))
    for cand in cands:
        a = _read(out, "rot_%s_z1" % cand["name"])[..., 0]
        b = _read(out, "rot_%s_z2" % cand["name"])[..., 0]
        corr = _correlation(a, b, *cand["shift"])
        good = (corr > .999) == (cand["label"] == "Rx(-a) Ry(-a)")
        ok = ok and good
        print("  %-14s shift %r: correlation %.4f%s"
              % (cand["label"], cand["shift"], corr,
                 "" if good else "  UNEXPECTED"))
    return ok


def main(argv):
    """Runs the probes in the reference and prints their measurements.

    Args:
        argv: the command line; argv[1], if given, is the work directory
            (default: a new temporary directory).

    Returns:
        The exit status: 0 if every measurement is as expected.
    """
    work = argv[1] if len(argv) > 1 else tempfile.mkdtemp(prefix="grain_probe")
    out = os.path.join(work, "out")
    os.makedirs(out, exist_ok=True)
    cands = candidates()
    cfg = {"out": out, "alphas": list(ALPHAS), "angle": ANGLE, "z1": Z1,
           "candidates": [{k: c[k] for k in ("name", "size", "z2")}
                          for c in cands]}
    script = os.path.join(work, "ref_probe.py")
    with open(script, "w", encoding="utf-8") as f:
        f.write(REFERENCE_SCRIPT % cfg)
    log = os.path.join(work, "ref_probe.log")
    status = refhost.run(script, log, TIMEOUT)
    log_text = ""
    if os.path.exists(log):
        with open(log, encoding="utf-8", errors="replace") as f:
            log_text = f.read()
    if status != 0 or "DONE" not in log_text:
        print("the reference failed (exit status %d), see %s" % (status, log))
        return 1
    ok = analyse(out, log_text, cands)
    print("PASS" if ok else "FAIL")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
