"""Keep a Windows development command and all its workers in one cancellation scope."""

import _winapi
import ctypes as c
from ctypes.wintypes import DWORD, HANDLE, WCHAR
import os
import sys
import threading


class _ExtendedLimits(c.Structure):
    # JOBOBJECT_EXTENDED_LIMIT_INFORMATION, including the basic limits and IO_COUNTERS.
    _fields_ = [
        ("process_time", c.c_int64), ("job_time", c.c_int64), ("flags", DWORD),
        ("min_working_set", c.c_size_t), ("max_working_set", c.c_size_t), ("process_limit", DWORD),
        ("affinity", c.c_size_t), ("priority", DWORD), ("scheduling", DWORD),
        ("io", c.c_uint64 * 6), ("memory_limits_and_peaks", c.c_size_t * 4),
    ]


class _ProcessEntry(c.Structure):
    # PROCESSENTRY32W
    _fields_ = [
        ("size", DWORD), ("usage", DWORD), ("pid", DWORD), ("heap", c.c_size_t),
        ("module", DWORD), ("threads", DWORD), ("parent", DWORD), ("priority", c.c_long),
        ("flags", DWORD), ("exe", WCHAR * 260),
    ]


_KILL_ON_JOB_CLOSE = 0x2000
_EXTENDED_LIMIT_INFORMATION = 9
_LAUNCHERS = {"python.exe", "cmd.exe", "bash.exe", "sh.exe", "powershell.exe", "pwsh.exe"}

_kernel = c.WinDLL("kernel32", use_last_error=True)
_kernel.CreateJobObjectW.restype = HANDLE
_kernel.CreateToolhelp32Snapshot.restype = HANDLE
_kernel.SetInformationJobObject.argtypes = [HANDLE, c.c_int, c.POINTER(_ExtendedLimits), DWORD]
_kernel.AssignProcessToJobObject.argtypes = [HANDLE, HANDLE]
_kernel.Process32FirstW.argtypes = _kernel.Process32NextW.argtypes = [HANDLE, c.POINTER(_ProcessEntry)]


def process_tree():
    """Return one snapshot of PID to (parent PID, lowercase executable name)."""
    snapshot = _kernel.CreateToolhelp32Snapshot(2, 0)  # TH32CS_SNAPPROCESS
    if snapshot == HANDLE(-1).value:
        raise c.WinError(c.get_last_error())
    try:
        entry = _ProcessEntry(c.sizeof(_ProcessEntry))
        parents = {}
        more = _kernel.Process32FirstW(snapshot, c.byref(entry))
        while more:
            parents[entry.pid] = entry.parent, entry.exe.lower()
            more = _kernel.Process32NextW(snapshot, c.byref(entry))
        if c.get_last_error() != 18:  # ERROR_NO_MORE_FILES
            raise c.WinError(c.get_last_error())
        return parents
    finally:
        _winapi.CloseHandle(snapshot)


def _watch_launchers():
    # Stopping the shell alone leaves both cmd and the venv's python.exe redirector alive.
    # Wait on the original process handles. Never terminate a launcher or look up its PID again.
    parents = process_tree()
    pid = parents[os.getpid()][0]
    # A background task may lose either cmd or the process that started cmd
    # before Python gets here. An interactive shell can outlive its own parent.
    caller = pid
    if pid in parents and parents[pid][1] == "python.exe" and sys.executable != sys._base_executable:
        caller = parents[pid][0]
    if caller in parents and parents[caller][1] == "cmd.exe" and not sys.stdout.isatty():
        caller = parents[caller][0]
    if caller not in parents:
        raise SystemExit("Development command cancelled: launcher exited during startup")

    handles = []
    while pid in parents and len(handles) < 63:  # WaitForMultipleObjects limit
        parent, exe = parents[pid]
        if exe not in _LAUNCHERS:
            break
        handle = _winapi.OpenProcess(_winapi.SYNCHRONIZE, False, pid)
        if _winapi.WaitForSingleObject(handle, 0) == _winapi.WAIT_OBJECT_0:
            raise SystemExit("Development command cancelled: launcher exited during startup")
        handles.append(handle)
        pid = parent

    def wait():
        _winapi.WaitForMultipleObjects(handles, False, _winapi.INFINITE)
        os._exit(130)  # also releases the test slot and the job handle

    if handles:
        threading.Thread(target=wait, daemon=True).start()


def _set_limits(job, flags):
    limits = _ExtendedLimits(flags=flags)
    if not _kernel.SetInformationJobObject(job, _EXTENDED_LIMIT_INFORMATION, c.byref(limits), c.sizeof(limits)):
        raise c.WinError(c.get_last_error())


def start():
    """Join before spawning anything. Only this process owns the non-inheritable handle."""
    job = _kernel.CreateJobObjectW(None, None)
    if not job:
        raise c.WinError(c.get_last_error())
    _set_limits(job, _KILL_ON_JOB_CLOSE)
    if not _kernel.AssignProcessToJobObject(job, _winapi.GetCurrentProcess()):
        raise c.WinError(c.get_last_error())
    _watch_launchers()
    return job  # Windows closes it on exit, including TerminateProcess.


def keep_launched_session(job):
    """A successful interactive launch hands its game or Command Center to the user."""
    _set_limits(job, 0)
