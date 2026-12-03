"""pytest configuration of the parity tests (tests/README.md, tests/nuke)."""

import os

import pytest

# (harness needs NumPy and OpenImageIO's module: it is imported where it is
# used, after test_reader_parity.py has skipped the tests without them)

MAX_REFERENCE_SESSIONS = 2  # a Non-Commercial licence allows two at once


def pytest_addoption(parser):
    """Adds --io-plugin-path, --hostdemo, --reference and --keep."""
    group = parser.getgroup("reference", "parity tests (tests/nuke)")
    group.addoption("--io-plugin-path",
                    default=os.environ.get("IO_PLUGIN_PATH"),
                    help="the directory of IO.ofx.bundle (default: "
                    "$IO_PLUGIN_PATH)")
    group.addoption("--hostdemo", default=os.environ.get("HOSTDEMO_BIN"),
                    help="openfx's hostDemo (default: $HOSTDEMO_BIN)")
    group.addoption("--reference", default=os.environ.get("REFERENCE_HOST"),
                    help="the reference host's executable (default: "
                    "$REFERENCE_HOST; there is no default path)")
    group.addoption("--keep", default=None,
                    help="keep the work files in this directory")


def pytest_configure(config):
    """Refuses more pytest-xdist workers than reference sessions."""
    workers = getattr(config.option, "numprocesses", None)
    if workers is not None and (not isinstance(workers, int)
                                or workers > MAX_REFERENCE_SESSIONS):
        raise pytest.UsageError(
            "tests/nuke: at most %d reference sessions run at once: use -n "
            "%d or less" % (MAX_REFERENCE_SESSIONS, MAX_REFERENCE_SESSIONS))


class Renderer:
    """Runs the cases of one session (or of one pytest-xdist worker)."""

    def __init__(self, reference, hostdemo, plugin_path, work):
        self.reference = reference
        self.hostdemo = hostdemo
        self.plugin_path = plugin_path
        self.work = work
        # case name -> harness.run_case()'s result, or its CaseError
        self._results = {}

    def results(self, case):
        """Both sides' renders of a case, run once per session.

        Raises:
            harness.CaseError: the case could not be run (also for the next
                tests of the case, without running it again).
        """
        import harness  # pylint: disable=import-outside-toplevel
        name = case["name"]
        if name not in self._results:
            try:
                self._results[name] = harness.run_case(
                    self.reference, self.hostdemo, self.plugin_path, case,
                    self.work)
            except harness.CaseError as ex:
                self._results[name] = ex
        result = self._results[name]
        if isinstance(result, harness.CaseError):
            raise result
        return result


@pytest.fixture(scope="session")
def renderer(request, tmp_path_factory):
    """The session's Renderer; skips every test if it cannot run."""
    import harness  # pylint: disable=import-outside-toplevel
    config = request.config
    plugin_path = config.getoption("--io-plugin-path")
    if not plugin_path or not os.path.isdir(
            os.path.join(plugin_path, "IO.ofx.bundle")):
        pytest.skip("no IO.ofx.bundle: use --io-plugin-path or "
                    "$IO_PLUGIN_PATH")
    hostdemo = config.getoption("--hostdemo")
    if not hostdemo or not os.access(hostdemo, os.X_OK):
        pytest.skip("no hostDemo: use --hostdemo or $HOSTDEMO_BIN (openfx's"
                    " BUILD_EXAMPLE_HOSTS)")
    keep = config.getoption("--keep")
    worker = getattr(config, "workerinput", {}).get("workerid", "main")
    if keep:
        work = os.path.join(os.path.abspath(keep), worker)
        os.makedirs(work, exist_ok=True)
    else:
        work = str(tmp_path_factory.mktemp("parity-" + worker))
    reference = config.getoption("--reference")
    try:
        harness.check_reference(reference, work)
    except harness.ReferenceUnavailable as ex:
        pytest.skip(str(ex))
    return Renderer(reference, hostdemo, plugin_path, work)
