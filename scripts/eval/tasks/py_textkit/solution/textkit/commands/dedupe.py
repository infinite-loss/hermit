from ..io import InputError, read_lines

NAME = "dedupe"
HELP = "remove duplicate lines"


def add_arguments(parser):
    parser.add_argument("files", nargs="*")
    parser.add_argument("-i", "--ignore-case", action="store_true", help="compare case-insensitively")
    parser.add_argument("-k", "--key", type=int, help="compare only the N-th whitespace-separated field")
    parser.add_argument("-c", "--count", action="store_true", help="prefix each line with its number of occurrences")


def run(args, out):
    if args.key is not None and args.key < 1:
        raise InputError("--key must be at least 1")

    def key_of(line):
        if args.key is not None:
            fields = line.split()
            line = fields[args.key - 1] if len(fields) >= args.key else ""
        return line.casefold() if args.ignore_case else line

    first, counts = {}, {}
    for line in read_lines(args.files):
        k = key_of(line)
        first.setdefault(k, line)
        counts[k] = counts.get(k, 0) + 1
    for k, line in first.items():
        out.write(f"{counts[k]}\t{line}\n" if args.count else line + "\n")
    return 0
