import unittest

from .helpers import textkit


class HeadTest(unittest.TestCase):
    def test_lines(self):
        self.assertEqual(textkit("head", "-n", "2", stdin="1\n2\n3\n"), (0, "1\n2\n", ""))
