"""Prune a toolchain folder to the slim CI fast-build layout (2_setup.cmd --slim).

Excludes files unused by hosted CI Release synthetic builds (landing.yml engine job):
  - xess-*/bin/libxess.dll (headers stay so ALAMO_RENDER_HAVE_XESS stays ON)
  - fidelityfx-*/bin/*.dll (headers stay so ALAMO_RENDER_HAVE_FFX stays ON)
  - msvc/VC/Tools/MSVC/*/bin (only Rust/launcher uses MSVC link.exe)
  - msvc/VC/Tools/MSVC/*/lib/x64/ debug libraries (keeping release libs such as libvcmath-md.lib)
  - msvc/Windows Kits/10/Lib/*/ucrt/x64/ debug UCRT libraries
  - llvm-*/bin/{clang-tidy,llvm-objdump,llvm-profdata,llvm-symbolizer}.exe
  - vvl/ (unused by synthetic CI, which runs with VK_LOADER_DRIVERS_DISABLE=*)
"""
from __future__ import annotations

from pathlib import Path
import re
import shutil
import sys
import tempfile
import unittest

_EXTRA_LLVM_TOOLS = ("clang-tidy.exe", "llvm-objdump.exe", "llvm-profdata.exe", "llvm-symbolizer.exe")
_DEBUG_VC_EXTRA_RE = re.compile(r"^(?:(?:libcpmtd|libconcrtd)[01]\.lib|msvcmrtd_netcore\.lib|clang_rt\.fuzzer_.*\.lib)$",
                                re.IGNORECASE)
_DEBUG_UCRT_LIBS = frozenset({"libucrtd.lib", "ucrtd.lib", "ucrtd.osmode.lib", "ucrtd.osmode_permissive.lib"})


def _is_debug_vc_lib(name: str) -> bool:
    low = name.lower()
    if low == "libvcmath-md.lib":
        return False
    return low.endswith("d.lib") or bool(_DEBUG_VC_EXTRA_RE.fullmatch(low))


def _remove_file(path: Path) -> tuple[int, int]:
    try:
        size = path.stat().st_size
        path.unlink()
        return 1, size
    except OSError:
        return 0, 0


def _remove_dir(path: Path) -> tuple[int, int]:
    if not path.is_dir():
        return 0, 0
    files, total = 0, 0
    for item in path.rglob("*"):
        if item.is_file():
            files += 1
            try:
                total += item.stat().st_size
            except OSError:
                pass
    shutil.rmtree(path, ignore_errors=True)
    return files, total


def _rmdir_if_empty(path: Path) -> None:
    try:
        if path.is_dir() and not any(path.iterdir()):
            path.rmdir()
    except OSError:
        pass


def prune_slim(toolchain_dir: Path) -> tuple[int, int]:
    """Prunes slim-CI exclusions under toolchain_dir. Returns (files_removed, bytes_removed)."""
    files, total = 0, 0

    def add(result: tuple[int, int]) -> None:
        nonlocal files, total
        files += result[0]
        total += result[1]

    for xess in toolchain_dir.glob("xess-*"):
        dll = xess / "bin" / "libxess.dll"
        if dll.is_file():
            add(_remove_file(dll))
            _rmdir_if_empty(dll.parent)

    for ffx in toolchain_dir.glob("fidelityfx-*"):
        bin_dir = ffx / "bin"
        if bin_dir.is_dir():
            for dll in bin_dir.glob("*.dll"):
                if dll.is_file():
                    add(_remove_file(dll))
            _rmdir_if_empty(bin_dir)

    for vc_ver in (toolchain_dir / "msvc" / "VC" / "Tools" / "MSVC").glob("*"):
        add(_remove_dir(vc_ver / "bin"))
        lib_x64 = vc_ver / "lib" / "x64"
        if lib_x64.is_dir():
            for lib in lib_x64.glob("*.lib"):
                if lib.is_file() and _is_debug_vc_lib(lib.name):
                    add(_remove_file(lib))

    for sdk_ver in (toolchain_dir / "msvc" / "Windows Kits" / "10" / "Lib").glob("*"):
        ucrt_x64 = sdk_ver / "ucrt" / "x64"
        if ucrt_x64.is_dir():
            for lib in ucrt_x64.glob("*.lib"):
                if lib.is_file() and lib.name.lower() in _DEBUG_UCRT_LIBS:
                    add(_remove_file(lib))

    for llvm_dir in toolchain_dir.glob("llvm-*"):
        bin_dir = llvm_dir / "bin"
        for tool in _EXTRA_LLVM_TOOLS:
            exe = bin_dir / tool
            if exe.is_file():
                add(_remove_file(exe))

    add(_remove_dir(toolchain_dir / "vvl"))

    return files, total


class _Tests(unittest.TestCase):
    def test_prune_slim_removes_exclusions_and_keeps_fast_build_files(self):
        with tempfile.TemporaryDirectory() as tmp:
            tc = Path(tmp)
            remove_paths = [
                "xess-3.0.2/bin/libxess.dll",
                "fidelityfx-2.4.0/bin/amd_fidelityfx_loader_vk.dll",
                "fidelityfx-2.4.0/bin/amd_fidelityfx_upscaler_vk.dll",
                "msvc/VC/Tools/MSVC/14.51.36231/bin/Hostx64/x64/cl.exe",
                "msvc/VC/Tools/MSVC/14.51.36231/bin/Hostx64/x64/link.exe",
                "msvc/VC/Tools/MSVC/14.51.36231/lib/x64/msvcrtd.lib",
                "msvc/VC/Tools/MSVC/14.51.36231/lib/x64/libcpmtd.lib",
                "msvc/VC/Tools/MSVC/14.51.36231/lib/x64/libcpmtd0.lib",
                "msvc/VC/Tools/MSVC/14.51.36231/lib/x64/libcpmtd1.lib",
                "msvc/VC/Tools/MSVC/14.51.36231/lib/x64/libconcrtd0.lib",
                "msvc/VC/Tools/MSVC/14.51.36231/lib/x64/msvcmrtd_netcore.lib",
                "msvc/VC/Tools/MSVC/14.51.36231/lib/x64/clang_rt.fuzzer_MD-x86_64.lib",
                "msvc/Windows Kits/10/Lib/10.0.28000.0/ucrt/x64/libucrtd.lib",
                "msvc/Windows Kits/10/Lib/10.0.28000.0/ucrt/x64/ucrtd.lib",
                "llvm-22.1.8/bin/clang-tidy.exe",
                "llvm-22.1.8/bin/llvm-objdump.exe",
                "llvm-22.1.8/bin/llvm-profdata.exe",
                "llvm-22.1.8/bin/llvm-symbolizer.exe",
                "vvl/bin/VkLayer_khronos_validation.dll",
                "vvl/bin/VkLayer_khronos_validation.json",
            ]
            keep_paths = [
                "xess-3.0.2/inc/xess/xess_vk.h",
                "fidelityfx-2.4.0/upscalers/include/ffx_upscale.h",
                "msvc/setup_x64.bat",
                "msvc/VC/Tools/MSVC/14.51.36231/lib/x64/msvcrt.lib",
                "msvc/VC/Tools/MSVC/14.51.36231/lib/x64/msvcprt.lib",
                "msvc/VC/Tools/MSVC/14.51.36231/lib/x64/libvcmath-md.lib",
                "msvc/Windows Kits/10/bin/10.0.28000.0/x64/rc.exe",
                "msvc/Windows Kits/10/Lib/10.0.28000.0/ucrt/x64/libucrt.lib",
                "msvc/Windows Kits/10/Lib/10.0.28000.0/ucrt/x64/ucrt.lib",
                "llvm-22.1.8/bin/clang-cl.exe",
                "llvm-22.1.8/bin/lld-link.exe",
                "llvm-22.1.8/bin/llvm-lib.exe",
                "ccache-4.14.4/bin/ccache.exe",
            ]
            for rel in remove_paths + keep_paths:
                p = tc / rel
                p.parent.mkdir(parents=True, exist_ok=True)
                p.write_bytes(b"1234")

            files, total = prune_slim(tc)
            self.assertEqual(files, len(remove_paths))
            self.assertEqual(total, len(remove_paths) * 4)
            for rel in remove_paths:
                self.assertFalse((tc / rel).exists(), rel)
            for rel in keep_paths:
                self.assertTrue((tc / rel).is_file(), rel)
            self.assertFalse((tc / "vvl").exists())
            self.assertFalse((tc / "xess-3.0.2/bin").exists())
            self.assertFalse((tc / "fidelityfx-2.4.0/bin").exists())


def main(argv: list[str]) -> int:
    if argv == ["selftest"]:
        suite = unittest.defaultTestLoader.loadTestsFromTestCase(_Tests)
        return 0 if unittest.TextTestRunner(verbosity=1).run(suite).wasSuccessful() else 1
    if len(argv) != 1:
        print("Usage: prune_slim.py <toolchain_dir> | selftest", file=sys.stderr)
        return 2
    target = Path(argv[0]).resolve()
    if not target.is_dir():
        print(f"prune_slim.py: not a directory: {target}", file=sys.stderr)
        return 1
    files, total = prune_slim(target)
    print(f"prune_slim: removed {files} files ({total / (1024 * 1024):.1f} MiB)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
