"""Hidden checks for the calculator task."""
import math
import unittest

from calc import CalcError, evaluate


class Values(unittest.TestCase):
    def eq(self, text, want, **variables):
        got = evaluate(text, variables) if variables else evaluate(text)
        if isinstance(want, int):
            self.assertEqual(got, want, text)
            self.assertIsInstance(got, int, text)
        else:
            self.assertIsInstance(got, float, text)
            self.assertAlmostEqual(got, want, places=9, msg=text)

    def test_left_associativity(self):
        self.eq("8 - 3 - 2", 3)
        self.eq("100 / 10 / 5", 2.0)
        self.eq("2 * 3 % 4", 2)
        self.eq("1 - 2 + 3", 2)

    def test_numbers(self):
        self.eq("2.5 * 2", 5.0)
        self.eq(".5 + 1", 1.5)
        self.eq("1e3", 1000.0)
        self.eq("2.5E-3 * 1000", 2.5)
        self.eq("  42  ", 42)

    def test_division_and_modulo(self):
        self.eq("6 / 3", 2.0)
        self.eq("7 % 3", 1)
        self.eq("-7 % 3", 2)
        self.eq("7.5 % 2", 1.5)

    def test_power(self):
        self.eq("2 ^ 10", 1024)
        self.eq("2 ^ 3 ^ 2", 512)
        self.eq("-2 ^ 2", -4)
        self.eq("(-2) ^ 2", 4)
        self.eq("2 ^ -1", 0.5)
        self.eq("2 * 3 ^ 2", 18)
        self.eq("4 ^ 0.5", 2.0)

    def test_unary(self):
        self.eq("-3", -3)
        self.eq("--3", 3)
        self.eq("+-+3", -3)
        self.eq("2 * -3", -6)
        self.eq("-(1 + 2) * 2", -6)

    def test_variables_and_constants(self):
        self.eq("x * 2 + y", 7, x=3, y=1)
        self.eq("rate_2 * 10", 5.0, rate_2=0.5)
        self.eq("pi", math.pi)
        self.eq("e ^ 1", math.e)
        self.eq("pi * 2", 6, pi=3)  # variables take precedence over constants

    def test_functions(self):
        self.eq("sqrt(16)", 4.0)
        self.eq("abs(-3)", 3)
        self.eq("min(3, 1, 2)", 1)
        self.eq("max(2)", 2)
        self.eq("max(1, 2 * 3, -1)", 6)
        self.eq("round(2.567, 2)", 2.57)
        self.eq("round(3.7)", 4)
        self.eq("sqrt(abs(-4)) + min(1, 2) * 2", 4.0)
        self.eq("max(x, 3)", 5, x=5)
        self.eq("abs(1) + 1", 2, abs=10)  # a call even if a variable has the name


class Errors(unittest.TestCase):
    def err(self, text, position, **variables):
        """position: the expected index, or a tuple of acceptable ones."""
        with self.assertRaises(CalcError, msg=text) as cm:
            evaluate(text, variables) if variables else evaluate(text)
        self.assertIsInstance(cm.exception, ValueError)
        allowed = position if isinstance(position, tuple) else (position,)
        self.assertIn(cm.exception.position, allowed, f"{text!r}: {cm.exception}")

    def test_syntax(self):
        self.err("1 +", 3)
        self.err("1 + * 2", 4)
        self.err("(1 + 2", 6)
        self.err("1 + 2)", 5)
        self.err("2 $ 3", 2)
        self.err("", 0)
        self.err("3 4", 2)
        self.err("2 ** 3", (2, 3))  # either star is a fair answer
        self.err("max(1,)", 6)
        self.err("()", 1)

    def test_names(self):
        self.err("1 + foo", 4)
        self.err("2 * nope(3)", 4)
        self.err("x + y", 4, x=1)

    def test_arguments(self):
        self.err("sqrt()", 0)
        self.err("1 + sqrt(1, 2)", 4)
        self.err("round(1, 2, 3)", 0)
        self.err("min()", 0)

    def test_math(self):
        self.err("1 / 0", 2)
        self.err("1 + 5 % (2 - 2)", 6)
        self.err("2 * (3 / (1 - 1))", 7)
        self.err("sqrt(-1)", 0)
        self.err("0 ^ -1", 2)


if __name__ == "__main__":
    unittest.main()
