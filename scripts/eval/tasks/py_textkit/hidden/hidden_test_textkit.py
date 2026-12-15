"""Hidden checks for the textkit dedupe task."""
import os
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.dirname(os.path.abspath(__file__))


def textkit(*args, stdin=""):
    r = subprocess.run([sys.executable, "-m", "textkit", *args], input=stdin, capture_output=True, text=True, cwd=ROOT)
    return r.returncode, r.stdout, r.stderr


class Hidden(unittest.TestCase):
    def test_basic_keeps_first_occurrence_in_order(self):
        self.assertEqual(textkit("dedupe", stdin="b\na\nb\nc\na\n"), (0, "b\na\nc\n", ""))

    def test_ignore_case_prints_first_spelling(self):
        self.assertEqual(textkit("dedupe", "-i", stdin="Apple\napple\nAPPLE\npear\n"), (0, "Apple\npear\n", ""))
        self.assertEqual(textkit("dedupe", "--ignore-case", stdin="x\nX\n"), (0, "x\n", ""))

    def test_key_field(self):
        data = "1 alice x\n2 bob y\n3 alice z\nshort\n4\n"
        self.assertEqual(textkit("dedupe", "-k", "2", stdin=data), (0, "1 alice x\n2 bob y\nshort\n", ""))
        self.assertEqual(textkit("dedupe", "--key", "1", stdin="a 1\nb 2\n  a 3\n"), (0, "a 1\nb 2\n", ""))

    def test_count(self):
        self.assertEqual(textkit("dedupe", "-c", stdin="a\nb\na\na\n"), (0, "3\ta\n1\tb\n", ""))
        self.assertEqual(textkit("dedupe", "-c", "-i", "-k", "2", stdin="1 A\n2 a\n3 b\n"), (0, "2\t1 A\n1\t3 b\n", ""))

    def test_files_and_dash(self):
        with tempfile.TemporaryDirectory() as d:
            p1, p2 = os.path.join(d, "one"), os.path.join(d, "two")
            open(p1, "w").write("a\nb\n")
            open(p2, "w").write("b\nc\n")
            self.assertEqual(textkit("dedupe", p1, "-", p2, stdin="z\na\n"), (0, "a\nb\nz\nc\n", ""))

    def test_errors_follow_the_convention(self):
        self.assertEqual(textkit("dedupe", "nope.txt"), (2, "", "textkit: dedupe: nope.txt: no such file\n"))
        code, out, err = textkit("dedupe", "-k", "0", stdin="a\n")
        self.assertEqual((code, out), (2, ""))
        self.assertTrue(err.startswith("textkit: dedupe: "), err)
        self.assertEqual(err.count("\n"), 1, err)

    def test_registered_and_listed(self):
        code, out, _ = textkit("list")
        self.assertEqual(code, 0)
        self.assertEqual(out, "count   count lines, words and characters\n"
                              "dedupe  remove duplicate lines\n"
                              "head    print the first N lines\n"
                              "match   print lines containing a substring\n"
                              "sort    sort lines\n")

    def test_documented_and_tested(self):
        readme = open(os.path.join(ROOT, "README.md")).read()
        self.assertIn("`dedupe`", readme)
        self.assertTrue(os.path.exists(os.path.join(ROOT, "tests", "test_dedupe.py")))
        r = subprocess.run([sys.executable, "-m", "unittest", "discover", "-s", "tests", "-t", "."],
                           capture_output=True, text=True, cwd=ROOT)
        self.assertEqual(r.returncode, 0, r.stderr[-2000:])
        self.assertIn("Ran ", r.stderr)


if __name__ == "__main__":
    unittest.main()
