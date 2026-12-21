"""ocio.py's search for the reference's OCIO configurations, without it.

find_shipped() finds the configurations that the reference host ships from
its executable's path, without assuming the install layout. These checks run
it on fake installations in a temporary directory: the macOS bundle layout,
the layout of the reference's docs (plugins/OCIOConfigs/configs next to the
executable), layouts that only the bounded walk finds, and a missing
configuration, whose error must list what was tried.
"""

import os

import pytest

pytest.importorskip("numpy")
pytest.importorskip("OpenImageIO")
import ocio  # noqa: E402  pylint: disable=wrong-import-position

NAME = "fn-nuke_cg-config-v3.0.0_aces-v2.0_ocio-v2.4"


def _install(tmp_path, exe, configs, directory=False):
    """Makes a fake installation.

    Args:
        tmp_path: the installation's top directory.
        exe: the executable, relative to tmp_path.
        configs: its OCIOConfigs/configs directory, relative to tmp_path, or
            None for none.
        directory: whether NAME is a directory with a config.ocio (as
            nuke-default is) rather than a NAME.ocio file.

    Returns:
        The executable's path, as a str.
    """
    exe_path = tmp_path / exe
    exe_path.parent.mkdir(parents=True, exist_ok=True)
    exe_path.write_text("", encoding="utf-8")
    if configs is not None:
        d = tmp_path / configs
        if directory:
            (d / NAME).mkdir(parents=True)
            (d / NAME / "config.ocio").write_text("", encoding="utf-8")
        else:
            d.mkdir(parents=True)
            (d / (NAME + ".ocio")).write_text("", encoding="utf-8")
    return str(exe_path)


def _file(tmp_path, configs, directory=False):
    """Returns the path of NAME's file in configs (relative to tmp_path)."""
    d = os.path.join(str(tmp_path / configs), NAME)
    return os.path.join(d, "config.ocio") if directory else d + ".ocio"


@pytest.mark.parametrize("exe, configs, directory", [
    # macOS: Contents/Resources next to Contents/MacOS
    ("Nuke.app/Contents/MacOS/Nuke", "Nuke.app/Contents/Resources/"
     "OCIOConfigs/configs", False),
    ("Nuke.app/Contents/MacOS/Nuke", "Nuke.app/Contents/Resources/"
     "OCIOConfigs/configs", True),
    # the docs' <install_dir>/plugins/OCIOConfigs/configs
    ("Nuke/Nuke", "Nuke/plugins/OCIOConfigs/configs", False),
    ("Nuke/Nuke.exe", "Nuke/plugins/OCIOConfigs/configs", True),
    # only the walk finds it, 4 levels below the executable's directory
    ("Nuke/bin/Nuke", "Nuke/bin/share/data/OCIOConfigs/configs", False),
])
def test_finds(tmp_path, exe, configs, directory):
    """Each layout's configuration is found."""
    exe_path = _install(tmp_path, exe, configs, directory)
    assert ocio.find_shipped(exe_path, NAME) == _file(tmp_path, configs,
                                                      directory)


def test_documented_before_walk(tmp_path):
    """The docs' plugins directory wins over one that the walk finds first."""
    exe = _install(tmp_path, "Nuke/Nuke", "Nuke/plugins/OCIOConfigs/configs")
    _install(tmp_path, "Nuke/Nuke", "Nuke/a/OCIOConfigs/configs")
    assert ocio.find_shipped(exe, NAME) == _file(
        tmp_path, "Nuke/plugins/OCIOConfigs/configs")


def test_walk_is_bounded(tmp_path):
    """A configuration 5 levels below is found only with depth=5."""
    exe = _install(tmp_path, "Nuke/Nuke", "Nuke/a/b/c/OCIOConfigs/configs")
    with pytest.raises(RuntimeError):
        ocio.find_shipped(exe, NAME)
    assert ocio.find_shipped(exe, NAME, depth=5) == _file(
        tmp_path, "Nuke/a/b/c/OCIOConfigs/configs")


def test_other_installation_not_found(tmp_path):
    """Another version's configurations, next to this one, are not found."""
    _install(tmp_path, "Nuke16/Nuke", "Nuke16/plugins/OCIOConfigs/configs")
    exe = _install(tmp_path, "Nuke17/Nuke", None)
    with pytest.raises(RuntimeError):
        ocio.find_shipped(exe, NAME)


def test_missing_lists_tried(tmp_path):
    """The error lists the fixed places tried and the walk's bound."""
    exe = _install(tmp_path, "Nuke/bin/Nuke", None)
    exe_dir = str(tmp_path / "Nuke" / "bin")
    tried = [os.path.join(d, "OCIOConfigs", "configs", f)
             for d in (os.path.join(exe_dir, "plugins"),
                       str(tmp_path / "Nuke" / "Resources"))
             for f in ("nosuchconfig.ocio",
                       os.path.join("nosuchconfig", "config.ocio"))]
    with pytest.raises(RuntimeError) as error:
        ocio.find_shipped(exe, "nosuchconfig")
    assert str(error.value) == (
        "no OCIO configuration nosuchconfig, tried %s and every"
        " OCIOConfigs/configs up to 4 levels below %s"
        % (", ".join(tried), exe_dir))


def test_reference_script_has_it():
    """The reference's script defines the same search and calls it."""
    assert "def find_shipped(" in ocio.REFERENCE_SCRIPT
    assert "find_shipped(nuke.EXE_PATH, " in ocio.REFERENCE_SCRIPT
    compile("ARGS = {}\n" + ocio.REFERENCE_SCRIPT, "reference", "exec")
