#!/usr/bin/env python3
"""
TP53 PVS1 Variants track (VCEP QC item 9.1, RM #37399).

One item per predicted null variant in the coding sequence of NM_000546.6, with the
PVS1 strength from the TP53 VCEP PVS1 flowchart (CSpec GN009 v2.4 attachment
"PVS1-Flowchart.pdf"). Replaces the November 2026 nonsense/frameshift prototype.

Variants:
  - nonsense SNVs: every single-base change that turns a sense codon into a stop codon
  - start-loss SNVs: every single-base change at c.1-c.3
  - every 1-nt and 2-nt deletion and duplication of coding bases (c.1-c.1182, stop
    codon included) that changes the protein

HGVS c. names follow the 3' rule on the genomic sequence in transcript orientation, so
a shift can run from the end of an exon into the intron but never across an exon/exon
junction. An event whose 3'-most description is intronic is a splice-site variant and
is left out: deleting the G at the end of exon 4 is c.375+1del, not c.375del (ClinVar
uses the same names). Also left out: 2-nt events whose two bases are in different exons
(not one genomic event) and events that leave the protein unchanged. Events that give
the same genomic sequence are merged under their 3'-most description.

The protein change comes from translating the mutant CDS and 3'UTR, assuming normal
splicing. PVS1 strength by where the new stop codon falls (flowchart):
  stop codon at p.2-p.350               PVS1           predicted NMD
  stop codon at p.Lys351-p.Ala355       PVS1_Strong    not NMD, >10% of protein removed
  stop codon at p.Gly356-p.Asp393       PVS1_Moderate  not NMD, <10% removed
  past the natural stop codon, or none  PVS1_Moderate  stop codon read-through
  start codon lost                      PVS1           "PVS1 may be applied"
A frameshift whose first changed codon is a stop codon is classed by that stop codon.

Both assemblies are built from their own copy of the transcript (no liftOver).

Usage: tp53PVS1Variants.py [-o outdir] [--db hg38 --db hg19]
"""

import argparse
import os
import subprocess
import sys
from collections import Counter

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import tp53FuncLib as lib

DEFAULT_OUTDIR = "/hive/users/lrnassar/claude/RM37399/pvs1Variants"
TWOBITTOFA = "/cluster/bin/x86_64/twoBitToFa"
FLANK = 50  # genomic bases fetched beyond each end of the transcript
COMPLEMENT = {'A': 'T', 'C': 'G', 'G': 'C', 'T': 'A', 'N': 'N'}

NMD_LAST = 350        # last codon of the NMD zone (stop codon upstream of p.Lys351)
STRONG_LAST = 355     # p.Lys351-p.Ala355: PVS1_Strong
NATURAL_STOP = 394    # NP_000537.3 has 393 amino acids

CHANGE_TEXT = {('snv', 1): "single-nucleotide substitution",
               ('del', 1): "1-nt deletion", ('del', 2): "2-nt deletion",
               ('dup', 1): "1-nt duplication", ('dup', 2): "2-nt duplication"}

NOT_NMD = ("Not predicted to undergo NMD (stop codon in exon 11 or in the 3'-most 50 nt "
           "of exon 10)")
CAVEATS = ("Splice effects, RNA evidence and clinical data can change the final PVS1 "
           "strength.<br>PS3 should not be applied at any strength if PVS1 is applied at "
           "full strength. PP3 should not be used in combination with PVS1.")

AUTOSQL = """table TP53PVS1Variants
"TP53 nonsense, frameshift, start-loss and read-through variants with their PVS1 strength"
   (
   string chrom;       "Reference sequence chromosome"
   uint   chromStart;  "Start position in chromosome"
   uint   chromEnd;    "End position in chromosome"
   string name;        "HGVS c. (NM_000546.6)"
   uint   score;       "Not used, all 0"
   char[1] strand;     "Not used, all ."
   uint   thickStart;  "Same as chromStart"
   uint   thickEnd;    "Same as chromEnd"
   uint   reserved;    "RGB color by PVS1 strength"
   string hgvsP;       "HGVS p. (NP_000537.3)"
   string pShort;      "HGVS p., one-letter"
   string varType;     "Variant type"
   string acmgCode;    "PVS1 strength|From the VCEP PVS1 flowchart"
   string points;      "Points"
   uint   stopCodon;   "New stop codon|Mutant protein codon, 0 = none"
   lstring _mouseOver; "Mouseover text"
   )
"""


def gene_sequence(db, tx):
    """Genomic sequence of the transcript plus FLANK bases on each side, in transcript
    orientation, and the genomic position of each base."""
    start = tx['txStart'] - FLANK
    end = tx['txEnd'] + FLANK
    out = subprocess.check_output(
        [TWOBITTOFA, "-seq=" + tx['chrom'], "-start={}".format(start),
         "-end={}".format(end), "/gbdb/{}/{}.2bit".format(db, db), "stdout"], text=True)
    seq = "".join(line.strip() for line in out.splitlines()
                  if not line.startswith(">")).upper()
    assert len(seq) == end - start, "{}: short sequence from twoBitToFa".format(db)
    gpos = list(range(start, end))
    if tx['strand'] == '-':
        seq = "".join(COMPLEMENT[b] for b in reversed(seq))
        gpos = gpos[::-1]
    return seq, gpos


def make_labeler(exonic, cds0, cds1):
    """Return a function giving the HGVS c. position (without 'c.') of a gene-sequence
    index: 123, -28, *5, 375+1 or 376-2."""
    n = len(exonic)
    prev_ex = [-1] * n
    next_ex = [-1] * n
    last = -1
    for i in range(n):
        if exonic[i] >= 0:
            last = i
        prev_ex[i] = last
    last = -1
    for i in range(n - 1, -1, -1):
        if exonic[i] >= 0:
            last = i
        next_ex[i] = last

    def mrna_label(m):
        if m < cds0:
            return "-{}".format(cds0 - m)
        if m >= cds1:
            return "*{}".format(m - cds1 + 1)
        return str(m - cds0 + 1)

    def label(i):
        if exonic[i] >= 0:
            return mrna_label(exonic[i])
        d5 = i - prev_ex[i]
        d3 = next_ex[i] - i
        if prev_ex[i] >= 0 and (next_ex[i] < 0 or d5 <= d3):
            return "{}+{}".format(mrna_label(exonic[prev_ex[i]]), d5)
        return "{}-{}".format(mrna_label(exonic[next_ex[i]]), d3)
    return label


def protein_change(ref_prot, mut_prot):
    """Compare the mutant protein with the reference. Returns None if unchanged, else
    (kind, hgvsP, pShort, stop) with kind 'start', 'ext', 'stop' or 'fs' and stop the
    position of the new stop codon in the mutant protein (0 if none or not assessed)."""
    if mut_prot == ref_prot:
        return None
    i = 0
    while i < len(ref_prot) and i < len(mut_prot) and ref_prot[i] == mut_prot[i]:
        i += 1
    if i == 0:
        return ('start', "p.Met1?", "p.M1?", 0)
    pos = i + 1
    stop = len(mut_prot) if mut_prot.endswith('*') else 0
    ref_aa = ref_prot[i]
    new_aa = mut_prot[i]
    three = lib.ONE_TO_THREE
    if ref_aa == '*':
        # HGVS extension: the number is the new stop position minus the old one
        ext = str(stop - len(ref_prot)) if stop else "?"
        return ('ext', "p.Ter{}{}extTer{}".format(pos, three[new_aa], ext),
                "p.*{}{}ext*{}".format(pos, new_aa, ext), stop)
    if new_aa == '*':
        return ('stop', "p.{}{}Ter".format(three[ref_aa], pos),
                "p.{}{}*".format(ref_aa, pos), pos)
    # HGVS frameshift: the number counts the first changed amino acid as 1
    fs = str(stop - pos + 1) if stop else "?"
    return ('fs', "p.{}{}{}fsTer{}".format(three[ref_aa], pos, three[new_aa], fs),
            "p.{}{}{}fs*{}".format(ref_aa, pos, new_aa, fs), stop)


def pvs1_call(var_type, stop):
    """PVS1 code and flowchart reason for a variant type and new stop codon position."""
    if var_type == "Start loss":
        return "PVS1", "PVS1 may be applied to initiation codon variants"
    what = "nonsense" if var_type == "Nonsense" else "frameshift-induced premature stop codon"
    if var_type != "Read-through" and 2 <= stop <= NMD_LAST:
        return "PVS1", "Predicted to undergo NMD: {} upstream of p.Lys351".format(what)
    if var_type != "Read-through" and NMD_LAST < stop <= STRONG_LAST:
        return "PVS1_Strong", ("{}. The stop codon is in p.Lys351-p.Ala355, so the variant "
                               "removes more than 10% of the protein".format(NOT_NMD))
    if var_type != "Read-through" and STRONG_LAST < stop < NATURAL_STOP:
        return "PVS1_Moderate", ("{}. The stop codon is in p.Gly356-p.Asp393, so the "
                                 "variant removes less than 10% of the protein, in a region "
                                 "whose role in protein function is unknown".format(NOT_NMD))
    if stop == 0:
        return "PVS1_Moderate", ("The frameshift reads through the natural stop codon and "
                                 "finds no new stop codon before the end of the mRNA (stop "
                                 "codon read-through)")
    assert stop > NATURAL_STOP, "unexpected stop codon position {}".format(stop)
    return "PVS1_Moderate", ("Frameshift-induced stop codon downstream of the natural stop "
                             "codon (stop codon read-through)")


def mouseover(name, hgvs_p, var_type, change, stop, code, points, reason):
    if var_type == "Start loss":
        stop_txt = "not assessed (the start codon is lost)"
    elif stop == 0:
        stop_txt = "none before the end of the mRNA"
    elif stop > NATURAL_STOP:
        stop_txt = ("codon {} of the mutant protein, past the natural stop codon "
                    "(p.{})".format(stop, NATURAL_STOP))
    else:
        stop_txt = "codon {} of the mutant protein".format(stop)
    return lib.html_ascii_safe(
        "<b>Variant:</b> {}:{} ({})"
        "<br><b>Type:</b> {} ({})"
        "<br><b>New stop codon:</b> {}"
        "<br><b>PVS1 strength:</b> {} ({} points)"
        "<br><b>Flowchart reason:</b> {}."
        "<br>{}".format(lib.TRANSCRIPT, name.replace(">", "&gt;"), hgvs_p, var_type, change,
                        stop_txt, code, points, reason, CAVEATS))


def make_row(chrom, g_start, g_end, name, kind, size, pc):
    """BED fields for one variant; pc is the protein_change() result."""
    pkind, hgvs_p, p_short, stop = pc
    if pkind == 'start':
        var_type = "Start loss"
    elif pkind == 'ext':
        var_type = "Read-through"
    elif kind == 'snv':
        var_type = "Nonsense"
    else:
        var_type = "Frameshift"
    code, reason = pvs1_call(var_type, stop)
    code = lib.display_code(code)
    points = "+{}".format(lib.code_points(code))
    return [chrom, str(g_start), str(g_end), name, "0", ".", str(g_start), str(g_end),
            lib.code_color(code), hgvs_p, p_short, var_type, code, points, str(stop),
            mouseover(name, hgvs_p, var_type, CHANGE_TEXT[(kind, size)], stop, code,
                      points, reason)]


def build_rows(db):
    """Return (rows, report) for one assembly."""
    s = lib.get_transcript_sequence(db)
    tx, mrna, cds0, cds1 = s['tx'], s['mrna'], s['cds0'], s['cds1']
    ref_prot = s['protein']
    assert len(ref_prot) == NATURAL_STOP, "{}: protein is not 393 aa".format(db)
    chrom = tx['chrom']
    gseq, gpos = gene_sequence(db, tx)
    g_index = {g: i for i, g in enumerate(gpos)}
    gidx = [g_index[g] for g in s['pos']]      # mRNA index -> gene-sequence index
    exonic = [-1] * len(gseq)                  # gene-sequence index -> mRNA index
    for m, i in enumerate(gidx):
        exonic[i] = m
        assert gseq[i] == mrna[m], "{}: genome and mRNA differ at {}".format(db, gpos[i])
    label = make_labeler(exonic, cds0, cds1)
    ncds = cds1 - cds0                         # 1182, stop codon included
    rows = []
    report = {'intronic': [], 'unchanged': [], 'junction': 0, 'merged': 0}

    # SNVs: nonsense in sense codons, and anything at the start codon
    for c in range(1, ncds - 3 + 1):
        m = cds0 + c - 1
        codon_start = cds0 + (c - 1) // 3 * 3
        for alt in "ACGT":
            if alt == mrna[m]:
                continue
            mut = mrna[:m] + alt + mrna[m + 1:]
            if c > 3 and lib.CODON_TABLE[mut[codon_start:codon_start + 3]] != '*':
                continue
            pc = protein_change(ref_prot, lib.translate(mut[cds0:]))
            name = "c.{}{}>{}".format(c, mrna[m], alt)
            rows.append(make_row(chrom, s['pos'][m], s['pos'][m] + 1, name, 'snv', 1, pc))

    # 1-nt and 2-nt deletions and duplications of coding bases
    for size in (1, 2):
        for kind in ("del", "dup"):
            seen = set()
            for c in range(1, ncds - size + 2):
                m = cds0 + c - 1
                i = gidx[m]
                if any(gidx[m + j] != i + j for j in range(size)):
                    report['junction'] += 1   # bases in two exons: not one genomic event
                    continue
                norm = i
                while gseq[norm] == gseq[norm + size]:
                    norm += 1
                if norm in seen:
                    report['merged'] += 1
                    continue
                seen.add(norm)
                if size == 1:
                    name = "c.{}{}".format(label(norm), kind)
                else:
                    name = "c.{}_{}{}".format(label(norm), label(norm + size - 1), kind)
                if any(exonic[j] < 0 for j in range(norm, norm + size)):
                    report['intronic'].append(name)
                    continue
                if kind == "del":
                    mut = mrna[:m] + mrna[m + size:]
                else:
                    mut = mrna[:m + size] + mrna[m:m + size] + mrna[m + size:]
                m2 = exonic[norm]
                if kind == "del":
                    assert mut == mrna[:m2] + mrna[m2 + size:], name
                else:
                    assert mut == mrna[:m2 + size] + mrna[m2:m2 + size] + mrna[m2 + size:], \
                        name
                if mut.endswith(mrna[cds0:]):
                    # The event sits just 5' of an intact coding sequence (c.1dup, c.1_2dup):
                    # the original ATG is still there, so the protein is unchanged
                    pc = None
                else:
                    pc = protein_change(ref_prot, lib.translate(mut[cds0:]))
                if pc is None:
                    report['unchanged'].append(name)
                    continue
                span = [gpos[j] for j in range(norm, norm + size)]
                rows.append(make_row(chrom, min(span), max(span) + 1, name, kind, size, pc))
    names = [r[3] for r in rows]
    assert len(names) == len(set(names)), "{}: duplicate item names".format(db)
    return rows, report


def build(db, outdir):
    print("=== {} ===".format(db))
    rows, report = build_rows(db)
    os.makedirs(outdir, exist_ok=True)
    as_file = os.path.join(outdir, "TP53PVS1Variants.as")
    lib.write_autosql(as_file, AUTOSQL)
    bed = os.path.join(outdir, "TP53PVS1Variants_{}.bed".format(db))
    with open(bed, "w") as fh:
        for r in rows:
            fh.write("\t".join(r) + "\n")
    lib.run_sort_bed(bed)
    bb = os.path.join(outdir, "TP53PVS1Variants{}.bb".format(db.capitalize()))
    subprocess.run(["bedToBigBed", "-type=bed9+7", "-as=" + as_file, "-tab",
                    "-extraIndex=name,hgvsP,pShort", bed, lib.chrom_sizes_path(db), bb],
                   check=True)
    print("  {} items written to {}".format(len(rows), bb))
    for (var_type, code), n in sorted(Counter((r[11], r[12]) for r in rows).items()):
        print("    {:<13} {:<14} {:>5}".format(var_type, code, n))
    print("  Left out: {} events with an intronic HGVS name: {}".format(
        len(report['intronic']), " ".join(report['intronic'])))
    print("  Left out: {} events that leave the protein unchanged: {}".format(
        len(report['unchanged']), " ".join(report['unchanged'])))
    print("  Left out: {} 2-nt events whose bases are in two exons".format(
        report['junction']))
    print("  Merged: {} events identical to a more 3' one".format(report['merged']))


def main():
    p = argparse.ArgumentParser(description=__doc__,
                                formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('-o', '--output-dir', default=DEFAULT_OUTDIR)
    p.add_argument('--db', action='append', help='hg38 or hg19 (repeat). Default: both.')
    args = p.parse_args()
    for db in args.db or ['hg38', 'hg19']:
        build(db, args.output_dir)


if __name__ == "__main__":
    main()
