"""Verify the compiled executor is present and optional roles are absent."""
import subprocess
import sys

symbols = subprocess.check_output([sys.argv[1], "--defined-only", "-C", sys.argv[2]], text=True)
if "nodedeck::Executor::receive(" not in symbols:
    raise SystemExit("Executor is missing (possibly optimized away by constant example settings)")
for forbidden in ("nodedeck::Client::", "nodedeck::Node::", "nodedeck::tcp_connect("):
    if forbidden in symbols:
        raise SystemExit(f"Optional client/node code was linked: {forbidden}")
print("Executor present; client and routing-node symbols absent")
