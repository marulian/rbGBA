#!/usr/bin/env python3
"""Starts rbgba-rendezvous on a loopback port and runs rbgba-rendezvous-test against it.

usage: run_test.py <server-binary> <test-binary> [port]
"""
import subprocess
import sys
import time


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 2
    server_bin, test_bin = sys.argv[1], sys.argv[2]
    port = sys.argv[3] if len(sys.argv) > 3 else "23999"
    server = subprocess.Popen([server_bin, "--port", port, "--ttl", "30"], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    try:
        time.sleep(0.5)
        if server.poll() is not None:
            print(server.stdout.read())
            print("server exited early")
            return 1
        result = subprocess.run([test_bin, port], timeout=60)
        return result.returncode
    finally:
        server.terminate()
        try:
            server.wait(timeout=5)
        except subprocess.TimeoutExpired:
            server.kill()


if __name__ == "__main__":
    sys.exit(main())
