#!/usr/bin/env python3
# Convert the bigBedToBed output of the Virtual Geneticist - Variant bigBed (bed9+17) into
# our bed9+17 for vgVariant.as: publication counts of 0 become empty fields, so the details
# page can hide them with skipEmptyFields, and the last field (supportSummary) is replaced by
# a mouseover that lists the non-zero counts. refs #38936
#
# usage: bigBedToBed vgVariant.orig.bb stdout | vgVariantToBed.py > vgVariant.bed
# Accepts counts that are 0 or already empty. pubLossOfFunction -1 means not applicable
# and becomes empty, too.

import sys, html

# field index (0-based) of the counts in the input, and their mouseover label
countFields = [
    (12, "pathogenic"),
    (13, "benign"),
    (14, "unknown"),
    (15, "case-ctrl"),
    (16, "patients"),
    (17, "homozyg"),
    (18, "compound het"),
    (19, "de novo"),
    (20, "funct"),
    (21, "normal funct"),
    (22, "abnormal funct"),
    (23, "LoF"),
    (24, "segr with dis"),
]
expFieldCount = 26

inCount = 0
emptyLoF = 0
for line in sys.stdin:
    row = line.rstrip("\n").split("\t")
    inCount += 1
    if len(row) != expFieldCount:
        sys.exit("line %d: %d fields, expected %d" % (inCount, len(row), expFieldCount))

    if row[23] == "-1":
        emptyLoF += 1
        row[23] = ""

    parts = ["total %s" % row[4]]
    for idx, label in countFields:
        val = row[idx]
        if val == "0":
            val = ""
        elif val != "" and not val.isdigit():
            sys.exit("line %d: field %d is not a count: %s" % (inCount, idx + 1, val))
        row[idx] = val
        if val != "":
            parts.append("%s %s" % (label, val))

    mouseOver = "<b>%s</b> %s<br><b>Papers:</b> %s" % \
        (html.escape(row[9]), html.escape(row[10]), ", ".join(parts))
    row[25] = mouseOver
    print("\t".join(row))

sys.stderr.write("vgVariantToBed: %d rows, %d with pubLossOfFunction -1 set to empty\n" %
                 (inCount, emptyLoF))
