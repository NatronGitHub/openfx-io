"""Check that a Linux testing bundle loads in a host that uses the system's copies of its libraries.

A host built on the distribution's libraries (Natron's Linux CI on Ubuntu 24.04, with Ubuntu's Qt, cairo,
fontconfig, GLib, libpng...) has already loaded some of them when it loads IO.ofx, and the dynamic loader reuses a
loaded library for every NEEDED entry with its soname: the bundle's copy of that soname is never loaded. So every
bundled library whose soname the system also has is taken from the system here, and every undefined symbol (with its
version) of the other bundled files must be defined by the bundled files or by the system libraries that they all
need (transitively). A bundle built against newer libraries than the system's fails here: e.g. Natron's Linux SDK's
OpenImageIO, which uses png_get_cICP (the SDK has libpng 1.6.59), or its librsvg's pangoft2, which uses
FcConfigSetDefaultSubstitute (the SDK has fontconfig 2.18), with Ubuntu 24.04's libpng 1.6.43 and fontconfig 2.15.
The ci.yml linux-ubuntu24 job also loads the bundle with the host's libraries preloaded; this check names the missing
symbols, and also covers the libraries that the job doesn't preload.
The symbols are looked up in all the objects together, not in each one's own NEEDED scope: a symbol that only an
unrelated bundled library defines counts as found (every bundled file hangs off IO.ofx, so this only matters for
contrived layouts), and a versioned reference to an unversioned definition is reported, which the loader accepts.

Usage:
    check_host_symbols.py [--readelf READELF] [--system-libdir DIR]... BINARY_DIR

BINARY_DIR is the bundle's IO.ofx.bundle/Contents/Linux-x86-64. The system libraries are looked up by file name (the
soname) in the --system-libdir directories (default: /usr/lib/x86_64-linux-gnu, /usr/lib64). Exit status: 0 if every
symbol and library is found, 1 if not, 2 on a usage error.
"""

import argparse
import collections
import os
import re
import subprocess
import sys
from typing import NamedTuple, Optional, Sequence

_DESCRIPTION = "Check that a Linux testing bundle loads in a host that uses the system's copies of its libraries."
_DEFAULT_SYSTEM_LIBDIRS = ('/usr/lib/x86_64-linux-gnu', '/usr/lib64')
_NEEDED_RE = re.compile(r'\(NEEDED\)\s+Shared library: \[(.+)\]')

# a dynamic symbol: (name, version), the version None if it has none
Symbol = tuple[str, Optional[str]]


class ElfInfo(NamedTuple):
    """The NEEDED sonames, undefined and defined dynamic symbols of an ELF file."""
    needed: list[str]
    undefined: set[Symbol]
    defined: set[Symbol]


def is_elf(path: str) -> bool:
    """Returns whether path is a regular file that starts with the ELF magic number."""
    if not os.path.isfile(path):
        return False
    with open(path, 'rb') as f:
        return f.read(4) == b'\x7fELF'


def read_elf(readelf: str, path: str) -> ElfInfo:
    """Returns the ElfInfo of path, read with readelf (GNU binutils' or LLVM's)."""
    dynamic = subprocess.run([readelf, '-d', '-W', path], capture_output=True, text=True, check=True).stdout
    needed = _NEEDED_RE.findall(dynamic)
    symbols = subprocess.run([readelf, '--dyn-syms', '-W', path], capture_output=True, text=True, check=True).stdout
    undefined: set[Symbol] = set()
    defined: set[Symbol] = set()
    for line in symbols.splitlines():
        # "Num: Value Size Type Bind Vis Ndx Name", e.g. "12: 0 0 FUNC GLOBAL DEFAULT UND png_get_cICP@PNG16_0 (3)"
        fields = line.split()
        if len(fields) < 8 or not fields[0].rstrip(':').isdigit():
            continue
        bind, ndx, name = fields[4], fields[6], fields[7]
        base, _, version = name.replace('@@', '@').partition('@')
        if not base:
            continue
        if ndx == 'UND':
            # (a weak undefined symbol may stay undefined)
            if bind != 'WEAK':
                undefined.add((base, version or None))
        else:
            defined.add((base, version or None))
            # (an unversioned reference binds to any version)
            defined.add((base, None))
    return ElfInfo(needed, undefined, defined)


def system_libraries(libdirs: Sequence[str]) -> dict[str, str]:
    """Returns {soname: path} of the files of libdirs whose name has '.so' (the first directory wins)."""
    libs = {}
    for libdir in libdirs:
        if not os.path.isdir(libdir):
            continue
        for name in sorted(os.listdir(libdir)):
            path = os.path.join(libdir, name)
            if '.so' in name and name not in libs and is_elf(path):
                libs[name] = path
    return libs


def check(readelf: str, bindir: str, libdirs: Sequence[str]) -> int:
    """Prints what the bundle in bindir lacks with the system's copies of its libraries; returns the problem count."""
    bundled = {name: os.path.join(bindir, name) for name in sorted(os.listdir(bindir))
               if is_elf(os.path.join(bindir, name))}
    system = system_libraries(libdirs)
    from_system = sorted(set(bundled) & set(system))
    print('bundled libraries taken from the system:', ' '.join(from_system) or 'none')
    # The objects of the process: the bundled files that the system doesn't have, and the system libraries that any
    # of them needs, transitively (a NEEDED soname that the bundle has, but the system too, is the system's)
    objects = {name: system[name] if name in system else path for name, path in bundled.items()}
    infos: dict[str, ElfInfo] = {}
    missing_libs = collections.defaultdict(set)
    pending = list(objects)
    while pending:
        name = pending.pop()
        if name in infos:
            continue
        infos[name] = read_elf(readelf, objects[name])
        for soname in infos[name].needed:
            if soname in objects:
                pending.append(soname)
            elif soname in system:
                objects[soname] = system[soname]
                pending.append(soname)
            else:
                missing_libs[soname].add(name)
    provided: set[Symbol] = set()
    for info in infos.values():
        provided |= info.defined
    problems = 0
    for soname, users in sorted(missing_libs.items()):
        print(f'{soname}: neither bundled nor in the system (needed by {" ".join(sorted(users))})')
        problems += 1
    for name in sorted(set(bundled) - set(system)):
        missing = sorted(f'{base}@{version}' if version else base
                         for base, version in infos[name].undefined - provided)
        if missing:
            print(f'{name}: {len(missing)} undefined symbols that nothing defines: {" ".join(missing)}')
            problems += len(missing)
    print(f'{problems} problems')
    return problems


def main(argv: Sequence[str]) -> int:
    parser = argparse.ArgumentParser(description=_DESCRIPTION)
    parser.add_argument('--readelf', default='readelf', help='readelf program (default: readelf)')
    parser.add_argument('--system-libdir', action='append', dest='libdirs',
                        help=f"directory of system libraries (repeatable; default: {', '.join(_DEFAULT_SYSTEM_LIBDIRS)})")
    parser.add_argument('bindir', help="the bundle's IO.ofx.bundle/Contents/Linux-x86-64")
    args = parser.parse_args(argv)
    if not os.path.isdir(args.bindir):
        parser.error(f'{args.bindir} is not a directory')
    return 1 if check(args.readelf, args.bindir, args.libdirs or list(_DEFAULT_SYSTEM_LIBDIRS)) else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
