#!/usr/bin/env python
"""Classify miRNATissueAtlas 2025 samples as healthy / cancer / other from SRA BioSample metadata.

Usage: classifyDisease.py <atlas_meta.parquet> <ena.tsv> <biosample.tsv> <out.tsv>

Aim: high precision, low recall. A sample is only labeled when one of its disease-related
BioSample attributes says so explicitly. Only attribute VALUES are matched (attribute names like
'cancer status' would give false hits). The study title is not used, because studies usually
contain patients and controls; it is written to the output for review.

Per attribute value, in this order:
  normalAdjacent  tissue next to a tumor (value mentions adjacent / paratumor / ...)
  healthy         value negates a disease ('cancer-free', 'non-cancer', 'no disease'),
                  or the value of a disease-type attribute is only a healthy term
                  ('Healthy', 'Control', 'Normal', 'Healthy control', '1-Control', 'No' ...)
  cancer          value names a cancer
  disease         value names another disease (category: neuro, metabolic, ...)
Per sample: normalAdjacent > cancer > disease > healthy > unknown. Conflicting healthy and
disease values (e.g. 'disease: control' + 'diagnosis: asthma') give the disease.

Output columns: sample, biotype, organ, tissue, project, study, status, category, evidence,
  diseaseAttrs, studyTitle
  status:   healthy | normalAdjacent | cancer | disease | unknown
  category: cancer, neuro, ..., for disease; else the status
"""
import sys, re
import pandas as pd

metaFile, enaFile, bsFile, outFile = sys.argv[1:5]

# attributes that describe the disease state of the donor or sample
DISEASE_ATTR = re.compile(r'disease|diagn|condition|health|phenotyp|subject status|cancer status|'
                          r'tumou?r status|is_tumor|histolog|clinical|group|case|sample_type|'
                          r'sample type|tissue type|tissue_type|patholog|source_name|cell type|cell_type|tissue$')
SKIP_ATTR = re.compile(r'smoking|menopaus|pregnan|nutrition|medication|treatment|age|sex|gender|'
                       r'batch|replicate|kit|race|ethnic|time|patient ?id|dev_stage|risk|msc|grade|stage')
# attributes where a bare 'No' / 'Negative' means: does not have the disease
STATUS_ATTR = re.compile(r'(cancer|tumou?r|disease) status|is_tumor')
# 2026-12-15: a tissue / source value that starts with 'healthy' ('tissue: healthy colon',
# 'healthy skin'); checked last, after all disease patterns
TISSUE_ATTR = re.compile(r'^(tissue|source_name|tissue_type|tissue type)$')
HEALTHY_TISSUE = re.compile(r'^\W*healthy\b', re.I)

ADJACENT = re.compile(r'adjacent|paratumou?r|para-tumou?r|peritumou?r|tumou?r[- ]free margin|'
                      r'non[- ]?tumou?r(al)? tissue|paired normal|normal[- ]appearing', re.I)
NEGATED = re.compile(r'(cancer|tumou?r|disease)[- ]free|non[- ]?(cancer|tumou?r|disease|malignan)|'
                     r'\bno (cancer|tumou?r|disease)|without (cancer|disease)', re.I)
HEALTHY_ONLY = re.compile(r'^\W*(\d+\W*)?(healthy|normal|control|controls|healthy controls?|'
                          r'healthy (subjects?|donors?|volunteers?|individuals?|people|adults?)|'
                          r'normal controls?|normal (tissue|donors?|subjects?)|non[- ]?diseased|'
                          r'disease[- ]free|cancer[- ]free|hc|none)\W*$', re.I)
STATUS_NO = re.compile(r'^\W*(\d+\W*)?(no|negative|false|0)\W*$', re.I)
CANCER = re.compile(r'cancer|carcinoma|tumou?r|neoplas|malignan|metasta|leuka?emia|lymphoma|'
                    r'myeloma|melanoma|glioma|glioblastoma|astrocytoma|blastoma|sarcoma|adenoma|'
                    r'mesothelioma|seminoma|myelodysplas|\bmds\b|\baml\b|\bcll\b|\bt-all\b|\bhcc\b|'
                    r'\bnsclc\b|\bcrc\b|\bpdac\b|\bccrcc\b|\bluad\b|\blusc\b', re.I)
DISEASES = [(re.compile(p, re.I), c) for p, c in [
    (r'alzheimer|parkinson|dementia|huntington|amyotrophic|\bals\b|multiple sclerosis|epilep|'
     r'schizophren|bipolar|depress|autis|stroke|migraine|neuropath|creutzfeldt|alcohol use|\baud\b|'
     r'traumatic brain', 'neuro'),
    (r'heart failure|cardiomyopath|myocardial|infarct|coronary|atheroscl|hypertens|\blvad\b|'
     r'arrhythm|atrial fibrillation|aneurysm', 'cardiovascular'),
    (r'diabet|obes|metabolic syndrome|nafld|nash|steatohepat|fatty liver|insulin resist', 'metabolic'),
    (r'sepsis|septic|infect|covid|sars-cov|\bhiv\b|hepatitis|\bhcv\b|\bhbv\b|tubercul|malaria|'
     r'influenza', 'infection'),
    (r'crohn|colitis|\bibd\b|arthritis|lupus|\bsle\b|psoria|asthma|copd|\bild\b|fibrosis|cirrho|'
     r'autoimmun|celiac|dermatitis|lichen', 'inflammatory'),   # lichen: 2026-12-15
    (r'preeclampsia|pre-eclampsia|eclampsia|gestational diabetes|preterm|miscarriage|'
     r'endometriosis|polycystic|pcos|infertil|implantation failure', 'reproductive'),
    (r'kidney disease|renal failure|\bckd\b|nephropath|glomerul|transplant', 'kidney'),
]]

def classifyValue(attr, value):
    """Return (status, category) for one attribute value, or None."""
    if ADJACENT.search(value):
        return 'normalAdjacent', 'normalAdjacent'
    if NEGATED.search(value) or HEALTHY_ONLY.match(value):
        return 'healthy', 'healthy'
    if STATUS_ATTR.search(attr) and STATUS_NO.match(value):
        return 'healthy', 'healthy'
    if CANCER.search(value):
        return 'cancer', 'cancer'
    for rx, cat in DISEASES:
        if rx.search(value):
            return 'disease', cat
    if TISSUE_ATTR.match(attr) and HEALTHY_TISSUE.match(value):
        return 'healthy', 'healthy'
    return None

RANK = {'normalAdjacent': 0, 'cancer': 1, 'disease': 2, 'healthy': 3}

meta = pd.read_parquet(metaFile)
ena = pd.read_csv(enaFile, sep='\t', dtype=str).set_index('run_accession')
bs = pd.read_csv(bsFile, sep='\t', dtype=str).dropna(subset=['value'])
bs['al'] = bs.attribute.str.lower()
bs = bs[bs.al.str.contains(DISEASE_ATTR) & ~bs.al.str.contains(SKIP_ATTR)]
bs = bs[~bs.value.str.lower().isin(['missing', 'not applicable', 'not collected', 'na', 'n/a', ''])]

bySample = {}
for s, a, v in zip(bs.sample_accession, bs.al, bs.value):
    bySample.setdefault(s, []).append((a, v))

out = []
for r in meta.itertuples():
    e = ena.loc[r.Sample] if r.Sample in ena.index else None
    study = e.study_accession if e is not None else r.Project
    stitle = e.study_title if e is not None else ''
    attrs = bySample.get(e.sample_accession, []) if e is not None else []
    hits = []
    for a, v in attrs:
        res = classifyValue(a, v)
        if res:
            hits.append((RANK[res[0]], res[0], res[1], f"{a}: {v}"))
    if hits:
        _, status, cat, ev = min(hits)
    else:
        status, cat, ev = 'unknown', 'unknown', ''
    out.append([r.Sample, r.Biotype, r.Organ_system, r.Tissue, r.Project, study, status, cat, ev,
                ' | '.join(f"{a}: {v}" for a, v in attrs), stitle])

df = pd.DataFrame(out, columns=['sample', 'biotype', 'organ', 'tissue', 'project', 'study', 'status',
                                'category', 'evidence', 'diseaseAttrs', 'studyTitle'])
df.to_csv(outFile, sep='\t', index=False)
print(pd.crosstab(df.status, df.biotype, margins=True).to_string(), file=sys.stderr)
