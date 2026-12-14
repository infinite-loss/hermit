"""Sales report: total amount per region from a CSV file."""
import argparse
import csv
import json
import sys


def totals(path):
    sums, counts, skipped = {}, {}, 0
    with open(path, newline="") as f:
        for row in csv.DictReader(f):
            try:
                amount = float(row["amount"])
            except (TypeError, ValueError):
                skipped += 1
                continue
            sums[row["region"]] = sums.get(row["region"], 0) + amount
            counts[row["region"]] = counts.get(row["region"], 0) + 1
    return sums, counts, skipped


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("csv_file")
    parser.add_argument("--format", choices=["text", "json", "csv"], default="text")
    parser.add_argument("--min-total", type=float, default=None)
    args = parser.parse_args(argv)
    try:
        sums, counts, skipped = totals(args.csv_file)
    except OSError as e:
        print(f"error: {e}", file=sys.stderr)
        sys.exit(2)
    if skipped:
        print(f"skipped {skipped} rows", file=sys.stderr)
    rows = [(r, round(t, 2), counts[r]) for r, t in sums.items() if args.min_total is None or t >= args.min_total]
    rows.sort(key=lambda x: (-x[1], x[0]))
    if args.format == "json":
        print(json.dumps([{"region": r, "total": t, "count": c} for r, t, c in rows]))
    elif args.format == "csv":
        w = csv.writer(sys.stdout)
        w.writerow(["region", "total", "count"])
        w.writerows(rows)
    else:
        for r, t, _ in rows:
            print(f"{r}: {t}")


if __name__ == "__main__":
    main()
