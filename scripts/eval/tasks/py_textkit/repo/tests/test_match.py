import unittest

from .helpers import textkit


class MatchTest(unittest.TestCase):
    def test_ignore_case(self):
        self.assertEqual(textkit("match", "-i", "AB", stdin="xab\nno\nAbc\n"), (0, "xab\nAbc\n", ""))

    def test_no_match_exits_1(self):
        self.assertEqual(textkit("match", "z", stdin="a\n")[0], 1)

    def test_empty_needle(self):
        self.assertEqual(textkit("match", "", stdin="a\n"), (2, "", "textkit: match: the substring must not be empty\n"))
