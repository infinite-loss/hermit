import unittest

from .helpers import textkit


class SortTest(unittest.TestCase):
    def test_reverse(self):
        self.assertEqual(textkit("sort", "-r", stdin="b\na\nc\n"), (0, "c\nb\na\n", ""))
