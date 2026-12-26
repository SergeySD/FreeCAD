# SPDX-License-Identifier: LGPL-2.1-or-later
"""Check the deployed helper's independent timeout, even with inherited signal state."""
import signal
import subprocess
import sys
import time


def main(exe):
    # Losing the writer during a frame must produce a prompt rejection.
    result = subprocess.run([exe], input=b"FCOW", capture_output=True, timeout=5, check=True)
    if b"INVALID_REQUEST" not in result.stdout:
        raise RuntimeError("Missing rejection after premature EOF")

    signal.signal(signal.SIGALRM, signal.SIG_IGN)
    signal.pthread_sigmask(signal.SIG_BLOCK, {signal.SIGALRM})
    start = time.monotonic()
    with subprocess.Popen([exe], stdin=subprocess.PIPE, stdout=subprocess.PIPE) as child:
        try:
            # No complete request, no EOF, no client to issue a kill.
            status = child.wait(timeout=70)
            elapsed = time.monotonic() - start
            if status != -signal.SIGALRM or elapsed < 59:
                raise RuntimeError(f"Unexpected worker exit {status} after {elapsed:.2f}s")
        finally:
            if child.poll() is None:
                child.kill()
                child.wait()


if __name__ == "__main__":
    main(sys.argv[1])
