import unittest

from .helpers import textkit


class CountTest(unittest.TestCase):
    def test_stdin(self):
        self.assertEqual(textkit("count", stdin="a b\nc\n"), (0, "2 3 6\n", ""))

    def test_missing_file(self):
        self.assertEqual(textkit("count", "nope.txt"), (2, "", "textkit: count: nope.txt: no such file\n"))
