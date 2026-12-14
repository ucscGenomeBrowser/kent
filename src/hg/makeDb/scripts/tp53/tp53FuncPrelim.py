#!/usr/bin/env python3
"""
TP53 VCEP Functional Preliminary PS3/BS3 track (primary subtrack of
Functional Evidence composite).

Drives colors from CSpec GN009 v2.4.0 Supplementary Table S3 &#8212; 4,193 missense
variants with pre-assigned PS3/BS3 codes integrating Kato, Funk, Giacomelli,
Kotler, and Kawaguchi assays.

Codes keep the VCEP's names (PS3 and BS3 without a suffix at their default
strength). Codon 72 rows are shown as changes from the reference Pro72 (Table S3
R72H is P72H here) and S3's R72P row is dropped (tp53FuncLib.s3_reference_key).

bigBed 9+7 with filterValues on preliminaryCode.
"""

import argparse
import os
import re
import sys
from collections import Counter

import openpyxl

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import tp53FuncLib as lib

DEFAULT_OUTDIR = "/hive/users/lrnassar/claude/RM37399/functionalAssays/prelim"
DEFAULT_SRC = "/hive/users/lrnassar/claude/RM37399/tp53_downloads/Functional-worksheet.xlsx"

PROT_RE = re.compile(r'^([A-Z])(\d+)([A-Z])$')

# The Table S3 codes, in the order of the trackDb filter. Points and colors come from
# tp53FuncLib (code_points, code_color).
S3_CODES = ('PS3', 'PS3_Moderate', 'PS3_Supporting', 'No evidence', 'BS3_Supporting', 'BS3')

AUTOSQL = """table TP53FuncPrelim
"TP53 VCEP preliminary PS3/BS3 functional codes from CSpec GN009 v2.4.0 Table S3"
   (
   string chrom;            "Reference sequence chromosome or scaffold"
   uint   chromStart;       "Start position in chromosome"
   uint   chromEnd;         "End position in chromosome"
   string name;             "Missense change (e.g. R175H)"
   uint   score;            "Not used, all 0"
   char[1] strand;          "Not used, all ."
   uint   thickStart;       "Same as chromStart"
   uint   thickEnd;         "Same as chromEnd"
   uint   reserved;         "RGB color"
   string preliminaryCode;  "PS3/PS3_Moderate/PS3_Supporting/No evidence/BS3_Supporting/BS3"
   string points;           "Tavtigian points"
   string katoClass;        "Kato 2003 class (Non-functional/Partially/Functional/No data)"
   string giacomelliClass;  "Giacomelli 2018 LOF call"
   string kotlerClass;      "Kotler 2018 LOF call (DBD only)"
   string kawaguchiClass;   "Kawaguchi 2005 class (tetramerization)"
   string funkClass;        "Funk 2025 LOF call (exons 5-8)"
   lstring _mouseOver;      "HTML mouseover"
   )
"""


def parse_missense(p):
    if not isinstance(p, str):
        return None
    m = PROT_RE.match(p.strip())
    if not m:
        return None
    return m.group(1), int(m.group(2)), m.group(3)


def na(v):
    if v is None:
        return "No data"
    s = str(v).strip()
    if not s or s.upper() == 'NA':
        return "No data"
    return s


def points_str(code):
    """Points of a code as shown in the BED and mouseover: '+4', '-1', '0'."""
    pts = lib.code_points(code)
    return "{:+d}".format(pts) if pts else "0"


def raw_scores_by_protein(raw_scores):
    """Re-key lib.load_per_paper_raw_scores() ({item name: {paper: value}}) on the
    resulting protein, (codon, alt amino acid) -> {paper: (value, the paper's own name)}.

    The papers name codon 72 changes from different wild types (Kato P72H, Giacomelli
    R72H: both His72), so a lookup by name would miss one of them. Giacomelli's R72P is
    the reference Pro72 protein: its key (72, 'P') matches no Table S3 row here, so it is
    never attached to anything, P72R included. Elsewhere every paper's wild type matches
    NP_000537.3, so the key is the same as the name."""
    out = {}
    for name, papers in raw_scores.items():
        m = PROT_RE.match(name)
        if not m or m.group(3) not in lib.ONE_TO_THREE or m.group(3) == '*':
            continue
        key = (int(m.group(2)), m.group(3))
        for paper, val in papers.items():
            prev = out.setdefault(key, {}).get(paper)
            if prev is not None and prev[1] != name:
                raise ValueError("{}: {} and {} are the same protein change".format(
                    paper, prev[1], name))
            out[key][paper] = (val, name)
    return out


def _fmt_assay(class_label, raw, raw_label, item_name):
    """Combine class label with raw score (e.g., 'Non-functional (median % WT: 9.2)').
    raw is (value, the paper's own name) or None; the paper's name is added when it
    differs from ours (codon 72: Giacomelli lists our P72H as R72H)."""
    if raw is None or raw[0] in (None, "", "N/A"):
        return class_label
    value, src_name = raw
    listed = "; listed as {}".format(src_name) if src_name != item_name else ""
    return "{} ({}: {}{})".format(class_label, raw_label, value, listed)


def mouseover(v, points, raw):
    """v: a row from load_variants; raw: {paper: (value, name)} for its protein change."""
    note = ""
    if v['n_rows'] > 1:
        note += ("<br><b>Nucleotide change:</b> {} (Table S3 gives this protein change a "
                 "separate row per nucleotide change)").format(v['seq_change'])
    if v['codon'] == 72:
        note += "<br><b>Codon 72:</b> this is Table S3's {} row. {}".format(
            v['s3_name'], lib.CODON72_NOTE)
    return (
        "<b>Preliminary &#8212; VCEP Table S3</b>"
        "<br><b>Variant:</b> {hgvsp} ({name}; NP_000537.3)"
        "<br><b>ACMG code:</b> {code} ({points})"
        "<br><b>Contributing assays (class &#8212; raw score):</b>"
        "<br>&nbsp;&nbsp;Kato 2003: {kato}"
        "<br>&nbsp;&nbsp;Giacomelli 2018: {giac}"
        "<br>&nbsp;&nbsp;Kotler 2018: {kotl}"
        "<br>&nbsp;&nbsp;Kawaguchi 2005: {kaw}"
        "<br>&nbsp;&nbsp;Funk 2025: {funk}"
        "<br><b>Source:</b> CSpec GN009 v2.4.0 &#167;PS3/BS3"
        "{note}"
    ).format(
        name=v['short'], hgvsp=v['hgvsp'], code=v['code'], points=points,
        kato=_fmt_assay(v['kato'], raw.get('kato'),       "median % WT", v['short']),
        giac=_fmt_assay(v['giac'], raw.get('giacomelli'), "etoposide Z", v['short']),
        kotl=v['kotl'],  # Kotler has no raw score subtrack (Table S3 class only)
        kaw =_fmt_assay(v['kaw'],  raw.get('kawaguchi'),  "OD state",    v['short']),
        funk=_fmt_assay(v['funk'], raw.get('funk'),       "RFS median",  v['short']),
        note=note,
    )


def load_variants(src_xlsx):
    """Table S3 rows keyed on the change from the reference protein (codon 72: S3 R72H
    is P72H here). Returns (rows, Table S3 names of the rows dropped: S3's R72P)."""
    wb = openpyxl.load_workbook(src_xlsx, data_only=True)
    ws = wb["Supplementary Table S3"]
    out = []
    dropped = []
    for row in ws.iter_rows(min_row=4, values_only=True):
        parsed = parse_missense(row[0])
        if not parsed:
            continue
        key = lib.s3_reference_key(parsed)
        if key is None:
            dropped.append(row[0].strip())
            continue
        wt, codon, alt = key
        code_raw = str(row[7]).strip() if row[7] is not None else 'No evidence'
        code = lib.display_code(code_raw)
        if code not in S3_CODES:
            raise ValueError("Table S3 {}: unknown code '{}'".format(row[0], code_raw))
        out.append({
            'wt': wt, 'codon': codon, 'alt': alt,
            'short': "{}{}{}".format(wt, codon, alt),
            'hgvsp': lib.protein_change_three(wt, codon, alt),
            's3_name': row[0].strip(),
            'seq_change': str(row[1]).strip() if row[1] is not None else '',
            'kato': na(row[2]),
            'funk': na(row[3]),
            'giac': na(row[4]),
            'kotl': na(row[5]),
            'kaw': na(row[6]),
            'code': code,
        })
    # Table S3 lists 24 protein changes once per nucleotide change; say so on those rows.
    n_rows = {}
    for v in out:
        n_rows[v['short']] = n_rows.get(v['short'], 0) + 1
    for v in out:
        v['n_rows'] = n_rows[v['short']]
    return out, dropped


def generate_bed(variants, tx, raw_by_protein):
    lines = []
    chrom = tx['chrom']
    for v in variants:
        code = v['code']
        points = points_str(code)
        segs = lib.aa_codon_genomic(v['codon'], tx)
        if not segs:
            continue
        mo = lib.html_ascii_safe(
            mouseover(v, points, raw_by_protein.get((v['codon'], v['alt']), {})))
        for g_start, g_end, _ex in segs:
            lines.append("\t".join([
                chrom, str(g_start), str(g_end),
                v['short'], "0", ".",
                str(g_start), str(g_end),
                lib.code_color(code), code, points,
                v['kato'], v['giac'], v['kotl'], v['kaw'], v['funk'],
                mo,
            ]))
    return lines


def build(db, outdir, src_xlsx):
    print("=== {} ===".format(db))
    os.makedirs(outdir, exist_ok=True)
    tx = lib.get_transcript_info(db)
    variants, dropped = load_variants(src_xlsx)
    print("  {} missense variants; dropped Table S3 rows: {}".format(
        len(variants), dropped))
    print("  Distribution: {}".format(Counter(v['code'] for v in variants)))
    raw_by_protein = raw_scores_by_protein(lib.load_per_paper_raw_scores())
    print("  Per-paper raw-score lookup: {} unique missense changes".format(
        len(raw_by_protein)))
    for v in variants:
        if v['codon'] == 72:
            raw = raw_by_protein.get((72, v['alt']), {})
            print("    codon 72: {} (S3 {}) {}: {}".format(
                v['short'], v['s3_name'], v['code'],
                {p: "{} {}".format(n, val) for p, (val, n) in sorted(raw.items())}))
    bed_lines = generate_bed(variants, tx, raw_by_protein)
    print("  {} BED rows".format(len(bed_lines)))

    as_file = os.path.join(outdir, "TP53FuncPrelim.as")
    lib.write_autosql(as_file, AUTOSQL)
    bed = os.path.join(outdir, "TP53FuncPrelim_{}.bed".format(db))
    with open(bed, 'w') as f:
        f.write("\n".join(bed_lines) + "\n")
    lib.run_sort_bed(bed)
    bb = os.path.join(outdir, "TP53FuncPrelim{}.bb".format(db.capitalize()))
    lib.run_bedToBigBed(bed, as_file, bb, lib.chrom_sizes_path(db), "bed9+7")
    print("  wrote {}".format(bb))


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('-o', '--output-dir', default=DEFAULT_OUTDIR)
    p.add_argument('--db', action='append', help='hg38 or hg19 (repeat). Default hg38.')
    p.add_argument('--src', default=DEFAULT_SRC)
    args = p.parse_args()
    dbs = args.db if args.db else ['hg38']
    for db in dbs:
        build(db, args.output_dir, args.src)


if __name__ == "__main__":
    main()
