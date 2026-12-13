#!/usr/bin/env python3
# Check the parameters and the renders in a hostDemo --report file.
#
# Usage: check_report.py <report.json> <check>...
# Checks:
#   type:<param>=<type>     the param's type, e.g. OfxParamTypeStrChoice
#   value:<param>=<value>   the param's value after the run (at time 0)
#   keys:<param>=<keys>     the param's keys after the run, [[time, value], ...] ([] if none)
#   mean@<t>=<r,g,b,a>      the per-component mean of the output image of every render (each view) at time t,
#                           within 1e-4
#   comps=<comps>           the components of the output image of every render, e.g. RGBA
#   alpha=<a>               the alpha of the output image of every render is <a> everywhere (its minimum and maximum)
#   rgb=<other.json>        the RGB mean of every render is the other report's at the same time and view, within 1e-4,
#                           and both have the same renders
#   crc=<other.json>        every render has the same image (CRC-32) as the other report's render at the same time
#                           and view, and both have the same renders
#   crc!=<other.json>       the images are not all the same as the other report's
#                           (<other.json>: relative to the directory of <report.json>)
# <value> and <keys> are JSON (e.g. 1, [[0,1],[1,3]]); a <value> that is not JSON is a string (e.g. x2).
# Exit status: 0 if all checks pass, 1 otherwise.
import json
import os
import sys

TOLERANCE = 1e-4


def crcs(renders):
    """Returns the CRC-32 of the output image of each render, keyed by (time, view)."""
    return {(r.get("time"), r.get("view")): (r.get("output") or {}).get("crc32") for r in renders}


def means(renders):
    """Returns the per-component mean of the output image of each render, keyed by (time, view)."""
    return {(r.get("time"), r.get("view")): (r.get("output") or {}).get("mean") for r in renders}


def main():
    if len(sys.argv) < 3:
        print("Usage: check_report.py <report.json> <check>...")
        return 1
    with open(sys.argv[1], encoding="utf-8") as f:
        report = json.load(f)
    params = report.get("params") or {}
    renders = report.get("renders") or []
    ok = True
    for check in sys.argv[2:]:
        what, sep, expected = check.partition("=")
        if not sep:
            print("check_report: invalid check %r" % check)
            ok = False
            continue
        if what in ("crc", "crc!"):
            try:
                with open(os.path.join(os.path.dirname(sys.argv[1]), expected), encoding="utf-8") as f:
                    other = json.load(f).get("renders") or []
            except (OSError, ValueError) as e:
                print("check_report: no report %s to compare with: %s" % (expected, e))
                ok = False
                continue
            got, want = crcs(renders), crcs(other)
            if not got or not want or None in got.values() or None in want.values():
                print("check_report: no CRC-32 to compare with %s: %s, %s" % (expected, got, want))
                ok = False
            elif (got == want) != (what == "crc"):
                print("check_report: images %s those of %s: %s, %s" % ("differ from" if what == "crc" else "same as",
                                                                      expected, got, want))
                ok = False
        elif what.startswith("value:") or what.startswith("keys:") or what.startswith("type:"):
            field, _, name = what.partition(":")
            try:
                value = json.loads(expected)
            except ValueError:
                value = expected
            if name not in params:
                print("check_report: no parameter %s" % name)
                ok = False
                continue
            got = params[name].get(field)
            if got != value:
                print("check_report: %s: %s %s, expected %s" % (name, field, json.dumps(got), json.dumps(value)))
                ok = False
        elif what == "comps":
            if not renders:
                print("check_report: no render")
                ok = False
            for r in renders:
                got = (r.get("output") or {}).get("comps")
                if got != expected:
                    print("check_report: t=%s view %s: components %s, expected %s" % (r.get("time"), r.get("view"), got,
                                                                                      expected))
                    ok = False
        elif what == "alpha":
            a = float(expected)
            if not renders:
                print("check_report: no render")
                ok = False
            for r in renders:
                out = r.get("output") or {}
                got = [v[3] for v in (out.get("min"), out.get("max")) if v and len(v) == 4]
                if len(got) != 2 or max(abs(v - a) for v in got) > TOLERANCE:
                    print("check_report: t=%s view %s: alpha min, max %s, expected %s" % (r.get("time"), r.get("view"),
                                                                                         got, a))
                    ok = False
        elif what == "rgb":
            try:
                with open(os.path.join(os.path.dirname(sys.argv[1]), expected), encoding="utf-8") as f:
                    other = json.load(f).get("renders") or []
            except (OSError, ValueError) as e:
                print("check_report: no report %s to compare with: %s" % (expected, e))
                ok = False
                continue
            got, want = means(renders), means(other)
            if not got or got.keys() != want.keys() or None in got.values() or None in want.values():
                print("check_report: no RGB means to compare with %s: %s, %s" % (expected, got, want))
                ok = False
            elif any(max(abs(got[k][c] - want[k][c]) for c in range(3)) > TOLERANCE for k in got):
                print("check_report: RGB means differ from those of %s: %s, %s" % (expected, got, want))
                ok = False
        elif what.startswith("mean@"):
            t = float(what[len("mean@"):])
            mean = [float(v) for v in expected.split(",")]
            rs = [r for r in renders if r.get("time") == t]
            if not rs:
                print("check_report: no render at t=%s" % t)
                ok = False
            for r in rs:
                out = r.get("output")
                got = out.get("mean") if out else None
                if not got or len(got) < len(mean) or max(abs(got[c] - mean[c]) for c in range(len(mean))) > TOLERANCE:
                    print("check_report: t=%s view %s: mean %s, expected %s" % (t, r.get("view"), got, mean))
                    ok = False
        else:
            print("check_report: invalid check %r" % check)
            ok = False
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
