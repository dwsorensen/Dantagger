"""Builds Dantagger._dantagger against the installed Dantagger C++ library.

The library is found through its dantagger.pc: $DANTAGGER_PREFIX (an install
prefix, or a source tree's build/ folder for a library not installed), else
~/.local, /usr/local, /usr.  The module is linked to that libdantagger.so with
its folder as run path, so nothing else needs setting at run time.  pybind11
is the copy in the repository's third_party/ (or an installed pybind11).
"""

import os
import pathlib
import re
import shlex

from setuptools import Extension, setup

HERE = pathlib.Path(__file__).resolve().parent


def find_pc():
    env = os.environ.get("DANTAGGER_PREFIX", "")
    prefixes = [pathlib.Path(env).expanduser()] if env else [
        pathlib.Path.home() / ".local", pathlib.Path("/usr/local"), pathlib.Path("/usr")]
    for p in prefixes:
        pc = p / "lib" / "pkgconfig" / "dantagger.pc"
        if pc.exists():
            return pc
    raise SystemExit(
        "Dantagger C++ library not found (no lib/pkgconfig/dantagger.pc in "
        + ", ".join(str(p) for p in prefixes)
        + "). Install it first: python3 build.py --install [--prefix DIR] in the Dantagger repository; "
        "for another prefix set DANTAGGER_PREFIX=DIR.")


def read_pc(path):
    """Variables and fields of a .pc file, ${var} expanded (pkg-config is not needed)."""
    variables, fields = {}, {}
    expand = lambda v: re.sub(r"\$\{(\w+)\}", lambda m: variables.get(m.group(1), ""), v)
    for line in path.read_text().splitlines():
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        m = re.match(r"^(\w[\w.]*)\s*=\s*(.*)$", line)
        if m:
            variables[m.group(1)] = expand(m.group(2))
            continue
        m = re.match(r"^([\w.]+)\s*:\s*(.*)$", line)
        if m:
            fields[m.group(1)] = expand(m.group(2))
    return variables, fields


def pybind11_include():
    vendored = HERE.parent / "third_party" / "pybind11" / "include"
    if (vendored / "pybind11" / "pybind11.h").exists():
        return str(vendored)
    try:
        import pybind11
        return pybind11.get_include()
    except ImportError:
        raise SystemExit("pybind11 not found (the repository's third_party/pybind11, or pip install pybind11)")


pc_file = find_pc()
_, pc = read_pc(pc_file)
cflags, libs = shlex.split(pc.get("Cflags", "")), shlex.split(pc.get("Libs", ""))
include_dirs = [f[2:] for f in cflags if f.startswith("-I")]
library_dirs = [f[2:] for f in libs if f.startswith("-L")]
libraries = [f[2:] for f in libs if f.startswith("-l")]
version = pc["Version"]
print(f"Dantagger: building against the C++ library {version} ({pc_file})")

setup(
    name="Dantagger",
    version=version,
    description="Swabian Time Tagger-compatible Python API for the TDC board (over the Dantagger C++ library)",
    url="https://github.com/dwsorensen/Dantagger",
    python_requires=">=3.9",
    install_requires=["numpy"],
    packages=["Dantagger"],
    ext_modules=[Extension(
        "Dantagger._dantagger",
        sources=["src/module.cpp"],
        include_dirs=[*include_dirs, pybind11_include()],
        library_dirs=library_dirs,
        libraries=libraries,
        runtime_library_dirs=library_dirs,
        extra_compile_args=["-std=c++17", "-O3", "-fvisibility=hidden", "-pthread"],
        extra_link_args=["-pthread"],
        language="c++",
    )],
    zip_safe=False,
)
