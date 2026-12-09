#!/usr/bin/env python3
"""
TP53 VCEP allele frequency track (BA1 / BS1 / PM2_Supporting) generator.

Reads the TP53 slice of the gnomAD v4.1 joint sites VCF (exomes + genomes combined) and
applies the population rules of CSpec GN009 v2.4:

    BA1             FAF >= 0.001 in one non-founder genetic ancestry group
    BS1             FAF >= 0.0003 and < 0.001 in one non-founder genetic ancestry group
                    (BA1 and BS1: the group must have >= 2,000 alleles tested and >= 2
                    alleles present; FAF is gnomAD's faf95)
    PM2_Supporting  total AF < 0.00003, and no non-founder group with 2 or more alleles at
                    an AF of 0.00004 or more

The non-founder groups are afr, amr, eas, nfe and sas. The CSpec ignores the groups
influenced by founder effects (Ashkenazi Jewish, Finnish, Amish, Middle Eastern and
"Remaining").

Low variant allele fraction (CSpec PM2 text): a variant that meets none of the three codes,
has a total AF > 0.00003 and has no non-founder group with multiple alleles at an AF above
0.00004 is recounted from the carriers with allele balance 0.35-0.65 (gnomAD allele-balance
histograms of the exomes and genomes, AN unchanged). If the recounted AF is < 0.00003,
PM2_Supporting applies; low allele-balance alleles are likely clonal hematopoiesis (CHIP).
BA1 and BS1 items get a caution note when most carriers have allele balance below 0.35.

gnomAD quality filters: a joint FILTER of PASS uses the joint (exomes + genomes) values,
EXOMES_FILTERED uses the genomes values only, GENOMES_FILTERED the exomes values only, and
BOTH_FILTERED sites are skipped. When the failed dataset's only filter is AC0 (none of its
carriers passed), its allele number still counts, so the joint values are used. A variant
whose carriers are all in calls that failed gnomAD's filters is left out and listed in
TP53AF_failedOnly_{db}.tsv. The exomes and genomes VCFs are read only for the VEP
annotation: HGVS names on the MANE transcript ENST00000269305 (= NM_000546.6).

Outputs per assembly (hg19 is lifted from the hg38 results):
    TP53AF{Db}.bb, TP53AF_{db}.bed  variants that meet a code (bigBed 9+16)
    TP53AF_present_{db}.txt         every variant with a PASS record in either gnomAD dataset
                                    (chrom-pos-ref-alt), read by tp53ProvisionalClass.py
    TP53AF_presentValues_{db}.tsv   the same variants with frequencies, code and notes
    TP53AF_failedOnly_{db}.tsv      variants seen only in calls that failed gnomAD's filters,
                                    with allele count and number and the filters; read by
                                    tp53ProvisionalClass.py for its mouseover
"""

import argparse
import collections
import math
import os
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import tp53FuncLib as lib

DEFAULT_OUTDIR = lib.HUB_DIR + "/afFrequencies"
# TP53 slice (chr17:7668402-7687550) of gnomad.joint.v4.1.sites.chr17.vcf.bgz, fetched from
# the public gnomAD bucket (makedoc doc/TP53.txt)
JOINT_VCF = lib.HUB_DIR + "/tp53_downloads/gnomad.joint.v4.1.sites.TP53.vcf.bgz"
# Read for the VEP annotation only; the joint VCF has none
EXOMES_VCF = "/hive/data/outside/gnomAD.4/v4.1/exomes/gnomad.exomes.v4.1.sites.chr17.vcf.bgz"
GENOMES_VCF = "/hive/data/outside/gnomAD.4/v4.1/genomes/gnomad.genomes.v4.1.sites.chr17.vcf.bgz"
TABIX = "/cluster/bin/x86_64/tabix"
TWOBITTOFA = "/cluster/bin/x86_64/twoBitToFa"
LIFT_CHAIN = "/cluster/data/hg38/bed/liftOver/hg38ToHg19.over.chain.gz"
MANE_ENST = "ENST00000269305"

# CSpec GN009 v2.4 population thresholds
BA1_FAF = 0.001
BS1_FAF = 0.0003
PM2_TOTAL_AF = 0.00003
PM2_GROUP_AF = 0.00004
GROUP_MIN_AN = 2000
GROUP_MIN_AC = 2
# gnomAD allele-balance histograms have 20 bins of 0.05 (0.00-0.05 ... 0.95-1.00)
AB_LOW_BINS = slice(0, 7)      # allele balance below 0.35
AB_MID_BINS = slice(7, 13)     # allele balance 0.35-0.65
AB_HIGH_BINS = slice(13, 20)   # allele balance above 0.65

NON_FOUNDER = {
    'afr': 'African/African American',
    'amr': 'Admixed American',
    'eas': 'East Asian',
    'nfe': 'European (non-Finnish)',
    'sas': 'South Asian',
}

# Joint FILTER value -> dataset whose values are used
DATASET_BY_FILTER = {'PASS': 'joint', 'EXOMES_FILTERED': 'genomes',
                     'GENOMES_FILTERED': 'exomes'}

RULES = {
    'BA1': "Filtering allele frequency (FAF) of 0.001 or more in a non-founder genetic "
           "ancestry group with at least 2,000 alleles tested and 2 or more alleles present",
    'BS1': "FAF of 0.0003 or more but below 0.001 in a non-founder genetic ancestry group "
           "with at least 2,000 alleles tested and 2 or more alleles present",
    'PM2_Supporting': "Total allele frequency below 0.00003, and below 0.00004 in every "
                      "non-founder genetic ancestry group with 2 or more alleles",
    'lowVaf': "Total allele frequency above 0.00003, and no genetic ancestry group with 2 "
              "or more alleles above 0.00004, so the frequency is recounted from the "
              "carriers with allele balance 0.35-0.65 (CSpec low-VAF rule); the recounted "
              "frequency is below 0.00003",
}
FOUNDER_NOTE = ("Groups influenced by founder effects (Ashkenazi Jewish, Finnish, Amish, "
                "Middle Eastern, Remaining) are ignored.")

AUTOSQL = """table TP53AF
"TP53 VCEP allele frequency codes (BA1, BS1, PM2_Supporting), gnomAD v4.1 exomes + genomes"
   (
   string chrom;        "Reference sequence chromosome or scaffold"
   uint   chromStart;   "Start position in chromosome"
   uint   chromEnd;     "End position in chromosome"
   string name;         "Variant (NM_000546.6)"
   uint   score;        "Not used, all 0"
   char[1] strand;      "Not used, all ."
   uint   thickStart;   "Same as chromStart"
   uint   thickEnd;     "Same as chromEnd"
   uint   reserved;     "RGB color"
   string acmgCode;     "ACMG code|BA1, BS1 or PM2_Supporting"
   string points;       "Points"
   string af;           "Total allele frequency (decimal)"
   string faf;          "FAF for BA1/BS1|Highest faf95 of an eligible group"
   string grpAf;        "Highest group AF|Non-founder groups with 2+ alleles"
   string grpName;      "Group with that AF|Allele count/number"
   string fafGroup;     "Group with that FAF|Allele count/number"
   lstring _mouseOver;  "HTML mouseover"
   string varKey;       "Variant on this assembly|chrom-pos-ref-alt"
   string hgvsp;        "Protein change (NP_000537.3)"
   string gnomadId;     "gnomAD v4.1 variant ID (GRCh38)"
   string afDisplay;    "Total allele frequency|Frequency (allele count/number)"
   uint   ac;           "Allele count"
   uint   an;           "Allele number"
   string dataset;      "gnomAD datasets used"
   string lowVaf;       "Low allele balance (CHIP)"
   )
"""


def parse_info(info):
    """Parse a VCF INFO column into a {key: value} dict; flags get True."""
    d = {}
    for kv in info.split(';'):
        k, sep, v = kv.partition('=')
        d[k] = v if sep else True
    return d


def to_int(v):
    """VCF integer; a missing value counts as 0."""
    if v is None or v is True or v in ('', '.'):
        return 0
    return int(v)


def to_float(v):
    if v is None or v is True or v in ('', '.'):
        return None
    return float(v)


def ab_hist(v):
    """gnomAD allele-balance histogram as a list of 20 ints, or None if absent."""
    if v is None or v is True or v in ('', '.'):
        return None
    bins = [int(float(x)) for x in v.split('|')]
    if len(bins) != 20:
        raise ValueError("unexpected allele-balance histogram: {}".format(v))
    return bins


def fmt_freq(x):
    """Frequency as a decimal with 4 significant digits, VCEP style (0.00001053)."""
    if x == 0:
        return "0"
    decimals = max(0, 3 - int(math.floor(math.log10(x))))
    return "{:.{}f}".format(x, decimals)


def fmt_faf(x):
    """gnomAD faf95 (3 significant digits in the VCF) as a plain decimal."""
    return "{:.12f}".format(x).rstrip('0').rstrip('.')


def fmt_count(ac, an):
    return "{:,}/{:,}".format(ac, an)


def freq_text(ac, an):
    """'0.00001053 (17/1,614,074)'"""
    return "{} ({})".format(fmt_freq(ac / an), fmt_count(ac, an))


def points_text(code):
    if code == 'BA1':
        return "stand-alone benign"
    return "{:+d}".format(lib.code_points(code))


def gnomad_id(chrom, pos, ref, alt):
    return "{}-{}-{}-{}".format(chrom, pos, ref, alt)


def hgvs_part(s):
    """'ENST00000269305.9:c.587G>A' -> 'c.587G>A'; VEP writes '=' as %3D."""
    if ':' not in s:
        return ''
    return s.split(':', 1)[1].replace('%3D', '=')


def read_vep_hgvs(region):
    """Read the HGVS names on the MANE transcript from the gnomAD v4.1 exomes and genomes
    VCFs. Returns ({gnomAD ID: (hgvsc, hgvsp)}, {gnomAD ID with a PASS record in either
    file}, {check name: count}). The checks count records whose NM_000546.6 annotation
    names a different c. change, and IDs whose exomes and genomes names differ."""
    hgvs = {}
    pass_ids = set()
    checks = collections.Counter()
    for path in (EXOMES_VCF, GENOMES_VCF):
        # stderr only carries tabix's "index file is older than the data file" warning
        out = subprocess.run([TABIX, path, region], capture_output=True, text=True,
                             check=True).stdout
        for line in out.splitlines():
            f = line.split('\t')
            gid = gnomad_id(f[0], f[1], f[3], f[4])
            if f[6] == 'PASS':
                pass_ids.add(gid)
            info = parse_info(f[7])
            ens = None
            nm = None
            for ann in str(info.get('vep', '')).split(','):
                a = ann.split('|')
                if len(a) < 12:
                    continue
                if a[6].split('.')[0] == MANE_ENST:
                    ens = (hgvs_part(a[10]), hgvs_part(a[11]))
                elif a[6] == lib.TRANSCRIPT:
                    nm = (hgvs_part(a[10]), hgvs_part(a[11]))
            if ens is None or not ens[0]:
                continue
            if nm is not None and nm[0] != ens[0]:
                checks['NM_000546.6 c. differs from ENST00000269305'] += 1
            if gid in hgvs:
                if hgvs[gid][0] != ens[0]:
                    checks['exomes and genomes c. differ'] += 1
                continue
            hgvs[gid] = ens
    return hgvs, pass_ids, checks


def dataset_label(info, filt):
    """Which gnomAD data the numbers come from, for the mouseover Source line."""
    if filt == 'PASS':
        if 'not_called_in_exomes' in info:
            return "genomes (not called in the exomes)"
        if 'not_called_in_genomes' in info:
            return "exomes (not called in the genomes)"
        return "exomes + genomes"
    if filt == 'EXOMES_FILTERED':
        return "genomes only (exomes failed gnomAD filters: {})".format(
            info['exomes_filters'].replace(',', ', '))
    return "exomes only (genomes failed gnomAD filters: {})".format(
        info['genomes_filters'].replace(',', ', '))


def dataset_values(info, ds):
    """Counts of one dataset ('joint', 'exomes' or 'genomes') from a joint VCF record. The
    allele-balance histogram is the exomes + genomes sum for 'joint'."""
    groups = {}
    for g in NON_FOUNDER:
        groups[g] = (to_int(info.get("AC_{}_{}".format(ds, g))),
                     to_int(info.get("AN_{}_{}".format(ds, g))),
                     to_float(info.get("faf95_{}_{}".format(ds, g))))
    if ds == 'joint':
        hists = [ab_hist(info.get('ab_hist_alt_bin_freq_exomes')),
                 ab_hist(info.get('ab_hist_alt_bin_freq_genomes'))]
    else:
        hists = [ab_hist(info.get('ab_hist_alt_bin_freq_' + ds))]
    hists = [h for h in hists if h is not None]
    hist = [sum(b) for b in zip(*hists)] if hists else None
    return {'ac': to_int(info.get('AC_' + ds)), 'an': to_int(info.get('AN_' + ds)),
            'groups': groups, 'hist': hist}


def failed_filters_text(info, filt):
    """'exomes AS_VQSR; genomes AS_VQSR': the filters of the dataset(s) that failed."""
    parts = []
    for ds, flags in (('exomes', ('EXOMES_FILTERED', 'BOTH_FILTERED')),
                      ('genomes', ('GENOMES_FILTERED', 'BOTH_FILTERED'))):
        if filt in flags and info.get(ds + '_filters'):
            parts.append("{} {}".format(ds, info[ds + '_filters'].replace(',', ', ')))
    return "; ".join(parts)


def read_joint(region):
    """Read the joint VCF slice. Returns (variants, stats, failed_only): one dict per
    variant with a PASS record in at least one dataset, with the counts of the dataset(s)
    used, and one dict per variant whose carriers are all in calls that failed gnomAD's
    filters (joint allele count and number, and the filters)."""
    out = subprocess.run([TABIX, JOINT_VCF, region], capture_output=True, text=True,
                         check=True).stdout
    variants = []
    failed_only = []
    stats = collections.Counter()
    for line in out.splitlines():
        f = line.split('\t')
        stats['records'] += 1
        filt = f[6]
        stats['FILTER ' + filt] += 1
        if ',' in f[4]:
            stats['skipped: multi-allelic'] += 1
            continue
        info = parse_info(f[7])
        pos = int(f[1])
        where = dict(chrom=f[0], start=pos - 1, end=pos - 1 + len(f[3]), ref=f[3], alt=f[4],
                     gid=gnomad_id(f[0], pos, f[3], f[4]))
        ds = DATASET_BY_FILTER.get(filt)
        label = None
        if filt in ('EXOMES_FILTERED', 'GENOMES_FILTERED'):
            failed = 'exomes' if filt == 'EXOMES_FILTERED' else 'genomes'
            if info.get(failed + '_filters') == 'AC0':
                # None of the failed dataset's carriers passed, but its allele number counts
                ds = 'joint'
                label = "exomes + genomes (no carriers in the {})".format(failed)
                stats['failed only AC0 in one dataset: joint values used'] += 1
        vals = dataset_values(info, ds) if ds else None
        if vals is None or vals['ac'] == 0:
            if filt == 'BOTH_FILTERED':
                stats['skipped: failed gnomAD filters in both datasets'] += 1
            else:
                # the passing dataset does not have the variant (the other one failed)
                stats['skipped: no carriers in a passing dataset'] += 1
            ac = to_int(info.get('AC_joint'))
            if ac:
                failed_only.append(dict(where, ac=ac, an=to_int(info.get('AN_joint')),
                                        filters=failed_filters_text(info, filt)))
            continue
        vals.update(where, dataset=label or dataset_label(info, filt))
        variants.append(vals)
    stats['variants with a PASS record'] = len(variants)
    stats['variants seen only in calls that failed gnomAD filters'] = len(failed_only)
    return variants, stats, failed_only


def best_faf(groups, guarded=True):
    """(faf95, group) of the non-founder group with the highest faf95. With guarded, only
    groups with >= 2,000 alleles tested and >= 2 alleles present count (CSpec BA1/BS1)."""
    best = None
    for g, (ac_g, an_g, faf_g) in groups.items():
        if faf_g is None:
            continue
        if guarded and (an_g < GROUP_MIN_AN or ac_g < GROUP_MIN_AC):
            continue
        if best is None or faf_g > best[0]:
            best = (faf_g, g)
    return best


def faf_code(best):
    if best is not None and best[0] >= BA1_FAF:
        return 'BA1'
    if best is not None and best[0] >= BS1_FAF:
        return 'BS1'
    return ''


def classify(v):
    """Apply the CSpec population rules to one variant (dict from read_joint). Sets
    v['code'] ('' if none is met), v['low_vaf'] (PM2 came from the low-VAF recount),
    v['recount'] ((carriers at 0.35-0.65, all carriers, carriers below 0.35, carriers
    above 0.65) or None), v['caution'] ((carriers below 0.35, all carriers) or None),
    v['note'] (why no code is met), v['faf_best'] and v['code_unguarded'] (BA1/BS1
    without the group-size condition, for the build summary)."""
    ac, an, groups = v['ac'], v['an'], v['groups']
    af = ac / an
    hist = v['hist']
    v.update(code='', low_vaf=False, recount=None, caution=None, note='')
    v['faf_best'] = best_faf(groups)
    v['code_unguarded'] = faf_code(best_faf(groups, guarded=False))
    code = faf_code(v['faf_best'])
    if code:
        v['code'] = code
        if hist and sum(hist[AB_LOW_BINS]) * 2 > sum(hist):
            v['caution'] = (sum(hist[AB_LOW_BINS]), sum(hist))
        return
    # PM2 group clause: a non-founder group with multiple alleles at >= 0.00004 blocks PM2
    blocking = [g for g, (ac_g, an_g, _f) in groups.items()
                if ac_g >= 2 and ac_g / an_g >= PM2_GROUP_AF]
    if af < PM2_TOTAL_AF and not blocking:
        v['code'] = 'PM2_Supporting'
        return
    if blocking:
        g = max(blocking, key=lambda x: groups[x][0] / groups[x][1])
        v['note'] = "{} has {} alleles, frequency 0.00004 or more: {}".format(
            NON_FOUNDER[g], groups[g][0], freq_text(groups[g][0], groups[g][1]))
        return
    if af == PM2_TOTAL_AF:
        v['note'] = "total allele frequency is not below 0.00003"
        return
    # Low-VAF recount: no code met, total AF > 0.00003 and no group with multiple alleles
    # above 0.00004 (no group is blocking at this point)
    if hist is None:
        v['note'] = ("total allele frequency is 0.00003 or more; no allele-balance data "
                     "to recount")
        return
    v['recount'] = (sum(hist[AB_MID_BINS]), sum(hist), sum(hist[AB_LOW_BINS]),
                    sum(hist[AB_HIGH_BINS]))
    if v['recount'][0] / an < PM2_TOTAL_AF:
        v['code'] = 'PM2_Supporting'
        v['low_vaf'] = True
        return
    v['note'] = ("total allele frequency is 0.00003 or more, also when recounted: " +
                 recount_text(v))


def recount_text(v):
    """'0.00001115 (18/1,613,988), from the 18 of 20 carriers with allele balance
    0.35-0.65 (2 below 0.35)'"""
    mid, total, low, high = v['recount']
    removed = []
    if low:
        removed.append("{} below 0.35".format(low))
    if high:
        removed.append("{} above 0.65".format(high))
    return "{}, from the {} of {} carriers with allele balance 0.35-0.65{}".format(
        freq_text(mid, v['an']), mid, total,
        " ({})".format(", ".join(removed)) if removed else "")


def low_vaf_label(v):
    """How the low-VAF PM2 came about. The CSpec recount keeps allele balance 0.35-0.65,
    so it can also drop carriers above 0.65; only say 'low allele-balance' when it did not."""
    if v['recount'][3]:
        return "after the CSpec low-VAF recount (carriers with allele balance 0.35-0.65)"
    return "after removing low allele-balance alleles (likely CHIP)"


def ab_note(v):
    """Short note for the bed and the TSV: the low-VAF recount or the BA1/BS1 caution."""
    if v['low_vaf']:
        return "PM2_Supporting {}: {}".format(low_vaf_label(v),
                                              freq_text(v['recount'][0], v['an']))
    if v['caution']:
        return "Caution: {} of {} carriers have allele balance below 0.35".format(
            *v['caution'])
    return ''


def top_group(v):
    """(AF, group, AC, AN) of the non-founder group with 2 or more alleles that has the
    highest AF, or None. A group with a single allele does not count for PM2."""
    best = None
    for g, (ac_g, an_g, _f) in v['groups'].items():
        if ac_g < 2:
            continue
        if best is None or ac_g / an_g > best[0]:
            best = (ac_g / an_g, g, ac_g, an_g)
    return best


def mouseover(v, hgvsc, hgvsp, db):
    code = v['code']
    variant = hgvsc.replace('>', '&gt;') if hgvsc else "no HGVS name on NM_000546.6"
    if hgvsp:
        variant += " ({})".format(hgvsp)
    code_txt = "{} ({})".format(lib.display_code(code), points_text(code))
    rule = RULES[code]
    if v['low_vaf']:
        code_txt += ", " + low_vaf_label(v)
        rule = RULES['lowVaf']
    lines = [
        "<b>Variant:</b> " + variant,
        "<b>gnomAD ID{}:</b> {}".format('' if db == 'hg38' else ' (GRCh38)', v['gid']),
        "<b>ACMG code:</b> " + code_txt,
        "<b>Rule:</b> {}. {}".format(rule, FOUNDER_NOTE),
        "<b>Total allele frequency:</b> " + freq_text(v['ac'], v['an']),
    ]
    if v['low_vaf']:
        lines.append("<b>Recounted frequency:</b> " + recount_text(v))
    if code in ('BA1', 'BS1'):
        faf, g = v['faf_best']
        lines.append("<b>Filtering allele frequency (FAF):</b> {} ({}, {} alleles)".format(
            fmt_faf(faf), NON_FOUNDER[g], fmt_count(*v['groups'][g][:2])))
        if v['caution']:
            lines.append("<b>Caution:</b> {} of {} carriers have allele balance below 0.35 "
                         "(possible CHIP)".format(*v['caution']))
    else:
        top = top_group(v)
        grp = "none"
        if top is not None:
            grp = "{} {} ({})".format(NON_FOUNDER[top[1]], fmt_freq(top[0]),
                                      fmt_count(top[2], top[3]))
        lines.append("<b>Highest non-founder group with 2+ alleles:</b> " + grp)
    lines.append("<b>Source:</b> gnomAD v4.1 " + v['dataset'])
    return lib.html_ascii_safe("<br>".join(lines))


def bed_row(v, hgvs, coords, db):
    """BED 9+16 line for a coded variant; coords = (chrom, start, end) on db."""
    chrom, start, end = coords
    var_key = gnomad_id(chrom, start + 1, v['ref'], v['alt'])
    hgvsc, hgvsp = hgvs.get(v['gid'], ('', ''))
    code = v['code']
    top = top_group(v)
    faf = v['faf_best']
    fields = [
        chrom, str(start), str(end), hgvsc or var_key, "0", ".", str(start), str(end),
        lib.code_color(code), lib.display_code(code), points_text(code),
        fmt_freq(v['ac'] / v['an']),
        fmt_faf(faf[0]) if faf else "N/A",
        fmt_freq(top[0]) if top else "N/A",
        "{} {}".format(NON_FOUNDER[top[1]], fmt_count(top[2], top[3])) if top else "N/A",
        "{} {}".format(NON_FOUNDER[faf[1]], fmt_count(*v['groups'][faf[1]][:2]))
        if faf else "N/A",
        mouseover(v, hgvsc, hgvsp, db),
        var_key, hgvsp, v['gid'], freq_text(v['ac'], v['an']), str(v['ac']), str(v['an']),
        v['dataset'], ab_note(v),
    ]
    return "\t".join(lib.html_ascii_safe(x) for x in fields)


def values_row(v, hgvs, key):
    hgvsc, hgvsp = hgvs.get(v['gid'], ('', ''))
    code = v['code']
    return "\t".join(lib.html_ascii_safe(x) for x in [
        key, v['gid'], hgvsc, hgvsp, lib.display_code(code) if code else '',
        points_text(code) if code else '', str(v['ac']), str(v['an']),
        fmt_freq(v['ac'] / v['an']), freq_text(v['ac'], v['an']), v['dataset'],
        ab_note(v) or ("Not met: " + v['note'] if v['note'] else '')])


VALUES_HEADER = ("#key\tgnomadId\thgvsc\thgvsp\tcode\tpoints\tac\tan\taf\tafText\tdataset"
                 "\tnote")


def lift_to_hg19(variants, tmp_dir):
    """liftOver each variant's hg38 interval; returns {gnomAD ID: (chrom, start, end)}."""
    in_bed = os.path.join(tmp_dir, "lift_in.bed")
    out_bed = os.path.join(tmp_dir, "lift_out.bed")
    unmapped = os.path.join(tmp_dir, "lift_unmapped.bed")
    with open(in_bed, 'w') as f:
        for v in variants:
            f.write("{}\t{}\t{}\t{}\n".format(v['chrom'], v['start'], v['end'], v['gid']))
    lib.run_liftOver(in_bed, LIFT_CHAIN, out_bed, unmapped)
    coords = {}
    with open(out_bed) as f:
        for line in f:
            flds = line.rstrip("\n").split("\t")
            coords[flds[3]] = (flds[0], int(flds[1]), int(flds[2]))
    return coords


def ref_mismatches(variants, coords, db):
    """gnomAD IDs whose ref allele does not match the db genome at the given coords (or
    whose interval changed length in the liftOver)."""
    placed = [v for v in variants if v['gid'] in coords]
    chrom = coords[placed[0]['gid']][0]
    lo = min(coords[v['gid']][1] for v in placed)
    hi = max(coords[v['gid']][2] for v in placed)
    out = subprocess.run([TWOBITTOFA, "-seq=" + chrom, "-start={}".format(lo),
                          "-end={}".format(hi), "/gbdb/{0}/{0}.2bit".format(db), "stdout"],
                         capture_output=True, text=True, check=True).stdout
    seq = "".join(out.splitlines()[1:]).upper()
    bad = set()
    for v in placed:
        c, s, e = coords[v['gid']]
        if c != chrom or e - s != len(v['ref']) or seq[s - lo:e - lo] != v['ref']:
            bad.add(v['gid'])
    return bad


def build(db, outdir, tmp_dir):
    print("=== {} ===".format(db))
    os.makedirs(outdir, exist_ok=True)
    # gnomAD is on hg38; the hg19 build lifts the hg38 results
    tx = lib.get_transcript_info('hg38')
    region = "{}:{}-{}".format(tx['chrom'], tx['txStart'] + 1, tx['txEnd'])
    variants, stats, failed_only = read_joint(region)
    for k in sorted(stats):
        print("  joint VCF {}: {}".format(k, stats[k]))
    hgvs, pass_ids, checks = read_vep_hgvs(region)
    present_ids = set(v['gid'] for v in variants)
    print("  HGVS names on {}: {} of {} variants".format(
        MANE_ENST, sum(1 for v in variants if v['gid'] in hgvs), len(variants)))
    for k in sorted(checks):
        print("  WARNING: {}: {}".format(k, checks[k]))
    if pass_ids != present_ids:
        print("  WARNING: PASS records in the exomes/genomes VCFs but not in the joint "
              "present set: {}; the other way round: {}".format(
                  len(pass_ids - present_ids), len(present_ids - pass_ids)))

    for v in variants:
        classify(v)

    if db == 'hg38':
        coords = {v['gid']: (v['chrom'], v['start'], v['end']) for v in variants}
    else:
        coords = lift_to_hg19(variants, tmp_dir)
        lost = [v['gid'] for v in variants if v['gid'] not in coords]
        print("  liftOver: {} of {} variants not lifted{}".format(
            len(lost), len(variants), (": " + ", ".join(lost[:10])) if lost else ""))
    bad = ref_mismatches(variants, coords, db)
    if bad:
        print("  WARNING: {} variants dropped, ref allele does not match {}: {}".format(
            len(bad), db, ", ".join(sorted(bad)[:10])))
    placed = [v for v in variants if v['gid'] in coords and v['gid'] not in bad]

    counts = collections.Counter(v['code'] or 'none' for v in placed)
    print("  codes: " + "  ".join("{}={}".format(k, counts[k]) for k in sorted(counts)))
    print("  PM2_Supporting from the low-VAF recount: {}".format(
        sum(1 for v in placed if v['low_vaf'])))
    print("  BA1/BS1 with the low allele-balance caution: {}".format(
        sum(1 for v in placed if v['caution'])))
    guard = collections.Counter((v['code_unguarded'], v['code']) for v in placed
                                if v['code_unguarded'] and v['code_unguarded'] != v['code'])
    print("  changed by the BA1/BS1 group-size condition: " + (", ".join(
        "{} -> {}: {}".format(a, b or 'none', n) for (a, b), n in sorted(guard.items()))
        or "none"))

    as_file = os.path.join(outdir, "TP53AF.as")
    lib.write_autosql(as_file, AUTOSQL)
    bed = os.path.join(outdir, "TP53AF_{}.bed".format(db))
    with open(bed, 'w') as f:
        for v in placed:
            if v['code']:
                f.write(bed_row(v, hgvs, coords[v['gid']], db) + "\n")
    lib.run_sort_bed(bed)
    bb = os.path.join(outdir, "TP53AF{}.bb".format(db.capitalize()))
    subprocess.run(["bedToBigBed", "-as=" + as_file, "-type=bed9+16", "-tab",
                    "-extraIndex=name,hgvsp,gnomadId", bed, lib.chrom_sizes_path(db), bb],
                   check=True)
    print("  wrote {}".format(bb))

    placed.sort(key=lambda x: coords[x['gid']][1])
    keys = [gnomad_id(coords[v['gid']][0], coords[v['gid']][1] + 1, v['ref'], v['alt'])
            for v in placed]
    path = os.path.join(outdir, "TP53AF_present_{}.txt".format(db))
    with open(path, 'w') as f:
        f.write("\n".join(keys) + "\n")
    print("  wrote gnomAD present set: {} variants -> {}".format(len(keys), path))
    path = os.path.join(outdir, "TP53AF_presentValues_{}.tsv".format(db))
    with open(path, 'w') as f:
        f.write(VALUES_HEADER + "\n")
        for v, key in zip(placed, keys):
            f.write(values_row(v, hgvs, key) + "\n")
    print("  wrote {}".format(path))

    if db == 'hg38':
        fcoords = {v['gid']: (v['chrom'], v['start'], v['end']) for v in failed_only}
    else:
        fcoords = lift_to_hg19(failed_only, tmp_dir)
    fbad = ref_mismatches(failed_only, fcoords, db) if fcoords else set()
    fplaced = sorted((v for v in failed_only if v['gid'] in fcoords and v['gid'] not in fbad),
                     key=lambda x: fcoords[x['gid']][1])
    path = os.path.join(outdir, "TP53AF_failedOnly_{}.tsv".format(db))
    with open(path, 'w') as f:
        f.write("#key\tac\tan\tfilters\n")
        for v in fplaced:
            c, s, _e = fcoords[v['gid']]
            f.write("{}\t{}\t{}\t{}\n".format(gnomad_id(c, s + 1, v['ref'], v['alt']), v['ac'],
                                              v['an'], v['filters']))
    print("  wrote variants seen only in failed gnomAD calls: {} -> {}".format(
        len(fplaced), path))


def main():
    p = argparse.ArgumentParser(description=__doc__,
                                formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('-o', '--output-dir', default=DEFAULT_OUTDIR)
    p.add_argument('--db', action='append', help='hg38 or hg19 (repeat). Default hg38.')
    p.add_argument('--tmp-dir', default='/data/tmp', help='parent dir for temp files')
    args = p.parse_args()
    tmp_dir = tempfile.mkdtemp(prefix='tp53AF.', dir=args.tmp_dir)
    try:
        for db in (args.db if args.db else ['hg38']):
            build(db, args.output_dir, tmp_dir)
    finally:
        shutil.rmtree(tmp_dir)


if __name__ == "__main__":
    main()
