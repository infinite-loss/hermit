from ..io import read_lines

NAME = "sort"
HELP = "sort lines"


def add_arguments(parser):
    parser.add_argument("files", nargs="*")
    parser.add_argument("-r", "--reverse", action="store_true", help="largest first")
    parser.add_argument("-f", "--ignore-case", action="store_true", help="fold case when comparing")


def run(args, out):
    key = str.casefold if args.ignore_case else None
    for line in sorted(read_lines(args.files), key=key, reverse=args.reverse):
        out.write(line + "\n")
    return 0
