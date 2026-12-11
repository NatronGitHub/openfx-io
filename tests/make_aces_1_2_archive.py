#!/usr/bin/env python3
"""Makes the ACES 1.2 config archive of test-oiio-colorspace.

Usage: make_aces_1_2_archive.py CONFIGS OUTPUT

CONFIGS is a checkout, with LF line endings, of
https://github.com/colour-science/OpenColorIO-Configs at
3af87f1d70ca3ea2a19cfd431b80de8014a00763; OUTPUT is the .tar.xz to write
(ocio-aces_1.2-3af87f1.tar.xz on the test-assets release, which
IO_TESTS_ACES_1_2_DOWNLOAD downloads). The archive holds aces_1.2/LICENSE.md,
aces_1.2/config.ocio and its .spi1d luts. It is a truncated config: without
the .spi3d luts (431 MB), its Output colorspaces don't work, and the test
doesn't use them. It is the same, byte for byte, for the same files and
liblzma: sorted names, no owners, fixed modes and times.
"""

import lzma
import pathlib
import sys
import tarfile

# the date of the upstream commit that built aces_1.2 (0857366e,
# 2020-04-05T08:41:30Z)
_MTIME = 1586076090


def make_archive(configs: pathlib.Path, output: pathlib.Path) -> None:
    """Writes the archive of configs/aces_1.2 to output."""
    aces = configs / "aces_1.2"
    if not (aces / "config.ocio").is_file():
        raise SystemExit(f"{aces / 'config.ocio'}: not found")
    files = [aces / "LICENSE.md", aces / "config.ocio"]
    files += (aces / "luts").glob("*.spi1d")
    names = sorted(path.relative_to(configs).as_posix() for path in files)
    with lzma.open(output, "wb", preset=9) as xz, tarfile.open(
        fileobj=xz, mode="w", format=tarfile.USTAR_FORMAT
    ) as tar:
        for name in names:
            info = tar.gettarinfo(configs / name, arcname=name)
            info.uid = info.gid = 0
            info.uname = info.gname = ""
            info.mode = 0o644
            info.mtime = _MTIME
            with (configs / name).open("rb") as f:
                tar.addfile(info, f)


def main(argv: list[str]) -> int:
    """Makes the archive of argv[1] in argv[2]; returns the exit status."""
    if len(argv) != 3:
        print(__doc__, file=sys.stderr)
        return 2
    make_archive(pathlib.Path(argv[1]), pathlib.Path(argv[2]))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
