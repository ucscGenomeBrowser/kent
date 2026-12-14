#!/usr/bin/env python3
"""
TP53 PS1/PM5 helper track (tp53PS1PM5) for the TP53 VCEP hub, RM #37399.

Display only. One item per amino acid residue that has a VCEP Pathogenic or Likely pathogenic
missense classification, drawn over the codon and colored by the strongest PM5 a different
missense change at that residue could get. The mouseover lists every VCEP-classified missense
at the residue (VUS and benign too), each with its Grantham score and whether it counts for
PM5, then the PM5 and PS1 strengths available and the CSpec conditions. The track is NON-FINAL:
curators apply PS1 and PM5 themselves, and they are not in the Provisional point sum.

Input: tp53_vcep_clinvar_variants.tsv written by tp53VCEPClinVar.py (run that first).

CSpec GN009 v2.4 rules used (registry text, quoted in the mouseover and description page):
- PM5 counts a known missense only if it is P/LP under the VCEP's specifications and "must
  reach a classification of pathogenicity without PM5". Here: the met codes are summed with
  tp53FuncLib.code_points, leaving out any PM5 code, and the sum must be >= 6 (P >= 10,
  LP 6-9; BA1 makes it Benign).
- PM5_Strong: >= 2 different pathogenic missense changes at the residue; PM5 (Moderate): 1;
  PM5_Supporting: 1 likely pathogenic missense change that has clinical data (PS2, PS4 or
  PP1, any strength).
- Grantham: "The variant being evaluated must be equal or worse (value is greater than) than
  the known pathogenic variant", so a known change counts only if the new change's Grantham
  score (wild type to new amino acid) is equal to or greater than the known change's.
- PS1: same amino acid change by a different nucleotide change; PS1 (Strong) if the known
  variant is Pathogenic, PS1_Moderate if Likely pathogenic.
- Splicing must be ruled out (RNA data or SpliceAI < 0.2); PS1 + PM5 together at most Strong
  (4 points).
- A known P/LP missense change that the VCEP classified with PVS1 gets its pathogenicity from
  a splicing effect, not the amino acid change, so it counts for neither PS1 nor PM5: the PS1
  rule says "Must confirm there is no difference using RNA data or SpliceAI", and both codes
  carry the caveat "Beware of changes that impact splicing rather than at the amino
  acid/protein level". In v2.4 this is p.Ser106Arg (PVS1 (RNA)).

Outputs in --output-dir: TP53PS1PM5.as, TP53PS1PM5_<db>.bed, TP53PS1PM5<Db>.bb (hg38, hg19).
"""

import argparse
import csv
import html
import os
import re
import subprocess
import sys
from collections import Counter

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import tp53FuncLib as lib

DEFAULT_OUTDIR = lib.HUB_DIR + "/ps1pm5"
DEFAULT_TSV = lib.HUB_DIR + "/vcepCuratedVars/tp53_vcep_clinvar_variants.tsv"

# Grantham R. Amino acid difference formula to help explain protein evolution. Science
# 1974;185(4154):862-864. PMID 4843792, doi:10.1126/science.185.4154.862.
# Table 2 of the paper, upper triangle, rows and columns in the paper's order. Values copied
# from AAindex2 entry GRAR740104 (https://www.genome.jp/ftp/db/community/aaindex/aaindex2)
# and checked on 2026-12-08 against an independent transcription of Table 2, the R package
# "grantham" 0.1.4 (https://github.com/patterninstitute/grantham,
# data-raw/grantham_distance_matrix.csv): all 190 values agree.
GRANTHAM_ORDER = "SRLPTAVGIFYCHQNKDEMW"
GRANTHAM_TABLE2 = (
    ('S', (110, 145, 74, 58, 99, 124, 56, 142, 155, 144, 112, 89, 68, 46, 121, 65, 80, 135,
           177)),
    ('R', (102, 103, 71, 112, 96, 125, 97, 97, 77, 180, 29, 43, 86, 26, 96, 54, 91, 101)),
    ('L', (98, 92, 96, 32, 138, 5, 22, 36, 198, 99, 113, 153, 107, 172, 138, 15, 61)),
    ('P', (38, 27, 68, 42, 95, 114, 110, 169, 77, 76, 91, 103, 108, 93, 87, 147)),
    ('T', (58, 69, 59, 89, 103, 92, 149, 47, 42, 65, 78, 85, 65, 81, 128)),
    ('A', (64, 60, 94, 113, 112, 195, 86, 91, 111, 106, 126, 107, 84, 148)),
    ('V', (109, 29, 50, 55, 192, 84, 96, 133, 97, 152, 121, 21, 88)),
    ('G', (135, 153, 147, 159, 98, 87, 80, 127, 94, 98, 127, 184)),
    ('I', (21, 33, 198, 94, 109, 149, 102, 168, 134, 10, 61)),
    ('F', (22, 205, 100, 116, 158, 102, 177, 140, 28, 40)),
    ('Y', (194, 83, 99, 143, 85, 160, 122, 36, 37)),
    ('C', (174, 154, 139, 202, 154, 170, 196, 215)),
    ('H', (24, 68, 32, 81, 40, 87, 115)),
    ('Q', (46, 53, 61, 29, 101, 130)),
    ('N', (94, 23, 42, 142, 174)),
    ('K', (101, 56, 95, 110)),
    ('D', (45, 160, 181)),
    ('E', (126, 152)),
    ('M', (67,)),
)

PATHOGENIC = 'Pathogenic'
LIKELY_PATHOGENIC = 'Likely pathogenic'
CLASS_ORDER = [PATHOGENIC, LIKELY_PATHOGENIC, 'Uncertain significance', 'Likely benign',
               'Benign']
CLINICAL_CODES = ('PS2', 'PS4', 'PP1')
PM5_LEVELS = ['PM5_Strong', 'PM5', 'PM5_Supporting', 'None']
# ACMG caveat for PS1 and PM5, as quoted in the CSpec registry ("originalACMGSummary"). Shown
# with a known P/LP missense change that the VCEP classified with PVS1, which does not count.
SPLICING_CAVEAT = ("Beware of changes that impact splicing rather than at the amino "
                   "acid/protein level.")
MISSENSE_RE = re.compile(r'^p\.([A-Z][a-z]{2})(\d+)([A-Z][a-z]{2})$')

# Strength by evidence type for codes the current CSpec does not use, so tp53FuncLib has no
# default for them (PM6 appears in a few curations made under older versions).
ACMG_TYPE_STRENGTH = {'PVS': 'VeryStrong', 'PS': 'Strong', 'PM': 'Moderate',
                      'PP': 'Supporting', 'BS': 'Strong', 'BP': 'Supporting'}

AUTOSQL = """table TP53PS1PM5
"TP53 PS1/PM5 helper: VCEP P/LP missense classifications per residue (NON-FINAL)"
   (
   string chrom;          "Reference sequence chromosome or scaffold"
   uint   chromStart;     "Start of the codon"
   uint   chromEnd;       "End of the codon"
   string name;           "Residue (one-letter)"
   uint   score;          "Not used, set to 0"
   char[1] strand;        "Strand of TP53"
   uint   thickStart;     "Same as chromStart"
   uint   thickEnd;       "Same as chromEnd"
   uint   reserved;       "RGB color"
   int    blockCount;     "Number of blocks (2 if the codon is split by an intron)"
   int[blockCount] blockSizes;  "Block sizes"
   int[blockCount] chromStarts; "Block starts relative to chromStart"
   string residue;        "Residue (three-letter)"
   string pm5Available;   "PM5 for a new missense change|Strongest, if its Grantham score allows"
   lstring pm5ByGrantham; "PM5 by Grantham score|Of the new change, from the wild type"
   lstring ps1;           "PS1 for the same amino acid change|By a different nucleotide change"
   uint   pCount;         "Pathogenic changes that count|Still P/LP without PM5"
   uint   lpClinCount;    "Likely pathogenic changes that count|Without PM5, with PS2, PS4 or PP1"
   lstring variants;      "VCEP-classified missense here"
   lstring _mouseOver;    "Mouseover text"
   )
"""
BED_TYPE = "bed12+8"
EXTRA_INDEX = "name"


def log(msg):
    print(msg, file=sys.stderr)


def grantham_matrix():
    """{(aa1, aa2): Grantham distance} for both orders of the 190 pairs (one-letter codes)."""
    m = {}
    for i, (aa, row) in enumerate(GRANTHAM_TABLE2):
        assert GRANTHAM_ORDER[i] == aa and len(row) == len(GRANTHAM_ORDER) - 1 - i, aa
        for other, dist in zip(GRANTHAM_ORDER[i + 1:], row):
            m[(aa, other)] = m[(other, aa)] = dist
    assert len(m) == 2 * 190
    return m


def code_points_any(code):
    """lib.code_points, plus codes the current CSpec does not use (PM6_Strong -> 4)."""
    base, strength = lib.split_code(code)
    if base in lib.DEFAULT_STRENGTH:
        return lib.code_points(code)
    if strength is None and '_' not in code:
        strength = ACMG_TYPE_STRENGTH.get(base[:3] if base.startswith('PVS') else base[:2])
    points = lib.STRENGTH_POINTS.get(strength, 0)
    return -points if base.startswith('B') else points


def bucket(points):
    """CSpec point rules: P >= 10, LP 6 to 9, VUS -1 to 5, LB -6 to -2, B <= -7."""
    if points >= 10:
        return PATHOGENIC
    if points >= 6:
        return LIKELY_PATHOGENIC
    if points >= -1:
        return 'Uncertain significance'
    if points >= -6:
        return 'Likely benign'
    return 'Benign'


def read_missense(tsv, protein, grantham):
    """VCEP-classified missense changes from the curated-variant TSV, with the re-sum."""
    out = []
    with open(tsv) as fh:
        for row in csv.DictReader(fh, delimiter='\t'):
            m = MISSENSE_RE.match(row['hgvsp'])
            if not m or m.group(3) == 'Ter' or m.group(1) == m.group(3):
                continue
            wt, aa, alt = lib.THREE_TO_ONE[m.group(1)], int(m.group(2)), \
                lib.THREE_TO_ONE[m.group(3)]
            if protein[aa - 1] != wt:
                raise ValueError("{} {}: wild type is {} in {}".format(
                    row['hgvsc'], row['hgvsp'], protein[aa - 1], lib.PROTEIN))
            codes = [x for x in row['met_codes'].split(';') if x]
            has_codes = row['source'] == 'evrepo'
            total = sum(code_points_any(x) for x in codes)
            pm5_codes = [x for x in codes if lib.split_code(x)[0] == 'PM5']
            without = total - sum(code_points_any(x) for x in pm5_codes)
            ba1 = 'BA1' in codes
            out.append({
                'c': row['hgvsc'].split(':', 1)[1], 'p': row['hgvsp'], 'wt': wt, 'aa': aa,
                'alt': alt, 'classification': row['classification'],
                'date': row['published'], 'codes': codes, 'has_codes': has_codes,
                'total': total, 'pm5_codes': pm5_codes, 'without_pm5': without,
                'class_without_pm5': 'Benign' if ba1 else bucket(without),
                'class_with_pm5': 'Benign' if ba1 else bucket(total),
                'clinical': [x for x in codes if lib.split_code(x)[0] in CLINICAL_CODES],
                'pvs1': [x for x in codes if lib.split_code(x)[0] == 'PVS1'],
                'grantham': grantham[(wt, alt)],
            })
    for v in out:
        pl = v['classification'] in (PATHOGENIC, LIKELY_PATHOGENIC)
        still_pl = v['class_without_pm5'] in (PATHOGENIC, LIKELY_PATHOGENIC)
        if not pl or not v['has_codes'] or not still_pl or v['pvs1']:
            v['counts'] = False
        elif v['classification'] == PATHOGENIC:
            v['counts'] = True
        else:
            v['counts'] = bool(v['clinical'])
    return out


def pm5_for_score(score, counted_p, counted_lp):
    """PM5 for a new missense change with this Grantham score, given the Grantham scores of
    the counted pathogenic and likely pathogenic (with clinical data) changes."""
    n_p = sum(1 for g in counted_p if g <= score)
    if n_p >= 2:
        return 'PM5_Strong'
    if n_p == 1:
        return 'PM5'
    if any(g <= score for g in counted_lp):
        return 'PM5_Supporting'
    return 'None'


def grantham_ranges(counted_p, counted_lp):
    """[(low, high, level)] over Grantham scores 0-215, merged where the level is the same."""
    ranges = []
    for score in range(0, 216):
        level = pm5_for_score(score, counted_p, counted_lp)
        if ranges and ranges[-1][2] == level:
            ranges[-1][1] = score
        else:
            ranges.append([score, score, level])
    return ranges


def range_text(low, high):
    if low == 0:
        return "below {}".format(high + 1)
    if high == 215:
        return "{} or more".format(low)
    if low == high:
        return str(low)
    return "{} to {}".format(low, high)


def variant_status(v):
    """Short text: does this change count for PM5, and why."""
    if v['classification'] not in (PATHOGENIC, LIKELY_PATHOGENIC):
        return "not P/LP"
    if not v['has_codes']:
        return "does not count: evidence codes not available, cannot check without PM5"
    if v['pvs1']:
        if v['aa'] == 1:
            return ("does not count: classified with {} as a start-loss change, not by the "
                    "amino acid change".format("/".join(v['pvs1'])))
        return ("does not count: classified with {}, so its pathogenicity comes from a "
                "splicing effect, not the amino acid change. CSpec caveat for PS1 and PM5: "
                "\"{}\"".format("/".join(v['pvs1']), SPLICING_CAVEAT))
    if v['pm5_codes']:
        resum = "{} points without {} ({})".format(
            v['without_pm5'], "/".join(v['pm5_codes']), v['class_without_pm5'])
    else:
        resum = "{} points, no PM5 used ({})".format(v['without_pm5'], v['class_without_pm5'])
    if v['class_without_pm5'] not in (PATHOGENIC, LIKELY_PATHOGENIC):
        return "does not count: " + resum
    if v['classification'] == PATHOGENIC:
        return "counts: " + resum
    if v['clinical']:
        return "counts for PM5_Supporting: {}; clinical data {}".format(
            resum, ", ".join(v['clinical']))
    return "does not count: {}; no PS2, PS4 or PP1".format(resum)


def residue_summary(wt, aa, variants):
    """Fields and mouseover for one residue."""
    three = lib.ONE_TO_THREE[wt]
    variants = sorted(variants, key=lambda v: (CLASS_ORDER.index(v['classification'])
                                               if v['classification'] in CLASS_ORDER else 9,
                                               v['alt'], v['c']))
    # Count different amino acid changes, not nucleotide changes.
    counted_p = {v['alt']: v['grantham'] for v in variants
                 if v['counts'] and v['classification'] == PATHOGENIC}
    counted_lp = {v['alt']: v['grantham'] for v in variants
                  if v['counts'] and v['classification'] == LIKELY_PATHOGENIC
                  and v['alt'] not in counted_p}
    ranges = grantham_ranges(list(counted_p.values()), list(counted_lp.values()))
    best = ranges[-1][2]
    by_grantham = "; ".join("{}: {}".format(range_text(lo, hi), "no PM5" if lvl == 'None'
                                            else lvl) for lo, hi, lvl in ranges)
    if best == 'None':
        by_grantham = "no PM5 at any Grantham score"
    ps1 = {}
    for v in variants:
        if v['pvs1']:
            continue
        if v['classification'] == PATHOGENIC:
            ps1[v['p']] = 'PS1'
        elif v['classification'] == LIKELY_PATHOGENIC and ps1.get(v['p']) != 'PS1':
            ps1[v['p']] = 'PS1_Moderate'
    ps1_text = "; ".join("{}: {}".format(p, code) for p, code in ps1.items())
    if ps1_text:
        ps1_line = ("{}. Only if there is no difference in splicing (RNA data or SpliceAI "
                    "&lt; 0.2).".format(html.escape(ps1_text)))
    else:
        ps1_text = "none"
        ps1_line = "none: no listed change counts."

    lines = ["<b>{}{} ({}{}): PS1/PM5 helper, NON-FINAL</b>".format(wt, aa, three, aa),
             "<b>VCEP-classified missense at {}{}</b> (Grantham score from {}):".format(
                 three, aa, three)]
    listed = []
    for v in variants:
        line = "{} ({}): {}, {}; Grantham {}; {}".format(
            v['p'], v['c'], v['classification'], v['date'], v['grantham'], variant_status(v))
        lines.append("&nbsp;&nbsp;" + html.escape(line))
        listed.append("{} {} {}".format(v['p'], v['c'], v['classification']))
    if best == 'None':
        pm5_line = ("no PM5: no listed change counts (a pathogenic change must still be "
                    "P/LP without PM5, a likely pathogenic one also needs PS2, PS4 or PP1, "
                    "and one classified with PVS1 does not count)")
    else:
        pm5_line = ("up to {}. Your variant's Grantham score must be &gt;= the known "
                    "variant's, so by its score: {}").format(best, html.escape(by_grantham))
    lines.append("<b>PM5 for a missense change not listed here:</b> " + pm5_line)
    lines.append("&nbsp;&nbsp;PM5_Strong needs &gt;= 2 different pathogenic changes that "
                 "count, PM5 needs 1, PM5_Supporting needs 1 likely pathogenic change with "
                 "PS2, PS4 or PP1. Splicing must be ruled out (RNA data or SpliceAI &lt; 0.2).")
    lines.append("<b>PS1 for the same amino acid change by another nucleotide change:</b> "
                 + ps1_line)
    lines.append("If both PS1 and PM5 are met, the combined strength is capped at Strong "
                 "(4 points).")
    lines.append("<i>Helper only: curators apply PS1 and PM5. Not part of the NON-FINAL "
                 "Provisional point sum.</i>")
    return {
        'name': "{}{}".format(wt, aa),
        'residue': "{}{}".format(three, aa),
        'pm5': best,
        'by_grantham': by_grantham,
        'ps1': ps1_text,
        'p_count': len(counted_p),
        'lp_count': len(counted_lp),
        'variants': "; ".join(listed),
        'mouseover': lib.html_ascii_safe("<br>".join(lines)),
    }


def bed12(aa, tx):
    """(chromStart, chromEnd, blockCount, sizes, starts) for codon aa."""
    segs = sorted((s, e) for s, e, _ex in lib.aa_codon_genomic(aa, tx))
    start, end = segs[0][0], segs[-1][1]
    sizes = ",".join(str(e - s) for s, e in segs) + ","
    starts = ",".join(str(s - start) for s, e in segs) + ","
    assert sum(e - s for s, e in segs) == 3, aa
    return start, end, len(segs), sizes, starts


def build_assembly(residues, db, outdir, as_file):
    tx = lib.get_transcript_info(db)
    bed = os.path.join(outdir, "TP53PS1PM5_{}.bed".format(db))
    with open(bed, 'w') as fh:
        for (wt, aa), r in sorted(residues.items(), key=lambda x: x[0][1]):
            start, end, count, sizes, starts = bed12(aa, tx)
            color = lib.COLOR_NONE if r['pm5'] == 'None' else lib.code_color(r['pm5'])
            fields = [tx['chrom'], start, end, r['name'], 0, tx['strand'], start, end, color,
                      count, sizes, starts, r['residue'], r['pm5'], r['by_grantham'], r['ps1'],
                      r['p_count'], r['lp_count'], r['variants'], r['mouseover']]
            fh.write("\t".join(lib.html_ascii_safe(str(x)) for x in fields) + "\n")
    lib.run_sort_bed(bed)
    bb = os.path.join(outdir, "TP53PS1PM5{}.bb".format(db.capitalize()))
    subprocess.run(["bedToBigBed", "-as=" + as_file, "-type=" + BED_TYPE, "-tab",
                    "-extraIndex=" + EXTRA_INDEX, bed, lib.chrom_sizes_path(db), bb],
                   check=True)
    log("  {}: {} residues -> {}".format(db, len(residues), bb))


def main():
    p = argparse.ArgumentParser(description="Build the TP53 PS1/PM5 helper bigBeds.")
    p.add_argument('-o', '--output-dir', default=DEFAULT_OUTDIR,
                   help='Output directory (default: %(default)s)')
    p.add_argument('--curated-tsv', default=DEFAULT_TSV,
                   help='tp53_vcep_clinvar_variants.tsv from tp53VCEPClinVar.py '
                        '(default: %(default)s)')
    p.add_argument('--db', action='append', help='hg38 or hg19 (repeat); default both')
    args = p.parse_args()
    os.makedirs(args.output_dir, exist_ok=True)
    dbs = args.db if args.db else ['hg38', 'hg19']

    protein = lib.get_transcript_sequence('hg38')['protein']
    missense = read_missense(args.curated_tsv, protein, grantham_matrix())
    by_residue = {}
    for v in missense:
        by_residue.setdefault((v['wt'], v['aa']), []).append(v)
    pl_residues = {k: vs for k, vs in by_residue.items()
                   if any(v['classification'] in (PATHOGENIC, LIKELY_PATHOGENIC) for v in vs)}
    log("{} VCEP-classified missense changes at {} residues; {} residues with a P/LP one".format(
        len(missense), len(by_residue), len(pl_residues)))

    # Curations whose own codes do not sum to their class (made under older rules).
    for v in missense:
        if v['has_codes'] and v['classification'] in (PATHOGENIC, LIKELY_PATHOGENIC) \
                and v['class_with_pm5'] != v['classification']:
            log("  note: {} {} is {}, its codes sum to {} ({})".format(
                v['p'], v['c'], v['classification'], v['total'], v['class_with_pm5']))

    residues = {k: residue_summary(k[0], k[1], vs) for k, vs in pl_residues.items()}
    as_file = os.path.join(args.output_dir, "TP53PS1PM5.as")
    lib.write_autosql(as_file, AUTOSQL)
    for db in dbs:
        build_assembly(residues, db, args.output_dir, as_file)
    counts = Counter(r['pm5'] for r in residues.values())
    log("PM5 available for a new missense change: " + ", ".join(
        "{} {}".format(level, counts.get(level, 0)) for level in PM5_LEVELS))


if __name__ == "__main__":
    main()
