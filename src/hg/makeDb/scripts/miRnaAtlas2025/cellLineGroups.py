#!/usr/bin/env python
"""Assign the cell line labels of the miRNATissueAtlas 2025 to cell line groups (heatmap rows).

Usage: cellLineGroups.py <cellLineCellosaurus.tsv> <cellLineAliases.tsv> <atlas_meta.parquet>
           <ena.tsv> <biosample.tsv> <sampleFixes.tsv> <outLabels.tsv> <outSamples.tsv> <outMoves.tsv>
           [tissueSampleMoves.tsv]

Inputs: cellosaurusMap.py output (atlas label -> Cellosaurus entry) and the manual alias table
(checked labels: alias, keep, primary, byStage, byEna, exclude). Rules, first that applies:
  1. alias table: its group (byStage: split by differentiation stage, byEna: pluripotent stem
     cells resolved per sample from ENA/BioSample, see resolvePsc; exclude: not a cell line,
     each sample must then match a row of sampleFixes.tsv)
  2. Cellosaurus entry:
     a. embryonic stem cell / induced pluripotent stem cell    -> pluripotent stem cells
     b. leukemia/lymphoma/myeloma or a blood cell type          -> blood and immune
     c. cancer line: the organ of its disease (NCIt term)       -> DISEASE_GROUP
        (not the sampling site: MCF-7 and K-562 come from a pleural effusion)
     d. otherwise cell type, then site of origin                -> CELLTYPE_GROUP, SITE_GROUP
  3. labels without a Cellosaurus entry (primary cells, mixed): the atlas label  -> LABEL_GROUP
Output: outLabels: label, organ, samples, group, rule, evidence (for review)
        outSamples: sample, group, sub (input of miRnaAtlas2025ToHeatmap.py --sampleGroups).
        Samples in group order (ORDER); sub = the cell line (Cellosaurus name if known);
        excluded samples are left out.
        outMoves: sample, study, label, biotype, organ, tissue, status: samples labelled as cell
        lines that sampleFixes.tsv moves to another biotype (tissue, EV) or drops
        (miRnaAtlas2025ToHeatmap.py --moveSamples).
Pluripotent stem cells: hESC and iPSC share one row (sub rows "hESC <line>", "naive hESC <line>",
"iPSC <line or study>"), grouped by the origin of the line, not by the study label; differentiated
samples go to their lineage or to "PSC-derived germ layers". Sub rows of the pluripotent row with
at most POOL samples are pooled as "<kind> other".
"""
import sys, re, csv, collections
import pandas as pd

celloFile, aliasFile, metaFile, enaFile, bsFile, fixFile, outFile, outSamples, outMoves = sys.argv[1:10]
# optional: tissueSampleMoves.tsv, samples with biotype cell_line there (atlas tissue samples that are
# cultured cells, or atlas cell lines regrouped; organ = our group, tissue = sub row), added to outSamples
tissueMovesFile = sys.argv[10] if len(sys.argv) > 10 else None

# 2026-12-15: + oral cavity, placenta and umbilical cord, muscle, adipose (same rows as the tissue tracks)
ORDER = ["nervous system", "eye", "thyroid", "heart and vessels", "blood and immune",
         "lung and airways", "oral cavity", "GI tract", "liver and pancreas", "kidney (embryonic)",
         "kidney and urinary tract", "male reproductive", "female reproductive",
         "placenta and umbilical cord", "breast", "muscle", "bone and connective tissue", "adipose",
         "skin", "pluripotent stem cells", "PSC-derived germ layers", "somatic stem cells",
         "other"]

BLOOD = re.compile(r'leuk|lymphom|myelom|sezary|T-cell|B-cell|monocyt|macrophag|natural killer', re.I)
DISEASE_GROUP = [  # (regex on the NCIt disease, group); first match wins
    (r'neuroblastoma|glioblastoma|glioma|oligodendrogliom|medulloblastoma', "nervous system"),
    (r'retinoblastoma|uveal', "eye"),
    (r'thyroid', "thyroid"),
    (r'lung|bronch', "lung and airways"),
    (r'colon|colorectal|rectal|gastric|stomach|esophag', "GI tract"),
    (r'hepat|liver|cholangio|pancrea', "liver and pancreas"),
    (r'renal|kidney', "kidney and urinary tract"),
    (r'prostat', "male reproductive"),
    (r'cervi|ovar|endometri|uter', "female reproductive"),
    (r'breast', "breast"),
    (r'osteosarcoma|sarcoma', "bone and connective tissue"),
    (r'melanoma|skin', "skin"),
]
CELLTYPE_GROUP = [
    (r'endothelial', "heart and vessels"),
    (r'retinal|muller', "eye"),
    (r'keratinocyte', "skin"),
    (r'stellate', "liver and pancreas"),
]
SITE_GROUP = [
    (r'endotheli|umbilical|vein|artery', "heart and vessels"),
    (r'kidney', "kidney and urinary tract"),
    (r'eye|retina|cornea', "eye"),
    (r'lung|bronch', "lung and airways"),
    (r'breast', "breast"),
    (r'liver', "liver and pancreas"),
    (r'skin|foreskin', "skin"),
    (r'bone', "bone and connective tissue"),
]
LABEL_GROUP = {  # atlas label (Tissue) of labels without a Cellosaurus entry
    "brain": "nervous system", "neuron": "nervous system", "astrocyte": "nervous system",
    "cerebellum": "nervous system", "neuroblastoma": "nervous system",
    "neural_progenitor": "nervous system", "neural_stem_cells": "nervous system",
    "retina": "eye", "conjunctiva": "eye",
    "thyroid": "thyroid",
    "heart": "heart and vessels", "artery": "heart and vessels",
    "lymphocyte": "blood and immune", "natural_killer": "blood and immune",
    "cd34": "blood and immune", "cd4": "blood and immune",
    "lung": "lung and airways", "bronchus": "lung and airways", "epithelium": "lung and airways",
    "pharynx": "lung and airways",
    "colon": "GI tract", "stomach": "GI tract", "esophagus": "GI tract",
    "oral_cavity": "oral cavity", "HGEPp": "oral cavity",
    "liver": "liver and pancreas", "HCC": "liver and pancreas", "bile_duct": "liver and pancreas",
    "pancreas": "liver and pancreas",
    "kidney": "kidney and urinary tract", "bladder": "kidney and urinary tract",
    "prostate": "male reproductive",
    "ovary": "female reproductive", "cervix": "female reproductive",
    "uterus": "female reproductive", "placenta": "placenta and umbilical cord",
    "glandular_breast_tissue": "breast", "HUMEC": "breast",
    "bone": "bone and connective tissue", "cartilage": "bone and connective tissue",
    "limb_muscle": "muscle", "adipose": "adipose",
    "skin": "skin", "melanocyte": "skin", "fibroblast": "skin", "keratinocyte": "skin",
    "dermis": "skin", "foreskin": "skin",
    "iPSC": "pluripotent stem cells", "embryo": "pluripotent stem cells", "BMSC": "somatic stem cells",
    "mesenchymal_stem_cells": "somatic stem cells",
    "umbilical_cord": "placenta and umbilical cord", "NCI_60_cancer_panel": "other",
}

SUB_NAME = {"pharynx": "nasopharynx"}   # display name of generic atlas labels (sub rows); pharynx: NPC lines

# Pluripotent stem cells. byEna = atlas labels embryo and iPSC (generic): resolved per sample.
# ENA cell_line, else cell_type -> hESC line (Cellosaurus)
ESC_LINE = {
    "H1": "H1", "H1 ESC": "H1",                       # CVCL_9771
    "H9": "H9",                                       # CVCL_9773
    "HS181": "HS181", "HS360": "HS360", "HS401": "HS401",   # CVCL_C229, CVCL_C202, CVCL_C212
    "ELF embryonic stem cell": "ELF1",                # CVCL_C115, naive hESC
    "Lis38": "Lis38", "Lis39": "Lis39",               # CVCL_Y364, CVCL_Y365
    "Lis45": "Lis45", "Lis46": "Lis46",               # not in Cellosaurus 57.0
}
NAIVE_LINES = {"HNES1", "ELF1"}
NAIVE_STUDY = {"PRJNA859152": r"virgin|naive"}   # Lis lines: naive or primed per sample title
# hESC differentiated in the study: (study, regex on sample_title) -> (group, sub row)
ESC_DIFF = [("PRJNA931236", r"\bD(16|30)\b", "blood and immune", "H1-derived hematopoietic")]
# PCBC (PRJNA338817, WiCell): BioSample cell_subtype = stage
PCBC_STAGE = {"EB": "embryoid bodies", "ECTO": "ectoderm", "DE": "definitive endoderm",
              "MESO-5": "mesoderm", "MESO-15": "mesoderm", "MESO-30": "mesoderm"}
# sub rows of pluripotent lines labelled by the alias table
PSC_SUB = {"H9": "hESC H9", "H7": "hESC H7", "HNES1": "naive hESC HNES1", "STS": "iPSC STS"}
PSC = "pluripotent stem cells"
POOL = 2   # pluripotent sub rows with <= POOL samples -> "<kind> other"


def resolvePsc(smp, lab):
    """byEna sample -> (group, sub row)"""
    if smp not in enaRun.index:
        sys.exit(f"{smp} ({lab}): not in ENA metadata")
    e = enaRun.loc[smp]
    sd = e.study_accession
    if sd == "PRJNA338817":     # PCBC: ESC and iPSC lines, undifferentiated (SC) and germ layers
        b = bsAttr.get(e.sample_accession, {})
        ct, cs, cl = b.get('cell_type'), b.get('cell_subtype'), b.get('cell_line')
        if cs != 'SC':
            return "PSC-derived germ layers", PCBC_STAGE[cs]
        if ct == 'ESC':
            return PSC, "hESC " + ("H9" if cl == "H9" else "PCBC lines")
        return PSC, "iPSC PCBC lines"
    if sd == "PRJNA314028":     # iPSC -> hypothalamic NPY/AgRP neurons, day in ENA cell_type
        day = int(re.search(r'day (\d+)', e.cell_type).group(1))
        return ((PSC, "iPSC hypothalamic study") if day == 0
                else ("nervous system", "iPSC-derived hypothalamic neurons"))
    if sd == "PRJNA341998":     # GEO GSE86227: CV-hIPS-B (CVCL_1N86), undifferentiated, ASO/saline
        return PSC, "iPSC CVB"
    if sd == "PRJNA299648":
        return PSC, "iPSC LCL-reprogrammed"
    for s, pat, g, sub in ESC_DIFF:
        if sd == s and re.search(pat, e.sample_title):
            return g, sub
    cl = e.cell_line or e.cell_type
    if cl not in ESC_LINE:
        sys.exit(f"{smp} ({lab}, {sd}): ENA line '{cl}' not in ESC_LINE")
    line = ESC_LINE[cl]
    naive = line in NAIVE_LINES or (sd in NAIVE_STUDY and re.search(NAIVE_STUDY[sd], e.sample_title))
    return PSC, ("naive hESC " if naive else "hESC ") + line


def firstMatch(rules, text):
    for pat, grp in rules:
        if text and re.search(pat, text, re.I):
            return grp
    return None

aliases = {r['atlasLabel']: r for r in csv.DictReader(open(aliasFile), delimiter='\t')}
rows = []
for r in csv.DictReader(open(celloFile), delimiter='\t'):
    lab, n = r['tissue'], int(r['samples'])
    a = aliases.get(lab)
    if a:
        grp, rule = a['group'] or '-', 'alias:' + a['action']
        ev = ' '.join(x for x in (a['cellosaurusAC'], a['name']) if x)
    elif r['match'] != 'none':
        ev = f"{r['ac']} {r['id']}"
        cat, dis, ct, site = r['category'], r['disease'], r['cellType'], r['site']
        if re.search(r'embryonic stem cell', cat, re.I):
            grp, rule = "pluripotent stem cells", 'category'
        elif re.search(r'pluripotent stem cell', cat, re.I):
            grp, rule = "pluripotent stem cells", 'category'
        elif re.search(r'stem cell', cat, re.I):
            grp, rule = "somatic stem cells", 'category'
        elif BLOOD.search(dis) or BLOOD.search(ct):
            grp, rule = "blood and immune", 'blood'
        elif cat == 'Cancer cell line' and firstMatch(DISEASE_GROUP, dis):
            grp, rule = firstMatch(DISEASE_GROUP, dis), 'disease: ' + dis.split(';')[0]
        elif firstMatch(CELLTYPE_GROUP, ct):
            grp, rule = firstMatch(CELLTYPE_GROUP, ct), 'cell type: ' + ct
        elif firstMatch(SITE_GROUP, site):
            grp, rule = firstMatch(SITE_GROUP, site), 'site: ' + site
        else:
            grp, rule = None, 'unassigned'
    else:
        grp, rule, ev = LABEL_GROUP.get(lab), 'atlas label', ''
    if grp is None:
        grp, rule = 'UNASSIGNED', rule
    rows.append([lab, r['organ'], n, grp, rule, ev,
                 (a['name'] if a and a['name'] else (r['id'] if not a and r['match'] != 'none'
                  else SUB_NAME.get(lab, lab.replace('_', ' '))))])

with open(outFile, 'w') as out:
    out.write('label\torgan\tsamples\tgroup\trule\tevidence\n')
    for row in rows:
        out.write('\t'.join(map(str, row[:6])) + '\n')

tot = collections.Counter()
for row in rows:
    tot[row[3]] += row[2]
for g in ORDER + sorted(set(tot) - set(ORDER)):
    if tot[g]:
        print(f"{g}\t{tot[g]}", file=sys.stderr)

# per sample: group and sub row (cell line); byStage labels split by BioSample differentiation stage
m = pd.read_parquet(metaFile)
m = m[m.Biotype == 'cell_line']
ena = pd.read_csv(enaFile, sep='\t', dtype=str, keep_default_na=False)
bs = pd.read_csv(bsFile, sep='\t', dtype=str, keep_default_na=False)
bsAttr = collections.defaultdict(dict)
for sa, at, v in zip(bs.sample_accession, bs.attribute, bs.value):
    bsAttr[sa].setdefault(at, v)
fixes = list(csv.DictReader(open(fixFile), delimiter='\t'))
stage = bs[bs.attribute == 'differentiation stage'].set_index('sample_accession').value
runStage = ena.assign(stage=ena.sample_accession.map(stage)).set_index('run_accession').stage
enaRun = ena.set_index('run_accession')
byLabel = {(row[1], row[0]): row for row in rows}
out, moves = [], []
for smp, org, lab in zip(m.Sample, m.Organ_system, m.Tissue):
    row = byLabel[(org, lab)]
    grp, rule, name = row[3], row[4], row[6]
    if rule == 'alias:exclude':   # not a cell line by its label: per study in sampleFixes.tsv
        e = enaRun.loc[smp] if smp in enaRun.index else None
        fx = [f for f in fixes if e is not None and f['study'] == e.study_accession
              and f['atlasLabel'] == lab and re.search(f['titleMatch'] or '', e.sample_title)]
        if len(fx) != 1:
            sys.exit(f"{smp} ({lab}): {len(fx)} matching rows in {fixFile}")
        fx = fx[0]
        if fx['action'] == 'cell_line':
            out.append((ORDER.index(fx['group']), smp, fx['group'], fx['sub']))
        else:
            moves.append((smp, fx['study'], lab, fx['action'], fx['organ'], fx['tissue'], fx['status']))
        continue
    if rule == 'alias:byStage':
        st = runStage.get(smp)
        if pd.isna(st):
            sys.exit(f"{smp} ({lab}): no differentiation stage in BioSample")
        grp, name = ((PSC, "iPSC NOCICEPTRA") if st == 'iPSC'
                     else ("nervous system", f"{name} iPSC-derived neural"))
    elif rule == 'alias:byEna':
        grp, name = resolvePsc(smp, lab)
    elif grp == PSC:
        name = PSC_SUB.get(name, name)
    out.append((ORDER.index(grp), smp, grp, name))
if tissueMovesFile:
    tm = pd.read_csv(tissueMovesFile, sep='\t', dtype=str, keep_default_na=False)
    tm = tm[tm.biotype == 'cell_line']
    out = [o for o in out if o[1] not in set(tm['sample'])]   # a listed atlas cell line: new group/sub wins
    for smp, grp, sub in zip(tm['sample'], tm.organ, tm.tissue):
        if grp not in ORDER:
            sys.exit(f"{smp}: group '{grp}' of {tissueMovesFile} not in ORDER")
        out.append((ORDER.index(grp), smp, grp, sub))
# pool small pluripotent sub rows by kind (hESC, naive hESC, iPSC)
nSub = collections.Counter(name for _, _, grp, name in out if grp == PSC)
def pooled(grp, name):
    if grp != PSC or nSub[name] > POOL:
        return name
    return re.match(r'(naive hESC|hESC|iPSC) ', name).group(1) + " other"
with open(outSamples, 'w') as f:
    f.write('sample\tgroup\tsub\n')
    for _, smp, grp, name in sorted(out):
        f.write(f"{smp}\t{grp}\t{pooled(grp, name)}\n")
with open(outMoves, 'w') as f:
    f.write('sample\tstudy\tlabel\tbiotype\torgan\ttissue\tstatus\n')
    for mv in sorted(moves):
        f.write('\t'.join(mv) + '\n')
nTm = int((~tm['sample'].isin(m.Sample)).sum()) if tissueMovesFile else 0
print(f"{len(out)} samples written ({nTm} from atlas tissue, tissueSampleMoves), "
      f"{len(moves)} moved or dropped (sampleFixes), "
      f"{len(m) - (len(out) - nTm) - len(moves)} excluded", file=sys.stderr)
