import argparse
import sys

from .commands import COMMANDS
from .io import InputError


def build_parser():
    parser = argparse.ArgumentParser(prog="textkit", description="Small text utilities.")
    sub = parser.add_subparsers(dest="command", required=True)
    sub.add_parser("list", help="list the commands")
    for cmd in COMMANDS:
        p = sub.add_parser(cmd.NAME, help=cmd.HELP, description=cmd.HELP)
        cmd.add_arguments(p)
        p.set_defaults(_cmd=cmd)
    return parser


def main(argv=None, out=None):
    out = out or sys.stdout
    args = build_parser().parse_args(argv)
    if args.command == "list":
        width = max(len(c.NAME) for c in COMMANDS)
        for cmd in sorted(COMMANDS, key=lambda c: c.NAME):
            out.write(f"{cmd.NAME:<{width}}  {cmd.HELP}\n")
        return 0
    try:
        return args._cmd.run(args, out)
    except InputError as e:
        sys.stderr.write(f"textkit: {args.command}: {e}\n")
        return 2
