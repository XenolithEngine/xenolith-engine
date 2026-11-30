#!/usr/bin/env python3
"""Exercise Linux capture against workers of a disposable child process."""

import ctypes
import errno
import multiprocessing
import os
import signal
import subprocess
import sys
import threading
import time


LIBC = ctypes.CDLL(None, use_errno=True)
LIBC.ptrace.argtypes = (ctypes.c_uint, ctypes.c_int, ctypes.c_void_p, ctypes.c_void_p)
LIBC.ptrace.restype = ctypes.c_long
LIBC.prctl.argtypes = (ctypes.c_int, ctypes.c_ulong, ctypes.c_ulong,
                      ctypes.c_ulong, ctypes.c_ulong)
PTRACE_DETACH = 17
PTRACE_SEIZE = 0x4206
PTRACE_INTERRUPT = 0x4207
WAIT_ALL_THREADS = 0x40000000
PR_SET_DUMPABLE = 4
PR_SET_PTRACER = 0x59616D61
MARKER = 0x1122334455667788
MODES = ("normal", "denied", "debugger", "collector-exit", "collector-timeout")


class IoVec(ctypes.Structure):
    _fields_ = (("base", ctypes.c_void_p), ("size", ctypes.c_size_t))


LIBC.process_vm_readv.argtypes = (ctypes.c_int, ctypes.POINTER(IoVec), ctypes.c_ulong,
                                 ctypes.POINTER(IoVec), ctypes.c_ulong, ctypes.c_ulong)
LIBC.process_vm_readv.restype = ctypes.c_ssize_t


def ptrace(request, thread):
    if LIBC.ptrace(request, thread, None, None) < 0:
        error = ctypes.get_errno()
        raise OSError(error, os.strerror(error))


def stop(thread):
    ptrace(PTRACE_SEIZE, thread)
    ptrace(PTRACE_INTERRUPT, thread)
    deadline = time.monotonic() + 2
    while time.monotonic() < deadline:
        pid, status = os.waitpid(thread, os.WNOHANG | WAIT_ALL_THREADS)
        if pid:
            assert os.WIFSTOPPED(status), status
            return
        time.sleep(0.002)
    raise TimeoutError(f"interrupt did not stop thread {thread}")


def read_marker(pid, address):
    value = ctypes.c_uint64()
    local = IoVec(ctypes.addressof(value), ctypes.sizeof(value))
    remote = IoVec(address, local.size)
    assert LIBC.process_vm_readv(pid, local, 1, remote, 1, 0) == local.size
    return value.value


def collect(mode, pid, address, start, result):
    threads = start.recv()
    attached = []
    response = None
    try:
        for thread in threads:
            try:
                stop(thread)
            except OSError as error:
                if error.errno not in (errno.EPERM, errno.EACCES):
                    raise
                response = ("denied", len(attached))
                break
            attached.append(thread)
        if response is None:
            if mode == "collector-exit":
                result.send(("stopped", len(attached)))
                os._exit(91)
            if mode == "collector-timeout":
                result.send(("stopped", len(attached)))
                time.sleep(60)
                raise AssertionError("collector survived its deadline")
            response = ("read", read_marker(pid, address))
    finally:
        for thread in reversed(attached):
            ptrace(PTRACE_DETACH, thread)
    result.send(response)


def receive(pipe):
    if not pipe.poll(4):
        raise TimeoutError("test process did not respond")
    return pipe.recv()


def target(mode, parent, control):
    ctx = multiprocessing.get_context("fork")
    start_rx, start_tx = ctx.Pipe(duplex=False)
    result_rx, result_tx = ctx.Pipe(duplex=False)
    marker = ctypes.c_uint64(MARKER)
    collector = ctx.Process(target=collect, args=(mode, os.getpid(),
                            ctypes.addressof(marker), start_rx, result_tx))
    collector.start()
    if mode == "denied":
        assert LIBC.prctl(PR_SET_DUMPABLE, 0, 0, 0, 0) == 0
    else:
        assert LIBC.prctl(PR_SET_PTRACER, collector.pid, 0, 0, 0) == 0

    resumed = []
    workers = []
    pipes = []
    for _ in range(2):
        read_fd, write_fd = os.pipe()
        worker = threading.Thread(target=lambda fd=read_fd: resumed.append(os.read(fd, 1)),
                                  daemon=True)
        worker.start()
        workers.append(worker)
        pipes.append((read_fd, write_fd))
    tids = tuple(worker.native_id for worker in workers)
    # Wait until both workers have left Python and entered the blocking read.
    deadline = time.monotonic() + 2
    while not all("pipe_read" in read_wait_channel(tid) for tid in tids):
        if time.monotonic() >= deadline:
            raise TimeoutError("workers did not block in read")
        time.sleep(0.002)

    try:
        parent.send(tids)
        assert receive(control) == "start"
        start_tx.send(tids)
        outcome = receive(result_rx)
        if mode == "collector-timeout":
            collector.join(0.2)
            assert collector.is_alive()
            collector.kill()
        collector.join(2)
        expected_exit = -signal.SIGKILL if mode == "collector-timeout" else (
            91 if mode == "collector-exit" else 0)
        assert collector.exitcode == expected_exit, collector.exitcode
        parent.send(outcome)
        assert receive(control) == "release"
        for _, fd in pipes:
            os.write(fd, b"x")
        for worker in workers:
            worker.join(1)
            assert not worker.is_alive(), "worker remained stopped"
        assert resumed == [b"x", b"x"], resumed
        parent.send("resumed")
    finally:
        if collector.is_alive():
            collector.kill()
            collector.join(2)
        for read_fd, write_fd in pipes:
            os.close(read_fd)
            os.close(write_fd)


def read_wait_channel(tid):
    with open(f"/proc/self/task/{tid}/wchan", encoding="ascii") as source:
        return source.read()


def scenario(mode):
    ctx = multiprocessing.get_context("fork")
    result_rx, result_tx = ctx.Pipe(duplex=False)
    control_rx, control_tx = ctx.Pipe(duplex=False)
    child = ctx.Process(target=target, args=(mode, result_tx, control_rx))
    child.start()
    debugger_thread = None
    try:
        threads = receive(result_rx)
        if mode == "debugger":
            stop(threads[1])
            debugger_thread = threads[1]
        control_tx.send("start")
        expected = {
            "normal": ("read", MARKER),
            "denied": ("denied", 0),
            "debugger": ("denied", 1),
            "collector-exit": ("stopped", 2),
            "collector-timeout": ("stopped", 2),
        }
        actual = receive(result_rx)
        assert actual == expected[mode], actual
        if debugger_thread is not None:
            ptrace(PTRACE_DETACH, debugger_thread)
            debugger_thread = None
        control_tx.send("release")
        assert receive(result_rx) == "resumed"
        child.join(2)
        assert child.exitcode == 0, child.exitcode
    finally:
        if debugger_thread is not None:
            ptrace(PTRACE_DETACH, debugger_thread)
        if child.is_alive():
            child.kill()
            child.join(2)


def main():
    if len(sys.argv) == 2 and sys.argv[1] in MODES:
        scenario(sys.argv[1])
        return
    for mode in MODES:
        process = subprocess.Popen([sys.executable, __file__, mode], start_new_session=True)
        try:
            status = process.wait(12)
            if not status:
                print(f"[ OK ] {mode}", flush=True)
                continue
            failure = f"FAIL {mode}: exit {status}"
        except subprocess.TimeoutExpired:
            failure = f"FAIL {mode}: timed out"
        # A failed child can leave its collector behind. The group belongs to this test.
        try:
            os.killpg(process.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
        process.wait()
        raise SystemExit(failure)


if __name__ == "__main__":
    main()
