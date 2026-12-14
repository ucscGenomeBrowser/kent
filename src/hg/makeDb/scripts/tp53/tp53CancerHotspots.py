#!/usr/bin/env python3
"""
TP53 VCEP PM1 track: one item for every missense change that meets PM1.

CSpec GN009 v2.4 PM1 (registry text):
    PM1:            missense variants within codons 175, 245, 248, 249, 273, 282, or germline
                    missense variants seen in cancerhotspots.org (v2) with >= 10 somatic
                    occurrences for the same amino acid change
    PM1_Supporting: 2-9 somatic occurrences for the same amino acid change

Items: all 19 missense changes at each of the six hotspot codons (PM1), plus every other
cancerhotspots.org missense change with 2 or more occurrences (>= 10 PM1, 2-9 PM1_Supporting).
The code comes from tp53FuncLib.pm1_code_and_points(), which the Provisional track also uses,
so the two tracks cannot disagree. Changes that do not meet PM1 are not drawn.

Counts come from the cancerhotspots.org v2 single-residue snapshot (cancerhotspots_single.json,
shared with the Provisional track). The snapshot date is kept next to it in
cancerhotspots_single.date. --refresh compares the snapshot with the live API and replaces it
(and the date) only when the content changed.
"""

import argparse
import datetime
import json
import os
import subprocess
import sys
import urllib.request
from collections import Counter

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import tp53FuncLib as lib

DEFAULT_OUTDIR = "/hive/users/lrnassar/claude/RM37399/cancerHotspots"
API_URL = "https://www.cancerhotspots.org/api/hotspots/single"
AMINO_ACIDS = "ACDEFGHIKLMNPQRSTVWY"
RULE_CODON = "Hotspot codon"
RULE_COUNT = "cancerhotspots.org count"
N_CINDEX = 3    # a protein change comes from at most 3 single-nucleotide changes

AUTOSQL = """table TP53CancerHotspots
"TP53 missense changes that meet PM1 under the TP53 VCEP CSpec (NM_000546.6)"
   (
   string chrom;          "Reference sequence chromosome or scaffold"
   uint   chromStart;     "Start position in chromosome"
   uint   chromEnd;       "End position in chromosome"
   string name;           "Protein change, one-letter (e.g. R175H)"
   uint   score;          "Not used, all 0"
   char[1] strand;        "Not used, all ."
   uint   thickStart;     "Same as chromStart"
   uint   thickEnd;       "Same as chromEnd"
   uint   reserved;       "RGB color"
   string acmgCode;       "PM1 code|PM1 or PM1_Supporting"
   string points;         "Points"
   string pm1Rule;        "PM1 rule met|Hotspot codon or cancerhotspots.org count"
   string hgvsP;          "Protein change|NP_000537.3"
   lstring hgvsC;         "c. change|Single-nucleotide changes, Table S2"
   uint   somaticCount;   "cancerhotspots.org count|Somatic occurrences of this change"
   uint   residueTotal;   "Residue total|All changes at this residue"
   lstring residueChanges; "Changes at this residue|cancerhotspots.org counts"
   string _cIndex1;       "Search key: c. change 1"
   string _cIndex2;       "Search key: c. change 2"
   string _cIndex3;       "Search key: c. change 3"
   lstring _mouseOver;    "HTML mouseover"
   )
"""


def snapshot_paths(snapshot):
    return snapshot, os.path.splitext(snapshot)[0] + ".date"


def snapshot_date(snapshot):
    """Date the snapshot content was retrieved (from the .date file next to it)."""
    _json, date_file = snapshot_paths(snapshot)
    with open(date_file) as f:
        return f.read().strip()


def tp53_entries(data):
    """TP53 entries in a stable order, for comparing two pulls."""
    rows = [h for h in data if h.get('hugoSymbol') == lib.GENE]
    return sorted(rows, key=lambda h: json.dumps(h, sort_keys=True))


def refresh_snapshot(snapshot):
    """Pull the live API; replace the snapshot only if its content changed."""
    req = urllib.request.Request(API_URL, headers={'User-Agent': 'UCSC-kent/TP53-hub'})
    with urllib.request.urlopen(req, timeout=60) as resp:
        body = resp.read()
    live = json.loads(body)
    with open(snapshot) as f:
        old = json.load(f)
    if tp53_entries(live) == tp53_entries(old):
        print("  live API: TP53 entries identical to the snapshot of {}; snapshot kept".format(
            snapshot_date(snapshot)))
        return
    old_res = {h.get('residue'): h for h in tp53_entries(old)}
    new_res = {h.get('residue'): h for h in tp53_entries(live)}
    changed = sorted(r for r in set(old_res) | set(new_res) if old_res.get(r) != new_res.get(r))
    with open(snapshot, 'wb') as f:
        f.write(body)
    today = datetime.date.today().isoformat()
    with open(snapshot_paths(snapshot)[1], 'w') as f:
        f.write(today + "\n")
    print("  live API: TP53 content changed at {} residues ({}); snapshot replaced, dated {}"
          .format(len(changed), ", ".join(str(r) for r in changed[:20]), today))


def single_nt_changes(cds):
    """{(wt, codon, alt): [c. changes]} for every single-nucleotide missense change."""
    out = {}
    for i in range(0, len(cds) - 3, 3):
        ref = cds[i:i + 3]
        wt = lib.CODON_TABLE[ref]
        for j in range(3):
            for b in "ACGT":
                if b == ref[j]:
                    continue
                alt = lib.CODON_TABLE[ref[:j] + b + ref[j + 1:]]
                if alt not in (wt, '*'):
                    out.setdefault((wt, i // 3 + 1, alt), []).append(
                        "c.{}{}>{}".format(i + j + 1, ref[j], b))
    return out


def residue_list(wt, codon, alt, residues):
    """'T125M 16, T125R 6, T125P 3 (this change); residue total 30' for the mouseover."""
    rwt, total, changes = residues[codon]
    ordered = sorted(changes.items(), key=lambda kv: (-kv[1], kv[0]))
    parts = []
    for a, n in ordered:
        label = "{}{}{} {}".format(wt, codon, a, n)
        if a == alt:
            label += " (this change)"
        parts.append(label)
    other = total - sum(changes.values())
    text = ", ".join(parts)
    if other:
        text += "; nonsense or synonymous: {}".format(other)
    return text, total


def build_items(protein, counts, residues, s2, snt):
    """One dict per PM1 item, six hotspot codons first."""
    keys = []
    for codon in lib.PM1_HOTSPOT_CODONS:
        for alt in AMINO_ACIDS:
            if alt != protein[codon - 1]:
                keys.append((codon, alt))
    for (codon, alt) in sorted(counts):
        if codon in lib.PM1_HOTSPOT_CODONS:
            continue
        if lib.pm1_code_and_points(codon, alt, counts)[0]:
            keys.append((codon, alt))
    items = []
    for codon, alt in keys:
        wt = protein[codon - 1]
        if residues.get(codon, (wt,))[0] != wt:
            raise ValueError("cancerhotspots.org residue {}{} does not match NP_000537.3 {}{}"
                             .format(residues[codon][0], codon, wt, codon))
        code, pts = lib.pm1_code_and_points(codon, alt, counts)
        assert code and lib.code_points(code) == pts, (codon, alt, code, pts)
        key = (wt, codon, alt)
        hgvsc = s2[key]['hgvsc'] if key in s2 else []
        # Table S2 lists every single-nucleotide missense change (codon 1 excepted), so a
        # change missing from it must need two or more nucleotide changes.
        assert sorted(hgvsc) == sorted(snt.get(key, [])), (key, hgvsc, snt.get(key))
        res_text, res_total = residue_list(wt, codon, alt, residues) if codon in residues \
            else ("none listed", 0)
        items.append({
            'wt': wt, 'codon': codon, 'alt': alt,
            'name': "{}{}{}".format(wt, codon, alt),
            'hgvsP': lib.protein_change_three(wt, codon, alt),
            'code': code, 'points': "+{}".format(pts),
            'rule': RULE_CODON if codon in lib.PM1_HOTSPOT_CODONS else RULE_COUNT,
            'count': counts.get((codon, alt), 0),
            'hgvsc': hgvsc,
            'residue_text': res_text, 'residue_total': res_total,
        })
    return items


def mouseover(it, date):
    hot = ", ".join(str(c) for c in lib.PM1_HOTSPOT_CODONS)
    lines = ["<b>{} ({})</b>".format(it['code'], it['points']),
             "<b>Variant:</b> {} ({}), NP_000537.3".format(it['hgvsP'], it['name'])]
    n = it['count']
    occ = "{} somatic occurrence{}".format(n, "" if n == 1 else "s")
    if it['rule'] == RULE_CODON:
        lines.append("<b>Reason:</b> codon {} is one of the six hotspot codons in the CSpec "
                     "PM1 rule ({}); any missense change there meets PM1".format(
                         it['codon'], hot))
        lines.append("<b>cancerhotspots.org:</b> " + (
            "{} of {}".format(occ, it['hgvsP']) if n else "{} not listed".format(it['hgvsP'])))
    else:
        lines.append("<b>Reason:</b> {} of {} in cancerhotspots.org v2 (CSpec: 10 or more "
                     "for the same amino acid change, PM1; 2-9, PM1_Supporting)".format(
                         occ, it['hgvsP']))
        lines.append("PM1 counts this exact amino acid change only, not the residue total.")
    lines.append("<b>All changes at {}{}:</b> {}; residue total {}".format(
        it['wt'], it['codon'], it['residue_text'], it['residue_total']))
    if it['hgvsc']:
        lines.append("<b>c. change (Table S2):</b> " + ", ".join(it['hgvsc']))
    else:
        lines.append("<b>c. change:</b> none; needs 2 or more nucleotide changes, so not in "
                     "Table S2")
    lines.append("<b>Source:</b> CSpec GN009 v2.4 PM1; cancerhotspots.org v2 single-residue "
                 "hotspots, snapshot {}".format(date))
    return lib.html_ascii_safe("<br>".join(lines))


def generate_bed(items, tx, date):
    lines = []
    split = 0
    for it in items:
        segs = lib.aa_codon_genomic(it['codon'], tx)
        if len(segs) > 1:
            split += 1
        cidx = (it['hgvsc'] + [""] * N_CINDEX)[:N_CINDEX]
        assert len(it['hgvsc']) <= N_CINDEX, it
        hgvsc = ", ".join(it['hgvsc']) if it['hgvsc'] else \
            "None (needs 2 or more nucleotide changes)"
        mo = mouseover(it, date)
        for g_start, g_end, _ex in segs:
            lines.append("\t".join([
                tx['chrom'], str(g_start), str(g_end), it['name'], "0", ".",
                str(g_start), str(g_end), lib.code_color(it['code']),
                it['code'], it['points'], it['rule'], it['hgvsP'], hgvsc,
                str(it['count']), str(it['residue_total']), it['residue_text'],
                cidx[0], cidx[1], cidx[2], mo,
            ]))
    return lines, split


def build(db, outdir, snapshot):
    print("=== {} ===".format(db))
    os.makedirs(outdir, exist_ok=True)
    date = snapshot_date(snapshot)
    counts, residues = lib.load_cancerhotspots(snapshot)
    seq = lib.get_transcript_sequence(db)
    tx = seq['tx']
    s2 = lib.load_s2()
    items = build_items(seq['protein'], counts, residues, s2, single_nt_changes(seq['cds']))
    by_code = Counter(it['code'] for it in items)
    by_rule = Counter((it['rule'], it['code']) for it in items)
    print("  snapshot {} ({}): {} missense changes listed at {} residues".format(
        snapshot, date, len(counts), sum(1 for r in residues.values() if r[2])))
    print("  {} PM1 items: {}".format(len(items), dict(by_code)))
    for k, n in sorted(by_rule.items()):
        print("    {} / {}: {}".format(k[0], k[1], n))
    print("  items with no single-nucleotide c. change: {}".format(
        sum(1 for it in items if not it['hgvsc'])))
    bed_lines, split = generate_bed(items, tx, date)
    print("  {} BED rows ({} items on a codon split across an intron)".format(
        len(bed_lines), split))

    as_file = os.path.join(outdir, "TP53CancerHotspots.as")
    lib.write_autosql(as_file, AUTOSQL)
    bed = os.path.join(outdir, "TP53CancerHotspots_{}.bed".format(db))
    with open(bed, 'w') as f:
        f.write("\n".join(bed_lines) + "\n")
    lib.run_sort_bed(bed)
    bb = os.path.join(outdir, "TP53CancerHotspots{}.bb".format(db.capitalize()))
    subprocess.run(["bedToBigBed", "-as=" + as_file, "-type=bed9+12", "-tab",
                    "-extraIndex=name,hgvsP,_cIndex1,_cIndex2,_cIndex3",
                    bed, lib.chrom_sizes_path(db), bb], check=True)
    print("  wrote {}".format(bb))


def main():
    p = argparse.ArgumentParser(description=__doc__,
                                formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('-o', '--output-dir', default=DEFAULT_OUTDIR)
    p.add_argument('--db', action='append', help='hg38 or hg19 (repeat). Default hg38.')
    p.add_argument('--snapshot', default=lib.HOTSPOTS_JSON,
                   help='cancerhotspots.org snapshot JSON (default: %(default)s)')
    p.add_argument('--refresh', action='store_true',
                   help='compare the snapshot with the live API first; replace it only if '
                        'the TP53 content changed')
    args = p.parse_args()
    if args.refresh:
        refresh_snapshot(args.snapshot)
    dbs = args.db if args.db else ['hg38']
    for db in dbs:
        build(db, args.output_dir, args.snapshot)


if __name__ == "__main__":
    main()
