import csv
import io
import json
import os
import subprocess
import sys
import tempfile
import unittest

DATA = "region,amount\nnorth,10.5\nsouth,3\nnorth,1.25\neast,abc\nwest,11.75\nsouth,\neast,0.5\n"


def run(*args):
    return subprocess.run([sys.executable, "report.py", *args], capture_output=True, text=True)


class Hidden(unittest.TestCase):
    def setUp(self):
        fd, self.path = tempfile.mkstemp(suffix=".csv")
        with os.fdopen(fd, "w") as f:
            f.write(DATA)

    def tearDown(self):
        os.unlink(self.path)

    def test_text_sorted(self):
        r = run(self.path)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(r.stdout.splitlines(), ["north: 11.75", "west: 11.75", "south: 3.0", "east: 0.5"])
        self.assertIn("skipped 2 rows", r.stderr)

    def test_json(self):
        r = run(self.path, "--format", "json")
        self.assertEqual(r.returncode, 0, r.stderr)
        data = json.loads(r.stdout)
        self.assertEqual(data[0], {"region": "north", "total": 11.75, "count": 2})
        self.assertEqual([d["region"] for d in data], ["north", "west", "south", "east"])
        self.assertEqual(data[2]["count"], 1)

    def test_csv_and_min_total(self):
        r = run(self.path, "--format", "csv", "--min-total", "3")
        self.assertEqual(r.returncode, 0, r.stderr)
        rows = list(csv.reader(io.StringIO(r.stdout)))
        self.assertEqual(rows[0], ["region", "total", "count"])
        self.assertEqual([row[0] for row in rows[1:]], ["north", "west", "south"])
        self.assertEqual(float(rows[1][1]), 11.75)

    def test_no_skips_no_message(self):
        with open(self.path, "w") as f:
            f.write("region,amount\na,1\n")
        r = run(self.path)
        self.assertNotIn("skipped", r.stderr)

    def test_missing_file(self):
        r = run("/nonexistent/file.csv")
        self.assertEqual(r.returncode, 2)
        self.assertNotIn("Traceback", r.stderr)
        self.assertTrue(r.stderr.strip())


if __name__ == "__main__":
    unittest.main()
