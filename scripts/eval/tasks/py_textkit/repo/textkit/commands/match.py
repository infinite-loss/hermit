from ..io import InputError, read_lines

NAME = "match"
HELP = "print lines containing a substring"


def add_arguments(parser):
    parser.add_argument("needle")
    parser.add_argument("files", nargs="*")
    parser.add_argument("-i", "--ignore-case", action="store_true", help="compare case-insensitively")
    parser.add_argument("-v", "--invert", action="store_true", help="print lines that do not match")


def run(args, out):
    if not args.needle:
        raise InputError("the substring must not be empty")
    needle = args.needle.casefold() if args.ignore_case else args.needle
    found = False
    for line in read_lines(args.files):
        hay = line.casefold() if args.ignore_case else line
        if (needle in hay) != args.invert:
            out.write(line + "\n")
            found = True
    return 0 if found else 1
