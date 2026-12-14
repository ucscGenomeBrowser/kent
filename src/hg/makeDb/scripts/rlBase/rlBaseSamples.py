#!/usr/bin/env python3
"""Select the RLBase hg38 samples for the rlBaseSamples faceted composite and
write the files it needs.

usage: rlBaseSamples.py rlsamples.tsv outDir raFile

rlsamples.tsv is the RLHub sample table (rlsamples.rda, converted with
rlBaseRdaToTsv.R). Only hg38 samples whose expected label is POS (an R-loop
pulldown, not an input, IgG or RNase H control) and that RLBase's quality
classifier also predicts as POS are kept.

Writes:
  outDir/rlBaseSamples.keys           S3 keys of the bigWigs, for rlBaseDownload.sh
  outDir/rlBaseSamples_metadata.tsv   facet table (metaDataUrl)
  outDir/rlBaseSamples_colors.json    facet colors (colorSettingsUrl)
  raFile                              the composite's subtrack stanzas
"""

import csv
import json
import os
import re
import sys
from collections import Counter

# assay family colors, also used for the bigWig signal
familyColors = {
    "DRIP":   (255, 0, 0),
    "R-ChIP": (0, 0, 255),
    "MapR":   (0, 107, 27),
    "RLCnT":  (224, 75, 0),
    "RDIP":   (189, 0, 157),
    "Other":  (100, 100, 100),
}

# RLBase cell type codes that are not standard cell line names. The breast
# fractions are from Zhang et al. 2017 (Rong Li lab, PMID 28649985).
cellTypeNames = {
    "SHS5Y5": "SH-SY5Y",
    "LP": "Breast luminal progenitor",
    "ML": "Breast mature luminal",
    "BE": "Breast basal epithelial",
    "STR": "Breast stromal",
}

probeNames = {"S9.6": "S9.6 antibody", "dRNH": "RNase H1-based (dRNH)",
              "RNA-m6A": "m6A antibody", "None": "None"}

def clean(s):
    " normalize whitespace (the source has non-breaking spaces) "
    s = s.replace("\xa0", " ")
    return re.sub(r"\s+", " ", s).strip()

def hexColor(rgb):
    return "#%02X%02X%02X" % rgb

def geoTitle(name):
    " 'GSM1720613: NT2 DRIPc-seq, rep 1; Homo sapiens; OTHER' -> (GSM, title) "
    name = re.sub(r"; Homo sapiens; [A-Z-]+$", "", clean(name))
    m = re.match(r"(GSM\d+): (.*)", name)
    if m:
        return m.group(1), m.group(2)
    # ENA (ERX) samples have a long study-level description here, not a
    # sample title; it would make every table row very tall
    if len(name) > 100:
        return "", ""
    return "", name

def main():
    inTsv, outDir, raFile = sys.argv[1:4]
    rows = list(csv.DictReader(open(inTsv), delimiter="\t"))
    hg38 = [r for r in rows if r["genome"] == "hg38"]
    keep = [r for r in hg38 if r["label"] == "POS" and r["prediction"] == "POS"]
    keep.sort(key=lambda r: r["rlsample"])
    sys.stderr.write("%d samples, %d hg38, %d hg38 with label and prediction POS, "
                     "%d of these flagged as discarded by RLBase\n" %
                     (len(rows), len(hg38), len(keep),
                      sum(r["discarded"] == "TRUE" for r in keep)))

    for r in keep:
        if r["family"] not in familyColors:
            sys.exit("unknown assay family %s" % r["family"])
        if r["coverage_s3"] != "coverage/%s_hg38.bw" % r["rlsample"]:
            sys.exit("unexpected coverage file name %s" % r["coverage_s3"])

    os.makedirs(outDir, exist_ok=True)
    with open(os.path.join(outDir, "rlBaseSamples.keys"), "w") as f:
        for r in keep:
            f.write(r["coverage_s3"] + "\n")

    header = ["Accession",
              "Cell_type",
              "Assay",
              "Assay_family|Group of related R-loop mapping methods",
              "Probe|Molecule used to capture R-loops",
              "Condition|Sample condition as annotated by RLBase",
              "Genotype",
              "Treatment",
              "Stranded|Strand-specific library",
              "Lab",
              "_GEO_sample",
              "_Title|Sample title in GEO or SRA",
              "_Study",
              "_PMID",
              "_Peaks|Number of peaks called by RLBase",
              "_RLBase_discarded|Sample marked as discarded in RLBase"]
    colorMap = {"Assay_family": {}}
    with open(os.path.join(outDir, "rlBaseSamples_metadata.tsv"), "w") as f:
        f.write("\t".join(header) + "\n")
        for r in keep:
            gsm, title = geoTitle(r["name"])
            cell = cellTypeNames.get(r["tissue"], clean(r["tissue"]))
            pmid = r["PMID"] if r["PMID"] != "NA" else ""
            vals = [r["rlsample"], cell, r["mode"], r["family"],
                    probeNames.get(r["ip_type"], r["ip_type"]),
                    r["condition"], r["genotype"], clean(r["other"]),
                    "yes" if r["strand_specific"] == "TRUE" else "no",
                    clean(r["lab"]), gsm, title, r["study"], pmid,
                    r["numPeaks"] if r["numPeaks"] != "NA" else "",
                    "yes" if r["discarded"] == "TRUE" else "no"]
            vals = [clean(v) for v in vals]
            f.write("\t".join(vals) + "\n")
            colorMap["Assay_family"][r["family"]] = hexColor(familyColors[r["family"]])
    with open(os.path.join(outDir, "rlBaseSamples_colors.json"), "w") as f:
        json.dump(colorMap, f, indent=4)
        f.write("\n")

    # default on: per assay family, the untreated sample with the most peaks.
    # R-ChIP uses a catalytically dead RNase H1 (D210N) transgene, so that
    # genotype counts as unmodified here.
    best = {}
    for r in keep:
        if r["genotype"] in ("WT", "D210N") and r["other"] == "NT" \
                and r["discarded"] == "FALSE" and r["numPeaks"] != "NA":
            fam = r["family"]
            if fam not in best or int(r["numPeaks"]) > int(best[fam]["numPeaks"]):
                best[fam] = r
    defaultOn = set(r["rlsample"] for r in best.values())

    with open(raFile, "w") as f:
        f.write("# generated by kent/src/hg/makeDb/scripts/rlBase/rlBaseSamples.py, do not edit\n\n")
        for i, r in enumerate(keep):
            acc = r["rlsample"]
            cell = cellTypeNames.get(r["tissue"], clean(r["tissue"]))
            gsm, title = geoTitle(r["name"])
            details = [x for x in (r["genotype"], clean(r["other"])) if x not in ("WT", "NT", "NA", "")]
            detailStr = " (%s)" % ", ".join(details) if details else ""
            onOff = "on" if acc in defaultOn else "off"
            f.write("    track rlBaseSamples_%s\n" % acc)
            f.write("    parent rlBaseSamples %s\n" % onOff)
            f.write("    shortLabel %s %s\n" % (cell, r["mode"]))
            f.write("    longLabel %s %s%s %s\n" % (cell, r["mode"], detailStr, acc))
            f.write("    type bigWig\n")
            f.write("    bigDataUrl /gbdb/hg38/rlBase/samples/%s_hg38.bw\n" % acc)
            f.write("    color %d,%d,%d\n" % familyColors[r["family"]])
            f.write("    priority %d\n" % (i + 1))
            f.write("\n")

    sys.stderr.write("assay families: %s\n" % dict(Counter(r["family"] for r in keep)))
    sys.stderr.write("on by default: %s\n" % sorted(defaultOn))

main()
