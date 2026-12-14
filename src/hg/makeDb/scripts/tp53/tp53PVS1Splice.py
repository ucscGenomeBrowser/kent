#!/usr/bin/env python3
"""
TP53 VCEP PVS1 Splice Sites track (under PVS1 Evidence).

Parses Supplementary Table S1 (1,061 rows) from the VCEP's updated PVS1
splicing worksheet (sent 2026-11; supersedes the CSpec GN009 v2.4.0 paper
supplement, which differed only at c.74+1G>C: PVS1_Strong -> PVS1).
Extracts the 120 canonical +/- 1,2 splice-site SNVs, forward-fills PVS1
strength assignments from the anchor variant to its two sibling variants
at the same position, and emits bigBed 9+6.

The worksheet's strength and rationale cells are often merged over several rows,
in three places across both positions of a site (c.-29+1/+2, c.-28-2/-1,
c.74+1/+2). openpyxl gives a merged value only to the top-left cell, so the
value is copied to every row of the range. If a future worksheet leaves a site
blank, the call comes from the VCEP PVS1 flowchart (CSpec attachment
"PVS1-Flowchart.pdf"), for the sites listed in FLOWCHART_SITES.
The exon 8 acceptor keeps the worksheet's PVS1 (the flowchart says PVS1_N/A).

Transcript: NM_000546.6 (chr17 minus strand).
"""

import argparse
import os
import re
import sys

import openpyxl

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import tp53FuncLib as lib

DEFAULT_OUTDIR = "/hive/users/lrnassar/claude/RM37399/pvs1Splice"
DEFAULT_SRC = "/hive/users/lrnassar/claude/RM37399/tp53_downloads/PVS1-Splicing-Worksheet_2026-11.xlsx"

VAR_RE = re.compile(r'^c\.(-?\d+)([+-])([12])([ACGT])>([ACGT])$')

CAVEATS = ("PS3 should not be applied at any strength if PVS1 is applied at full strength. "
           "PP3 should not be used in combination with PVS1.")
SOURCE = "TP53 VCEP PVS1 splicing worksheet (CSpec Table S1, VCEP update 2026-11)"

# VCEP PVS1 flowchart calls, used only if the worksheet leaves one of these sites blank; keyed by
# (exon, 'donor'/'acceptor'): (code, the flowchart's site label, the flowchart branch).
FLOWCHART_SITES = {
    (1, 'donor'): ("PVS1_N/A", "E1 donor site (\u03941q81)",
                   "Predicted splicing alterations do not affect reading-frame"),
    (2, 'acceptor'): ("PVS1_N/A", "E2 acceptor site (\u03942p7)",
                      "Predicted splicing alterations do not affect reading-frame"),
    (2, 'donor'): ("PVS1", "Exon 2 donor (\u03942)",
                   "Predicted splicing alteration targets start codon. Closest potential "
                   "start codon at p.Met40 (exon 4)"),
}
FROM_FLOWCHART = "From the VCEP PVS1 flowchart (worksheet blank)"

AUTOSQL = """table TP53PVS1Splice
"TP53 VCEP PVS1 splice-site variants (+/- 1,2) from CSpec GN009 v2.4.0 Table S1"
   (
   string chrom;       "Reference sequence chromosome or scaffold"
   uint   chromStart;  "Start position in chromosome"
   uint   chromEnd;    "End position in chromosome"
   string name;        "HGVSc variant"
   uint   score;       "Not used, all 0"
   char[1] strand;     "Not used, all ."
   uint   thickStart;  "Same as chromStart"
   uint   thickEnd;    "Same as chromEnd"
   uint   reserved;    "RGB color"
   string acmgCode;    "PVS1 strength"
   string points;      "Points"
   string assignSource; "Assigned, inherited from site anchor, or from the VCEP PVS1 flowchart"
   lstring rationale;  "VCEP rationale (Table S1, or the flowchart where Table S1 is blank)"
   uint   exonNum;     "mRNA exon number"
   lstring _mouseOver; "HTML mouseover"
   )
"""


def site_key(v):
    return (v['exon'], 'donor' if v['sign'] == '+' else 'acceptor')


def cdna_splice_to_genomic(exon_num, sign, offset, tx):
    """Return BED (g_start, g_end) for a canonical +/-1/+/-2 splice variant."""
    n_exons = len(tx['exonStarts'])
    if tx['strand'] == '-':
        idx = n_exons - exon_num
    else:
        idx = exon_num - 1
    ex_g_start = tx['exonStarts'][idx]
    ex_g_end = tx['exonEnds'][idx]
    if tx['strand'] == '-':
        if sign == '+':
            g = ex_g_start - offset
        else:
            g = ex_g_end + offset - 1
    else:
        if sign == '+':
            g = ex_g_end + offset - 1
        else:
            g = ex_g_start - offset
    return (g, g + 1)


def load_variants(src_xlsx):
    wb = openpyxl.load_workbook(src_xlsx, data_only=True)
    ws = wb["Table S1"]
    # openpyxl puts a merged cell's value only in its top-left cell; copy it to the rest,
    # for the strength (P) and rationale (Q) columns only. Other columns are merged in
    # sections that repeat a variant (e.g. RNA evidence rows), which must stay skipped.
    merged = {}
    for rng in ws.merged_cells.ranges:
        top = ws.cell(rng.min_row, rng.min_col).value
        for r in range(rng.min_row, rng.max_row + 1):
            for c in range(max(rng.min_col, 16), min(rng.max_col, 17) + 1):
                merged[(r, c)] = top
    variants = []
    for r, row in enumerate(ws.iter_rows(min_row=4, values_only=True), start=4):
        row = [merged.get((r, c), val) for c, val in enumerate(row, start=1)]
        if row[0] is None or not row[2] or not isinstance(row[2], str):
            continue
        m = VAR_RE.match(row[2].strip())
        if not m:
            continue
        variants.append({
            'exon': int(row[0]),
            'variant': row[2].strip(),
            'c_pos': int(m.group(1)),
            'sign': m.group(2),
            'offset': int(m.group(3)),
            'ref': m.group(4),
            'alt': m.group(5),
            'prediction': str(row[11]).strip() if row[11] else '',
            'pvs1_raw': row[15],
            'rationale_raw': row[16],
        })
    # Forward-fill within each splice-site position
    by_site = {}
    for v in variants:
        key = (v['c_pos'], v['sign'], v['offset'])
        by_site.setdefault(key, []).append(v)
    for _key, vs in by_site.items():
        anchor_pvs1 = next((x['pvs1_raw'] for x in vs if x['pvs1_raw']), None)
        anchor_rat = next((x['rationale_raw'] for x in vs if x['rationale_raw']), None)
        for x in vs:
            x['flowchart'] = None
            if x['pvs1_raw']:
                x['final_pvs1'] = x['pvs1_raw']
                x['final_rat'] = x['rationale_raw'] or anchor_rat
                x['assign_source'] = "Assigned"
            elif anchor_pvs1:
                x['final_pvs1'] = anchor_pvs1
                x['final_rat'] = anchor_rat
                x['assign_source'] = "Inherited from site anchor"
            elif site_key(x) in FLOWCHART_SITES:
                code, label, branch = FLOWCHART_SITES[site_key(x)]
                x['final_pvs1'] = code
                # The field keeps to plain ASCII (the details page shows HTML entities
                # literally); the mouseover carries the flowchart's full site label.
                x['final_rat'] = "Flowchart: {}, under \"{}\"".format(
                    label.split(' (')[0], branch)
                x['assign_source'] = FROM_FLOWCHART
                x['flowchart'] = (code, label, branch)
            else:
                raise ValueError("{}: no PVS1 call in the worksheet or the flowchart".format(
                    x['variant']))
    # The worksheet's calls at the other position of each flowchart-filled site must agree
    # with the flowchart, or the fill would contradict the VCEP's own worksheet.
    filled = {site_key(v) for v in variants if v['assign_source'] == FROM_FLOWCHART}
    for v in variants:
        if v['assign_source'] != FROM_FLOWCHART and site_key(v) in filled:
            want = FLOWCHART_SITES[site_key(v)][0]
            if v['final_pvs1'].split(' (')[0].strip() != want:
                raise ValueError("{}: worksheet {} but flowchart {} for this site".format(
                    v['variant'], v['final_pvs1'], want))
    return variants


def points_str(code):
    pts = lib.code_points(code)
    return "+{}".format(pts) if pts > 0 else str(pts)


def mouseover(v, acmg, pts):
    side = "donor" if v['sign'] == '+' else "acceptor"
    lines = ["<b>{} ({})</b>: {}".format(acmg, pts, v['variant']),
             "<b>Exon:</b> {} {} ({}{})".format(v['exon'], side, v['sign'], v['offset'])]
    if v['flowchart']:
        code, label, branch = v['flowchart']
        lines.append("<b>Assignment:</b> from the VCEP PVS1 flowchart, because the worksheet "
                     "leaves this site blank. Flowchart: {}, under \"{}\": {}".format(
                         label, branch, code))
        if v['prediction']:
            lines.append("<b>Worksheet SpliceAI prediction:</b> " + v['prediction'])
    else:
        if v['final_rat']:
            rat_text = v['final_rat']
        else:
            rat_text = ("VCEP-assigned strength; detailed rationale not populated "
                        "in Table S1 for this position.")
        lines.append("<b>Assignment:</b> " + v['assign_source'])
        lines.append("<b>VCEP rationale:</b> " + rat_text)
    if 'N/A' not in acmg:
        lines.append("<b>Caveats:</b> " + CAVEATS)
    lines.append("<b>Source:</b> " + SOURCE + ("; VCEP PVS1 flowchart" if v['flowchart'] else ""))
    # "<10%" is text, not a tag; escape it for the HTML popup
    return lib.html_ascii_safe(re.sub(r"<(?=\d)", "&lt;", "<br>".join(lines)))


def generate_bed(variants, tx):
    lines = []
    chrom = tx['chrom']
    for v in variants:
        try:
            g_start, g_end = cdna_splice_to_genomic(v['exon'], v['sign'], v['offset'], tx)
        except IndexError:
            continue
        if g_start >= g_end:
            continue
        acmg = lib.display_code(v['final_pvs1'])
        pts = points_str(acmg)
        lines.append("\t".join([
            chrom, str(g_start), str(g_end),
            v['variant'], "0", ".",
            str(g_start), str(g_end),
            lib.code_color(acmg), acmg, pts, v['assign_source'],
            lib.html_ascii_safe(v['final_rat'] or ""),
            str(v['exon']),
            mouseover(v, acmg, pts),
        ]))
    return lines


def build(db, outdir, src_xlsx):
    print("=== {} ===".format(db))
    os.makedirs(outdir, exist_ok=True)
    tx = lib.get_transcript_info(db)
    variants = load_variants(src_xlsx)
    print("  {} splice variants parsed".format(len(variants)))
    from collections import Counter
    dist = Counter(v['final_pvs1'] for v in variants)
    print("  Strength distribution:")
    for k, n in dist.most_common():
        print("    {}: {}".format(k, n))
    src = Counter(v['assign_source'] for v in variants)
    print("  Assignment: {}".format(dict(src)))
    bed_lines = generate_bed(variants, tx)
    print("  {} BED rows".format(len(bed_lines)))

    as_file = os.path.join(outdir, "TP53PVS1Splice.as")
    lib.write_autosql(as_file, AUTOSQL)
    bed = os.path.join(outdir, "TP53PVS1Splice_{}.bed".format(db))
    with open(bed, 'w') as f:
        f.write("\n".join(bed_lines) + "\n")
    lib.run_sort_bed(bed)
    bb = os.path.join(outdir, "TP53PVS1Splice{}.bb".format(db.capitalize()))
    lib.run_bedToBigBed(bed, as_file, bb, lib.chrom_sizes_path(db), "bed9+6")
    print("  wrote {}".format(bb))


def main():
    p = argparse.ArgumentParser(description=__doc__,
                                formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('-o', '--output-dir', default=DEFAULT_OUTDIR)
    p.add_argument('--db', action='append', help='hg38 or hg19 (repeat). Default hg38.')
    p.add_argument('--src', default=DEFAULT_SRC, help='Source XLSX (Table S1)')
    args = p.parse_args()
    dbs = args.db if args.db else ['hg38']
    for db in dbs:
        build(db, args.output_dir, args.src)


if __name__ == "__main__":
    main()
