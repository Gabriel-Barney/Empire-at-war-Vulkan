"""The compiler launcher of a build with a profile (cmake/AlamoProfile.cmake): profile_compile.py CLANG-CL ARGS... SOURCE.

The names of file-local functions hold the source path as the command line gives it, in anonymous namespaces as a hash
that no option strips. CMake gives absolute paths, so this makes the source relative to the build folder; the profile then
fits a build in any checkout.

The names and hashes clang prints with -pgo-trace-func-hash go to <object>.functions: the source, then one "NAME HASH"
line per function. dev.cmd package compares them with the profile.
"""
import os
import re
import subprocess
import sys

TRACE = re.compile(rb"Funcname=(.+), Hash=(\d+) in building .*")


def main(argv):
    source = os.path.relpath(argv[-1]).replace("\\", "/")
    p = subprocess.run([*argv[:-1], source], stderr=subprocess.PIPE)
    functions = []
    for line in p.stderr.splitlines(keepends=True):
        m = TRACE.match(line)
        if m:
            functions.append(m[1] + b" " + m[2] + b"\n")
        else:
            sys.stderr.buffer.write(line)
    if functions:
        obj = next(a[3:] for a in argv if a.startswith("/Fo"))
        with open(obj + ".functions", "wb") as f:
            f.writelines([source.encode() + b"\n", *functions])
    return p.returncode


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
