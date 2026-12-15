import unittest

from .helpers import textkit


class DedupeTest(unittest.TestCase):
    def test_keeps_first(self):
        self.assertEqual(textkit("dedupe", stdin="b\na\nb\n"), (0, "b\na\n", ""))
