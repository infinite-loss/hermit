from ..io import InputError, read_lines

NAME = "head"
HELP = "print the first N lines"


def add_arguments(parser):
    parser.add_argument("files", nargs="*")
    parser.add_argument("-n", "--lines", type=int, default=10, help="number of lines (default 10)")


def run(args, out):
    if args.lines < 0:
        raise InputError("--lines must not be negative")
    for line in read_lines(args.files)[: args.lines]:
        out.write(line + "\n")
    return 0
