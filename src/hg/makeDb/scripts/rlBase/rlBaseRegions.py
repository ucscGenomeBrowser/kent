#!/usr/bin/env python3
"""Convert the RLHub R-loop region table (rlregions_table.rda, converted to TSV
with rlBaseRdaToTsv.R) to a BED file for rlBaseRegions.as.

usage: rlBaseRegions.py rlregions_table.tsv out.bed

The 'location' column is chrom:start-end:strand with a 0-based start (all
starts are multiples of 10, the window size RLBase used), so it is written
unchanged. The score is computed like RLBase's own track hub
(buildGenomeBrowserHub.R): the confidence score capped at 2.0 and scaled
linearly to 0-1000.
"""

import csv
import re
import sys

# color by which consensus the region came from
sourceInfo = {
    "S96":      ("S9.6",          "216,38,38"),
    "dRNH":     ("dRNH",          "0,119,158"),
    "dRNH S96": ("S9.6 and dRNH", "46,0,184"),
}

# same cell type renames as rlBaseSamples.py
cellTypeNames = {
    "SHS5Y5": "SH-SY5Y",
    "LP": "Breast luminal progenitor",
    "ML": "Breast mature luminal",
    "BE": "Breast basal epithelial",
    "STR": "Breast stromal",
}

def na(s):
    return "" if s == "NA" else s

def commaSpace(s, rename={}):
    return ", ".join(rename.get(x, x) for x in na(s).split(",")) if na(s) else ""

def main():
    inTsv, outBed = sys.argv[1:3]
    rows = list(csv.DictReader(open(inTsv), delimiter="\t"))
    confs = [min(float(r["confidence_score"]), 2.0) for r in rows]
    cMin, cMax = min(confs), max(confs)

    out = []
    for r, c in zip(rows, confs):
        m = re.match(r"^(chr[^:]+):(\d+)-(\d+):(.)$", r["location"])
        if not m:
            sys.exit("cannot parse location %s" % r["location"])
        chrom, start, end, strand = m.group(1), int(m.group(2)), int(m.group(3)), m.group(4)
        if chrom != r["chrom"] or end <= start:
            sys.exit("bad location %s" % r["location"])
        score = int(1000 * (c - cMin) / (cMax - cMin))
        srcLabel, color = sourceInfo[r["source"]]
        corrR = na(r["corrR"])
        corrP = na(r["corrPAdj"])
        out.append((chrom, start, [
            chrom, str(start), str(end), r["rlregion"], str(score), strand,
            str(start), str(end), color,
            "%.3f" % float(r["confidence_score"]), srcLabel,
            str(int(float(r["nSamples"]))), str(int(float(r["nStudies"]))),
            "%.1f" % float(r["pct_case"]),
            str(int(float(r["nModes"]))), commaSpace(r["modes"]),
            str(int(float(r["nTissues"]))), commaSpace(r["tissues"], cellTypeNames),
            commaSpace(r["mainGenes"]), commaSpace(r["allGenes"]),
            "yes" if r["is_rlfs"] == "TRUE" else "no",
            "yes" if r["is_repeat"] == "TRUE" else "no",
            "%.3f" % float(corrR) if corrR else "",
            "%.3g" % float(corrP) if corrP else ""]))
    out.sort(key=lambda x: (x[0], x[1]))
    with open(outBed, "w") as f:
        for _, _, fields in out:
            f.write("\t".join(fields) + "\n")
    sys.stderr.write("%d regions written\n" % len(out))

main()
