#!/usr/bin/env python3
"""Recolor a gnomAD constraint bigBed (LoF or missense) to the color scheme of the
gnomAD browser's gene page constraint table, without recomputing any metric.

LoF files (have a _loeuf field) are colored by the LOEUF value already in the file:
    LOEUF < 0.33   255,38,0    (gnomAD #ff2600)
    LOEUF < 0.66   255,147,0   (gnomAD #ff9300)
    LOEUF < 1      255,192,0   (gnomAD #ffc000)
    LOEUF >= 1     0,0,0       (gnomAD leaves these uncolored)
    pLI NA         160,160,160 (stored as _pli -1)
Missense files (have a _zscore field) keep the Z > 3.09 decision that the original
build made on the unrounded Z, which is the red/black color already in the file:
    red            255,147,0   (gnomAD highlights Z > 3.09 in #ff9300)
    black          0,0,0
    Z NA or NaN    160,160,160

The old build script (combine.awk) compared a missing Z as text, so "NA" and "NaN"
came out red with a Z of 0.00, and it kept the LOEUF of the previous row when pLI
was NA. Besides the color, only these values change, in those rows only:
    LoF, pLI NA:   _loeuf (left over from another row) becomes -1, like _pli
    missense, Z NA or NaN: "Z: 0.00" in _mouseOver and "Z = 0.00" in the missense
                   field become "Z: NA" and "Z = NA"
Everything else is copied unchanged. Needs bigBedInfo, bigBedToBed and bedToBigBed
on the PATH.
"""

import argparse
import os
import subprocess
import sys
import tempfile
from collections import Counter

LOF_RED = "255,38,0"
ORANGE = "255,147,0"
LOF_YELLOW = "255,192,0"
BLACK = "0,0,0"
GREY = "160,160,160"
OLD_RED = "244,0,2"

def errAbort(msg):
    """Print an error and exit."""
    sys.stderr.write("error: %s\n" % msg)
    sys.exit(1)

def runOut(cmd):
    """Run a command and return its stdout as text."""
    return subprocess.run(cmd, check=True, capture_output=True, text=True).stdout

def asFieldNames(asText):
    """Return the field names of an autoSql table, in order."""
    names = []
    inTable = False
    for line in asText.splitlines():
        line = line.strip()
        if line.startswith("("):
            inTable = True
            continue
        if line.startswith(")"):
            break
        if inTable and ";" in line:
            names.append(line.split(";")[0].split()[-1])
    return names

def bbInfo(bbFile):
    """Return (definedFieldCount, extraFieldCount, indexFieldNames) of a bigBed."""
    defined = extra = None
    for line in runOut(["bigBedInfo", bbFile]).splitlines():
        if line.startswith("definedFieldCount:"):
            defined = int(line.split()[1])
        elif line.startswith("extraFieldCount:"):
            extra = int(line.split()[1])
    indexes = []
    for line in runOut(["bigBedInfo", "-extraIndex", bbFile]).splitlines():
        words = line.split()
        if len(words) >= 3 and words[1] == "(field":
            indexes.append(words[0])
    if defined is None or extra is None:
        errAbort("could not read field counts of %s" % bbFile)
    return defined, extra, indexes

def lofColor(loeuf):
    """gnomAD LOEUF bins, on the two-decimal value stored in the file."""
    if loeuf < 0:
        return None
    if loeuf < 0.33:
        return LOF_RED
    if loeuf < 0.66:
        return ORANGE
    if loeuf < 1:
        return LOF_YELLOW
    return BLACK

def recolorLof(row, col, counts):
    """Recolor one LoF row in place."""
    pli = float(row[col["_pli"]])
    if pli == -1:
        if not row[col["_mouseOver"]].startswith("LOEUF: NA, pLI: NA"):
            errAbort("pLI -1 but mouseOver is not NA: %s" % "\t".join(row))
        row[8] = GREY
        row[col["_loeuf"]] = "-1"
        counts["pLI NA, grey, _loeuf set to -1"] += 1
        return
    color = lofColor(float(row[col["_loeuf"]]))
    if color is None or not 0 <= pli <= 1:
        errAbort("LOEUF or pLI out of range: %s" % "\t".join(row))
    row[8] = color
    counts[color] += 1

def recolorMissense(row, col, counts):
    """Recolor one missense row in place."""
    z = float(row[col["_zscore"]])
    oldColor = row[8]
    if oldColor == OLD_RED and z == 0:
        # only a Z that is not a number (NA, NaN) is red with a Z of 0.00
        mouseOver = row[col["_mouseOver"]]
        missense = row[col["missense"]]
        if not mouseOver.startswith("Z: 0.00") or missense.count("Z = 0.00") != 1:
            errAbort("missing Z but unexpected text: %s" % "\t".join(row))
        row[col["_mouseOver"]] = "Z: NA" + mouseOver[len("Z: 0.00"):]
        row[col["missense"]] = missense.replace("Z = 0.00", "Z = NA")
        row[8] = GREY
        counts["Z NA, grey, Z text set to NA"] += 1
    elif oldColor == OLD_RED:
        if z < 3.09:
            errAbort("red item with Z below 3.09: %s" % "\t".join(row))
        row[8] = ORANGE
        counts[ORANGE] += 1
    elif oldColor == BLACK:
        if z > 3.09:
            errAbort("black item with Z above 3.09: %s" % "\t".join(row))
        row[8] = BLACK
        counts[BLACK] += 1
    else:
        errAbort("unexpected color %s: %s" % (oldColor, "\t".join(row)))

def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("inBb", help="gnomAD constraint bigBed to recolor")
    parser.add_argument("outBb", help="new bigBed to write")
    parser.add_argument("chromSizes", help="chrom.sizes of the assembly")
    args = parser.parse_args()

    if os.path.exists(args.outBb):
        errAbort("%s already exists, will not overwrite" % args.outBb)

    asText = runOut(["bigBedInfo", "-asOut", args.inBb])
    names = asFieldNames(asText)
    col = {name: i for i, name in enumerate(names)}
    defined, extra, indexes = bbInfo(args.inBb)
    if defined + extra != len(names):
        errAbort("autoSql has %d fields, file has %d" % (len(names), defined + extra))
    if "_loeuf" in col:
        recolor = recolorLof
    elif "_zscore" in col:
        recolor = recolorMissense
    else:
        errAbort("%s has neither a _loeuf nor a _zscore field" % args.inBb)

    outDir = os.path.dirname(os.path.abspath(args.outBb))
    with tempfile.TemporaryDirectory(dir=outDir, prefix="recolorTmp.") as tmpDir:
        asFile = os.path.join(tmpDir, "fields.as")
        bedFile = os.path.join(tmpDir, "recolored.bed")
        with open(asFile, "w") as f:
            f.write(asText)
        counts = Counter()
        bed = runOut(["bigBedToBed", args.inBb, "stdout"])
        with open(bedFile, "w") as out:
            for line in bed.splitlines():
                row = line.split("\t")
                if len(row) != len(names):
                    errAbort("row has %d fields, expected %d" % (len(row), len(names)))
                recolor(row, col, counts)
                out.write("\t".join(row) + "\n")
        cmd = ["bedToBigBed", "-type=bed%d+%d" % (defined, extra), "-tab",
               "-as=" + asFile]
        if indexes:
            cmd.append("-extraIndex=" + ",".join(indexes))
        cmd += [bedFile, args.chromSizes, args.outBb]
        subprocess.run(cmd, check=True)

    sys.stderr.write("%s -> %s\n" % (args.inBb, args.outBb))
    for key, n in sorted(counts.items()):
        sys.stderr.write("    %-34s %d\n" % (key, n))

if __name__ == "__main__":
    main()
