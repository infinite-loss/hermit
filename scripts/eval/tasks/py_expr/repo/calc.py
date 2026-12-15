"""A small calculator: evaluate("1 + 2 * 3") -> 7."""


class CalcError(ValueError):
    pass


def tokenize(text):
    tokens = []
    i = 0
    while i < len(text):
        c = text[i]
        if c.isspace():
            i += 1
        elif c.isdigit():
            j = i
            while j < len(text) and text[j].isdigit():
                j += 1
            tokens.append(("num", int(text[i:j])))
            i = j
        elif c in "+-*/()":
            tokens.append(("op", c))
            i += 1
        else:
            raise CalcError(f"unexpected character {c!r}")
    return tokens


class Parser:
    def __init__(self, tokens):
        self.tokens = tokens
        self.pos = 0

    def peek(self):
        return self.tokens[self.pos] if self.pos < len(self.tokens) else None

    def take(self):
        tok = self.peek()
        self.pos += 1
        return tok

    def expr(self):
        left = self.term()
        tok = self.peek()
        if tok in (("op", "+"), ("op", "-")):
            self.take()
            right = self.expr()
            return left + right if tok[1] == "+" else left - right
        return left

    def term(self):
        left = self.atom()
        while self.peek() in (("op", "*"), ("op", "/")):
            op = self.take()[1]
            right = self.atom()
            left = left * right if op == "*" else left / right
        return left

    def atom(self):
        tok = self.take()
        if tok is None:
            raise CalcError("unexpected end of input")
        if tok[0] == "num":
            return tok[1]
        if tok == ("op", "("):
            value = self.expr()
            if self.take() != ("op", ")"):
                raise CalcError("missing )")
            return value
        raise CalcError(f"unexpected {tok[1]!r}")


def evaluate(text):
    parser = Parser(tokenize(text))
    value = parser.expr()
    if parser.peek() is not None:
        raise CalcError(f"unexpected {parser.peek()[1]!r}")
    return value
