#!/usr/bin/env python3
"""
TP53 VCEP curated variants track (tp53VCEPCuratedVars) for the TP53 VCEP hub, RM #37399.

Sources:
- ClinGen Evidence Repository (EvRepo): every TP53 VCEP classification, with the evidence
  codes the VCEP marked met and not met.
- UCSC's ClinVar bigBed (/gbdb/<db>/bbi/clinvar/clinvarMain.bb, kept current by the ClinVar
  otto job). It gives (1) the p. change of every coding variant, matched on the c. change or
  the ClinVar variation ID, so no web lookups are needed, and (2) the TP53 records with review
  status "reviewed by expert panel" that EvRepo does not have. Those are added with their
  ClinVar classification and a note that their evidence codes are not in EvRepo.
- VCEP Table S2 (tp53FuncLib.SRC_S2): EvRepo writes BP4 without its strength. Where Table S2
  gives the same nucleotide change BP4_Moderate, the code is shown as BP4_Moderate.

Outputs in --output-dir:
  evrepo_tp53.json                 the EvRepo download used for this build
  tp53_vcep_clinvar_variants.tsv   one row per item, columns in TSV_COLUMNS below
  TP53VCEPCuratedVars.as           autoSql of the bigBeds
  TP53VCEPCuratedVars_<db>.bed and TP53VCEPCuratedVars<Db>.bb, for hg38 and hg19
The bigBed name is the c. change. hgvsp (three-letter) and pShort (one-letter) hold the p.
change of coding variants and are empty for non-coding ones. name, hgvsp and pShort are
indexed for search. The output is sorted and does not depend on the order EvRepo returns, so
two builds from the same data give identical files, and an update job can compare them.
"""

import argparse
import datetime
import html
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import urllib.request
from collections import Counter

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import tp53FuncLib as lib

EVREPO_URL = ("https://erepo.genome.network/evrepo/api/classifications"
              "?gene=TP53&matchLimit=2000&format=json")
EVREPO_UI_URL = "https://erepo.clinicalgenome.org/evrepo/ui/interpretation/{}"
CLINVAR_VCV_URL = "https://www.ncbi.nlm.nih.gov/clinvar/variation/{}/"
CLINVAR_BB = "/gbdb/{}/bbi/clinvar/clinvarMain.bb"
DEFAULT_OUTDIR = lib.HUB_DIR + "/vcepCuratedVars"
TSV_NAME = "tp53_vcep_clinvar_variants.tsv"
EVREPO_JSON_NAME = "evrepo_tp53.json"
CLINVAR_ONLY_NOTE = "Evidence codes not available in the ClinGen Evidence Repository"
SRC_EVREPO = "ClinGen Evidence Repository"
SRC_CLINVAR = "ClinVar expert-panel record"

LIFTOVER_CHAINS = {
    'hg38': '/gbdb/hg19/liftOver/hg19ToHg38.over.chain.gz',
    'hg19': '/gbdb/hg38/liftOver/hg38ToHg19.over.chain.gz',
}
G_HGVS_PREFIX = {'hg38': 'NC_000017.11:g.', 'hg19': 'NC_000017.10:g.'}

CLASSIFICATION_CANONICAL = {
    'pathogenic': 'Pathogenic',
    'likely pathogenic': 'Likely pathogenic',
    'uncertain significance': 'Uncertain significance',
    'likely benign': 'Likely benign',
    'benign': 'Benign',
}

# Evidence codes are listed in this order (ACMG/AMP order), so the output is the same
# whatever order EvRepo returns them in.
CODE_ORDER = ['PVS1', 'PS1', 'PS2', 'PS3', 'PS4', 'PM1', 'PM2', 'PM3', 'PM4', 'PM5', 'PM6',
              'PP1', 'PP2', 'PP3', 'PP4', 'PP5', 'BA1', 'BS1', 'BS2', 'BS3', 'BS4',
              'BP1', 'BP2', 'BP3', 'BP4', 'BP5', 'BP6', 'BP7']

# tp53_vcep_clinvar_variants.tsv, one row per item, sorted by hg38 position then c. change.
# The first 13 columns are the layout of the earlier builds; the rest were added 2026-12.
TSV_COLUMNS = [
    ('var_id', "ClinVar variation ID"),
    ('caid', "ClinGen allele registry ID (CAR:CA...)"),
    ('display', "NM_000546.6(TP53):c. change, with the p. change in brackets if coding"),
    ('hgvsc', "NM_000546.6:c. change"),
    ('hgvsp', "p. change, three-letter (empty if not coding)"),
    ('classification', "Pathogenic, Likely pathogenic, Uncertain significance, "
                       "Likely benign or Benign"),
    ('published', "EvRepo publication date, or ClinVar last-evaluated date"),
    ('met_codes', "codes the VCEP marked met, ';'-separated, VCEP style (no suffix at the "
                  "default strength)"),
    ('not_met_count', "number of codes marked not met"),
    ('hg38_start', "BED start on hg38"),
    ('hg38_end', "BED end on hg38"),
    ('hg19_start', "BED start on hg19"),
    ('hg19_end', "BED end on hg19"),
    ('source', "evrepo or clinvar (record from ClinVar only, no evidence codes)"),
    ('note', "note shown with the item (ClinVar-only records)"),
    ('p_short', "p. change, one-letter (empty if not coding)"),
    ('not_met_codes', "codes marked not met, ';'-separated"),
    ('evrepo_uuid', "EvRepo interpretation ID (record page: EVREPO_UI_URL)"),
    ('cspec_version', "CSpec version the VCEP curation used, as EvRepo gives it"),
]

AUTOSQL = """table TP53VCEPCuratedVars
"TP53 VCEP classifications from the ClinGen Evidence Repository and ClinVar"
   (
   string chrom;           "Reference sequence chromosome or scaffold"
   uint   chromStart;      "Start position in chromosome"
   uint   chromEnd;        "End position in chromosome"
   string name;            "c. change (NM_000546.6)"
   uint   score;           "Not used, set to 0"
   char[1] strand;         "Not used, set to ."
   uint   thickStart;      "Same as chromStart"
   uint   thickEnd;        "Same as chromEnd"
   uint   reserved;        "RGB color"
   string classification;  "VCEP classification"
   string hgvsc;           "c. change"
   string hgvsp;           "p. change|NP_000537.3"
   string pShort;          "p. change, one-letter"
   lstring metCodes;       "Applied evidence codes"
   string publishedDate;   "Date|Published (EvRepo) or last evaluated (ClinVar)"
   string source;          "Source"
   string note;            "Note"
   string varId;           "ClinVar variation ID"
   string caid;            "ClinGen allele registry ID"
   string evrepoId;        "ClinGen Evidence Repository record ID"
   lstring notMetCodes;    "Codes evaluated as not met"
   lstring _mouseOver;     "Mouseover text"
   )
"""
BED_TYPE = "bed9+13"
EXTRA_INDEX = "name,hgvsp,pShort"

TX_PREFIX_RE = re.compile(r'^NM_000546(?:\.\d+)?(?:\(TP53\))?:')
REPEAT_RE = re.compile(r'^c\.([-*]?\d+(?:[-+]\d+)?)(?:_[-*]?\d+(?:[-+]\d+)?)?'
                       r'([ACGT]+)\[(\d+)\]$')
CLINVAR_TITLE_RE = re.compile(r'NM_000546\.(\d+)\(TP53\):(c\.\S+)(?: \((p\.[^)]+)\))?')
PROSE_RE = re.compile(r'^NM_000546\.\d+\(TP53\):(c\.\S+)(?: \((p\.[^)]+)\))?$')
SNV_RE = re.compile(r'^c\.(\d+)([ACGT])>([ACGT])$')
G_SNV_RE = re.compile(r'^g\.(\d+)[ACGT]>[ACGT]$')
G_RANGE_RE = re.compile(r'^g\.(\d+)(?:_(\d+))?(del|ins|dup)')


def log(msg):
    print(msg, file=sys.stderr)


def strip_tx(hgvs):
    """'NM_000546.6:c.886C>T' or 'NM_000546.6(TP53):c.886C>T (p.Arg296Cys)' -> 'c.886C>T'."""
    return TX_PREFIX_RE.sub('', hgvs.strip()).split(' ')[0]


def c_key(c):
    """Key for matching one c. change written in different ways: no transcript, no deleted or
    duplicated bases after del/dup (c.993+1delG -> c.993+1del), and repeat notation reduced
    to start, unit and count (c.85_87AAC[1] and ClinVar's c.85AAC[1] -> c.85AAC[1])."""
    c = re.sub(r'(del|dup)[ACGT]+$', r'\1', strip_tx(c))
    m = REPEAT_RE.match(c)
    if m:
        c = 'c.{}{}[{}]'.format(m.group(1), m.group(2), m.group(3))
    return c


def is_coding(c):
    """True if every position of the c. change is in the CDS: no c.-N, c.*N or intron offset."""
    m = re.match(r'^c\.([^A-Za-z\[]+)', c)
    return bool(m) and re.match(r'^\d+(_\d+)?$', m.group(1)) is not None


def p_one_letter(p):
    """'p.Ser127Tyr' -> 'p.S127Y', 'p.Lys373fs' -> 'p.K373fs', 'p.Ter394LeuextTer?' ->
    'p.*394Lext*?'."""
    return re.sub('|'.join(lib.THREE_TO_ONE), lambda m: lib.THREE_TO_ONE[m.group(0)], p)


def code_sort_key(code):
    base = code.split('_')[0]
    return (CODE_ORDER.index(base) if base in CODE_ORDER else len(CODE_ORDER), code)


def canonical_class(label):
    return CLASSIFICATION_CANONICAL.get((label or '').strip().lower(), (label or '').strip())


# ---------------------------------------------------------------------------
# Inputs
# ---------------------------------------------------------------------------
def load_evrepo(json_path, outdir):
    """EvRepo TP53 interpretations, from json_path or a fresh download. The JSON that was
    used is saved as outdir/evrepo_tp53.json."""
    saved = os.path.join(outdir, EVREPO_JSON_NAME)
    if json_path:
        log("Reading EvRepo records from {}".format(json_path))
        with open(json_path) as fh:
            raw = fh.read()
    else:
        log("Fetching TP53 VCEP classifications from EvRepo...")
        req = urllib.request.Request(EVREPO_URL, headers={'User-Agent': 'UCSC-kent/TP53-hub'})
        with urllib.request.urlopen(req, timeout=120) as resp:
            raw = resp.read().decode('utf-8')
    entries = json.loads(raw).get('variantInterpretations', [])
    if not json_path or os.path.abspath(json_path) != os.path.abspath(saved):
        with open(saved, 'w') as fh:
            fh.write(raw)
    log("  {} EvRepo records".format(len(entries)))
    return entries


def load_s2_bp4_moderate():
    """c. changes (no transcript) that Table S2 gives BP4_Moderate."""
    import openpyxl
    wb = openpyxl.load_workbook(lib.SRC_S2, read_only=True, data_only=True)
    ws = wb["Supplementary Table S2"]
    out = set()
    for row in ws.iter_rows(min_row=4, values_only=True):
        code = str(row[4]).strip().lower() if row[4] is not None else ''
        if isinstance(row[0], str) and code == 'bp4_moderate':
            out.add(strip_tx(row[0]))
    wb.close()
    return out


def bigbed_field_names(bb):
    """Field names of a bigBed, from its autoSql."""
    out = subprocess.check_output(["bigBedInfo", "-as", bb], text=True)
    names = []
    for line in out.splitlines():
        m = re.match(r'^\s*[a-z]+(?:\[[^\]]*\])?\s+(\w+)\s*;', line)
        if m:
            names.append(m.group(1))
    return names


def read_clinvar(db):
    """TP53 records of UCSC's ClinVar bigBed on db, over the NM_000546.6 transcript plus 10 kb
    each side. Returns a list of dicts."""
    bb = CLINVAR_BB.format(db)
    names = bigbed_field_names(bb)
    tx = lib.get_transcript_info(db)
    out = subprocess.check_output(
        ["bigBedToBed", "-chrom=" + tx['chrom'], "-start={}".format(tx['txStart'] - 10000),
         "-end={}".format(tx['txEnd'] + 10000), bb, "stdout"], text=True)
    recs = []
    for line in out.splitlines():
        f = dict(zip(names, line.split('\t')))
        genes = [g.split('|')[-1] for g in f['geneId'].split(',')]
        if lib.GENE not in genes:
            continue
        title = f['origName'].split(' : ', 1)[-1]
        m = CLINVAR_TITLE_RE.search(title)
        caid = re.search(r'ClinGen:(CA\d+)', f.get('otherIds', ''))
        recs.append({
            'var_id': str(f['_variantId']),
            'vcv': f['vcvId'],
            'title_c': m.group(2) if m else '',
            'title_p': (m.group(3) or '') if m else '',
            'classification': canonical_class(f['clinSign']),
            'expert_panel': 'reviewed by expert panel' in f['reviewStatus'],
            'last_eval': f['lastEval'],
            'caid': 'CAR:' + caid.group(1) if caid else '',
            'chrom': f['chrom'],
            'start': int(f['chromStart']),
            'end': int(f['chromEnd']),
        })
    log("  {} ClinVar bigBed: {} TP53 records, {} reviewed by expert panel".format(
        db, len(recs), sum(r['expert_panel'] for r in recs)))
    return recs


# ---------------------------------------------------------------------------
# EvRepo records
# ---------------------------------------------------------------------------
def g_to_bed(g):
    """'g.7676124G>A' or 'g.7676391_7676393del' (NC_000017 g. without the accession) ->
    (start, end) in BED coordinates, or None if the notation is not handled."""
    m = G_SNV_RE.match(g)
    if m:
        pos = int(m.group(1))
        return (pos - 1, pos)
    m = G_RANGE_RE.match(g)
    if m:
        start = int(m.group(1))
        end = int(m.group(2)) if m.group(2) else start
        if m.group(3) == 'ins':
            return (start, start)
        return (start - 1, end)
    return None


def parse_evrepo(entry, s2_bp4mod):
    """One EvRepo interpretation -> item dict."""
    hgvs = entry.get('hgvs') or []
    c6 = [strip_tx(h) for h in hgvs if h.startswith('NM_000546.6:c.')]
    prose = [PROSE_RE.match(h) for h in hgvs]
    prose = [m for m in prose if m]
    if not c6:
        raise ValueError("EvRepo record {} has no NM_000546.6 c. change".format(
            entry.get('uuid')))
    # Show the c. the record's own ClinVar-style title uses when it is one of the NM_000546.6
    # forms (c.85_87AAC[1] rather than c.88_90del), otherwise the first NM_000546.6 form.
    c = next((m.group(1) for m in prose if m.group(1) in c6), c6[0])
    coords = {}
    for db, prefix in G_HGVS_PREFIX.items():
        for h in hgvs:
            if h.startswith(prefix):
                coords[db] = g_to_bed(h[len(prefix) - 2:])
                if coords[db]:
                    break
    guideline = (entry.get('guidelines') or [{}])[0]
    if len(entry.get('guidelines') or []) != 1:
        log("  WARNING: EvRepo record {} has {} guidelines; using the first".format(
            entry.get('uuid'), len(entry.get('guidelines') or [])))
    met, not_met = [], []
    for agent in guideline.get('agents') or []:
        for code in agent.get('evidenceCodes') or []:
            status = (code.get('status') or '').strip().lower()
            if status == 'met':
                met.append(code.get('label') or '')
            elif status == 'not met':
                not_met.append(code.get('label') or '')
    if 'BP4' in met and c in s2_bp4mod:
        met = ['BP4_Moderate' if x == 'BP4' else x for x in met]
    met = sorted({lib.display_code(x) for x in met}, key=code_sort_key)
    not_met = sorted({lib.display_code(x) for x in not_met}, key=code_sort_key)
    return {
        'source': 'evrepo',
        'var_id': entry.get('variationId') or '',
        'vcv': '',
        'caid': entry.get('caid') or '',
        'uuid': entry.get('uuid') or '',
        'cspec_version': guideline.get('version') or '',
        'published': entry.get('publishedDate') or '',
        'classification': canonical_class((guideline.get('outcome') or {}).get('label')),
        'c': c,
        'c_keys': {c_key(x) for x in c6},
        'prose_p': next((m.group(2) for m in prose if m.group(2) and m.group(1) in c6), ''),
        'hgvsp': '',
        'coords': coords,
        'met_codes': met,
        'not_met_codes': not_met,
        'note': '',
    }


def check_snv_p(v, seq):
    """For a coding SNV, compare the reference base with NM_000546.6 and the p. change with
    the translated codon. Returns a problem string, or '' if it agrees."""
    m = SNV_RE.match(v['c'])
    if not m:
        return ''
    pos, ref, alt = int(m.group(1)), m.group(2), m.group(3)
    i = seq['cds0'] + pos - 1
    if seq['mrna'][i] != ref:
        return "reference base is {} on NM_000546.6".format(seq['mrna'][i])
    codon_start = seq['cds0'] + (pos - 1) // 3 * 3
    codon = list(seq['mrna'][codon_start:codon_start + 3])
    codon[(pos - 1) % 3] = alt
    wt = seq['protein'][(pos - 1) // 3]
    mut = lib.CODON_TABLE["".join(codon)]
    aa = (pos - 1) // 3 + 1
    if mut == wt:
        expected = "p.{}{}=".format(lib.ONE_TO_THREE[wt], aa)
    else:
        expected = "p.{}{}{}".format(lib.ONE_TO_THREE[wt], aa, lib.ONE_TO_THREE[mut])
    if v['hgvsp'] != expected:
        return "p. is {}, the codon gives {}".format(v['hgvsp'] or '(none)', expected)
    return ''


def attach_clinvar(variants, cv38):
    """Give every EvRepo item its ClinVar record (by variation ID, else by c. change): the p.
    change, and the variation ID / VCV when EvRepo lacks them. Returns the ClinVar
    expert-panel records that match no EvRepo item, as new items."""
    by_id = {r['var_id']: r for r in cv38}
    by_c = {}
    for r in cv38:
        if r['title_c']:
            by_c.setdefault(c_key(r['title_c']), []).append(r)
    matched = set()
    for v in variants:
        r = by_id.get(v['var_id']) if v['var_id'] else None
        if r is None:
            hits = [h for k in v['c_keys'] for h in by_c.get(k, [])]
            if len(hits) > 1:
                log("  WARNING: {} matches {} ClinVar records by c. change; using {}".format(
                    v['c'], len(hits), hits[0]['vcv']))
            r = hits[0] if hits else None
            if r is not None and not v['var_id']:
                log("  {}: no ClinVar ID in EvRepo, matched {} by c. change".format(
                    v['c'], r['vcv']))
        if r is None:
            log("  WARNING: {} ({}) has no record in the ClinVar bigBed".format(
                v['c'], v['var_id'] or 'no ClinVar ID'))
            v['hgvsp'] = v['prose_p'] if is_coding(v['c']) else ''
            if v['var_id'].isdigit():
                v['vcv'] = "VCV{:09d}".format(int(v['var_id']))
            continue
        if r['title_c'] and c_key(r['title_c']) not in v['c_keys']:
            log("  WARNING: {} matched ClinVar {} by ID, but ClinVar calls it {}".format(
                v['c'], r['vcv'], r['title_c']))
        matched.add(r['var_id'])
        v['var_id'] = v['var_id'] or r['var_id']
        v['vcv'] = r['vcv']
        if is_coding(v['c']):
            v['hgvsp'] = r['title_p'] or v['prose_p']
            if v['prose_p'] and r['title_p'] and v['prose_p'] != r['title_p']:
                log("  WARNING: {}: ClinVar p. {} differs from EvRepo's {}".format(
                    v['c'], r['title_p'], v['prose_p']))
    added = []
    evrepo_keys = set().union(*(v['c_keys'] for v in variants))
    for r in cv38:
        if not r['expert_panel'] or r['var_id'] in matched:
            continue
        c = r['title_c']
        if not c:
            log("  WARNING: ClinVar expert-panel record {} has no NM_000546 c. change; "
                "left out".format(r['vcv']))
            continue
        if c_key(c) in evrepo_keys:
            log("  WARNING: ClinVar expert-panel record {} ({}) is a change EvRepo has under "
                "another ClinVar ID; not added".format(r['vcv'], c))
            continue
        added.append({
            'source': 'clinvar',
            'var_id': r['var_id'],
            'vcv': r['vcv'],
            'caid': r['caid'],
            'uuid': '',
            'cspec_version': '',
            'published': datetime.datetime.strptime(r['last_eval'], "%b %d,%Y").strftime(
                "%Y-%m-%d"),
            'classification': r['classification'],
            'c': c,
            'c_keys': {c_key(c)},
            'prose_p': '',
            'hgvsp': r['title_p'] if is_coding(c) else '',
            'coords': {},
            'met_codes': [],
            'not_met_codes': [],
            'note': CLINVAR_ONLY_NOTE,
        })
    return added


# ---------------------------------------------------------------------------
# Coordinates
# ---------------------------------------------------------------------------
def liftover(coords, db, tmpdir):
    """{item c.: (start, end)} on the other assembly -> {item c.: (chrom, start, end)} on db."""
    in_bed = os.path.join(tmpdir, "lift.{}.in.bed".format(db))
    out_bed = os.path.join(tmpdir, "lift.{}.out.bed".format(db))
    un_bed = os.path.join(tmpdir, "lift.{}.unmapped.bed".format(db))
    with open(in_bed, 'w') as fh:
        for name, (start, end) in coords.items():
            fh.write("chr17\t{}\t{}\t{}\n".format(start, end, name))
    lib.run_liftOver(in_bed, LIFTOVER_CHAINS[db], out_bed, un_bed)
    lifted = {}
    with open(out_bed) as fh:
        for line in fh:
            f = line.rstrip('\n').split('\t')
            lifted[f[3]] = (f[0], int(f[1]), int(f[2]))
    return lifted


def place_items(items, cv_by_db, tmpdir):
    """Set item['bed'][db] = (chrom, start, end) on hg38 and hg19. EvRepo items use their
    NC_000017 g. change (liftOver from the other assembly if that is missing); ClinVar-only
    items use the coordinates of the ClinVar bigBed on that assembly."""
    for db in ('hg38', 'hg19'):
        other = 'hg19' if db == 'hg38' else 'hg38'
        cv_by_id = {r['var_id']: r for r in cv_by_db[db]}
        need = {}
        for v in items:
            v.setdefault('bed', {})
            if v['source'] == 'clinvar':
                r = cv_by_id.get(v['var_id'])
                v['bed'][db] = (r['chrom'], r['start'], r['end']) if r else None
            elif v['coords'].get(db):
                v['bed'][db] = ('chr17',) + v['coords'][db]
            elif v['coords'].get(other):
                need[v['c']] = v['coords'][other]
        if need:
            lifted = liftover(need, db, tmpdir)
            log("  {}: {} of {} items lifted from {}".format(db, len(lifted), len(need), other))
            for v in items:
                if v['c'] in need:
                    v['bed'][db] = lifted.get(v['c'])


# ---------------------------------------------------------------------------
# Output
# ---------------------------------------------------------------------------
def mouseover(v):
    title = html.escape(v['c'])
    if v['hgvsp']:
        title += " ({})".format(html.escape(v['hgvsp']))
    lines = ["<b>{}</b>".format(title),
             "<b>Classification:</b> {}".format(html.escape(v['classification']))]
    if v['source'] == 'evrepo':
        lines.append("<b>Date:</b> {} (published in the ClinGen Evidence Repository)".format(
            html.escape(v['published'])))
        version = " (CSpec v{})".format(html.escape(v['cspec_version'])) \
            if v['cspec_version'] else ""
        lines.append("<b>Applied codes{}:</b> {}".format(
            version, html.escape(", ".join(v['met_codes'])) if v['met_codes'] else "none"))
        source = "<b>Source:</b> <a href=\"{}\" target=\"_blank\">{}</a>".format(
            EVREPO_UI_URL.format(html.escape(v['uuid'])), SRC_EVREPO)
    else:
        lines.append("<b>Date:</b> {} (last evaluated, ClinVar)".format(
            html.escape(v['published'])))
        lines.append("<b>Applied codes:</b> {}".format(
            CLINVAR_ONLY_NOTE[0].lower() + CLINVAR_ONLY_NOTE[1:]))
        source = "<b>Source:</b> {}".format(SRC_CLINVAR)
    if v['var_id']:
        source += "{} <a href=\"{}\" target=\"_blank\">{}</a>".format(
            "; ClinVar" if v['source'] == 'evrepo' else "",
            CLINVAR_VCV_URL.format(html.escape(v['var_id'])), html.escape(v['vcv']))
    lines.append(source)
    return lib.html_ascii_safe("<br>".join(lines))


def bed_line(v, db):
    chrom, start, end = v['bed'][db]
    fields = [
        chrom, str(start), str(end), v['c'], '0', '.', str(start), str(end),
        lib.CLASS_COLORS.get(v['classification'], lib.COLOR_NONE),
        v['classification'],
        lib.TRANSCRIPT + ':' + v['c'],
        v['hgvsp'],
        v['p_short'],
        ", ".join(v['met_codes']),
        v['published'],
        SRC_EVREPO if v['source'] == 'evrepo' else SRC_CLINVAR,
        v['note'],
        v['var_id'],
        v['caid'],
        v['uuid'],
        ", ".join(v['not_met_codes']),
        mouseover(v),
    ]
    return "\t".join(lib.html_ascii_safe(x) for x in fields)


def build_assembly(items, db, outdir, as_file):
    placed = [v for v in items if v['bed'].get(db)]
    for v in items:
        if not v['bed'].get(db):
            log("  WARNING: {} has no {} position; left out of the {} bigBed".format(
                v['c'], db, db))
    bed = os.path.join(outdir, "TP53VCEPCuratedVars_{}.bed".format(db))
    with open(bed, 'w') as fh:
        for v in placed:
            fh.write(bed_line(v, db) + "\n")
    lib.run_sort_bed(bed)
    bb = os.path.join(outdir, "TP53VCEPCuratedVars{}.bb".format(db.capitalize()))
    subprocess.run(["bedToBigBed", "-as=" + as_file, "-type=" + BED_TYPE, "-tab",
                    "-extraIndex=" + EXTRA_INDEX, bed, lib.chrom_sizes_path(db), bb],
                   check=True)
    log("  {}: {} items -> {}".format(db, len(placed), bb))
    return len(placed)


def write_tsv(items, path):
    with open(path, 'w') as fh:
        fh.write("\t".join(name for name, _desc in TSV_COLUMNS) + "\n")
        for v in items:
            h38 = v['bed'].get('hg38') or (None, '', '')
            h19 = v['bed'].get('hg19') or (None, '', '')
            if v['hgvsp']:
                display = "{}({}):{} ({})".format(lib.TRANSCRIPT, lib.GENE, v['c'], v['hgvsp'])
            else:
                display = "{}({}):{}".format(lib.TRANSCRIPT, lib.GENE, v['c'])
            row = [v['var_id'], v['caid'], display, lib.TRANSCRIPT + ':' + v['c'], v['hgvsp'],
                   v['classification'], v['published'], ';'.join(v['met_codes']),
                   str(len(v['not_met_codes'])), str(h38[1]), str(h38[2]), str(h19[1]),
                   str(h19[2]), v['source'], v['note'], v['p_short'],
                   ';'.join(v['not_met_codes']), v['uuid'], v['cspec_version']]
            fh.write("\t".join(lib.html_ascii_safe(x) for x in row) + "\n")


def main():
    p = argparse.ArgumentParser(
        description="Build the TP53 VCEP curated variants bigBeds (EvRepo + ClinVar).")
    p.add_argument('-o', '--output-dir', default=DEFAULT_OUTDIR,
                   help='Output directory (default: %(default)s)')
    p.add_argument('--db', action='append',
                   help='hg38 or hg19 (repeat); default both')
    p.add_argument('--evrepo-json',
                   help='Read the EvRepo records from this file instead of downloading them')
    args = p.parse_args()
    outdir = args.output_dir
    os.makedirs(outdir, exist_ok=True)
    dbs = args.db if args.db else ['hg38', 'hg19']

    entries = load_evrepo(args.evrepo_json, outdir)
    if not entries:
        log("ERROR: no records from EvRepo")
        sys.exit(1)
    s2_bp4mod = load_s2_bp4_moderate()
    variants = [parse_evrepo(e, s2_bp4mod) for e in entries]
    no_class = [v['c'] for v in variants if not v['classification']]
    if no_class:
        log("  WARNING: EvRepo records without a classification, left out: {}".format(
            ", ".join(no_class)))
        variants = [v for v in variants if v['classification']]

    cv_by_db = {'hg38': read_clinvar('hg38'), 'hg19': read_clinvar('hg19')}
    added = attach_clinvar(variants, cv_by_db['hg38'])
    for v in added:
        log("  added from ClinVar (not in EvRepo): {} {} {} {}".format(
            v['vcv'], v['c'], v['hgvsp'], v['classification']))
    items = variants + added

    names = Counter(v['c'] for v in items)
    dups = [n for n, k in names.items() if k > 1]
    if dups:
        log("ERROR: more than one record for {}".format(", ".join(dups)))
        sys.exit(1)

    # Every coding variant needs a p. change; check SNVs against the transcript.
    seq = lib.get_transcript_sequence('hg38')
    problems = []
    for v in items:
        if is_coding(v['c']) and not v['hgvsp']:
            problems.append("{}: coding, but no p. change found".format(v['c']))
        if is_coding(v['c']):
            msg = check_snv_p(v, seq)
            if msg:
                problems.append("{}: {}".format(v['c'], msg))
        v['p_short'] = p_one_letter(v['hgvsp']) if v['hgvsp'] else ''
    if problems:
        log("ERROR: c./p. check failed:\n  " + "\n  ".join(problems))
        sys.exit(1)

    tmpdir = tempfile.mkdtemp(prefix="tp53VCEPClinVar.", dir="/data/tmp")
    try:
        place_items(items, cv_by_db, tmpdir)
    finally:
        shutil.rmtree(tmpdir)
    items.sort(key=lambda v: ((v['bed'].get('hg38') or ('', -1, -1))[1], v['c']))

    tsv = os.path.join(outdir, TSV_NAME)
    write_tsv(items, tsv)
    log("TSV: {} ({} rows)".format(tsv, len(items)))
    as_file = os.path.join(outdir, "TP53VCEPCuratedVars.as")
    lib.write_autosql(as_file, AUTOSQL)
    for db in dbs:
        build_assembly(items, db, outdir, as_file)

    log("\nItems: {} ({} EvRepo, {} ClinVar only)".format(
        len(items), len(variants), len(added)))
    for c, n in Counter(v['classification'] for v in items).most_common():
        log("  {}: {}".format(c, n))


if __name__ == "__main__":
    main()
