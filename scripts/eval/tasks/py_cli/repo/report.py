"""Sales report: total amount per region from a CSV file."""
import argparse
import csv


def totals(path):
    out = {}
    with open(path, newline="") as f:
        for row in csv.DictReader(f):
            out[row["region"]] = out.get(row["region"], 0) + float(row["amount"])
    return out


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("csv_file")
    args = parser.parse_args(argv)
    for region, total in totals(args.csv_file).items():
        print(f"{region}: {total}")


if __name__ == "__main__":
    main()
