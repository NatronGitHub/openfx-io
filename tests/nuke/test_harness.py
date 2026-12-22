"""harness.py's reference-host runs, without the reference host.

harness.py runs the reference host through SupportExt's parity/refhost.py,
as grain.py does: `$REFHOST_RUN SCRIPT.py LOG`, with $REFHOST_TIMEOUT. These
checks give it a $REFHOST_RUN that runs the script with this Python and a
stand-in nuke module (a Constant node whose samples are 0.5), so that the
harness logic runs as it does with the reference host: the script and the log
it passes, the timeout, and how check_reference() reads the result.
"""

import sys

import pytest

pytest.importorskip("numpy")
pytest.importorskip("OpenImageIO")
import harness  # noqa: E402  pylint: disable=wrong-import-position

# the stand-in for the reference host's nuke module: what check_reference()'s
# script uses
FAKE_NUKE = """\
class _Node:
    def __init__(self, **knobs):
        self.knobs = knobs

    def sample(self, channel, x, y):
        del channel, x, y  # Unused.
        return self.knobs["color"]


class nodes:
    Constant = _Node
"""


def _refhost_run(tmp_path, status=None, nuke=True):
    """Writes a $REFHOST_RUN and returns its path.

    It records its arguments and $REFHOST_TIMEOUT in calls.txt, then runs the
    script with this Python (and the stand-in nuke module if nuke), its output
    in the log, and exits with the script's status, or with status if given.
    """
    fake = tmp_path / "fake"
    fake.mkdir(exist_ok=True)
    if nuke:
        (fake / "nuke.py").write_text(FAKE_NUKE, encoding="utf-8")
    path = tmp_path / "refhost_run"
    end = "exit $?" if status is None else "exit %d" % status
    path.write_text(
        '#!/bin/sh\n'
        'printf "%%s\\n" "$1" "$2" "$REFHOST_TIMEOUT" >> "%s"\n'
        'PYTHONPATH="%s" "%s" "$1" > "$2" 2>&1\n'
        '%s\n' % (tmp_path / "calls.txt", fake, sys.executable, end),
        encoding="utf-8")
    path.chmod(0o755)
    return str(path)


def _calls(tmp_path):
    """The (script, log, timeout) of each $REFHOST_RUN call."""
    lines = (tmp_path / "calls.txt").read_text(encoding="utf-8").splitlines()
    return [tuple(lines[i:i + 3]) for i in range(0, len(lines), 3)]


def test_run_script(tmp_path, monkeypatch):
    """run_script() writes the script and runs it as refhost.run() does."""
    monkeypatch.setenv("REFHOST_RUN", _refhost_run(tmp_path))
    script = str(tmp_path / "s.py")
    log = str(tmp_path / "s.log")
    status = harness.run_script(
        script, "import sys\nprint('hello')\nsys.exit(3)\n", log, 42)
    assert status == 3
    assert _calls(tmp_path) == [(script, log, "42")]
    with open(log, encoding="utf-8") as f:
        assert f.read() == "hello\n"


def test_run_script_without_refhost_run(tmp_path, monkeypatch):
    """Without $REFHOST_RUN, run_script() raises ReferenceUnavailable."""
    monkeypatch.delenv("REFHOST_RUN", raising=False)
    with pytest.raises(harness.ReferenceUnavailable):
        harness.run_script(str(tmp_path / "s.py"), "", str(tmp_path / "l"), 1)
    assert not (tmp_path / "s.py").exists()


def test_check_reference(tmp_path, monkeypatch):
    """check_reference() passes when the reference renders the Constant."""
    monkeypatch.setenv("REFHOST_RUN", _refhost_run(tmp_path))
    work = tmp_path / "work"
    work.mkdir()
    harness.check_reference(str(work))
    assert _calls(tmp_path) == [(str(work / "check_reference.py"),
                                 str(work / "check_reference.log"),
                                 str(harness.REFERENCE_TIMEOUT))]
    with open(work / "check_reference.json", encoding="utf-8") as f:
        assert f.read() == "0.5"


@pytest.mark.parametrize("status,nuke",
                         [(1, True), (None, False), (0, False)])
def test_check_reference_fails(tmp_path, monkeypatch, status, nuke):
    """A reference that fails, or that writes no result, is unavailable.

    The cases: the wrapper fails after a script that passed; the script fails
    (no nuke module, as a host that doesn't start); the script fails but the
    wrapper exits with 0 (no result: the result of an earlier run, left in
    the work directory, is not reused).
    """
    monkeypatch.setenv("REFHOST_RUN", _refhost_run(tmp_path, status, nuke))
    work = tmp_path / "work"
    work.mkdir()
    (work / "check_reference.json").write_text("0.5", encoding="utf-8")
    with pytest.raises(harness.ReferenceUnavailable, match="REFHOST_RUN"):
        harness.check_reference(str(work))


# a stand-in for hostDemo: it writes the --report of one render per time of
# $FAKE_TIMES (by default, those of --frames), each output in a file named
# after its time, and records its --frames argument
FAKE_HOSTDEMO = """\
import json
import os
import sys

args = sys.argv[1:]
report = args[args.index("--report") + 1]
frames = args[args.index("--frames") + 1]
with open("frames.txt", "w") as f:
    f.write(frames)
times = os.environ.get("FAKE_TIMES") or frames
renders = []
for t in times.split(","):
    renders.append({"time": float(t), "output": {
        "bounds": [0, 0, 1, 1], "comps": "RGBA",
        "files": ["out.%s.pfm" % t]}})
with open(report, "w") as f:
    json.dump({"renders": renders}, f)
"""


def _hostdemo(tmp_path):
    """Writes the stand-in hostDemo and returns its path."""
    path = tmp_path / "hostdemo"
    path.write_text("#!%s\n%s" % (sys.executable, FAKE_HOSTDEMO),
                    encoding="utf-8")
    path.chmod(0o755)
    return str(path)


def test_run_hostdemo_frames(tmp_path, monkeypatch):
    """run_hostdemo_frames() gives the outputs in the order of the frames."""
    monkeypatch.delenv("IO_TEST_WRAPPER", raising=False)
    monkeypatch.setenv("FAKE_TIMES", "16,0,1")
    outputs = harness.run_hostdemo_frames(_hostdemo(tmp_path), "plugins", [],
                                          "out", str(tmp_path), (0, 1, 16))
    assert (tmp_path / "frames.txt").read_text() == "0,1,16"
    assert [o["files"] for o in outputs] == [
        ["out.0.pfm"], ["out.1.pfm"], ["out.16.pfm"]]


@pytest.mark.parametrize("times", ["0,0,16", "0,1", "0,1,2"])
def test_run_hostdemo_frames_fails(tmp_path, monkeypatch, times):
    """A time rendered twice, missing or unasked for raises CaseError."""
    monkeypatch.delenv("IO_TEST_WRAPPER", raising=False)
    monkeypatch.setenv("FAKE_TIMES", times)
    with pytest.raises(harness.CaseError):
        harness.run_hostdemo_frames(_hostdemo(tmp_path), "plugins", [], "out",
                                    str(tmp_path), (0, 1, 16))


def test_run_hostdemo(tmp_path, monkeypatch):
    """run_hostdemo() renders frame 0 and gives its output, as before."""
    monkeypatch.delenv("IO_TEST_WRAPPER", raising=False)
    monkeypatch.delenv("FAKE_TIMES", raising=False)
    output = harness.run_hostdemo(_hostdemo(tmp_path), "plugins", [], "out",
                                  str(tmp_path))
    assert (tmp_path / "frames.txt").read_text() == "0"
    assert output["files"] == ["out.0.pfm"]
