"""pytest configuration of the parity tests (tests/README.md, tests/nuke)."""

import os

import pytest

# (harness needs NumPy and OpenImageIO's module: it is imported where it is
# used, after test_reader_parity.py has skipped the tests without them)

MAX_REFERENCE_SESSIONS = 2  # a Non-Commercial licence allows two at once


def pytest_addoption(parser):
    """Adds --io-plugin-path, --hostdemo, --ocio-render and --keep."""
    group = parser.getgroup("reference", "parity tests (tests/nuke)")
    group.addoption("--io-plugin-path",
                    default=os.environ.get("IO_PLUGIN_PATH"),
                    help="the directory of IO.ofx.bundle (default: "
                    "$IO_PLUGIN_PATH)")
    group.addoption("--hostdemo", default=os.environ.get("HOSTDEMO_BIN"),
                    help="openfx's hostDemo (default: $HOSTDEMO_BIN)")
    group.addoption("--ocio-render",
                    default=os.environ.get("OCIO_PARITY_RENDER"),
                    help="ocio_parity_render, built in build/tests (default:"
                    " $OCIO_PARITY_RENDER)")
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

    def __init__(self, hostdemo, plugin_path, work, unavailable=None):
        self.hostdemo = hostdemo
        self.plugin_path = plugin_path
        self.work = work
        # the harness.ReferenceUnavailable of a reference that can't render,
        # which every case raises, or None
        self._unavailable = unavailable
        # case name -> harness.run_case()'s result, or its CaseError
        self._results = {}

    def results(self, case):
        """Both sides' renders of a case, run once per session.

        Raises:
            harness.CaseError: the case could not be run (also for the next
                tests of the case, without running it again), or the
                reference can't render (harness.ReferenceUnavailable).
        """
        import harness  # pylint: disable=import-outside-toplevel
        if self._unavailable is not None:
            # (a new exception per test: one instance raised again would
            # carry the frames of every earlier test)
            raise harness.ReferenceUnavailable(str(self._unavailable))
        name = case["name"]
        if name not in self._results:
            try:
                self._results[name] = harness.run_case(
                    self.hostdemo, self.plugin_path, case, self.work)
            except harness.CaseError as ex:
                self._results[name] = ex
        result = self._results[name]
        if isinstance(result, harness.CaseError):
            raise result
        return result


def _host_and_work(config, tmp_path_factory, keep_prefix, tmp_prefix):
    """The bundle's directory, hostDemo and the work directory of a session.

    The work directory is _work()'s. Skips every test without the bundle or
    hostDemo.
    """
    plugin_path = config.getoption("--io-plugin-path")
    if not plugin_path or not os.path.isdir(
            os.path.join(plugin_path, "IO.ofx.bundle")):
        pytest.skip("no IO.ofx.bundle: use --io-plugin-path or "
                    "$IO_PLUGIN_PATH")
    hostdemo = config.getoption("--hostdemo")
    if not hostdemo or not os.access(hostdemo, os.X_OK):
        pytest.skip("no hostDemo: use --hostdemo or $HOSTDEMO_BIN (openfx's"
                    " BUILD_EXAMPLE_HOSTS)")
    return plugin_path, hostdemo, _work(config, tmp_path_factory,
                                        keep_prefix, tmp_prefix)


def _work(config, tmp_path_factory, keep_prefix, tmp_prefix):
    """The work directory of a session (or of a pytest-xdist worker).

    It is <keep_prefix><worker> in the --keep directory, else a new
    <tmp_prefix><worker> temporary directory.
    """
    keep = config.getoption("--keep")
    worker = getattr(config, "workerinput", {}).get("workerid", "main")
    if keep:
        work = os.path.join(os.path.abspath(keep), keep_prefix + worker)
        os.makedirs(work, exist_ok=True)
        return work
    return str(tmp_path_factory.mktemp(tmp_prefix + worker))


@pytest.fixture(scope="session")
def renderer(request, tmp_path_factory):
    """The session's Renderer.

    Skips every test without $REFHOST_RUN, the bundle or hostDemo. With
    $REFHOST_RUN set, a reference host that can't render makes every test
    fail, as in test_grain_parity.py: a broken reference setup is not a pass.
    """
    if not os.environ.get("REFHOST_RUN"):
        pytest.skip("no reference host: set $REFHOST_RUN (SupportExt's "
                    "parity/refhost.py)")
    import harness  # pylint: disable=import-outside-toplevel
    plugin_path, hostdemo, work = _host_and_work(
        request.config, tmp_path_factory, "", "parity-")
    unavailable = None
    try:
        harness.check_reference(work)
    except harness.ReferenceUnavailable as ex:
        unavailable = ex
    return Renderer(hostdemo, plugin_path, work, unavailable)


@pytest.fixture(scope="session")
def grain_renderer(request, tmp_path_factory):
    """The session's GrainRenderer (test_grain_parity.py).

    Skips every test if it cannot run.
    """
    if not os.environ.get("REFHOST_RUN"):
        pytest.skip("no reference host: set $REFHOST_RUN (SupportExt's "
                    "parity/refhost.py)")
    import grain  # pylint: disable=import-outside-toplevel
    plugin_path, hostdemo, work = _host_and_work(
        request.config, tmp_path_factory, "grain-", "grain-")
    return grain.GrainRenderer(hostdemo, plugin_path, work)


@pytest.fixture(scope="session")
def ocio_renderer(request, tmp_path_factory):
    """The session's OcioRenderer (test_ocio_parity.py).

    Skips every test without $REFHOST_RUN or ocio_parity_render. With
    $REFHOST_RUN set, a reference host that can't render makes every test
    fail, as in test_grain_parity.py.
    """
    if not os.environ.get("REFHOST_RUN"):
        pytest.skip("no reference host: set $REFHOST_RUN (SupportExt's "
                    "parity/refhost.py)")
    import harness  # pylint: disable=import-outside-toplevel
    import ocio  # pylint: disable=import-outside-toplevel
    import ocio_cases  # pylint: disable=import-outside-toplevel
    program = request.config.getoption("--ocio-render")
    if not program or not os.access(program, os.X_OK):
        pytest.skip("no ocio_parity_render: use --ocio-render or "
                    "$OCIO_PARITY_RENDER (build/tests/ocio_parity_render)")
    work = _work(request.config, tmp_path_factory, "ocio-", "ocio-")
    renderer = ocio.OcioRenderer(os.path.abspath(program), work,
                                 ocio_cases.CASES)
    try:
        harness.check_reference(work)
    except harness.ReferenceUnavailable as ex:
        renderer.fail_all(ex)
    return renderer
