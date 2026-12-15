"""A small calculator: evaluate("1 + 2 * 3") -> 7."""
import math
import re


class CalcError(ValueError):
    def __init__(self, message, position):
        super().__init__(f"{message} at position {position}")
        self.position = position


CONSTANTS = {"pi": math.pi, "e": math.e}


def _round(x, n=0):
    if isinstance(n, float):
        if not n.is_integer():
            raise ValueError("digits must be an integer")
        n = int(n)
    return round(x, n) if n else round(x)


FUNCTIONS = {  # name -> (min args, max args or None, function)
    "sqrt": (1, 1, math.sqrt),
    "abs": (1, 1, abs),
    "min": (1, None, lambda *a: min(a)),
    "max": (1, None, lambda *a: max(a)),
    "round": (1, 2, _round),
}

TOKEN = re.compile(r"\s*(?:(\d+\.?\d*(?:[eE][+-]?\d+)?|\.\d+(?:[eE][+-]?\d+)?)|([A-Za-z_]\w*)|([-+*/%^(),]))")


def tokenize(text):
    tokens, i = [], 0
    while i < len(text):
        if text[i].isspace():
            i += 1
            continue
        m = TOKEN.match(text, i)
        if not m:
            raise CalcError(f"unexpected character {text[i]!r}", i)
        start = m.start(m.lastindex)
        if m.group(1):
            s = m.group(1)
            tokens.append(("num", float(s) if any(c in s for c in ".eE") else int(s), start))
        elif m.group(2):
            tokens.append(("name", m.group(2), start))
        else:
            tokens.append(("op", m.group(3), start))
        i = m.end()
    tokens.append(("end", None, len(text)))
    return tokens


class Parser:
    def __init__(self, text, variables):
        self.tokens = tokenize(text)
        self.pos = 0
        self.variables = variables

    def peek(self):
        return self.tokens[self.pos]

    def take(self):
        tok = self.tokens[self.pos]
        self.pos += 1
        return tok

    def is_op(self, *ops):
        tok = self.peek()
        return tok[0] == "op" and tok[1] in ops

    def unexpected(self, tok):
        what = "end of input" if tok[0] == "end" else repr(str(tok[1]))
        raise CalcError(f"unexpected {what}", tok[2])

    def expect(self, op):
        tok = self.take()
        if tok[0] != "op" or tok[1] != op:
            self.unexpected(tok)

    def expr(self):
        left = self.term()
        while self.is_op("+", "-"):
            op = self.take()[1]
            right = self.term()
            left = left + right if op == "+" else left - right
        return left

    def term(self):
        left = self.unary()
        while self.is_op("*", "/", "%"):
            tok = self.take()
            right = self.unary()
            if tok[1] == "*":
                left = left * right
            elif right == 0:
                raise CalcError("division by zero", tok[2])
            elif tok[1] == "/":
                left = left / right
            else:
                left = left % right
        return left

    def unary(self):
        if self.is_op("-"):
            self.take()
            return -self.unary()
        if self.is_op("+"):
            self.take()
            return self.unary()
        return self.power()

    def power(self):
        base = self.atom()
        if self.is_op("^"):
            tok = self.take()
            exponent = self.unary()  # right-associative; allows 2^-1
            try:
                result = base ** exponent
            except ZeroDivisionError:
                raise CalcError("division by zero", tok[2])
            if isinstance(result, complex):
                raise CalcError("result is not a real number", tok[2])
            return result
        return base

    def atom(self):
        tok = self.take()
        kind, value, position = tok
        if kind == "num":
            return value
        if kind == "op" and value == "(":
            result = self.expr()
            self.expect(")")
            return result
        if kind == "name":
            if self.is_op("("):
                return self.call(value, position)
            if value in self.variables:
                return self.variables[value]
            if value in CONSTANTS:
                return CONSTANTS[value]
            raise CalcError(f"unknown variable {value!r}", position)
        self.unexpected(tok)

    def call(self, name, position):
        if name not in FUNCTIONS:
            raise CalcError(f"unknown function {name!r}", position)
        self.take()  # (
        args = []
        if not self.is_op(")"):
            args.append(self.expr())
            while self.is_op(","):
                self.take()
                args.append(self.expr())
        self.expect(")")
        low, high, fn = FUNCTIONS[name]
        if len(args) < low or (high is not None and len(args) > high):
            raise CalcError(f"wrong number of arguments for {name}", position)
        try:
            return fn(*args)
        except (ValueError, TypeError) as e:
            raise CalcError(f"{name}: {e}", position)


def evaluate(text, variables=None):
    parser = Parser(text, dict(variables or {}))
    value = parser.expr()
    if parser.peek()[0] != "end":
        parser.unexpected(parser.peek())
    return value
