import os
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def textkit(*args, stdin=""):
    """Run the CLI; returns (exit status, stdout, stderr)."""
    r = subprocess.run([sys.executable, "-m", "textkit", *args], input=stdin, capture_output=True, text=True, cwd=ROOT)
    return r.returncode, r.stdout, r.stderr
