#!/usr/bin/env python3
"""
TP53 VCEP In Silico Predictors: single amino acid in-frame deletion subtrack.

Subtrack of the In Silico Predictors container (the track IDs keep the older
"Bioinformatic" names). Gives the CSpec GN009 v2.4 PP3/BP4 code of every single amino
acid in-frame deletion in the VCEP's single-aa BayesDel spreadsheet
(single_aa_bayesdel.xlsx, sheet VICTOR.ann.del: hg19 VCF-style POS/REF/ALT and
BayesDel_nsfp33a_noAF).

Rows: the sheet rows whose protein change deletes exactly one amino acid, read from the
NP_000537.3:p.XxxNNNdel ID or, for the rows named the ClinVar way, from the p. change in
Func_Detail. A ClinVar-named deletion that VICTOR writes as a delins is kept when
translating it shows that it removes exactly one residue (c.324_326del,
p.G108_F109delinsG, is p.Phe109del); it can then share its protein name with a different
DNA change in the sheet. Deletions of more than one amino acid and true delins rows are
left out. VICTOR's Func_Type is not used (it calls p.Asp393del StopGain and some
split-codon deletions SpliceCDS).

CSpec rule for single amino acid in-frame deletions (Supporting strength only):
  PP3 (+1): BayesDel >= 0.16
  PP3 (+1): BayesDel < 0.16 and SpliceAI >= 0.2 (predicted splice effect, flagged)
  BP4 (-1): BayesDel < 0.16 and SpliceAI < 0.2

SpliceAI is the largest of the four delta scores for the exact 3-nt deletion (same
position, REF and ALT) in Illumina's precomputed unmasked indel scores, the file behind
the browser's SpliceAI track (/gbdb/{hg38,hg19}/bbi/spliceAIindels.bb). That file keeps
only scores >= 0.02, so a deletion that is not listed scores below 0.02. Codes come from
the hg38 scores and are used for both assemblies; hg19 scores are compared and any
difference is printed.

Codons 25, 187, 261, 307 and 367 are split across two exons. Deleting one of them is not a
single 3-base genomic deletion (the sheet writes each as one deletion running through the
intron), so SpliceAI cannot score it: BayesDel >= 0.16 still gives PP3, below that the
code is "Not assessed (splicing)". These are drawn over the codon's three exonic bases as
two blocks; every other deletion is drawn over its three deleted bases.

Coordinates come from NM_000546.6 on each assembly. On hg19 the computed POS/REF/ALT of
every contiguous deletion must equal the sheet's.

Output: bigBed 12+7 with filters on acmgCode and splicePP3Flag and extra indexes on name
and hgvsc.
"""

import argparse
import collections
import os
import re
import subprocess
import sys

import openpyxl

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import tp53FuncLib as lib

DEFAULT_OUTDIR = "/hive/users/lrnassar/claude/RM37399/bioinformaticDel"
DEFAULT_SRC = "/hive/users/lrnassar/claude/RM37399/tp53_downloads/single_aa_bayesdel.xlsx"
SPLICEAI_BB = "/gbdb/{db}/bbi/spliceAIindels.bb"
CODE_DB = "hg38"  # codes are computed on this assembly and used for every assembly

BAYESDEL_PP3 = 0.16
SPLICEAI_PP3 = 0.2
SPLICEAI_LISTED = 0.02  # spliceAIindels.bb keeps only delta scores >= 0.02
NOT_ASSESSED = "Not assessed (splicing)"

# NP_000537.3:p.Ser392del
NP_ID_RE = re.compile(r'^NP_000537\.3:p\.([A-Z][a-z]{2})(\d+)del$')
# Func_Detail, e.g. NM_000546:c.1174_1176delTCA:p.S392del:g.7572933_7572935delTGA[...]
FUNC_DETAIL_RE = re.compile(r'^NM_000546(?:\.\d+)?:(c\.[^:\[]+):(p\.[^:\[]+)')
DEL_C_RE = re.compile(r'^c\.(\d+)_(\d+)del[ACGT]*$')
DEL_P1_RE = re.compile(r'^p\.([A-Z])(\d+)del$')

CSPEC_RULE = (
    "PP3: BayesDel score &ge; 0.16, or SpliceAI &ge; 0.2 (predicted splice effect). "
    "BP4: BayesDel score &lt; 0.16 AND no predicted splicing impact (SpliceAI &lt; 0.2).")
SOURCE = ("CSpec GN009 v2.4 PP3/BP4, single amino acid in-frame deletions; BayesDel from "
          "the VCEP's single-aa BayesDel spreadsheet")

AUTOSQL = """table TP53BioinformaticDel
"TP53 VCEP PP3/BP4 codes for single amino acid in-frame deletions (CSpec GN009 v2.4)"
   (
   string chrom;        "Reference sequence chromosome or scaffold"
   uint   chromStart;   "Start position in chromosome"
   uint   chromEnd;     "End position in chromosome"
   string name;         "Protein change (HGVS p.)"
   uint   score;        "Not used, all 0"
   char[1] strand;      "Not used, all ."
   uint   thickStart;   "Same as chromStart"
   uint   thickEnd;     "Same as chromEnd"
   uint   reserved;     "RGB color"
   int    blockCount;   "Number of blocks, 2 if the codon spans an exon junction"
   int[blockCount] blockSizes;  "Block sizes"
   int[blockCount] chromStarts; "Block starts relative to chromStart"
   string acmgCode;     "ACMG code|PP3, BP4 or Not assessed (splicing)"
   string points;       "Points"
   string hgvsc;        "cDNA change (HGVS c.)"
   string bayesDel;     "BayesDel (no AF)|VCEP single-aa BayesDel sheet"
   string spliceAI;     "Max SpliceAI delta|Illumina precomputed scores"
   string splicePP3Flag; "Splicing PP3|SpliceAI >= 0.2"
   lstring _mouseOver;  "HTML mouseover"
   )
"""


def drop_reason(hgvsp):
    """Why a ClinVar-named row is not a single amino acid deletion."""
    if not hgvsp:
        return "no protein change in Func_Detail"
    if "delins" in hgvsp:
        return "delins"
    if "_" in hgvsp:
        return "more than one amino acid deleted"
    return "not a deletion"


def residue_deleted(seq, c_start, c_end):
    """Residue number (1-based) whose loss gives the same protein as deleting
    c.c_start_c_end, the most C-terminal one if several do; None if the deletion does
    anything other than remove one residue."""
    cds = seq['cds']
    mutant = lib.translate(cds[:c_start - 1] + cds[c_end:])
    ref = seq['protein']
    hits = [i for i in range(len(ref) - 1) if ref[:i] + ref[i + 1:] == mutant]
    return hits[-1] + 1 if hits else None


def load_deletions(src_xlsx, seq):
    """Read the sheet. Returns (kept, dropped): one dict per single amino acid deletion,
    and (row ID, protein change, reason) for every other row. seq is the transcript from
    lib.get_transcript_sequence, used to translate ClinVar-named deletions that VICTOR
    writes as a delins."""
    wb = openpyxl.load_workbook(src_xlsx, data_only=True)
    ws = wb["VICTOR.ann.del"]
    kept = []
    dropped = []
    for row in ws.iter_rows(min_row=2, values_only=True):
        if not row or row[0] is None:
            continue
        ident = str(row[2])
        detail = FUNC_DETAIL_RE.match(str(row[10] or ""))
        victor_p = None
        m = NP_ID_RE.match(ident)
        if m:
            aa = lib.THREE_TO_ONE[m.group(1)]
            codon = int(m.group(2))
        else:
            hgvsp = detail.group(2) if detail else ""
            m = DEL_P1_RE.match(hgvsp)
            if m:
                aa = m.group(1)
                codon = int(m.group(2))
            else:
                c_del = DEL_C_RE.match(detail.group(1)) if detail else None
                codon = None
                if c_del:
                    codon = residue_deleted(seq, int(c_del.group(1)), int(c_del.group(2)))
                if codon is None:
                    dropped.append((ident, hgvsp, drop_reason(hgvsp)))
                    continue
                aa = seq['protein'][codon - 1]
                victor_p = hgvsp
        kept.append({
            'ident': ident,
            'hg19_pos': int(row[1]),
            'ref': str(row[3]),
            'alt': str(row[4]),
            'bayesdel': float(row[7]),
            'bayesdel_text': str(row[7]),
            'aa': aa,
            'codon': codon,
            'hgvsp': "p.{}{}del".format(lib.ONE_TO_THREE[aa], codon),
            'detail_c': detail.group(1) if detail else "",
            'victor_p': victor_p,
        })
    return kept, dropped


def genomic_sequence(db, chrom, start, end):
    """Plus-strand genome sequence of chrom:start-end (0-based, half-open), upper case."""
    out = subprocess.check_output(
        ["/cluster/bin/x86_64/twoBitToFa", "/gbdb/{0}/{0}.2bit".format(db), "stdout",
         "-seq=" + chrom, "-start={}".format(start), "-end={}".format(end)], text=True)
    return "".join(line.strip() for line in out.splitlines()
                   if not line.startswith(">")).upper()


def place_deletions(dels, db):
    """Add d[db] = {'blocks': [(start, end), ...], 'vcf': (POS, REF, ALT) or None} and
    d['split'], d['exons'] (transcript exon numbers of a split codon), d['hgvsc'] to every
    deletion. Returns the transcript info. Each deleted residue is checked against the
    NP_000537.3 sequence, and on hg19 each contiguous deletion against the sheet."""
    seq = lib.get_transcript_sequence(db)
    tx = seq['tx']
    span_start = tx['txStart'] - 1
    genome = genomic_sequence(db, tx['chrom'], span_start, tx['txEnd'])
    n_exons = len(tx['exonStarts'])
    for d in dels:
        if seq['protein'][d['codon'] - 1] != d['aa']:
            raise ValueError("{}: residue {} is {} on {}, not {}".format(
                d['ident'], d['codon'], seq['protein'][d['codon'] - 1], db, d['aa']))
        del_len = len(d['ref']) - len(d['alt'])
        segs = lib.aa_codon_genomic(d['codon'], tx)
        if len(segs) > 1:
            # The sheet writes these as one deletion through the intron; show the codon.
            if del_len == 3:
                raise ValueError("{}: split codon written as a 3-nt deletion".format(
                    d['ident']))
            d['split'] = True
            d['hgvsc'] = "c.{}_{}del".format(3 * d['codon'] - 2, 3 * d['codon'])
            d['exons'] = sorted(n_exons - ex + 1 if tx['strand'] == '-' else ex
                                for _s, _e, ex in segs)
            d[db] = {'blocks': sorted((s, e) for s, e, _ex in segs), 'vcf': None}
            continue
        m = DEL_C_RE.match(d['detail_c'])
        if not m or int(m.group(2)) - int(m.group(1)) != 2 or del_len != 3:
            raise ValueError("{}: not a 3-nt deletion: {} {}>{}".format(
                d['ident'], d['detail_c'], d['ref'], d['alt']))
        c_start, c_end = int(m.group(1)), int(m.group(2))
        gpos = [seq['pos'][seq['cds0'] + c - 1] for c in range(c_start, c_end + 1)]
        start, end = min(gpos), max(gpos) + 1
        if end - start != 3:
            raise ValueError("{}: {} is not contiguous on {}".format(
                d['ident'], d['detail_c'], db))
        pad = genome[start - 1 - span_start]
        vcf = (start, pad + genome[start - span_start:end - span_start], pad)
        if db == 'hg19' and vcf != (d['hg19_pos'], d['ref'], d['alt']):
            raise ValueError("{}: hg19 {} differs from the sheet's {}".format(
                d['ident'], vcf, (d['hg19_pos'], d['ref'], d['alt'])))
        d['split'] = False
        d['exons'] = None
        d['hgvsc'] = "c.{}_{}del".format(c_start, c_end)
        d[db] = {'blocks': [(start, end)], 'vcf': vcf}
    return tx


def load_spliceai(db, tx):
    """{(chromStart, 'REF>ALT'): (max delta, delta type)} from the TP53 records of
    spliceAIindels.bb in the transcript span. The bigBed has one record per delta type
    with a score >= 0.02, at chromStart = VCF POS - 1, named REF>ALT (VCF alleles)."""
    out = subprocess.check_output(
        ["bigBedToBed", "-chrom=" + tx['chrom'], "-start={}".format(tx['txStart']),
         "-end={}".format(tx['txEnd']), SPLICEAI_BB.format(db=db), "stdout"], text=True)
    best = {}
    for line in out.splitlines():
        f = line.split("\t")
        if f[12] != lib.GENE:
            continue
        key = (int(f[1]), f[3])
        score = float(f[9])
        if key not in best or score > best[key][0]:
            best[key] = (score, f[10])
    return best


def spliceai_for(d, db, spliceai):
    """(max delta, type) of a contiguous deletion on db; (None, None) if not listed."""
    pos, ref, alt = d[db]['vcf']
    return spliceai.get((pos - 1, ref + ">" + alt), (None, None))


def classify(d):
    """CSpec PP3/BP4 code for a single amino acid in-frame deletion.
    Returns (code, splicing PP3 met)."""
    splice_effect = d['spliceai'] is not None and d['spliceai'] >= SPLICEAI_PP3
    if d['bayesdel'] >= BAYESDEL_PP3:
        return 'PP3', splice_effect
    if d['split']:
        return NOT_ASSESSED, False
    if splice_effect:
        return 'PP3', True
    return 'BP4', False


def points_text(code):
    pts = lib.code_points(code)
    return "{:+d}".format(pts) if pts else "0"


def spliceai_field(d):
    if d['split']:
        return "Not available"
    if d['spliceai'] is None:
        return "<{}".format(SPLICEAI_LISTED)
    return "{:.2f}".format(d['spliceai'])


def mouseover(d):
    code = d['code']
    if code == NOT_ASSESSED:
        code_line = "{}, no points".format(code)
    else:
        code_line = "{} ({})".format(code, points_text(code))
    if d['split']:
        splice_line = "not available"
        note = ("Codon {} is split between exons {} and {}, so this deletion is not a single "
                "3-base genomic deletion and SpliceAI cannot score it. ").format(
                    d['codon'], d['exons'][0], d['exons'][1])
        if code == 'PP3':
            note += "PP3 applies from BayesDel alone."
        else:
            note += "BP4 needs SpliceAI &lt; 0.2, so it cannot be assessed."
    else:
        if d['spliceai'] is None:
            splice_line = "&lt; {}".format(SPLICEAI_LISTED)
        else:
            splice_line = "{:.2f} ({})".format(d['spliceai'], d['sa_type'].replace('_', ' '))
        splice_line += ", Illumina precomputed SpliceAI"
        note = ""
        if d['splice_pp3'] and d['bayesdel'] < BAYESDEL_PP3:
            note = ("BayesDel is below 0.16, but SpliceAI predicts a splice effect, "
                    "so PP3 applies (not BP4).")
        elif d['splice_pp3']:
            note = "SpliceAI also predicts a splice effect. PP3 is applied once."
    if d['victor_p']:
        note = ("The VCEP sheet lists this ClinVar variant as a delins ({}), but it deletes "
                "only one amino acid, {}{}. {}").format(
                    d['victor_p'], lib.ONE_TO_THREE[d['aa']], d['codon'], note).strip()
    lines = [
        "<b>In Silico Predictors: single amino acid in-frame deletion</b>",
        "<b>Variant:</b> {} ({})".format(d['hgvsc'], d['hgvsp']),
        "<b>ACMG code:</b> " + code_line,
        "<b>BayesDel (no AF):</b> " + d['bayesdel_text'],
        "<b>SpliceAI max delta:</b> " + splice_line,
    ]
    if note:
        lines.append("<b>Note:</b> " + note)
    lines.append("<b>CSpec rule:</b> " + CSPEC_RULE)
    lines.append("<b>Source:</b> " + SOURCE)
    return lib.html_ascii_safe("<br>".join(lines))


def bed_line(d, db, chrom):
    blocks = d[db]['blocks']
    start, end = blocks[0][0], blocks[-1][1]
    return "\t".join([
        chrom, str(start), str(end),
        d['hgvsp'], "0", ".",
        str(start), str(end),
        lib.code_color(d['code']),
        str(len(blocks)),
        ",".join(str(e - s) for s, e in blocks) + ",",
        ",".join(str(s - start) for s, _e in blocks) + ",",
        d['code'], points_text(d['code']),
        d['hgvsc'],
        d['bayesdel_text'],
        spliceai_field(d),
        "Yes" if d['splice_pp3'] else "No",
        mouseover(d),
    ])


def assign_codes(dels, dbs):
    """SpliceAI and code for every deletion from CODE_DB; other assemblies' scores are
    compared with it and differences printed."""
    spliceai = {}
    for db in sorted(set(dbs) | {CODE_DB}):
        tx = place_deletions(dels, db)
        spliceai[db] = load_spliceai(db, tx)
    for d in dels:
        d['spliceai'], d['sa_type'] = (None, None)
        if not d['split']:
            d['spliceai'], d['sa_type'] = spliceai_for(d, CODE_DB, spliceai[CODE_DB])
        d['code'], d['splice_pp3'] = classify(d)
    for db in sorted(set(dbs) - {CODE_DB}):
        diffs = []
        for d in dels:
            if d['split']:
                continue
            other = spliceai_for(d, db, spliceai[db])[0]
            if other != d['spliceai']:
                diffs.append((d['hgvsp'], d['spliceai'], other))
        print("  SpliceAI {} vs {}: {} differences".format(db, CODE_DB, len(diffs)))
        for diff in diffs:
            print("    {}: {} {}, {} {}".format(diff[0], CODE_DB, diff[1], db, diff[2]))


def write_track(dels, db, outdir):
    chrom = lib.get_transcript_info(db)['chrom']
    as_file = os.path.join(outdir, "TP53BioinformaticDel.as")
    lib.write_autosql(as_file, AUTOSQL)
    bed = os.path.join(outdir, "TP53BioinformaticDel_{}.bed".format(db))
    with open(bed, 'w') as f:
        f.write("\n".join(bed_line(d, db, chrom) for d in dels) + "\n")
    lib.run_sort_bed(bed)
    bb = os.path.join(outdir, "TP53BioinformaticDel{}.bb".format(db.capitalize()))
    subprocess.run(["bedToBigBed", "-as=" + as_file, "-type=bed12+7", "-tab",
                    "-extraIndex=name,hgvsc", bed, lib.chrom_sizes_path(db), bb], check=True)
    print("  {}: {} items, wrote {}".format(db, len(dels), bb))


def build(dbs, outdir, src_xlsx):
    os.makedirs(outdir, exist_ok=True)
    dels, dropped = load_deletions(src_xlsx, lib.get_transcript_sequence(CODE_DB))
    print("  {} single amino acid deletions kept, {} rows dropped".format(
        len(dels), len(dropped)))
    for reason, n in sorted(collections.Counter(r for _i, _p, r in dropped).items()):
        print("    dropped, {}: {}".format(reason, n))
    for ident, hgvsp, reason in dropped:
        print("      {} {} ({})".format(ident, hgvsp, reason))
    assign_codes(dels, dbs)
    print("  Codes: {}".format(dict(collections.Counter(d['code'] for d in dels))))
    print("  PP3 from SpliceAI only: {}".format(
        ", ".join("{} ({:.2f})".format(d['hgvsp'], d['spliceai']) for d in dels
                  if d['splice_pp3'] and d['bayesdel'] < BAYESDEL_PP3)))
    print("  Split codons: {}".format(
        ", ".join("{} {}".format(d['hgvsp'], d['code']) for d in dels if d['split'])))
    for db in dbs:
        write_track(dels, db, outdir)


def main():
    p = argparse.ArgumentParser(description=__doc__,
                                formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('-o', '--output-dir', default=DEFAULT_OUTDIR)
    p.add_argument('--db', action='append', help='hg38 or hg19 (repeat). Default hg38.')
    p.add_argument('--src', default=DEFAULT_SRC)
    args = p.parse_args()
    dbs = args.db if args.db else ['hg38']
    build(dbs, args.output_dir, args.src)


if __name__ == "__main__":
    main()
