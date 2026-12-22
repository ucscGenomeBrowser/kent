#!/usr/bin/env python3
"""
TP53 VCEP NON-FINAL Provisional Classification track generator.

For every possible p53 missense protein change, sum the Tavtigian points from the
evidence codes the VCEP has pre-computed or that follow directly from its rules:

  * PM1        six hotspot codons + cancerhotspots.org (tp53FuncLib.pm1_code_and_points)
  * PS3 / BS3  CSpec GN009 v2.4 Table S3
  * PP3 / BP4  CSpec GN009 v2.4 Table S2, and splicing PP3 (SpliceAI >= 0.2)
  * BA1 / BS1 / PM2_Supporting  gnomAD v4.1 exomes + genomes (tp53AFfrequencies.py)
  * BS2        FLOSSIES cohort (tp53Flossies.py)

Rows are the protein changes in Table S3 plus the Table S2 changes that Table S3 lacks
(only p.Pro72Arg: Table S3 names codon 72 from Arg72, see tp53FuncLib.s3_reference_key).

The point sum is bucketed into P / LP / VUS / LB / B by the CSpec ranges, including the
CSpec caveat that a final -1 is Likely Benign when at least 2 benign codes are applied
and PM2_Supporting is the only pathogenic code. BA1 is stand-alone Benign and forces
class = Benign regardless of other evidence.

A protein change can come from several nucleotide changes. When their evidence differs
(SpliceAI on both sides of 0.2, Table S2 PP3/BP4 code, Table S3 code, gnomAD frequency or
FLOSSIES BS2), the row shows the code used in the sum and the code of each nucleotide
change, gets a per-nucleotide flag (ntVerify), and does not get the -1 caveat.

Codes the hub cannot compute (PVS1, PS1, PM5, PS2, PS4, PP1, PP4, BS4, BP7) are listed in
every mouseover as not included. This is NOT a ClinGen classification; the warning is
in every mouseover, since clinicians read the mouseover, not the description page.

bigBed 9+16, indexed on the item name, the p. change and up to three c. changes, so any
of them can be typed into the position box.
"""

import argparse
import os
import re
import subprocess
import sys
from collections import Counter

import openpyxl

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import tp53FuncLib as lib

DEFAULT_OUTDIR = lib.HUB_DIR + "/provisionalClass"
AF_DIR = lib.HUB_DIR + "/afFrequencies"
AF_BED_TPL = AF_DIR + "/TP53AF_{}.bed"
AF_AS = AF_DIR + "/TP53AF.as"
AF_PRESENT_TPL = AF_DIR + "/TP53AF_presentValues_{}.tsv"
AF_FAILED_TPL = AF_DIR + "/TP53AF_failedOnly_{}.tsv"
FLOSSIES_BED_TPL = lib.HUB_DIR + "/flossies/TP53Flossies_{}.bed"

PROT_RE = re.compile(r'^([A-Z])(\d+)([A-Z])$')
HGVSC_RE = re.compile(r'^c\.(\d+)([ACGT])>([ACGT])$')
GNOMAD_ID_RE = re.compile(r'^(chr[0-9XYM]+)-(\d+)-([ACGT]+)-([ACGT]+)$')

SPLICE_PP3_THRESHOLD = 0.2  # CSpec GN009: SpliceAI >= 0.2 -> splicing PP3

CAVEAT_MINUS1 = (
    "A final point value of -1 may be overridden to Likely Benign in cases where at "
    "least 2 benign evidence codes are applied AND PM2_Supporting is the only "
    "pathogenic code applied.")

NOT_ASSESSED_MULTI_NT = ("Not assessed (needs 2 or more nucleotide changes; "
                         "this check works per nucleotide change)")


def bucket(pts):
    if pts >= 10:
        return 'Pathogenic'
    if 6 <= pts <= 9:
        return 'Likely pathogenic'
    if -6 <= pts <= -2:
        return 'Likely benign'
    if pts <= -7:
        return 'Benign'
    return 'Uncertain significance'


AUTOSQL = """table TP53ProvisionalClass
"TP53 NON-FINAL Provisional Classification by Tavtigian point sum (NOT a ClinGen classification)"
   (
   string chrom;             "Reference sequence chromosome or scaffold"
   uint   chromStart;        "Start position in chromosome"
   uint   chromEnd;          "End position in chromosome"
   string name;              "Missense change (e.g., R175H)"
   uint   score;             "Not used, all 0"
   char[1] strand;           "Not used, all ."
   uint   thickStart;        "Same as chromStart"
   uint   thickEnd;          "Same as chromEnd"
   uint   reserved;          "RGB color"
   string provisionalClass;  "Provisional class (Pathogenic/LP/VUS/LB/Benign)"
   int    totalPoints;       "Sum of applied Tavtigian points"
   string appliedCodes;      "Codes contributing (semicolon-separated)"
   string pm1;               "PM1 contribution"
   string ps3bs3;            "PS3/BS3 contribution (from Table S3)"
   string pp3bp4;            "PP3/BP4 contribution (Table S2 + splicing)"
   string af;                "AF code (BA1/BS1/PM2_Supporting/none)"
   string bs2;               "BS2 evidence (FLOSSIES cohort observation)"
   string spliceAI;          "Max SpliceAI delta (from Table S2)"
   string ntVerify;          "Per-nucleotide check|Evidence that differs by nt change"
   string hgvsc;             "c. change(s) on NM_000546.6 (comma-separated; empty if 2+ nt needed)"
   string hgvsp;             "p. change on NP_000537.3"
   string _cIndex1;          "Search index: first c. change"
   string _cIndex2;          "Search index: second c. change"
   string _cIndex3;          "Search index: third c. change"
   lstring _mouseOver;       "HTML mouseover"
   )
"""


def fmt_pts(pts):
    return "+{}".format(pts) if pts > 0 else str(pts)


def code_text(code):
    """'BS3 (-4)' style text for a code, in the VCEP's naming."""
    return "{} ({})".format(lib.display_code(code), fmt_pts(lib.code_points(code)))


def load_s3(path=lib.SRC_S3):
    """Table S3: preliminary PS3/BS3 per missense change, keyed by the change from the
    reference protein (one-letter), as a list of (seqChange, code). Most changes have one
    row; 24 have one row per nucleotide change (column "Seq_change", e.g. "C>A",
    "c.560G>A", "CCG>CTA") because some assays measured specific codons, and 9 of those
    differ in code. Codon 72 rows are re-keyed with lib.s3_reference_key (S3 R72H ->
    P72H; S3 R72P dropped)."""
    wb = openpyxl.load_workbook(path, data_only=True)
    ws = wb["Supplementary Table S3"]
    out = {}
    for row in ws.iter_rows(min_row=4, values_only=True):
        m = PROT_RE.match(str(row[0] or '').strip())
        if not m:
            continue
        key = lib.s3_reference_key((m.group(1), int(m.group(2)), m.group(3)))
        if key is None:
            continue
        seq_change = str(row[1]).strip() if row[1] is not None else 'NA'
        code = str(row[7]).strip() if row[7] is not None else 'No evidence'
        out.setdefault(key, []).append((seq_change, code))
    return out


def s3_code_per_path(s3_rows, paths):
    """Resolve Table S3 rows to one code per single-nucleotide c. change.

    Returns (code, per_path_text): code is the S3 code when every row agrees, or when
    every c. change maps to an S3 row with the same code (rows for multi-nucleotide
    changes such as "GTG>TTA" do not apply to a single-nucleotide c. change). code is
    None when the c. changes disagree or cannot be matched; per_path_text then lists the
    code of each c. change (or of each S3 row) for the mouseover."""
    codes = set(c for _sc, c in s3_rows)
    if len(codes) == 1:
        return (s3_rows[0][1], '')
    per_path = []
    for c_pos, c_ref, c_alt in paths:
        hgvsc = "c.{}{}>{}".format(c_pos, c_ref, c_alt)
        hits = [c for sc, c in s3_rows if sc in (hgvsc, "{}>{}".format(c_ref, c_alt))]
        per_path.append((hgvsc, hits[0] if len(hits) == 1 else None))
    if per_path and all(c is not None for _h, c in per_path) and \
            len(set(c for _h, c in per_path)) == 1:
        return (per_path[0][1], '')
    if per_path:
        text = "; ".join("{}: {}".format(h, lib.display_code(c) if c else "no matching row")
                         for h, c in per_path)
    else:
        text = "; ".join("{}: {}".format(sc, lib.display_code(c)) for sc, c in s3_rows)
    return (None, text)


def s2_paths(rec):
    """(c_pos, ref, alt) for each single-nucleotide c. change of a Table S2 record."""
    out = []
    for hgvsc in rec['hgvsc']:
        m = HGVSC_RE.match(hgvsc)
        if m:
            out.append((int(m.group(1)), m.group(2), m.group(3)))
    return out


def as_field_index(as_path):
    """{fieldName: 0-based column} from an autoSql file."""
    idx = {}
    n = 0
    with open(as_path) as f:
        for line in f:
            m = re.match(r'\s*(?:l?string|u?int|float|double|u?byte|u?short|'
                         r'char\[\d+\])\s+(\w+)\s*;', line)
            if m:
                idx[m.group(1)] = n
                n += 1
    return idx


def need_input(path, script, db):
    """Exit if an input made by another build script is missing: without it every change
    would count as absent from gnomAD (PM2_Supporting) and BA1, BS1 and BS2 would be lost."""
    if not os.path.exists(path):
        sys.exit("tp53ProvisionalClass.py: {} is missing; run {} --db {} first".format(
            path, script, db))


def load_af_lookup(db):
    """Read TP53AF_<db>.bed: {(chrom, pos1based, ref, alt): (code, frequency text)}.
    The gnomAD ID (chrN-pos-ref-alt, 1-based) is found by its pattern in any column;
    the code and the frequency text by their autoSql names."""
    out = {}
    path = AF_BED_TPL.format(db)
    need_input(path, 'tp53AFfrequencies.py', db)
    idx = as_field_index(AF_AS)
    code_col = idx['acmgCode']
    text_col = idx.get('afDisplay')
    faf_col = idx.get('faf')
    faf_group_col = idx.get('fafGroup')
    with open(path) as f:
        for line in f:
            flds = line.rstrip("\n").split("\t")
            key = None
            for fld in flds:
                m = GNOMAD_ID_RE.match(fld)
                if m:
                    key = (m.group(1), int(m.group(2)), m.group(3), m.group(4))
                    break
            if key is None:
                continue
            text = flds[text_col] if text_col is not None else ''
            if flds[code_col] in ('BA1', 'BS1') and faf_col is not None and flds[faf_col]:
                # BA1/BS1 are decided by one group's filtering allele frequency, not the total
                text = "filtering AF {} in {}; total {}".format(
                    flds[faf_col], flds[faf_group_col], text)
            out[key] = (flds[code_col], text)
    return out


def load_gnomad_present(db):
    """Read TP53AF_presentValues_<db>.tsv (written by tp53AFfrequencies.py: every gnomAD
    variant with a PASS record at the TP53 locus, keyed by this assembly's 1-based
    chrN-pos-ref-alt) and return {key: text}, where text is the frequency and, when no
    population code is met, the reason. Used to tell 'absent from gnomAD' from 'present
    but not coded' when deciding PM2_Supporting, and for the mouseover."""
    out = {}
    path = AF_PRESENT_TPL.format(db)
    need_input(path, 'tp53AFfrequencies.py', db)
    with open(path) as f:
        header = f.readline().lstrip("#").rstrip("\n").split("\t")
        col = {name: i for i, name in enumerate(header)}
        for line in f:
            flds = line.rstrip("\n").split("\t")
            m = GNOMAD_ID_RE.match(flds[col['key']])
            if not m:
                continue
            text = flds[col['afText']]
            note = flds[col['note']]
            if note.startswith("Not met: "):
                text += "; " + note[len("Not met: "):]
            out[(m.group(1), int(m.group(2)), m.group(3), m.group(4))] = text
    return out


def load_gnomad_failed_only(db):
    """Read TP53AF_failedOnly_<db>.tsv (written by tp53AFfrequencies.py: variants whose
    gnomAD carriers are all in calls that failed its quality filters) and return
    {key: mouseover text}. These count as absent for PM2_Supporting, but the mouseover says
    why rather than 'absent from gnomAD'."""
    out = {}
    path = AF_FAILED_TPL.format(db)
    need_input(path, 'tp53AFfrequencies.py', db)
    with open(path) as f:
        f.readline()
        for line in f:
            key, ac, _an, filters = line.rstrip("\n").split("\t")
            m = GNOMAD_ID_RE.match(key)
            if not m:
                continue
            out[(m.group(1), int(m.group(2)), m.group(3), m.group(4))] = (
                "only in gnomAD v4.1 calls that failed its quality filters ({} allele{}: {}), "
                "so treated as absent".format(ac, "" if int(ac) == 1 else "s", filters))
    return out


def load_flossies_lookup(db):
    """Read TP53Flossies_<db>.bed and return {(chrom, pos1based, ref, alt) -> bs2 code}
    for rows that meet BS2 at any tier (BS2 / BS2_Moderate / BS2_Supporting). Match is
    variant-specific: a FLOSSIES observation supports BS2 only for the exact nt change
    observed. The tier reflects the carrier count per CSpec GN009."""
    out = {}
    path = FLOSSIES_BED_TPL.format(db)
    need_input(path, 'tp53Flossies.py', db)
    with open(path) as f:
        for line in f:
            flds = line.rstrip("\n").split("\t")
            if len(flds) < 19 or lib.split_code(flds[9])[0] != 'BS2':
                continue
            out[(flds[0], int(flds[1]) + 1, flds[17], flds[18])] = flds[9]
    return out


def genomic_key(c_pos, c_ref, c_alt, tx):
    """gnomAD-style key (chrom, pos1based, ref, alt) of a coding SNV, or None."""
    g = lib.cdna_coding_to_genomic(c_pos, tx)
    if g is None:
        return None
    rcomp = {'A': 'T', 'T': 'A', 'C': 'G', 'G': 'C'}
    if tx['strand'] == '-':
        c_ref, c_alt = rcomp.get(c_ref, c_ref), rcomp.get(c_alt, c_alt)
    return (tx['chrom'], g + 1, c_ref, c_alt)


def af_evidence(paths, af_lookup, present_set, tx, failed_only):
    """Allele-frequency code for a protein change from all of its c. changes.

    Returns (code, detail, af_divergent). Priority (most benign first): BA1 > BS1 >
    PM2_Supporting > none. PM2_Supporting applies when a path is coded PM2 (present but
    rare) or when every path is absent from gnomAD. A path present in gnomAD but not rare
    enough blocks the absent-based PM2. af_divergent is True when the paths give different
    codes; the protein-level row can show only one, so it is flagged for a per-nt check.
    """
    per_path = []   # (hgvsc, state, text); state: a code, 'absent' or 'other'
    for c_pos, c_ref, c_alt in paths:
        key = genomic_key(c_pos, c_ref, c_alt, tx)
        if key is None:
            continue
        hgvsc = "c.{}{}>{}".format(c_pos, c_ref, c_alt)
        hit = af_lookup.get(key)
        if hit:
            per_path.append((hgvsc, hit[0], hit[1] or 'in gnomAD v4.1'))
        elif key not in present_set:
            per_path.append((hgvsc, 'absent', failed_only.get(key, 'absent from gnomAD v4.1')))
        else:
            per_path.append((hgvsc, 'other', present_set[key] or 'in gnomAD v4.1'))
    states = [s for _h, s, _t in per_path]
    eff = set('PM2_Supporting' if s == 'absent' else ('' if s == 'other' else s)
              for s in states)
    af_divergent = len(eff) > 1
    if len(per_path) == 1:
        detail = per_path[0][2]
    else:
        detail = "; ".join("{}: {}".format(h, t) for h, _s, t in per_path)
    for code in ('BA1', 'BS1', 'PM2_Supporting'):
        if code in states:
            return (code, detail, af_divergent)
    if states and all(s == 'absent' for s in states):
        return ('PM2_Supporting', detail, af_divergent)
    return ('', detail, af_divergent)


def bs2_evidence(paths, flossies_lookup, tx):
    """Strongest FLOSSIES BS2 tier matching any c. change by exact position and
    ref/alt, else None, plus [(c. change, its tier or None)]. BS2 needs the SAME nt
    change: an observation of c.1120G>A does not support BS2 for c.1120G>C even though
    both give p.G374R."""
    best = None
    per_path = []
    for c_pos, c_ref, c_alt in paths:
        key = genomic_key(c_pos, c_ref, c_alt, tx)
        hit = flossies_lookup.get(key) if key else None
        per_path.append(("c.{}{}>{}".format(c_pos, c_ref, c_alt), hit))
        if hit and (best is None or lib.code_points(hit) < lib.code_points(best)):
            best = hit
    return best, per_path


HEADER_WARNING = (
    "<b style='color:#c00000'>"
    "NON-FINAL: NOT a ClinGen classification &#8212; preliminary point-sum only."
    "</b>"
)

NOT_INCLUDED = (
    "<br><b>Not included; curators apply these manually:</b> PVS1 (null variants only; "
    "see the PVS1 tracks); PS1 and PM5 (need VCEP classifications of other variants at "
    "this codon; see the PS1/PM5 helper track); PS2, PS4, PP1, PP4 and BS4 (need clinical "
    "data); BP7 (synonymous and intronic variants only).")


def mouseover(r):
    """Build the HTML mouseover from a row dict (see generate_rows)."""
    lines = [HEADER_WARNING]
    if r['hgvsc']:
        lines.append("<b>Variant:</b> {} ({})".format(" or ".join(r['hgvsc']), r['hgvsp']))
    else:
        lines.append("<b>Variant:</b> {} (needs 2 or more nucleotide changes; no "
                     "single-nucleotide c. change gives it)".format(r['hgvsp']))
    cls_text = "{} ({} point{})".format(r['cls'], fmt_pts(r['total']),
                                        "" if abs(r['total']) == 1 else "s")
    if r['minus1_override']:
        cls_text += "; -1 overridden to Likely benign, see note"
    lines.append("<b>Provisional class:</b> " + cls_text)
    lines.append("<b>PM1:</b> " + r['pm1_text'])
    lines.append("<b>PS3/BS3:</b> " + r['ps3_text'])
    lines.append("<b>PP3/BP4:</b> " + r['pp3_text'])
    lines.append("<b>AF (gnomAD v4.1 exomes + genomes):</b> " + r['af_text'])
    lines.append("<b>BS2 (FLOSSIES):</b> " + r['bs2_text'])
    lines.append("<b>Applied codes:</b> " + (r['applied'] or "(none)"))
    html = "<br>".join(lines)
    html += r['notes']
    html += NOT_INCLUDED
    return lib.html_ascii_safe(html)


def generate_rows(s3, s2, hotspot_counts, af_lookup, present_set, flossies_lookup, tx,
                  failed_only):
    """One dict per protein change (drawn once per codon segment by bed_lines)."""
    keys = set(s3) | set(s2)
    rows = []
    for key in sorted(keys, key=lambda k: (k[1], k[2])):
        wt, codon, alt = key
        s2_rec = s2.get(key)
        paths = s2_paths(s2_rec) if s2_rec else []
        notes = ""

        # PM1
        pm1_code, _pm1_pts = lib.pm1_code_and_points(codon, alt, hotspot_counts)
        if pm1_code:
            if codon in lib.PM1_HOTSPOT_CODONS:
                why = "codon {} is one of the six CSpec hotspot codons".format(codon)
            else:
                why = "{} somatic occurrences of this change in cancerhotspots.org".format(
                    hotspot_counts.get((codon, alt), 0))
            pm1_text = "{}; {}".format(code_text(pm1_code), why)
        else:
            pm1_text = "Not met"

        # PP3/BP4 from Table S2, with the splicing rule
        spliceai = spliceai_min = 0.0
        pp3_code = ''
        splice_pp3_active = splice_overrode_bp4 = splice_straddle = False
        insilico_divergent = False
        if s2_rec:
            s2_code = s2_rec['code']
            spliceai = s2_rec['spliceai']
            spliceai_min = s2_rec['spliceai_min']
            if lib.split_code(s2_code)[0] in ('PP3', 'BP4'):
                pp3_code = lib.display_code(s2_code)
            # SpliceAI >= 0.2 -> splicing PP3 (supersedes a missense BP4), applied only
            # when every nt path is >= the threshold. When the paths straddle it, keep
            # the missense code and flag the row for a per-nt check.
            splice_pp3_active = bool(paths) and spliceai_min >= SPLICE_PP3_THRESHOLD
            splice_straddle = (spliceai >= SPLICE_PP3_THRESHOLD
                               and spliceai_min < SPLICE_PP3_THRESHOLD)
            if splice_pp3_active:
                splice_overrode_bp4 = lib.split_code(pp3_code)[0] == 'BP4'
                if splice_overrode_bp4 or not pp3_code:
                    pp3_code = 'PP3 (splicing)'
            if pp3_code:
                pp3_text = code_text(pp3_code)
            else:
                pp3_text = "No evidence (Table S2)"
            insilico_divergent = s2_rec['code_divergent']
            if insilico_divergent:
                pp3_text += " used in the sum; per nucleotide change: " + "; ".join(
                    "{}: {}".format(h, lib.display_code(c) if lib.split_code(c)[0] in
                                    ('PP3', 'BP4') else "No evidence")
                    for h, c in s2_rec['nt_codes'].items())
        else:
            pp3_text = ("Not assessed (needs 2 or more nucleotide changes; Table S2 covers "
                        "single-nucleotide changes only)")
        if splice_straddle:
            notes += ("<br><b>SpliceAI:</b> {:.2f}&ndash;{:.2f} &mdash; <span style="
                      "'color:#c00000'>path-dependent: the nt changes at this codon "
                      "straddle the 0.2 threshold, so splicing PP3 is not applied at the "
                      "protein level. Check the exact nt change in the In Silico "
                      "Predictors track.</span>").format(spliceai_min, spliceai)
        elif spliceai > 0:
            if splice_pp3_active and splice_overrode_bp4:
                notes += ("<br><b>SpliceAI:</b> {:.2f} &mdash; <span style='color:#c00000;"
                          "font-weight:bold'>splicing PP3 applies (supersedes missense "
                          "BP4); potential splice disruption.</span>").format(spliceai)
            elif splice_pp3_active:
                notes += "<br><b>SpliceAI:</b> {:.2f} &mdash; splicing PP3 applies".format(
                    spliceai)
            else:
                notes += "<br><b>SpliceAI:</b> {:.2f}".format(spliceai)
        if insilico_divergent:
            notes += ("<br><b>In silico (path-dependent):</b> <span style='color:#c00000'>"
                      "Table S2 gives the nt changes at this codon different PP3/BP4 codes; "
                      "check the exact change in the In Silico Predictors track.</span>")

        # PS3/BS3 from Table S3. CSpec: no protein-level functional code when the
        # variant is called splicing via PP3.
        s3_rows = s3.get(key)
        ps3_code = ''
        s3_divergent = False
        s3_code = None
        if s3_rows:
            s3_code, s3_path_text = s3_code_per_path(s3_rows, paths)
            s3_divergent = s3_code is None
        if s3_rows is None:
            if codon == 72:
                ps3_text = "Not applicable (no functional code for P72R; see the codon 72 note)"
            else:
                ps3_text = "No evidence (not in Table S3)"
        elif s3_divergent:
            ps3_text = ("Not applied at the protein level: Table S3 gives a different code "
                        "per nucleotide change (" + s3_path_text + ")")
        elif lib.split_code(s3_code)[0] in ('PS3', 'BS3'):
            ps3_code = lib.display_code(s3_code)
            ps3_text = code_text(ps3_code)
        else:
            ps3_text = "No evidence (Table S3)"
        if ps3_code and splice_pp3_active:
            ps3_text = "{} not applied: splicing PP3 takes precedence (CSpec)".format(
                ps3_code)
            ps3_code = ''

        # Allele frequency
        if paths:
            af_code, af_detail, af_divergent = af_evidence(paths, af_lookup, present_set, tx,
                                                           failed_only)
            if af_code == 'BA1':
                af_text = "BA1 (stand-alone benign)"
            elif af_code:
                af_text = code_text(af_code)
            else:
                af_text = "Not met"
            if af_detail:
                af_text += "; " + af_detail
        else:
            af_code, af_divergent = '', False
            af_text = NOT_ASSESSED_MULTI_NT
        if af_divergent:
            notes += ("<br><b>gnomAD AF (path-dependent):</b> <span style='color:#c00000'>"
                      "the nt changes at this codon differ in allele frequency; check the "
                      "exact change in the Allele Frequencies track.</span>")

        # BS2 from FLOSSIES
        bs2_divergent = False
        if paths:
            bs2_code, bs2_per_path = bs2_evidence(paths, flossies_lookup, tx)
            bs2_text = code_text(bs2_code) if bs2_code else "Not met (not observed in FLOSSIES)"
            bs2_divergent = len(set(c for _h, c in bs2_per_path)) > 1
            if bs2_divergent:
                bs2_text += " used in the sum; per nucleotide change: " + "; ".join(
                    "{}: {}".format(h, c or "not observed") for h, c in bs2_per_path)
                notes += ("<br><b>FLOSSIES (path-dependent):</b> <span style='color:#c00000'>"
                          "BS2 holds only for the nt change observed in FLOSSIES; check the "
                          "exact change in the FLOSSIES track.</span>")
        else:
            bs2_code = None
            bs2_text = NOT_ASSESSED_MULTI_NT

        # Sum and class, codes in the order of the mouseover lines
        applied = [c for c in (pm1_code, ps3_code, pp3_code, af_code, bs2_code) if c]
        total = sum(lib.code_points(c) for c in applied)
        minus1_override = False
        if af_code == 'BA1':
            cls = 'Benign'
            notes += ("<br><b>BA1 stand-alone Benign:</b> filtering "
                      "allele frequency &ge; 0.001 forces class = Benign.")
        else:
            cls = bucket(total)
            benign = [c for c in applied if lib.split_code(c)[0].startswith('B')]
            pathogenic = [c for c in applied if not lib.split_code(c)[0].startswith('B')]
            if total == -1 and len(benign) >= 2 and pathogenic == ['PM2_Supporting']:
                # A code that holds for only some nucleotide changes cannot carry the
                # caveat at the protein level
                if splice_straddle or insilico_divergent or af_divergent or s3_divergent \
                        or bs2_divergent:
                    notes += ("<br><b>-1 caveat (CSpec) not applied:</b> a code in the sum "
                              "holds for only some of the nucleotide changes at this codon, "
                              "so the caveat is not applied at the protein level.")
                else:
                    cls = 'Likely benign'
                    minus1_override = True
                    notes += "<br><b>-1 override (CSpec caveat):</b> " + CAVEAT_MINUS1
        if codon == 72:
            notes += "<br><b>Codon 72:</b> " + lib.CODON72_NOTE

        nt_flags = []
        if splice_straddle:
            nt_flags.append('SpliceAI')
        if insilico_divergent:
            nt_flags.append('In silico')
        if af_divergent:
            nt_flags.append('gnomAD AF')
        if s3_divergent:
            nt_flags.append('Functional')
            notes += ("<br><b>Functional (path-dependent):</b> <span style='color:#c00000'>"
                      "Table S3 codes this protein change per nucleotide change; check the "
                      "exact change in the Functional Evidence track.</span>")
        if bs2_divergent:
            nt_flags.append('FLOSSIES')
        hgvsc = list(s2_rec['hgvsc']) if s2_rec else []
        row = {
            'key': key, 'cls': cls, 'total': total, 'minus1_override': minus1_override,
            'applied': "; ".join(code_text(c) if lib.split_code(c)[0] != 'BA1'
                                 else "BA1 (stand-alone benign)" for c in applied),
            'pm1_code': pm1_code, 'ps3_code': ps3_code, 'pp3_code': pp3_code,
            'af_code': af_code, 'bs2_code': bs2_code or '',
            'pm1_text': pm1_text, 'ps3_text': ps3_text, 'pp3_text': pp3_text,
            'af_text': af_text, 'bs2_text': bs2_text,
            # comma-separated for the trackDb filter (filterType multipleListOr)
            'spliceai': spliceai, 'nt_verify': ",".join(nt_flags) if nt_flags else "-",
            'hgvsc': hgvsc, 'hgvsp': lib.protein_change_three(wt, codon, alt),
            'notes': notes,
        }
        row['mouseover'] = mouseover(row)
        rows.append(row)
    return rows


MAX_C_PATHS = 3  # one search-index field per c. change


def bed_lines(rows, tx):
    lines = []
    for r in rows:
        wt, codon, alt = r['key']
        short = "{}{}{}".format(wt, codon, alt)
        if len(r['hgvsc']) > MAX_C_PATHS:
            raise ValueError("{}: more than {} c. changes".format(short, MAX_C_PATHS))
        c_index = r['hgvsc'] + [''] * (MAX_C_PATHS - len(r['hgvsc']))
        for g_start, g_end, _ex in lib.aa_codon_genomic(codon, tx):
            lines.append("\t".join([
                tx['chrom'], str(g_start), str(g_end), short, "0", ".",
                str(g_start), str(g_end), lib.CLASS_COLORS[r['cls']],
                r['cls'], str(r['total']), r['applied'],
                r['pm1_code'] or "-", r['ps3_code'] or "-", r['pp3_code'] or "-",
                r['af_code'] or "-", r['bs2_code'] or "-",
                "{:.2f}".format(r['spliceai']) if r['spliceai'] else "0.00",
                r['nt_verify'], ",".join(r['hgvsc']), r['hgvsp']] + c_index + [r['mouseover'],
            ]))
    return lines



def build(db, outdir):
    print("=== {} ===".format(db))
    os.makedirs(outdir, exist_ok=True)
    s3 = load_s3()
    s2 = lib.load_s2()
    hotspot_counts, _residues = lib.load_cancerhotspots()
    af_lookup = load_af_lookup(db)
    present_set = load_gnomad_present(db)
    failed_only = load_gnomad_failed_only(db)
    flossies_lookup = load_flossies_lookup(db)
    print("  S3 entries: {}   S2 entries: {}   cancerhotspots: {}   AF: {}   "
          "gnomAD present: {}   only in failed gnomAD calls: {}   FLOSSIES BS2: {}".format(
              len(s3), len(s2), len(hotspot_counts), len(af_lookup), len(present_set),
              len(failed_only), len(flossies_lookup)))

    tx = lib.get_transcript_info(db)
    rows = generate_rows(s3, s2, hotspot_counts, af_lookup, present_set, flossies_lookup, tx,
                         failed_only)
    lines = bed_lines(rows, tx)
    print("  {} protein changes, {} BED rows".format(len(rows), len(lines)))

    as_file = os.path.join(outdir, "TP53ProvisionalClass.as")
    lib.write_autosql(as_file, AUTOSQL)
    bed = os.path.join(outdir, "TP53ProvisionalClass_{}.bed".format(db))
    with open(bed, 'w') as f:
        f.write("\n".join(lines) + "\n")
    lib.run_sort_bed(bed)
    bb = os.path.join(outdir, "TP53ProvisionalClass{}.bb".format(db.capitalize()))
    subprocess.run(["bedToBigBed", "-as=" + as_file, "-type=bed9+16", "-tab",
                    "-extraIndex=name,hgvsp,_cIndex1,_cIndex2,_cIndex3", bed,
                    lib.chrom_sizes_path(db), bb], check=True)
    print("  wrote {}".format(bb))

    print("  Class distribution: {}".format(dict(Counter(r['cls'] for r in rows))))
    print("  -1 overrides to Likely benign: {}".format(
        sum(1 for r in rows if r['minus1_override'])))
    print("  per-nt flags (protein changes): {}".format(dict(Counter(
        flag for r in rows if r['nt_verify'] != '-' for flag in r['nt_verify'].split(',')))))
    print("  AF codes: {}".format(dict(Counter(r['af_code'] or '-' for r in rows))))
    print("  BS2 applied: {}".format(dict(Counter(r['bs2_code'] for r in rows
                                                  if r['bs2_code']))))


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('-o', '--output-dir', default=DEFAULT_OUTDIR)
    p.add_argument('--db', action='append', help='hg38 or hg19 (repeat). Default hg38.')
    args = p.parse_args()
    dbs = args.db if args.db else ['hg38']
    for db in dbs:
        build(db, args.output_dir)


if __name__ == "__main__":
    main()
