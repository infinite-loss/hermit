import unittest

from duration import parse_duration


class Hidden(unittest.TestCase):
    def test_valid(self):
        cases = {"45s": 45, "1h30m": 5400, "2d 4h": 2 * 86400 + 4 * 3600, " 90s ": 90, "1H": 3600,
                 "120": 120, "30m1h": 5400, "1d1h1m1s": 90061, "0s": 0, "10M": 600, " 1 h 2 m ": 3720}
        for text, want in cases.items():
            with self.subTest(text=text):
                self.assertEqual(parse_duration(text), want)

    def test_invalid(self):
        for text in ["", "   ", "5x", "h", "1hm", "1h2h", "-5s", "1.5h", "s1"]:
            with self.subTest(text=text):
                with self.assertRaises(ValueError):
                    parse_duration(text)


if __name__ == "__main__":
    unittest.main()
