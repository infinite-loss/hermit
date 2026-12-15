"""Input handling shared by all commands."""
import sys


class InputError(Exception):
    """A problem with the user's input; reported as `textkit: <command>: <message>`, exit status 2."""


def read_lines(paths):
    """Lines (without their newline) of the given files in order; stdin for [] or '-'."""
    lines = []
    for path in paths or ["-"]:
        if path == "-":
            text = sys.stdin.read()
        else:
            try:
                with open(path, encoding="utf-8") as f:
                    text = f.read()
            except FileNotFoundError:
                raise InputError(f"{path}: no such file")
            except IsADirectoryError:
                raise InputError(f"{path}: is a directory")
            except UnicodeDecodeError:
                raise InputError(f"{path}: not UTF-8 text")
        lines.extend(text.splitlines())
    return lines
