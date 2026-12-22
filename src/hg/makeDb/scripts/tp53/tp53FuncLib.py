"""
Shared helpers for the TP53 VCEP hub build scripts.

All TP53 tracks use the same canonical transcript (NM_000546.6, chr17 minus
strand, 393 aa) and share the amino-acid-to-genomic mapping logic. Centralizing
it here keeps the minus-strand handling consistent across tracks, avoiding the
off-by-one class of bugs that bit InSiGHT's PMS2 before being fixed.

Canonical transcript: NM_000546.6 / NP_000537.3 (MANE Select)
"""

import subprocess

TRANSCRIPT = "NM_000546.6"
PROTEIN = "NP_000537.3"
GENE = "TP53"


def run_sort_bed(bed):
    """Sort a BED file in place by chrom, then start."""
    subprocess.run(["sort", "-k1,1", "-k2,2n", bed, "-o", bed], check=True)


def run_liftOver(in_bed, chain, out_bed, unmapped):
    """Wrap liftOver."""
    subprocess.run(
        ["liftOver", in_bed, chain, out_bed, unmapped],
        check=True)


def get_transcript_info(db, accession=TRANSCRIPT):
    """Query hgsql ncbiRefSeq and return a dict with tx/cds/exon info."""
    query = (
        "SELECT name, chrom, strand, txStart, txEnd, cdsStart, cdsEnd, "
        "exonStarts, exonEnds FROM ncbiRefSeq WHERE name='{}'"
    ).format(accession)
    result = subprocess.check_output(
        ["hgsql", db, "-Ne", query], text=True)
    if not result.strip():
        raise ValueError("Transcript {} not found in {}.ncbiRefSeq".format(accession, db))
    fields = result.strip().split('\t')
    exon_starts = [int(x) for x in fields[7].rstrip(',').split(',')]
    exon_ends = [int(x) for x in fields[8].rstrip(',').split(',')]
    return {
        'name': fields[0],
        'chrom': fields[1],
        'strand': fields[2],
        'txStart': int(fields[3]),
        'txEnd': int(fields[4]),
        'cdsStart': int(fields[5]),
        'cdsEnd': int(fields[6]),
        'exonStarts': exon_starts,
        'exonEnds': exon_ends,
    }


def build_cds_regions(tx):
    """Return list of (start, end, exon_num) CDS segments, reversed for minus strand."""
    cds = []
    for i in range(len(tx['exonStarts'])):
        ex_start = tx['exonStarts'][i]
        ex_end = tx['exonEnds'][i]
        if ex_end <= tx['cdsStart'] or ex_start >= tx['cdsEnd']:
            continue
        cds.append((max(ex_start, tx['cdsStart']),
                    min(ex_end, tx['cdsEnd']),
                    i + 1))
    if tx['strand'] == '-':
        cds = cds[::-1]
    return cds


def aa_to_genomic(aa_start, aa_end, tx):
    """Map an AA range (1-based inclusive) to genomic segments in BED half-open.

    Returns (g_start, g_end, exon_num). exon_num counts exons in genomic order
    (1 = leftmost), so on the minus strand it is NOT the transcript exon number:
    transcript exon = number of exons + 1 - exon_num.

    Uses the +/- strand-aware implementation from InSiGHT's clinDomains
    (post-PMS2-off-by-one-fix). Do not re-derive this math.
    """
    cds = build_cds_regions(tx)
    nt_start = (aa_start - 1) * 3 + 1
    nt_end = aa_end * 3
    segments = []
    cumulative = 0
    for start, end, exon_num in cds:
        region_len = end - start
        r_nt_start = cumulative + 1
        r_nt_end = cumulative + region_len
        if r_nt_end >= nt_start and r_nt_start <= nt_end:
            ov_nt_start = max(nt_start, r_nt_start)
            ov_nt_end = min(nt_end, r_nt_end)
            off_start = ov_nt_start - r_nt_start
            off_end = ov_nt_end - r_nt_start
            if tx['strand'] == '+':
                g_start = start + off_start
                g_end = start + off_end + 1
            else:
                g_end = end - off_start
                g_start = end - off_end - 1
                if g_start > g_end:
                    g_start, g_end = g_end, g_start
            segments.append((g_start, g_end, exon_num))
        cumulative += region_len
    return segments


def aa_codon_genomic(aa_pos, tx):
    """Convenience: genomic segments covering a single codon."""
    return aa_to_genomic(aa_pos, aa_pos, tx)


def cdna_coding_to_genomic(c_pos, tx):
    """Map a CDS-relative cDNA position (1-based, c.1..c.CDSlen) to a genomic
    coord (0-based inclusive). Returns None if position is outside the CDS.
    """
    aa_pos = (c_pos - 1) // 3 + 1
    within = (c_pos - 1) % 3
    segs = aa_to_genomic(aa_pos, aa_pos, tx)
    if not segs:
        return None
    # Collapse the (up to 2) segments for a codon into 3 nucleotide positions
    # in mRNA order.
    if tx['strand'] == '+':
        nts = []
        for g_start, g_end, _ex in segs:
            for g in range(g_start, g_end):
                nts.append(g)
    else:
        # Minus strand: mRNA order is reverse of genomic order
        nts = []
        for g_start, g_end, _ex in segs:
            # This segment's mRNA order = highest-to-lowest genomic
            for g in range(g_end - 1, g_start - 1, -1):
                nts.append(g)
        # Segments on minus strand came in "reversed exon order" &#8212; confirm by
        # checking that nts is monotonically decreasing. If a codon spans an
        # intron the two segments should already be ordered correctly.
    if within >= len(nts):
        return None
    return nts[within]


def write_autosql(path, content):
    with open(path, 'w') as f:
        f.write(content)
        if not content.endswith('\n'):
            f.write('\n')


def run_bedToBigBed(bed, as_file, bb, chrom_sizes, bed_type):
    """Invoke bedToBigBed with the given type (e.g., 'bed9+5')."""
    subprocess.run(
        ["bedToBigBed", "-as=" + as_file, "-type=" + bed_type, "-tab",
         bed, chrom_sizes, bb],
        check=True)


def chrom_sizes_path(db):
    return "/cluster/data/{}/chrom.sizes".format(db)


PER_PAPER_BEDS = {
    'kato':       ("/hive/users/lrnassar/claude/RM37399/functionalAssays/kato/TP53FuncKato_hg38.bed", 10),
    'giacomelli': ("/hive/users/lrnassar/claude/RM37399/functionalAssays/giacomelli/TP53FuncGiacomelli_hg38.bed", 10),
    'kawaguchi':  ("/hive/users/lrnassar/claude/RM37399/functionalAssays/kawaguchi/TP53FuncKawaguchi_hg38.bed", 9),
    'funk':       ("/hive/users/lrnassar/claude/RM37399/functionalAssays/funk/TP53FuncFunk_hg38.bed", 10),
}


def load_per_paper_raw_scores():
    """Read the per-paper functional assay BED files and return
    {short_protein_change: {kato_pct, giac_z, kaw_state, funk_rfs}}.

    Score column index (0-based):
      kato       -> col 10  (median % WT transactivation)
      giacomelli -> col 10  (A549 etoposide Z-score)
      kawaguchi  -> col 9   (oligomer state: Tetramer / Dimer / Monomer)
      funk       -> col 10  (CRISPR RFS median)
    """
    import os
    out = {}
    for paper, (path, score_col) in PER_PAPER_BEDS.items():
        if not os.path.exists(path):
            continue
        with open(path) as f:
            for line in f:
                flds = line.rstrip("\n").split("\t")
                if len(flds) <= score_col:
                    continue
                name = flds[3]
                val = flds[score_col]
                out.setdefault(name, {})[paper] = val
    return out


def html_ascii_safe(s):
    """Encode any non-ASCII character as an HTML numeric entity (&#NNNN;).

    UCSC hgTracks renders mouseover text through a pipeline that does not
    always preserve raw UTF-8 bytes; non-ASCII characters show up as
    mojibake (e.g. em dash as 'â€"'). Converting to &#NNNN; is reliable.
    Keeps & < > " ' as literals since they are valid in the existing
    mouseover HTML (the templates already escape user-controlled data
    separately where needed).
    """
    if s is None:
        return s
    return "".join(
        ch if ord(ch) < 128 else "&#{};".format(ord(ch))
        for ch in str(s)
    )


# ---------------------------------------------------------------------------
# Inputs read by more than one track script
# ---------------------------------------------------------------------------
HUB_DIR = "/hive/users/lrnassar/claude/RM37399"
# CSpec attachment "PP3-BP4-codes.xlsx" (Supplementary Table S2)
SRC_S2 = HUB_DIR + "/tp53_downloads/bioinformatic_worksheet.xlsx"
# CSpec attachment "Functional-worksheet.xlsx" (Supplementary Table S3)
SRC_S3 = HUB_DIR + "/tp53_downloads/Functional-worksheet.xlsx"
# cancerhotspots.org v2 single-residue hotspots, snapshot written by tp53CancerHotspots.py
HOTSPOTS_JSON = HUB_DIR + "/cancerHotspots/cancerhotspots_single.json"


# ---------------------------------------------------------------------------
# Evidence code names, strengths, points and colors (CSpec GN009 v2.4)
# ---------------------------------------------------------------------------
# Default strength of each code, from the CSpec registry "defaultStrength". The VCEP
# writes a code without a suffix at its default strength (PS3, BS3, PM1) and with one
# when the strength was changed (PM2_Supporting, PS3_Moderate, BP4_Moderate).
DEFAULT_STRENGTH = {
    'PVS1': 'VeryStrong',
    'PS1': 'Strong', 'PS2': 'Strong', 'PS3': 'Strong', 'PS4': 'Strong',
    'PM1': 'Moderate', 'PM2': 'Moderate', 'PM5': 'Moderate',
    'PP1': 'Supporting', 'PP3': 'Supporting', 'PP4': 'Supporting',
    'BA1': 'StandAlone',
    'BS1': 'Strong', 'BS2': 'Strong', 'BS3': 'Strong', 'BS4': 'Strong',
    'BP4': 'Supporting', 'BP7': 'Supporting',
    # ACMG codes the current CSpec marks not applicable for TP53; older VCEP curations
    # in the Evidence Repository still carry some of them (e.g. PM6_Strong).
    'PM3': 'Moderate', 'PM4': 'Moderate', 'PM6': 'Moderate',
    'PP2': 'Supporting', 'PP5': 'Supporting',
    'BP1': 'Supporting', 'BP2': 'Supporting', 'BP3': 'Supporting', 'BP5': 'Supporting',
    'BP6': 'Supporting',
}
STRENGTH_POINTS = {'VeryStrong': 8, 'Strong': 4, 'Moderate': 2, 'Supporting': 1}
_STRENGTH_SPELLINGS = {
    'verystrong': 'VeryStrong', 'strong': 'Strong', 'moderate': 'Moderate',
    'supporting': 'Supporting', 'standalone': 'StandAlone',
}


def split_code(code):
    """Return (base, strength) for a code such as 'PS3', 'BS3_Supporting',
    'PP3_moderate' or 'PP3 (splicing)'. A code with no suffix gets its CSpec default
    strength; an unrecognized suffix (e.g. 'PVS1_N/A') gives strength None."""
    code = str(code).split(' (')[0].strip()
    base, _, suffix = code.partition('_')
    if suffix:
        strength = _STRENGTH_SPELLINGS.get(suffix.replace(' ', '').replace('_', '').lower())
    else:
        strength = DEFAULT_STRENGTH.get(base)
    return base, strength


def display_code(code):
    """Code name in the VCEP's style: no suffix at the default strength
    (PS3_Strong -> PS3, PM1_Moderate -> PM1); anything unrecognized is unchanged.
    A trailing qualifier such as ' (splicing)' or ' (RNA)' is kept."""
    code = str(code)
    qualifier = ''
    if ' (' in code:
        code, qualifier = code.split(' (', 1)
        qualifier = ' (' + qualifier
    base, strength = split_code(code)
    if base not in DEFAULT_STRENGTH or strength is None:
        return code + qualifier
    if strength == DEFAULT_STRENGTH[base]:
        return base + qualifier
    return base + '_' + strength + qualifier


def code_points(code):
    """Tavtigian points for a code, negative for benign codes. BA1 is stand-alone
    (it forces Benign rather than adding points) and returns 0, as does anything
    that is not a scored code (No evidence, Not assessed, N/A)."""
    base, strength = split_code(code)
    if base not in DEFAULT_STRENGTH or base == 'BA1' or strength not in STRENGTH_POINTS:
        return 0
    points = STRENGTH_POINTS[strength]
    return -points if base.startswith('B') else points


# Hub-wide item colors (VCEP QC item 10, RM #37399): reds for pathogenic evidence and
# classes, blues for benign, greys for VUS and for no evidence; darker means stronger.
# The colors are ColorBrewer RdBu, which stays readable with red-green color blindness
# and in grayscale. The same strength gets the same color in every track.
COLOR_P_VERY_STRONG = "103,0,13"
COLOR_P_STRONG = "178,24,43"
COLOR_P_MODERATE = "214,96,77"
COLOR_P_SUPPORTING = "244,165,130"
COLOR_VUS = "130,130,130"
COLOR_NONE = "200,200,200"
COLOR_B_SUPPORTING = "146,197,222"
COLOR_B_MODERATE = "67,147,195"
COLOR_B_STRONG = "33,102,172"
COLOR_B_STAND_ALONE = "5,48,97"

CLASS_COLORS = {
    'Pathogenic': COLOR_P_STRONG,
    'Likely pathogenic': COLOR_P_MODERATE,
    'Uncertain significance': COLOR_VUS,
    'Likely benign': COLOR_B_MODERATE,
    'Benign': COLOR_B_STRONG,
}


def code_color(code):
    """Item color for an evidence code by direction and strength. Anything that is
    not a scored code (No evidence, Not assessed, PVS1_N/A) gets COLOR_NONE."""
    base, strength = split_code(code)
    if base not in DEFAULT_STRENGTH or strength is None:
        return COLOR_NONE
    if base == 'BA1':
        return COLOR_B_STAND_ALONE
    if base.startswith('B'):
        return {'Strong': COLOR_B_STRONG, 'Moderate': COLOR_B_MODERATE,
                'Supporting': COLOR_B_SUPPORTING}.get(strength, COLOR_NONE)
    return {'VeryStrong': COLOR_P_VERY_STRONG, 'Strong': COLOR_P_STRONG,
            'Moderate': COLOR_P_MODERATE,
            'Supporting': COLOR_P_SUPPORTING}.get(strength, COLOR_NONE)


# ---------------------------------------------------------------------------
# Amino acid names and Table S2 (in silico PP3/BP4, single-nucleotide missense)
# ---------------------------------------------------------------------------
THREE_TO_ONE = {
    'Ala': 'A', 'Arg': 'R', 'Asn': 'N', 'Asp': 'D', 'Cys': 'C', 'Glu': 'E', 'Gln': 'Q',
    'Gly': 'G', 'His': 'H', 'Ile': 'I', 'Leu': 'L', 'Lys': 'K', 'Met': 'M', 'Phe': 'F',
    'Pro': 'P', 'Ser': 'S', 'Thr': 'T', 'Trp': 'W', 'Tyr': 'Y', 'Val': 'V', 'Ter': '*',
}
ONE_TO_THREE = {v: k for k, v in THREE_TO_ONE.items()}


def protein_change_three(wt, codon, alt):
    """('A', 74, 'V') -> 'p.Ala74Val'."""
    return "p.{}{}{}".format(ONE_TO_THREE[wt], codon, ONE_TO_THREE[alt])


def load_s2(path=SRC_S2):
    """Table S2, keyed by protein change (wt, codon, alt) in one-letter codes.

    Returns {key: {'code', 'spliceai' (max over nucleotide changes), 'spliceai_min',
    'hgvsc': [c. changes that give this protein change, in table order],
    'nt_codes': {c. change: its code}, 'code_divergent': True when they differ}}. When
    nucleotide changes of one protein change have different codes, 'code' is the stronger
    one, or the first listed when a PP3 and a BP4 code are equally strong; the Provisional
    track flags such rows ("In silico") and lists the code of each nucleotide change.
    """
    import re
    import openpyxl
    hgvsp_re = re.compile(r'^p\.([A-Z][a-z]{2})(\d+)([A-Z][a-z]{2})$')
    priority = {'PP3_moderate': 5, 'BP4_moderate': 5, 'PP3': 4, 'BP4': 4, 'No evidence': 1}
    wb = openpyxl.load_workbook(path, data_only=True)
    ws = wb["Supplementary Table S2"]
    out = {}
    for row in ws.iter_rows(min_row=4, values_only=True):
        m = hgvsp_re.match(str(row[1] or '').strip())
        if not m or m.group(1) not in THREE_TO_ONE or m.group(3) not in THREE_TO_ONE:
            continue
        key = (THREE_TO_ONE[m.group(1)], int(m.group(2)), THREE_TO_ONE[m.group(3)])
        hgvsc = str(row[0]).strip() if row[0] is not None else ''
        code = str(row[4]).strip() if row[4] is not None else 'No evidence'
        try:
            spliceai = float(row[5]) if row[5] is not None else 0.0
        except (ValueError, TypeError):
            spliceai = 0.0
        rec = out.get(key)
        if rec is None:
            out[key] = {'code': code, 'spliceai': spliceai, 'spliceai_min': spliceai,
                        'hgvsc': [hgvsc] if hgvsc else [],
                        'nt_codes': {hgvsc: code} if hgvsc else {}}
            continue
        if priority.get(code, 0) > priority.get(rec['code'], 0):
            rec['code'] = code
        rec['spliceai'] = max(rec['spliceai'], spliceai)
        rec['spliceai_min'] = min(rec['spliceai_min'], spliceai)
        if hgvsc and hgvsc not in rec['hgvsc']:
            rec['hgvsc'].append(hgvsc)
            rec['nt_codes'][hgvsc] = code
    for rec in out.values():
        rec['code_divergent'] = len(set(rec['nt_codes'].values())) > 1
    return out


# ---------------------------------------------------------------------------
# Codon 72 in Table S3 (VCEP QC item 8, RM #37399)
# ---------------------------------------------------------------------------
# Table S3 names codon-72 changes from Arg72 (R72A, R72H, R72L, R72P, R72S, R72T),
# while NP_000537.3 and Table S2 have Pro72. Each S3 row except R72P describes the same
# protein as the genome's P72X variant (R72H and P72H are both His72), so it is keyed
# on P72X. R72P is dropped: it would be the reference protein, and its row mixes Kato's
# P72R result (an Arg72 protein) with Giacomelli's R72P result (a Pro72 protein).
CODON72_NOTE = (
    "Table S3 names codon 72 changes from Arg72 (the common Arg72 allele, rs1042522). "
    "Each is shown here as the matching change from the reference Pro72, which gives "
    "the same protein (Table S3 R72H is P72H here). P72R itself has no functional code.")


def s3_reference_key(key):
    """Map a Table S3 key (wt, codon, alt) to the change from the reference protein.
    Returns None for S3's R72P row."""
    wt, codon, alt = key
    if codon == 72 and wt == 'R':
        if alt == 'P':
            return None
        return ('P', 72, alt)
    return key


# ---------------------------------------------------------------------------
# PM1 (CSpec: six hotspot codons, or cancerhotspots.org counts per amino acid change)
# ---------------------------------------------------------------------------
PM1_HOTSPOT_CODONS = (175, 245, 248, 249, 273, 282)


def load_cancerhotspots(path=HOTSPOTS_JSON):
    """Read the cancerhotspots.org single-residue snapshot for TP53.

    Returns (counts, residues): counts {(codon, alt): n} for every missense change
    listed; residues {codon: (wt, tumorCount, {alt: n})} with the missense changes
    listed at that residue (synonymous, stop and splice entries left out)."""
    import json
    counts = {}
    residues = {}
    with open(path) as f:
        data = json.load(f)
    for h in data:
        if h.get('hugoSymbol') != GENE:
            continue
        res = h.get('residue') or ''
        # Splice-site entries (X125, X126, X331) share codon numbers with real residues
        if res.startswith('X'):
            continue
        try:
            wt, codon = res[0], int(res[1:])
        except (IndexError, ValueError):
            continue
        changes = {}
        for alt, n in (h.get('variantAminoAcid') or {}).items():
            if alt == wt or len(alt) != 1 or not alt.isalpha() or alt in ('X',) or n is None:
                continue
            changes[alt] = n
            counts[(codon, alt)] = n
        residues[codon] = (wt, h.get('tumorCount'), changes)
    return counts, residues


def pm1_code_and_points(codon, alt, counts):
    """CSpec PM1 for a missense change: any change at the six hotspot codons, or >= 10
    somatic occurrences of the same amino acid change in cancerhotspots.org -> PM1 (+2);
    2-9 occurrences -> PM1_Supporting (+1); otherwise ('', 0)."""
    if codon in PM1_HOTSPOT_CODONS:
        return ('PM1', 2)
    n = counts.get((codon, alt), 0)
    if n >= 10:
        return ('PM1', 2)
    if n >= 2:
        return ('PM1_Supporting', 1)
    return ('', 0)


# ---------------------------------------------------------------------------
# Transcript sequence and translation
# ---------------------------------------------------------------------------
_BASES = "TCAG"
_AMINO = "FFLLSSSSYY**CC*WLLLLPPPPHHQQRRRRIIIMTTTTNNKKSSRRVVVVAAAADDEEGGGG"
CODON_TABLE = {a + b + c: _AMINO[16 * i + 4 * j + k]
               for i, a in enumerate(_BASES) for j, b in enumerate(_BASES)
               for k, c in enumerate(_BASES)}
_COMPLEMENT = {'A': 'T', 'C': 'G', 'G': 'C', 'T': 'A'}


def translate(seq):
    """Translate from the first base, stopping after the first stop codon."""
    prot = []
    for i in range(0, len(seq) - 2, 3):
        aa = CODON_TABLE[seq[i:i + 3]]
        prot.append(aa)
        if aa == '*':
            break
    return "".join(prot)


def get_transcript_sequence(db):
    """Sequence of NM_000546.6 on db, in mRNA orientation.

    Returns a dict: 'tx' (get_transcript_info), 'pos' (genomic 0-based position of
    each mRNA base), 'mrna', 'cds0'/'cds1' (mRNA index of the first coding base and
    one past the stop codon), 'cds' and 'protein' (393 aa plus the stop). Asserts that
    the CDS translates cleanly."""
    import os
    tx = get_transcript_info(db)
    bed = "/data/tmp/tp53TxSeq.{}.{}.bed".format(db, os.getpid())
    with open(bed, "w") as fh:
        for i, (s, e) in enumerate(zip(tx['exonStarts'], tx['exonEnds'])):
            fh.write("{}\t{}\t{}\tex{}\n".format(tx['chrom'], s, e, i))
    out = subprocess.check_output(
        ["/cluster/bin/x86_64/twoBitToFa", "-bed=" + bed,
         "/gbdb/{}/{}.2bit".format(db, db), "stdout"], text=True)
    os.remove(bed)
    seqs = {}
    cur = None
    for line in out.splitlines():
        if line.startswith(">"):
            cur = line[1:].split(":")[0]
            seqs[cur] = []
        else:
            seqs[cur].append(line.upper())
    pos = []
    seq = []
    for i, (s, _e) in enumerate(zip(tx['exonStarts'], tx['exonEnds'])):
        for j, b in enumerate("".join(seqs["ex{}".format(i)])):
            pos.append(s + j)
            seq.append(b)
    if tx['strand'] == '-':
        pos = pos[::-1]
        seq = [_COMPLEMENT[b] for b in seq[::-1]]
    mrna = "".join(seq)
    g2m = {g: i for i, g in enumerate(pos)}
    if tx['strand'] == '-':
        cds0, cds1 = g2m[tx['cdsEnd'] - 1], g2m[tx['cdsStart']] + 1
    else:
        cds0, cds1 = g2m[tx['cdsStart']], g2m[tx['cdsEnd'] - 1] + 1
    cds = mrna[cds0:cds1]
    protein = translate(cds)
    assert protein[0] == 'M' and protein.endswith('*') and len(protein) == len(cds) // 3, \
        "{} CDS of {} does not translate cleanly".format(db, TRANSCRIPT)
    return {'tx': tx, 'pos': pos, 'mrna': mrna, 'cds0': cds0, 'cds1': cds1,
            'cds': cds, 'protein': protein}
