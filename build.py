"""Builds the Dantagger library (CMake is not installed on the lab PC; g++ is driven directly).

    python3 build.py              # build/lib/libdantagger.so, build/tdcctl, build/ftcfg, build/usb_bench
    python3 build.py --tests      # + C++ tests (host library, ftcfg, core), run them
    python3 build.py --asan       # the C++ tests under AddressSanitizer + UBSan
    python3 build.py --bench      # + benchmarks (build/bench)
    python3 build.py --python     # + the Python module in place (python/Dantagger), for this interpreter
    python3 build.py --all        # everything above
    python3 build.py --install [--prefix DIR]     # build, then install into DIR (default ~/.local)
    python3 build.py --uninstall [--prefix DIR]

The install puts libdantagger.so (+ FTDI's libftd3xx.so beside it), the
headers (include/dantagger, include/tdcctl, include/au2ft601),
lib/pkgconfig/dantagger.pc, bin/tdcctl and bin/ftcfg (the FT601
configuration tool) into the prefix.  Python is not
installed by it: `/path/to/venv/bin/pip install ./python` builds the module
for that venv against the installed library (see python/setup.py).  The app
is its own repository (Dantagger-App) and builds against the installed
library.

Objects are cached in build/obj and rebuilt when their source, their flags or
any project header changed (third-party objects only when their source did).
Flags: -O3 -march=x86-64-v3 (AVX2; every x86 CPU since ~2015).  The PC is
shared: -j defaults to 2.
"""

import argparse
import concurrent.futures
import pathlib
import shutil
import subprocess
import sys
import sysconfig

ROOT = pathlib.Path(__file__).resolve().parent
BUILD = ROOT / "build"
TP = ROOT / "third_party"
D3XX = TP / "ftd3xx" / "1.1.8"
PYBIND = TP / "pybind11" / "include"

HOST = ROOT / "host"
HOST_CORE = [HOST / "src" / f"{f}.cpp" for f in ("protocol", "tdc_protocol", "tdc_session", "run_file", "histogram",
                                                 "gauss_fit", "stall_probe", "read_mode")]
HOST_D3XX = [HOST / "src" / f"{f}.cpp" for f in ("ft601_config", "sha256", "config_workflow", "d3xx_common",
                                                 "d3xx_transport", "usb_trace")]
CORE = sorted((ROOT / "core").glob("*.cpp"))
INCLUDES = [ROOT / "core", HOST / "include", HOST / "src"]
WARN = ["-Wall", "-Wextra"]
HOST_WARN = ["-Wpedantic", "-Wconversion", "-Werror"]   # TDC_Firmware's discipline for its own files

_newest_header = None


def newest_header():
    global _newest_header
    if _newest_header is None:
        hs = []
        for d in (HOST, ROOT / "core"):
            hs += [p for p in d.rglob("*.hpp") if "_orig" not in p.parts]
        _newest_header = max((h.stat().st_mtime for h in hs), default=0)
    return _newest_header


def compile_one(src, obj, flags, project=True):
    lang = "gcc" if src.suffix == ".c" else "g++"
    deps = max(src.stat().st_mtime, newest_header() if project else 0)
    flag_file = obj.with_suffix(".flags")
    if obj.exists() and obj.stat().st_mtime > deps and flag_file.exists() and flag_file.read_text() == " ".join(flags):
        return obj
    obj.parent.mkdir(parents=True, exist_ok=True)
    r = subprocess.run([lang, *flags, "-c", str(src), "-o", str(obj)], capture_output=True, text=True)
    if r.returncode != 0:
        sys.stderr.write(r.stdout + r.stderr)
        raise SystemExit(f"compile failed: {src}")
    if r.stderr.strip():
        sys.stderr.write(r.stderr)
    flag_file.write_text(" ".join(flags))
    return obj


def compile_all(sources, tag, flags, jobs, project=True):
    with concurrent.futures.ThreadPoolExecutor(max_workers=jobs) as ex:
        futs = [ex.submit(compile_one, s, BUILD / "obj" / tag / (s.stem + ".o"), flags, project) for s in sources]
        return [f.result() for f in futs]


def link(objs, out, extra):
    out.parent.mkdir(parents=True, exist_ok=True)
    r = subprocess.run(["g++", *[str(o) for o in objs], "-o", str(out), *extra], capture_output=True, text=True)
    if r.returncode != 0:
        sys.stderr.write(r.stdout + r.stderr)
        raise SystemExit(f"link failed: {out}")


def run(exe, *args):
    print(f"running {exe.relative_to(ROOT)}", flush=True)
    r = subprocess.run([str(exe), *args])
    if r.returncode != 0:
        raise SystemExit(f"{exe.name} FAILED")


def lib_objects(tag, flags, jobs):
    """Host library (TDC_Firmware discipline) + Dantagger core."""
    return (compile_all(HOST_CORE + HOST_D3XX, tag + "_host", flags + HOST_WARN, jobs) +
            compile_all(CORE, tag + "_core", flags, jobs))


def read_version():
    """(major, minor, patch) from core/version.hpp."""
    import re
    text = (ROOT / "core" / "version.hpp").read_text()
    return tuple(int(re.search(rf"#define DANTAGGER_VERSION_{k} (\d+)", text).group(1)) for k in ("MAJOR", "MINOR", "PATCH"))


VERSION = read_version()
VERSION_STR = ".".join(map(str, VERSION))
SONAME = f"libdantagger.so.{VERSION[0]}.{VERSION[1]}"   # no stable C++ ABI: minor versions do not mix
LIB_FILE = f"libdantagger.so.{VERSION_STR}"
PUBLIC_HEADERS = {   # include/<dir>/ <- source
    "dantagger": sorted((ROOT / "core").glob("*.hpp")),
    "tdcctl": sorted((HOST / "include" / "tdcctl").glob("*.hpp")),
    "au2ft601": sorted((HOST / "include" / "au2ft601").glob("*.hpp")),
}


def pc_text(prefix, libdir, includedir):
    return (f"prefix={prefix}\nlibdir={libdir}\nincludedir={includedir}\n\n"
            "Name: dantagger\n"
            "Description: TDC board library (Alchitry Au V2 + FT601 + TDC-GPX2): board backend, decoding, measurements\n"
            "URL: https://github.com/dwsorensen/Dantagger\n"
            f"Version: {VERSION_STR}\n"
            "Cflags: -I${includedir} -std=c++17 -pthread\n"
            "Libs: -L${libdir} -ldantagger -Wl,-rpath,${libdir} -pthread\n")


def symlink(target, link_path):
    if link_path.is_symlink() or link_path.exists():
        link_path.unlink()
    link_path.symlink_to(target)


def build_library(lib):
    """build/lib: libdantagger.so (+ libftd3xx.so beside it, found through $ORIGIN),
    build/include: the public headers as installed (links into the tree), and
    build/lib/pkgconfig/dantagger.pc for builds against this tree uninstalled."""
    out_dir = BUILD / "lib"
    out_dir.mkdir(parents=True, exist_ok=True)
    link(lib, out_dir / LIB_FILE, ["-shared", f"-Wl,-soname,{SONAME}", "-Wl,--no-undefined", f"-L{D3XX}", "-lftd3xx",
                                   "-pthread", "-Wl,-rpath,$ORIGIN"])
    symlink(LIB_FILE, out_dir / SONAME)
    symlink(SONAME, out_dir / "libdantagger.so")
    shutil.copy2((D3XX / "libftd3xx.so").resolve(), out_dir / "libftd3xx.so")
    inc = BUILD / "include"
    inc.mkdir(parents=True, exist_ok=True)
    symlink(ROOT / "core", inc / "dantagger")
    symlink(HOST / "include" / "tdcctl", inc / "tdcctl")
    symlink(HOST / "include" / "au2ft601", inc / "au2ft601")
    pc = out_dir / "pkgconfig"
    pc.mkdir(exist_ok=True)
    (pc / "dantagger.pc").write_text(pc_text(BUILD, out_dir, inc))
    print(f"built build/lib/{LIB_FILE} (Dantagger {VERSION_STR})")


def build_python_inplace():
    """python/Dantagger/_dantagger*.so for the Python running build.py, linked to
    build/lib (development and tests; pip install ./python is the install)."""
    py_inc = sysconfig.get_paths()["include"]
    flags = ["-std=c++17", "-O3", "-march=x86-64-v3", "-fPIC", "-pthread", "-DNDEBUG", *WARN, f"-I{BUILD / 'include'}",
             f"-I{PYBIND}", f"-isystem{py_inc}", "-fvisibility=hidden"]
    mod = compile_all([ROOT / "python" / "src" / "module.cpp"], "ext", flags, 1)
    out = ROOT / "python" / "Dantagger" / ("_dantagger" + sysconfig.get_config_var("EXT_SUFFIX"))
    link(mod, out, ["-shared", f"-L{BUILD / 'lib'}", "-ldantagger", "-pthread", f"-Wl,-rpath,{BUILD / 'lib'}"])
    print(f"built {out.relative_to(ROOT)} (for {sys.executable})")


def default_prefix():
    return pathlib.Path.home() / ".local"


def install(prefix):
    """The library, its headers, dantagger.pc and tdcctl into PREFIX; a manifest
    for --uninstall.  Nothing Python: pip install ./python into the venv you want."""
    prefix = prefix.expanduser().resolve()
    libdir, incdir, bindir = prefix / "lib", prefix / "include", prefix / "bin"
    share = prefix / "share" / "dantagger"
    manifest = share / "install-manifest.txt"
    if manifest.exists():
        uninstall(prefix, quiet=True)   # an older version's files (other headers, soname)
    files = []

    def put(src, dst, mode=None):
        dst.parent.mkdir(parents=True, exist_ok=True)
        if dst.is_symlink() or dst.exists():
            dst.unlink()
        shutil.copy2(src, dst)
        if mode is not None:
            dst.chmod(mode)
        files.append(dst)

    put(BUILD / "lib" / LIB_FILE, libdir / LIB_FILE, 0o755)
    for name, target in ((SONAME, LIB_FILE), ("libdantagger.so", SONAME)):
        symlink(target, libdir / name)
        files.append(libdir / name)
    put(BUILD / "lib" / "libftd3xx.so", libdir / "libftd3xx.so", 0o755)
    for d, headers in PUBLIC_HEADERS.items():
        for h in headers:
            put(h, incdir / d / h.name, 0o644)
    pc = libdir / "pkgconfig" / "dantagger.pc"
    pc.parent.mkdir(parents=True, exist_ok=True)
    pc.write_text(pc_text(prefix, "${prefix}/lib", "${prefix}/include"))
    files.append(pc)
    put(BUILD / "tdcctl", bindir / "tdcctl", 0o755)
    put(BUILD / "ftcfg", bindir / "ftcfg", 0o755)
    share.mkdir(parents=True, exist_ok=True)
    manifest.write_text("".join(f"{f}\n" for f in files))
    print(f"installed Dantagger {VERSION_STR} into {prefix} ({len(files)} files; list in {manifest})")
    print(f"  C++:    -I{incdir} -L{libdir} -ldantagger -Wl,-rpath,{libdir}   (or {pc})")
    print(f"  Python: /path/to/venv/bin/pip install {ROOT / 'python'}"
          + ("" if prefix == default_prefix().resolve() else f"   (with DANTAGGER_PREFIX={prefix})"))


def uninstall(prefix, quiet=False):
    prefix = prefix.expanduser().resolve()
    manifest = prefix / "share" / "dantagger" / "install-manifest.txt"
    if not manifest.exists():
        raise SystemExit(f"no Dantagger installation in {prefix} (no {manifest})")
    n = 0
    dirs = set()
    for line in manifest.read_text().splitlines():
        f = pathlib.Path(line)
        if f.is_symlink() or f.exists():
            f.unlink()
            n += 1
            dirs.add(f.parent)
    manifest.unlink()
    dirs.add(manifest.parent)
    for d in sorted(dirs, key=lambda p: len(p.parts), reverse=True):   # empty folders we made (include/dantagger, ...)
        try:
            d.rmdir()
        except OSError:
            pass
    if not quiet:
        print(f"removed Dantagger from {prefix} ({n} files)")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--tests", action="store_true")
    ap.add_argument("--bench", action="store_true")
    ap.add_argument("--asan", action="store_true")
    ap.add_argument("--python", action="store_true", help="the Python module in place, for this interpreter")
    ap.add_argument("--all", action="store_true")
    ap.add_argument("--install", action="store_true")
    ap.add_argument("--uninstall", action="store_true")
    ap.add_argument("--prefix", type=pathlib.Path, default=default_prefix(), help="install prefix (default ~/.local)")
    ap.add_argument("-j", type=int, default=2, help="parallel compiles (the PC is shared; default 2)")
    args = ap.parse_args()
    if args.uninstall:
        uninstall(args.prefix)
        return
    if args.all:
        args.tests = args.bench = args.asan = args.python = True

    inc = [f"-I{p}" for p in INCLUDES] + [f"-isystem{D3XX}"]
    base = ["-std=c++17", "-O3", "-march=x86-64-v3", "-fPIC", "-pthread", "-DNDEBUG", *WARN, *inc]
    d3xx_link = [f"-L{D3XX}", "-lftd3xx", "-pthread", f"-Wl,-rpath,{D3XX}"]
    lib = lib_objects("lib", base, args.j)

    build_library(lib)
    if args.python:
        build_python_inplace()

    # tdcctl command-line tool (TDC_Firmware's, unchanged) and the USB throughput tool.
    # Linked to libdantagger.so: build/lib here, PREFIX/lib once installed.
    tool_link = [f"-L{BUILD / 'lib'}", "-ldantagger", "-pthread", "-Wl,-rpath,$ORIGIN/lib:$ORIGIN/../lib"]
    cli = compile_all([HOST / "src" / "tdcctl_main.cpp"], "cli", base + HOST_WARN, 1)
    link(cli, BUILD / "tdcctl", tool_link)
    usb = compile_all([ROOT / "tools" / "usb_bench.cpp"], "tools", base, 1)
    link(usb, BUILD / "usb_bench", tool_link)
    # ftcfg: the FT601's persistent configuration (FIFO clock 66.67 / 50 / 100 MHz);
    # it calls FTDI's D3XX directly, so it also links libftd3xx (in build/lib).
    cfg = compile_all([HOST / "src" / "ftcfg_main.cpp"], "cli", base + HOST_WARN, 1)
    link(cfg, BUILD / "ftcfg", tool_link + ["-lftd3xx"])
    print("built build/tdcctl, build/ftcfg, build/usb_bench")

    if args.tests:
        tflags = [f for f in base if f != "-DNDEBUG"]
        host_t = compile_all([HOST / "tests" / "tdc_tests.cpp"], "tests_host", tflags + HOST_WARN, 1)
        link(lib + host_t, BUILD / "tdc_tests", d3xx_link)
        nc_t = compile_all([HOST / "tests" / "nocancel_tests.cpp"], "tests_host", tflags + HOST_WARN, 1)
        link(lib + nc_t, BUILD / "nocancel_tests", d3xx_link)
        rtl = compile_all([HOST / "tests" / "rtl_frames.cpp"], "tests_host", tflags + HOST_WARN, 1)
        link(lib + rtl, BUILD / "rtl_frames", d3xx_link)
        cfg_t = compile_all([HOST / "tests" / "ftcfg_tests.cpp"], "tests_host", tflags + HOST_WARN, 1)
        link(lib + cfg_t, BUILD / "ftcfg_tests", d3xx_link)
        core_t = compile_all([ROOT / "tests" / "cpp" / "test_core.cpp"], "tests_core", tflags, 1)
        link(lib + core_t, BUILD / "cpp_tests", d3xx_link)
        run(BUILD / "tdc_tests")
        run(BUILD / "nocancel_tests")
        run(BUILD / "ftcfg_tests", str(HOST / "tests" / "data" / "ft601-config-000000000001.bin"))
        run(BUILD / "cpp_tests")

    if args.asan:
        aflags = ["-std=c++17", "-O1", "-g", "-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-fPIC",
                  "-pthread", *WARN, *inc]
        alib = lib_objects("asan", aflags, args.j)
        host_t = compile_all([HOST / "tests" / "tdc_tests.cpp"], "asan_tests_host", aflags + HOST_WARN, 1)
        core_t = compile_all([ROOT / "tests" / "cpp" / "test_core.cpp"], "asan_tests_core", aflags, 1)
        alink = d3xx_link + ["-fsanitize=address,undefined"]
        link(alib + host_t, BUILD / "tdc_tests_asan", alink)
        link(alib + core_t, BUILD / "cpp_tests_asan", alink)
        run(BUILD / "tdc_tests_asan")
        run(BUILD / "cpp_tests_asan")

    if args.bench:
        bench = compile_all([ROOT / "bench" / "bench_core.cpp"], "bench", base, 1)
        link(lib + bench, BUILD / "bench", d3xx_link)
        print("built build/bench")

    if args.install:
        install(args.prefix)


if __name__ == "__main__":
    main()
