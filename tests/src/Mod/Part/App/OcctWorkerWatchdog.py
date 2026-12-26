# SPDX-License-Identifier: LGPL-2.1-or-later
"""Check the deployed helper's independent timeout, even with inherited signal state."""
import os
import select
import signal
import struct
import subprocess
import sys
import time


def parent(fixture, encoder):
    frame = subprocess.check_output([encoder, "--request"], timeout=3)
    # Main.cpp keeps a duplicate of stdout for replies until process exit.
    child = subprocess.Popen([fixture], stdin=subprocess.PIPE, stderr=subprocess.PIPE)
    try:
        child.stdin.write(frame)
        child.stdin.close()
        if not select.select([child.stderr], [], [], 3)[0] or int(child.stderr.readline()) != child.pid:
            raise RuntimeError("Worker did not enter execute")
        print(child.pid, flush=True)
        os._exit(0)  # Simulate loss of the real parent without waiting for the worker.
    finally:
        child.kill()
        child.wait()


def idle(exe, encoder):
    request = subprocess.check_output([encoder, "--request"], timeout=5)
    with subprocess.Popen([exe, "--persistent"], stdin=subprocess.PIPE,
                          stdout=subprocess.PIPE) as worker:
        try:
            worker.stdin.write(request)
            worker.stdin.flush()
            header = worker.stdout.read(28)
            metadata, geometry = struct.unpack_from("<IQ", header, 16)
            if metadata + geometry > 1024 * 1024:
                raise RuntimeError("Unexpected box reply size")
            worker.stdout.read(metadata + geometry)
            if worker.stdout.read(1) != b"R":
                raise RuntimeError("Missing ready marker")
            start = time.monotonic()
            status = worker.wait(timeout=42)
            if status != -signal.SIGALRM or time.monotonic() - start < 34:
                raise RuntimeError("Unexpected idle termination")
        finally:
            if worker.poll() is None:
                worker.kill()
                worker.wait()


def main(exe, fixture, encoder):
    # Losing the writer during a frame must produce a prompt rejection.
    result = subprocess.run([exe], input=b"FCOW", capture_output=True, timeout=5, check=True)
    if b"INVALID_REQUEST" not in result.stdout:
        raise RuntimeError("Missing rejection after premature EOF")

    signal.signal(signal.SIGALRM, signal.SIG_IGN)
    signal.pthread_sigmask(signal.SIG_BLOCK, {signal.SIGALRM})
    start = time.monotonic()
    with subprocess.Popen([exe], stdin=subprocess.PIPE, stdout=subprocess.PIPE) as child:
        try:
            with subprocess.Popen([sys.executable, __file__, "--parent", fixture, encoder],
                                  stdout=subprocess.PIPE, bufsize=0) as owner:
                if owner.wait(timeout=8) != 0:
                    raise RuntimeError("Parent failed before handoff")
                pid = int(owner.stdout.readline())
                if not select.select([owner.stdout], [], [], 68)[0]:
                    os.kill(pid, signal.SIGKILL)
                    raise RuntimeError("Orphan survived watchdog deadline")
                if owner.stdout.read(1) or time.monotonic() - start < 59:
                    raise RuntimeError("Orphan replied or exited early")
            # No complete request, no EOF, no client to issue a kill.
            status = child.wait(timeout=2)
            elapsed = time.monotonic() - start
            if status != -signal.SIGALRM or elapsed < 59:
                raise RuntimeError(f"Unexpected worker exit {status} after {elapsed:.2f}s")
        finally:
            if child.poll() is None:
                child.kill()
                child.wait()


if __name__ == "__main__":
    if sys.argv[1] == "--idle":
        idle(*sys.argv[2:])
    elif sys.argv[1] == "--parent":
        parent(*sys.argv[2:])
    else:
        main(*sys.argv[1:])
