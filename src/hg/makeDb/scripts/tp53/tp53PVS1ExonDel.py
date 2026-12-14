#!/usr/bin/env python3
"""
TP53 VCEP PVS1 Exon Deletions track (under PVS1 Evidence).

Builds a bigBed 9+7 with one item per NM_000546.6 exon (11 items, delE1..delE11), each
spanning the exon and carrying the VCEP PVS1 flowchart's call for deleting that one exon
(CSpec GN009 v2.4 PVS1; CSpec attachment "PVS1-Flowchart.pdf"):

    delE1                               PVS1_N/A       does not target the coding sequence
    delE2                               PVS1           removes the initiation codon; the
                                                       potential rescue ATG (p.Met40) is kept
    delE3, delE5-delE9                  PVS1           frameshift, NMD predicted
    delE4                               PVS1           in frame, critical region
    delE10                              PVS1           frameshift, no NMD, critical region
    delE11                              PVS1_Moderate  <10% of protein removed, role unknown

Multi-exon deletions and duplications are too many to draw; the description page lists
them from the flowchart. Before writing, the script checks each call's premise against the
transcript sequence (non-coding exon 1, start codon in exon 2 and p.Met40 in exon 4, reading
frame and NMD for exons 3-10, <10% of the protein in exon 11) and stops on a mismatch.
"""

import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import tp53FuncLib as lib

DEFAULT_OUTDIR = "/hive/users/lrnassar/claude/RM37399/pvs1ExonDel"

CAVEATS = ("PS3 should not be applied at any strength if PVS1 is applied at full strength. "
           "PP3 should not be used in combination with PVS1.")
NMD_BRANCH = ("Single to multi exon deletion that disrupts the reading frame and is predicted "
              "to undergo NMD (nonsense or frameshift induced PTC upstream of p.Lys351)")
NMD_SINGLES = "Single-exon deletions in this branch: delE3, delE5, delE6, delE7, delE8, delE9"

# exon: (code, premise checked below, short reason, flowchart branch)
EXON_CALLS = {
    1: ("PVS1_N/A", "noncoding", "does not target the coding sequence",
        "Single exon deletion does not target the coding sequence: delE1"),
    2: ("PVS1", "start", "removes the initiation codon; the potential rescue ATG (p.Met40) "
        "in exon 4 is kept",
        "Single to multi exon deletion that targets the initiation codon, preserving the "
        "potential rescue ATG (p.Met40) in exon 4: delE1_E2, delE1_E3, delE2, delE2_E3"),
    4: ("PVS1", "inframe", "in frame; truncated/altered region is critical to protein function",
        "Single to multi exon deletion preserves the reading-frame; truncated/altered region "
        "is critical to protein function. Single: delE4"),
    10: ("PVS1", "fs_no_nmd", "frameshift, not predicted to undergo NMD; truncated/altered "
         "region is critical to protein function",
         "Single to multi exon deletion that disrupts the reading frame and is NOT predicted "
         "to undergo NMD (nonsense or frameshift induced PTC downstream of p.Leu350); "
         "truncated/altered region is critical to protein function. Single: delE10"),
    11: ("PVS1_Moderate", "last_exon", "includes the last exon; role of region in protein "
         "function is unknown; removes <10% of the protein",
         "Single to multi exon deletion includes last exon; role of region in protein "
         "function is unknown; variant removes <10% of protein: delE11"),
}
for _ex in (3, 5, 6, 7, 8, 9):
    EXON_CALLS[_ex] = ("PVS1", "fs_nmd", "frameshift, NMD predicted",
                       NMD_BRANCH + ". " + NMD_SINGLES)

AUTOSQL = """table TP53PVS1ExonDel
"TP53 VCEP PVS1 call for deleting one NM_000546.6 exon (VCEP PVS1 flowchart)"
   (
   string chrom;        "Reference sequence chromosome or scaffold"
   uint   chromStart;   "Start position in chromosome"
   uint   chromEnd;     "End position in chromosome"
   string name;         "Deletion (delE1 to delE11)"
   uint   score;        "Not used, all 0"
   char[1] strand;      "Not used, all ."
   uint   thickStart;   "Same as chromStart"
   uint   thickEnd;     "Same as chromEnd"
   uint   reserved;     "RGB color"
   string acmgCode;     "PVS1 code"
   string points;       "Points"
   uint   exonNum;      "Exon|NM_000546.6"
   string exonRange;    "Exon c. range"
   string reason;       "Reason|Short form of the flowchart branch"
   lstring flowchart;   "Flowchart|VCEP PVS1 flowchart wording"
   lstring _mouseOver;  "HTML mouseover"
   )
"""


def exon_layout(seq):
    """Exon lengths and mRNA [start, end) per exon, in mRNA order (exon 1 first)."""
    tx = seq['tx']
    lens = [e - s for s, e in zip(tx['exonStarts'], tx['exonEnds'])]
    genomic = list(zip(tx['exonStarts'], tx['exonEnds']))
    if tx['strand'] == '-':
        lens = lens[::-1]
        genomic = genomic[::-1]
    spans, pos = [], 0
    for n in lens:
        spans.append((pos, pos + n))
        pos += n
    return lens, spans, genomic


def c_pos(i, seq):
    """HGVS c. position of mRNA index i."""
    if i < seq['cds0']:
        return "c.-{}".format(seq['cds0'] - i)
    if i < seq['cds1']:
        return "c.{}".format(i - seq['cds0'] + 1)
    return "c.*{}".format(i - seq['cds1'] + 1)


def deletion_effect(exon, seq, lens, spans):
    """(frame shift in bases, NMD predicted) when only this exon (3-10) is deleted. NMD is
    predicted when the new stop codon ends more than 50 nt before the last exon junction."""
    keep = [k for k in range(1, len(lens) + 1) if k != exon]
    mrna = "".join(seq['mrna'][spans[k - 1][0]:spans[k - 1][1]] for k in keep)
    last_junction = sum(lens[k - 1] for k in keep[:-1])
    stop = None
    for q in range(seq['cds0'], len(mrna) - 2, 3):
        if lib.CODON_TABLE[mrna[q:q + 3]] == '*':
            stop = q
            break
    assert stop is not None, exon
    return lens[exon - 1] % 3, last_junction - (stop + 3) > 50


def check_premises(seq, lens, spans):
    """Stop if a call's premise does not hold on this transcript."""
    cds0, cds1 = seq['cds0'], seq['cds1']
    for exon, (code, premise, _r, _f) in sorted(EXON_CALLS.items()):
        s, e = spans[exon - 1]
        coding = max(0, min(e, cds1) - max(s, cds0))
        if premise == "noncoding":
            ok = coding == 0
        elif premise == "start":
            met40 = cds0 + 39 * 3
            m40_exon = next(k for k, (a, b) in enumerate(spans, 1) if a <= met40 < b)
            ok = s <= cds0 < e and seq['protein'][39] == 'M' and m40_exon == 4
        elif premise == "last_exon":
            removed_aa = (cds1 - max(s, cds0)) // 3
            ok = exon == len(lens) and removed_aa < 0.1 * (len(seq['protein']) - 1)
        else:
            shift, nmd = deletion_effect(exon, seq, lens, spans)
            ok = {"inframe": shift == 0, "fs_nmd": shift != 0 and nmd,
                  "fs_no_nmd": shift != 0 and not nmd}[premise]
        if not ok:
            raise ValueError("delE{}: flowchart premise '{}' does not hold".format(
                exon, premise))


def mouseover(exon, code, pts, rng, length, coding, reason, flowchart):
    lines = ["<b>{} ({})</b>: deletion of exon {} only (delE{})".format(
                 code, pts, exon, exon),
             "<b>Exon {}:</b> {} ({} bp{})".format(
                 exon, rng, length, ", non-coding" if coding == 0 else ""),
             "<b>Reason:</b> " + reason,
             "<b>Flowchart:</b> " + flowchart,
             "Multi-exon deletions and duplications are listed on the description page."]
    if 'N/A' not in code:
        lines.append("<b>Caveats:</b> " + CAVEATS)
    lines.append("<b>Source:</b> VCEP PVS1 flowchart (CSpec GN009 v2.4 PVS1); exons of "
                 "NM_000546.6, the biologically relevant transcript")
    # "<10%" is text, not a tag; escape it for the HTML popup
    return lib.html_ascii_safe(re.sub(r"<(?=\d)", "&lt;", "<br>".join(lines)))


def generate_bed(seq):
    tx = seq['tx']
    lens, spans, genomic = exon_layout(seq)
    assert len(lens) == len(EXON_CALLS) == 11, len(lens)
    check_premises(seq, lens, spans)
    lines = []
    for exon in range(1, len(lens) + 1):
        code, _premise, reason, flowchart = EXON_CALLS[exon]
        pts = lib.code_points(code)
        pts = "+{}".format(pts) if pts > 0 else str(pts)
        s, e = spans[exon - 1]
        rng = "{} to {}".format(c_pos(s, seq), c_pos(e - 1, seq))
        coding = max(0, min(e, seq['cds1']) - max(s, seq['cds0']))
        g_start, g_end = genomic[exon - 1]
        lines.append("\t".join([
            tx['chrom'], str(g_start), str(g_end), "delE{}".format(exon), "0", ".",
            str(g_start), str(g_end), lib.code_color(code),
            code, pts, str(exon), rng, reason, flowchart,
            mouseover(exon, code, pts, rng, lens[exon - 1], coding, reason, flowchart),
        ]))
    return lines


def build(db, outdir):
    print("=== {} ===".format(db))
    seq = lib.get_transcript_sequence(db)
    bed_lines = generate_bed(seq)
    print("  {} exon deletion items (flowchart premises checked)".format(len(bed_lines)))

    os.makedirs(outdir, exist_ok=True)
    as_file = os.path.join(outdir, "TP53PVS1ExonDel.as")
    lib.write_autosql(as_file, AUTOSQL)

    bed = os.path.join(outdir, "TP53PVS1ExonDel_{}.bed".format(db))
    with open(bed, 'w') as f:
        f.write("\n".join(bed_lines) + "\n")
    lib.run_sort_bed(bed)

    bb = os.path.join(outdir, "TP53PVS1ExonDel{}.bb".format(db.capitalize()))
    lib.run_bedToBigBed(bed, as_file, bb, lib.chrom_sizes_path(db), "bed9+7")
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
