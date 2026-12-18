"""The renderer fixture of conftest.py, without the reference host.

A set $REFHOST_RUN means that a parity run is wanted: a reference host that
can't render then fails the reader parity tests, as it fails the grain ones;
they are skipped only when $REFHOST_RUN is unset (tests/README.md, section
4b). These checks run test_reader_parity.py in a pytest subprocess, with an
empty IO.ofx.bundle, a hostDemo that does nothing and a $REFHOST_RUN that
fails, so that nothing renders.
"""

import os
import subprocess
import sys

import pytest

HERE = os.path.dirname(os.path.abspath(__file__))


def _program(path, status):
    """Writes a shell script that exits with status, and returns its path."""
    with open(path, "w", encoding="utf-8") as f:
        f.write("#!/bin/sh\nexit %d\n" % status)
    os.chmod(path, 0o755)
    return path


def _run_reader_parity(tmp_path, refhost_run):
    """Runs the reader parity tests until the first failure.

    Args:
        tmp_path: the test's temporary directory (the stubs, the bundle and
            the inner run's work files).
        refhost_run: whether $REFHOST_RUN is set, to a program that fails.

    Returns:
        The inner pytest's output (stdout and stderr).
    """
    pytest.importorskip("numpy")
    pytest.importorskip("OpenImageIO")
    plugins = tmp_path / "plugins"
    (plugins / "IO.ofx.bundle").mkdir(parents=True)
    hostdemo = _program(str(tmp_path / "hostDemo"), 0)
    env = dict(os.environ)
    for name in ("REFHOST_RUN", "IO_TEST_WRAPPER", "PYTEST_ADDOPTS",
                 "PYTEST_PLUGINS"):
        env.pop(name, None)
    env["PYTHONDONTWRITEBYTECODE"] = "1"  # (no __pycache__ in the tree)
    if refhost_run:
        env["REFHOST_RUN"] = _program(str(tmp_path / "refhost_run"), 1)
    args = [sys.executable, "-m", "pytest", "-p", "no:xdist", "-q", "-rfs",
            "--maxfail=1", "--io-plugin-path", str(plugins), "--hostdemo",
            hostdemo, "--basetemp", str(tmp_path / "run"),
            os.path.join(HERE, "test_reader_parity.py")]
    proc = subprocess.run(args, cwd=HERE, env=env, stdout=subprocess.PIPE,
                          stderr=subprocess.STDOUT, text=True, timeout=300,
                          check=False)
    return proc.stdout


def test_failing_reference_fails(tmp_path):
    """With $REFHOST_RUN set, a reference that can't render fails."""
    out = _run_reader_parity(tmp_path, True)
    assert "1 failed" in out and "ReferenceUnavailable" in out, out


def test_no_refhost_run_skips(tmp_path):
    """Without $REFHOST_RUN, the tests are skipped."""
    out = _run_reader_parity(tmp_path, False)
    assert "failed" not in out and "skipped" in out, out
