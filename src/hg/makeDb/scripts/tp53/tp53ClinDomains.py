#!/usr/bin/env python3
"""
TP53 VCEP domains track (context only, shown under PVS1 Evidence).

Builds a bigBed 9+3 of the seven TP53 domains and important motifs that the CSpec
GN009 v2.4 defines in its PVS1 section "for the purposes of unified curation". The
domains carry no evidence code and no points; in particular they are not part of PM1,
which uses six hotspot codons and cancerhotspots.org counts (tp53CancerHotspots.py).

Transcript: NM_000546.6 / NP_000537.3 (MANE Select), 393 aa, chr17 minus strand.
"""

import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import tp53FuncLib as lib

DEFAULT_OUTDIR = "/hive/users/lrnassar/claude/RM37399/clinDomains"

# CSpec GN009 v2.4, PVS1 "Very Strong" text: "For the purposes of unified curation, the TP53
# domains/important motifs by amino acid range are defined as: ..."
# (item name, CSpec label, first aa, last aa) on NP_000537.3
DOMAINS = [
    ("TAD1", "TAD1", 17, 25),
    ("TAD2", "TAD2", 48, 56),
    ("Proline residues", "Proline residues", 64, 92),
    ("DNA binding domain", "DNA binding domain", 100, 292),
    ("Hinge domain", "Hinge domain", 293, 324),
    ("Oligomerization domain", "Oligomerization domain", 325, 356),
    ("C-terminal domain", "C-terminal domain (Basic domain)", 368, 387),
]

AUTOSQL = """table TP53clinDomains
"TP53 domains and important motifs as defined in the CSpec PVS1 section (NM_000546.6)"
   (
   string chrom;        "Reference sequence chromosome or scaffold"
   uint   chromStart;   "Start position in chromosome"
   uint   chromEnd;     "End position in chromosome"
   string name;         "Domain or motif"
   uint   score;        "Not used, all 0"
   char[1] strand;      "Not used, all ."
   uint   thickStart;   "Same as chromStart"
   uint   thickEnd;     "Same as chromEnd"
   uint   reserved;     "RGB color"
   string cspecLabel;   "CSpec name|As written in the CSpec PVS1 section"
   string aaRange;      "Amino acids|NP_000537.3"
   lstring _mouseOver;  "HTML mouseover"
   )
"""


def mouseover(label, aa_lo, aa_hi):
    return lib.html_ascii_safe("<br>".join([
        "<b>{}:</b> aa {}-{} (NP_000537.3)".format(label, aa_lo, aa_hi),
        "<b>Context only:</b> no evidence code and no points",
        "<b>Definition:</b> one of the TP53 domains and important motifs that the CSpec "
        "defines in its PVS1 section \"for the purposes of unified curation\"",
        "<b>Not PM1:</b> PM1 uses the six hotspot codons and cancerhotspots.org counts "
        "(see the PM1 track)",
        "<b>Source:</b> CSpec GN009 v2.4, PVS1",
    ]))


def generate_bed(tx):
    lines = []
    for name, label, aa_lo, aa_hi in DOMAINS:
        mo = mouseover(label, aa_lo, aa_hi)
        for g_start, g_end, _ex in lib.aa_to_genomic(aa_lo, aa_hi, tx):
            if g_start >= g_end:
                continue
            lines.append("\t".join([
                tx['chrom'], str(g_start), str(g_end), name, "0", ".",
                str(g_start), str(g_end), lib.COLOR_VUS,
                label, "{}-{}".format(aa_lo, aa_hi), mo,
            ]))
    return lines


def build(db, outdir):
    print("=== {} ===".format(db))
    tx = lib.get_transcript_info(db)
    print("  {} at {}:{}-{} {}".format(
        tx['name'], tx['chrom'], tx['txStart'], tx['txEnd'], tx['strand']))
    bed_lines = generate_bed(tx)
    print("  {} domains, {} BED rows (domains split at exon boundaries)".format(
        len(DOMAINS), len(bed_lines)))

    os.makedirs(outdir, exist_ok=True)
    as_file = os.path.join(outdir, "TP53clinDomains.as")
    lib.write_autosql(as_file, AUTOSQL)

    bed = os.path.join(outdir, "TP53clinDomains_{}.bed".format(db))
    with open(bed, 'w') as f:
        f.write("\n".join(bed_lines) + "\n")
    lib.run_sort_bed(bed)

    bb = os.path.join(outdir, "TP53clinDomains{}.bb".format(db.capitalize()))
    lib.run_bedToBigBed(bed, as_file, bb, lib.chrom_sizes_path(db), "bed9+3")
    print("  wrote {}".format(bb))


def main():
    import argparse
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('-o', '--output-dir', default=DEFAULT_OUTDIR)
    p.add_argument('--db', action='append',
                   help='Assembly db (hg38 or hg19); repeat for both. Default: hg38 only.')
    args = p.parse_args()
    dbs = args.db if args.db else ['hg38']
    for db in dbs:
        build(db, args.output_dir)


if __name__ == "__main__":
    main()
