from ..io import read_lines

NAME = "count"
HELP = "count lines, words and characters"


def add_arguments(parser):
    parser.add_argument("files", nargs="*")


def run(args, out):
    lines = read_lines(args.files)
    words = sum(len(line.split()) for line in lines)
    chars = sum(len(line) + 1 for line in lines)
    out.write(f"{len(lines)} {words} {chars}\n")
    return 0
