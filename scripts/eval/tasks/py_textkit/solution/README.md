# textkit

Small text utilities: `python3 -m textkit <command> [options] [files...]`.
Files default to standard input; `-` also means standard input.

| command | what it does |
|---------|--------------|
| `count` | count lines, words and characters |
| `match` | print lines containing a substring |
| `head`  | print the first N lines |
| `sort`  | sort lines |
| `dedupe` | remove duplicate lines |

`python3 -m textkit list` prints every command with its one-line help.

## Adding a command

Each command is a module in `textkit/commands/` exposing `NAME`, `HELP`, `add_arguments(parser)` and
`run(args, out) -> int`. Register it in `textkit/commands/__init__.py`, list it in this README and give it
a test file `tests/test_<name>.py`. Read input with `textkit.io.read_lines(args.files)`; never open files
yourself, so that errors are reported the same way by every command.
