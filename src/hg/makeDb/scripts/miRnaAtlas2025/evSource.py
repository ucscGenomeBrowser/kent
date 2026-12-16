#!/usr/bin/env python
"""Classify the extracellular vesicle (EV) samples of the miRNATissueAtlas 2025 by the source the
vesicles were collected from, using NCBI BioSample attributes.

Usage: evSource.py <atlas_meta.parquet> <ena.tsv> <biosample.tsv> <cellosaurus.txt> <evOverrides.tsv>
                   <outLabels.tsv> <outSamples.tsv> [sampleMoves.tsv]

sampleMoves.tsv (cellLineGroups.py, from sampleFixes.tsv): samples of other atlas biotypes with
biotype EV are added; a non-empty tissue column replaces their atlas tissue label (sub row).
Atlas EV samples moved to another biotype or dropped (evSampleMoves.tsv) leave the EV set.

The atlas organ of an EV sample often describes the donor, not the vesicle source (breast milk EVs
are labeled breast, plasma of kidney patients kidney). Per sample, the values of source-describing
attributes (source_name, tissue, sample type, cell type, isolation source, ...) are matched, first
rule wins. Before the rules, evOverrides.tsv (hand-checked per study or atlas label) is applied;
its group "exclude" leaves the samples out.
  notEV          FFPE or surgical tissue sample (no EV isolation)       -> left out, for review
  cell culture   conditioned medium, supernatant, cell line, culture
  CSF, milk, saliva, urine, plasma, serum, whole blood
  other fluids   follicular/amniotic fluid, ascites, aqueous humor, tears, semen, lavage, bile
  tissue         EVs isolated from tissue (tissue, biopsy, explant)
  unknown        nothing matched: falls back to the atlas tissue label if that names a fluid, or
                 to cell culture if it is the name of a human Cellosaurus cell line
Outputs: outLabels: atlas organ, tissue, samples per source (review table)
         outSamples: sample, group, sub, evidence. sub = atlas tissue (cell line or tissue name).
"""
import sys, re, collections
import pandas as pd

metaFile, enaFile, bsFile, celloFile, overFile, outLabels, outSamples = sys.argv[1:8]
moveFile = sys.argv[8] if len(sys.argv) > 8 else None
over = pd.read_csv(overFile, sep='\t', dtype=str)
overStudy = dict(zip(over[over.keyType == 'study'].key, over[over.keyType == 'study'].group))
overLabel = dict(zip(over[over.keyType == 'label'].key, over[over.keyType == 'label'].group))

def norm(s):
    return re.sub(r'[-_ /.()]', '', s).lower()

# names and synonyms of human Cellosaurus entries
celloNames, names, human = set(), [], False
for line in open(celloFile, encoding='utf-8'):
    code, val = line[:2], line[5:].rstrip('\n')
    if code == 'ID':
        names, human = [val], False
    elif code == 'SY':
        names += [x.strip() for x in val.split(';')]
    elif code == 'OX' and 'NCBI_TaxID=9606' in val:
        human = True
    elif code == '//' and human:
        celloNames.update(norm(n) for n in names if n)

ORDER = ["plasma", "serum", "whole blood", "cerebrospinal fluid", "milk", "saliva", "urine",
         "other body fluids", "cell culture", "tissue"]
SOURCE_ATTR = re.compile(r'source|tissue|sample.?type|cell.?type|isolat|body|fluid|biomaterial|'
                         r'specimen|material|cell.?line', re.I)
RULES = [
    ("notEV", r'\bffpe\b|formalin|lobectomy|resection|wedge|lung explant|\blvrs\b'),
    ("milk", r'milk'),   # before culture: "milk cell" is a milk sample
    ("cell culture", r'conditioned|supernatant|culture|cell.?line|secreted|in vitro|'
                     r'\bmsc\b|stromal cell|stem cell|ipsc|derived cells|cells?\b(?!-free)'),
    ("cerebrospinal fluid", r'cerebrospinal|\bcsf\b'),
    ("saliva", r'saliva'),
    ("urine", r'urin'),
    ("plasma", r'plasma'),
    ("serum", r'serum|sera\b'),
    ("whole blood", r'\bblood\b'),
    ("other body fluids", r'follicular|amniotic|ascites|aqueous|tear|semen|seminal|lavage|bile|'
                          r'synovial|pleural|effusion'),
    ("tissue", r'tissue|biopsy|explant|tumou?r|placenta|adipose'),
]
LABEL_FALLBACK = {"plasma": "plasma", "serum": "serum", "blood": "whole blood",
                  "spinal_cord": "cerebrospinal fluid", "csf": "cerebrospinal fluid",
                  "milk": "milk", "saliva": "saliva", "urine": "urine",
                  "follicular_fluid": "other body fluids", "amniotic_fluid": "other body fluids"}

m = pd.read_parquet(metaFile)
ev = m[m.Biotype == 'EV']
if moveFile:
    mv = pd.read_csv(moveFile, sep='\t', dtype=str, keep_default_na=False)
    out = set(mv[mv.biotype != 'EV']['sample']) & set(ev.Sample)   # moved to another biotype or dropped
    ev = ev[~ev.Sample.isin(out)]
    print(f"{len(out)} EV samples moved out by {moveFile}", file=sys.stderr)
    mv = mv[mv.biotype == 'EV'].set_index('sample')
    add = m[m.Sample.isin(mv.index)].copy()
    if len(add) != len(mv):
        sys.exit(f"{moveFile}: {len(mv) - len(add)} EV samples not in {metaFile}")
    add['Tissue'] = [mv.tissue[s] or t for s, t in zip(add.Sample, add.Tissue.astype(str))]
    ev = pd.concat([ev.astype({'Tissue': str}), add.astype({'Tissue': str})])
    print(f"{len(add)} samples added from {moveFile}", file=sys.stderr)
ena = pd.read_csv(enaFile, sep='\t', dtype=str)[['run_accession', 'sample_accession', 'study_accession']]
run2study = ena.set_index('run_accession').study_accession
bs = pd.read_csv(bsFile, sep='\t', dtype=str).dropna(subset=['value'])
bs = bs[bs.attribute.str.contains(SOURCE_ATTR)]
text = bs.groupby('sample_accession').value.apply(lambda v: ' | '.join(v))
run2text = ena.assign(t=ena.sample_accession.map(text)).set_index('run_accession').t

counts = collections.defaultdict(collections.Counter)
rows = []
for smp, org, tis in zip(ev.Sample, ev.Organ_system, ev.Tissue):
    t = run2text.get(smp)
    t = '' if pd.isna(t) else t
    study = run2study.get(smp)
    if study in overStudy or tis in overLabel:
        src = overStudy.get(study) or overLabel[tis]
        counts[(org, tis)][src] += 1
        rows.append((smp, src, tis.replace('_', ' '), 'override ' + (study if study in overStudy else tis)))
        continue
    src = next((g for g, pat in RULES if re.search(pat, t, re.I)), None)
    if src == "whole blood" and tis in ("plasma", "serum"):
        src = None   # a bare "blood" in BioSample is weaker than the atlas plasma/serum label
    if src is None:
        src = LABEL_FALLBACK.get(tis) or LABEL_FALLBACK.get(org)
        ev_ = 'atlas label'
        if src is None and norm(tis) in celloNames:
            src, ev_ = "cell culture", 'atlas label is a Cellosaurus cell line'
        if src is None:
            src, ev_ = "unknown", ''
    else:
        ev_ = t[:80]
    counts[(org, tis)][src] += 1
    rows.append((smp, src, tis.replace('_', ' '), ev_))

srcs = ORDER + ["notEV", "exclude", "unknown"]
with open(outLabels, 'w') as f:
    f.write('organ\ttissue\tsamples\t' + '\t'.join(srcs) + '\n')
    for (org, tis), c in sorted(counts.items(), key=lambda kv: -sum(kv[1].values())):
        f.write(f"{org}\t{tis}\t{sum(c.values())}\t" + '\t'.join(str(c[s]) for s in srcs) + '\n')
with open(outSamples, 'w') as f:
    f.write('sample\tgroup\tsub\tevidence\n')
    for smp, src, sub, e in sorted(rows, key=lambda r: (srcs.index(r[1]), r[2], r[0])):
        f.write(f"{smp}\t{src}\t{sub}\t{e}\n")
tot = collections.Counter(r[1] for r in rows)
for s in srcs:
    print(f"{s}\t{tot[s]}", file=sys.stderr)
