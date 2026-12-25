"""Unpack the part of the LLVM release archive the engine build uses (14_llvm.cmd): extract_llvm.py ARCHIVE DEST.

The archive holds about 10 GB of tools and libraries. This keeps the compiler, the linker and the binary tools, the compiler's own headers and
the AddressSanitizer, profile and builtins runtimes for x64, so the folder and CI's toolchain cache stay small. It fills
DEST.partial first: an interrupted run never leaves a folder that looks complete.
"""
import re
import shutil
import sys
import tarfile
from pathlib import Path

TOOLS = ("clang-cl", "clang-tidy", "lld-link", "llvm-lib", "llvm-objdump", "llvm-profdata", "llvm-symbolizer")
KEEP = re.compile(r"bin/(?:" + "|".join(TOOLS) + r")\.exe"
                  r"|lib/clang/\d+/include/.+"
                  r"|lib/clang/\d+/lib/windows/clang_rt\.(?:asan_dynamic|asan_dynamic_runtime_thunk"
                  r"|asan_static_runtime_thunk|builtins|profile)-x86_64\.(?:dll|lib)")


def main():
    archive, dest = Path(sys.argv[1]), Path(sys.argv[2])
    partial = dest.with_name(dest.name + ".partial")
    if partial.exists():
        shutil.rmtree(partial)
    tools = set()
    with tarfile.open(archive, "r|xz") as tar:
        for member in tar:
            name = member.name.partition("/")[2]  # without the archive's one top folder
            if not member.isfile() or not KEEP.fullmatch(name):
                continue
            target = partial / name
            target.parent.mkdir(parents=True, exist_ok=True)
            with tar.extractfile(member) as source, target.open("wb") as out:
                shutil.copyfileobj(source, out, 1 << 20)
            if name.startswith("bin/"):
                tools.add(target.stem)
    missing = sorted(set(TOOLS) - tools)
    if missing:
        print(f"{archive} has no {', '.join(missing)}", file=sys.stderr)
        return 1
    partial.rename(dest)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
