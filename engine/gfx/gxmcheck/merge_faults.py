#!/usr/bin/env python3
"""Puts the fault lists of several osk-sim-gxm runs (OSK_GXMCHECK_OUT) together.

  merge_faults.py A.tsv B.tsv ... [--out ALL.tsv]

One line per different fault, most frequent first within its kind; "runs" says in how many of the lists it is."""
import argparse
import csv
import re
import sys


def identity(row):
    """what makes a fault the same one in another run: its kind says which columns count (gxc.h)"""
    key = [row["kind"]]
    if "P" in row["key"]:
        key.append(row["program"])
    if "M" in row["key"]:
        key += [row["mesh"], row["submesh"]]
    if "D" in row["key"]:  # addresses, sizes and frames differ from run to run
        key.append(re.sub(r"0x[0-9a-f]+|\d+", "#", row["text"]))
    return tuple(key)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("lists", nargs="+")
    ap.add_argument("--out")
    a = ap.parse_args()
    faults = {}
    for path in a.lists:
        with open(path, encoding="utf-8", errors="replace", newline="") as f:
            for row in csv.DictReader(f, delimiter="\t", quoting=csv.QUOTE_NONE):
                have = faults.setdefault(identity(row), dict(row, count=0, runs=set()))
                have["count"] += int(row["count"])
                have["runs"].add(path)
    rows = sorted(faults.values(), key=lambda r: (r["kind"], -r["count"]))
    out = open(a.out, "w", encoding="utf-8", newline="\n") if a.out else sys.stdout
    print("runs\tcount\tkind\ttext\tmesh\tsubmesh\tmaterial\tprogram\tplace", file=out)
    for r in rows:
        print("\t".join(str(x) for x in (len(r["runs"]), r["count"], r["kind"], r["text"], r["mesh"], r["submesh"], r["material"],
                                         r["program"], r["place"])), file=out)
    if a.out:
        out.close()
    print("%d different faults in %d lists" % (len(rows), len(a.lists)), file=sys.stderr)


if __name__ == "__main__":
    main()
