"""The renderer fixtures of conftest.py, without the reference host.

They are renderer (test_reader_parity.py) and ocio_renderer
(test_ocio_parity.py).

A set $REFHOST_RUN means that a parity run is wanted: a reference host that
can't render then fails the reader and OCIO parity tests, as it fails the
grain ones; they are skipped only when $REFHOST_RUN is unset (tests/
README.md, sections 4b and 4d). These checks run test_reader_parity.py and
test_ocio_parity.py in a pytest subprocess, with an empty IO.ofx.bundle, a
hostDemo and an ocio_parity_render that do nothing and a $REFHOST_RUN that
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


def _run_parity(tmp_path, refhost_run, tests):
    """Runs parity tests until the first failure.

    Args:
        tmp_path: the test's temporary directory (the stubs, the bundle and
            the inner run's work files).
        refhost_run: whether $REFHOST_RUN is set, to a program that fails.
        tests: the test file.

    Returns:
        The inner pytest's output (stdout and stderr).
    """
    pytest.importorskip("numpy")
    pytest.importorskip("OpenImageIO")
    plugins = tmp_path / "plugins"
    (plugins / "IO.ofx.bundle").mkdir(parents=True)
    hostdemo = _program(str(tmp_path / "hostDemo"), 0)
    ocio_render = _program(str(tmp_path / "ocio_parity_render"), 0)
    env = dict(os.environ)
    for name in ("REFHOST_RUN", "IO_TEST_WRAPPER", "PYTEST_ADDOPTS",
                 "PYTEST_PLUGINS"):
        env.pop(name, None)
    env["PYTHONDONTWRITEBYTECODE"] = "1"  # (no __pycache__ in the tree)
    if refhost_run:
        env["REFHOST_RUN"] = _program(str(tmp_path / "refhost_run"), 1)
    args = [sys.executable, "-m", "pytest", "-p", "no:xdist", "-q", "-rfs",
            "--maxfail=1", "--io-plugin-path", str(plugins), "--hostdemo",
            hostdemo, "--ocio-render", ocio_render, "--basetemp",
            str(tmp_path / "run"), os.path.join(HERE, tests)]
    proc = subprocess.run(args, cwd=HERE, env=env, stdout=subprocess.PIPE,
                          stderr=subprocess.STDOUT, text=True, timeout=300,
                          check=False)
    return proc.stdout


TESTS = ("test_reader_parity.py", "test_ocio_parity.py")


@pytest.mark.parametrize("tests", TESTS)
def test_failing_reference_fails(tmp_path, tests):
    """With $REFHOST_RUN set, a reference that can't render fails."""
    out = _run_parity(tmp_path, True, tests)
    assert "1 failed" in out and "ReferenceUnavailable" in out, out


@pytest.mark.parametrize("tests", TESTS)
def test_no_refhost_run_skips(tmp_path, tests):
    """Without $REFHOST_RUN, the tests are skipped."""
    out = _run_parity(tmp_path, False, tests)
    assert "failed" not in out and "skipped" in out, out
