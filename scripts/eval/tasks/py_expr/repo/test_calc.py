import unittest

from calc import CalcError, evaluate


class CalcTest(unittest.TestCase):
    def test_precedence(self):
        self.assertEqual(evaluate("1 + 2 * 3"), 7)
        self.assertEqual(evaluate("(1 + 2) * 3"), 9)

    def test_errors(self):
        with self.assertRaises(CalcError):
            evaluate("1 +")


if __name__ == "__main__":
    unittest.main()
