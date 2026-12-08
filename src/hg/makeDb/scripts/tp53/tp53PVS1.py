#!/usr/bin/env python3
"""
TP53 VCEP PVS1 zones track (initiation codon plus nonsense/frameshift zones).

Builds a bigBed 9+6 from the CSpec GN009 v2.4 PVS1 text and the VCEP's PVS1 flowchart
(CSpec attachment "PVS1-Flowchart.pdf"), NM_000546.6, chr17 minus strand:

    PVS1           p.Met1 (c.1-c.3)  initiation codon: "PVS1 may be applied"
    PVS1           aa 2-350           stop before p.Lys351, NMD predicted
    PVS1_Strong    aa 351-355         stop in p.Lys351-p.Ala355, not NMD, >10% removed
    PVS1_Moderate  aa 356-393         stop in p.Gly356-p.Asp393 (or a frameshift whose stop
                                      falls past the natural stop), not NMD, <10% removed

The zones say where the premature stop codon falls. Per the flowchart, the strength of a
nonsense or frameshift variant is set by where its new stop codon falls, not by where the
variant starts. Canonical splice sites (tp53PVS1Splice.py) and exon deletions
(tp53PVS1ExonDel.py) are separate tracks.
"""

import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import tp53FuncLib as lib

DEFAULT_OUTDIR = "/hive/users/lrnassar/claude/RM37399/pvs1"

CAVEATS = ("PS3 should not be applied at any strength if PVS1 is applied at full strength. "
           "PP3 should not be used in combination with PVS1.")
NULL_ONLY = ("For nonsense and frameshift variants only. Not for missense, in-frame, "
             "synonymous or other intronic variants; those can get PVS1 only from RNA "
             "evidence. Canonical splice sites (+/-1,2) are in the PVS1 Splice Sites track.")
START_ONLY = "For initiation codon variants only (changes to c.1-c.3, p.Met1)."
STOP_RULE = ("Strength is set by where the new stop codon falls, per the flowchart: a "
             "frameshift that starts in one zone and stops in another gets the strength of "
             "the zone where it stops.")
OTHER_TRACKS = ("Canonical +/-1,2 splice-site variants: see PVS1 Splice Sites. Exon deletions: "
                "see PVS1 Exon Deletions.")

# (code, first aa, last aa, variants it applies to, where the premature stop codon falls,
#  flowchart wording)
ZONES = [
    ("PVS1", 1, 1, "Initiation codon variants", "",
     "PVS1 may be applied to initiation codon variants"),
    ("PVS1", 2, 350, "Nonsense and frameshift variants", "Before p.Lys351 (p.2-p.350)",
     "Predicted to undergo NMD (PTC not in exon 11 or in the 3'-most 50 nt of exon 10): "
     "nonsense upstream of p.Lys351, or frameshift-induced premature termination codon "
     "(PTC) upstream of p.Lys351"),
    ("PVS1_Strong", 351, 355, "Nonsense and frameshift variants", "In p.Lys351-p.Ala355",
     "Not predicted to undergo NMD (nonsense downstream of p.Leu350, or frameshift-induced "
     "PTC in exon 11 or in the 3'-most 50 nt of exon 10); variant removes >10% of protein: "
     "nonsense (or frameshift-induced PTC) located in the p.Lys351-p.Ala355 range"),
    ("PVS1_Moderate", 356, 393, "Nonsense and frameshift variants",
     "In p.Gly356-p.Asp393, or past the natural stop codon",
     "Not predicted to undergo NMD; role of region in protein function is unknown; variant "
     "removes <10% of protein: nonsense (or frameshift-induced PTC) located in the "
     "p.Gly356-p.Asp393 range. Also PVS1_Moderate: frameshift-induced PTC downstream of the "
     "natural stop codon (stop codon read-through)"),
]

AUTOSQL = """table TP53PVS1
"TP53 VCEP PVS1 strength by initiation codon and by where a premature stop codon falls"
   (
   string chrom;        "Reference sequence chromosome or scaffold"
   uint   chromStart;   "Start position in chromosome"
   uint   chromEnd;     "End position in chromosome"
   string name;         "PVS1 code"
   uint   score;        "Not used, all 0"
   char[1] strand;      "Not used, all ."
   uint   thickStart;   "Same as chromStart"
   uint   thickEnd;     "Same as chromEnd"
   uint   reserved;     "RGB color"
   string acmgCode;     "PVS1 code"
   string points;       "Points"
   string appliesTo;    "Applies to|Variant types this item covers"
   string stopCodon;    "Premature stop codon falls|Protein position of the new stop"
   lstring rationale;   "Flowchart|VCEP PVS1 flowchart wording"
   lstring _mouseOver;  "HTML mouseover"
   )
"""


def mouseover(code, points, stop, rationale):
    if stop:
        lines = ["<b style='color:#c00000'>{}</b>".format(NULL_ONLY),
                 "<b>{} ({})</b> when the premature stop codon falls {}".format(
                     code, points, stop[0].lower() + stop[1:])]
    else:
        lines = ["<b style='color:#c00000'>{}</b>".format(START_ONLY),
                 "<b>{} ({})</b>: initiation codon, p.Met1 (c.1-c.3)".format(code, points)]
    lines.append("<b>Flowchart:</b> " + rationale)
    if stop:
        lines.append(STOP_RULE)
    lines.append(OTHER_TRACKS)
    lines.append("<b>Caveats:</b> " + CAVEATS)
    lines.append("<b>Source:</b> CSpec GN009 v2.4 PVS1 and the VCEP PVS1 flowchart "
                 "(NM_000546.6, NP_000537.3)")
    # "<10%" is text, not a tag; escape it for the HTML popup
    return lib.html_ascii_safe(re.sub(r"<(?=\d)", "&lt;", "<br>".join(lines)))


def generate_bed(tx):
    lines = []
    for code, aa_lo, aa_hi, applies, stop, rationale in ZONES:
        points = "+{}".format(lib.code_points(code))
        mo = mouseover(code, points, stop, rationale)
        for g_start, g_end, _ex in lib.aa_to_genomic(aa_lo, aa_hi, tx):
            if g_start >= g_end:
                continue
            lines.append("\t".join([
                tx['chrom'], str(g_start), str(g_end), code, "0", ".",
                str(g_start), str(g_end), lib.code_color(code),
                code, points, applies, stop, lib.html_ascii_safe(rationale), mo,
            ]))
    return lines


def build(db, outdir):
    print("=== {} ===".format(db))
    tx = lib.get_transcript_info(db)
    bed_lines = generate_bed(tx)
    print("  {} items, {} BED rows (zones split at exon boundaries)".format(
        len(ZONES), len(bed_lines)))

    os.makedirs(outdir, exist_ok=True)
    as_file = os.path.join(outdir, "TP53PVS1.as")
    lib.write_autosql(as_file, AUTOSQL)

    bed = os.path.join(outdir, "TP53PVS1_{}.bed".format(db))
    with open(bed, 'w') as f:
        f.write("\n".join(bed_lines) + "\n")
    lib.run_sort_bed(bed)

    bb = os.path.join(outdir, "TP53PVS1{}.bb".format(db.capitalize()))
    lib.run_bedToBigBed(bed, as_file, bb, lib.chrom_sizes_path(db), "bed9+6")
    print("  wrote {}".format(bb))


def main():
    import argparse
    p = argparse.ArgumentParser(description=__doc__,
                                formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('-o', '--output-dir', default=DEFAULT_OUTDIR)
    p.add_argument('--db', action='append', help='hg38 or hg19 (repeat). Default hg38.')
    args = p.parse_args()
    dbs = args.db if args.db else ['hg38']
    for db in dbs:
        build(db, args.output_dir)


if __name__ == "__main__":
    main()
