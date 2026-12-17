#!/usr/bin/env python
"""Rows and sub rows of the miRNATissueAtlas 2025 extracellular vesicle track (miRnaAtlas2025EV).

Usage: evSubRows.py <evSourceSamples.tsv> <hsa_disease.tsv> <ena.tsv> <evSubRows.tsv> <out.tsv>

Rows are the vesicle sources of evSource.py (cell culture EVs are a track of their own, excluded
samples are left out). Sub rows:
  plasma, serum, whole blood, cerebrospinal fluid, saliva, urine, follicular fluid: donor status (hsa_disease.tsv
      category); disease classes with fewer than MIN_DISEASE samples in a row are pooled as
      "other disease"
  milk: none (one sub row named like the row; the mouseover shows no sub row table)
  other body fluids, tissue surface, tissue: the fluid, surface or tissue, from evSubRows.tsv
      (hand-checked per study); tissue surface = EVs collected from organ surfaces at surgery
evSubRows.tsv (study, titleMatch, group, sub, status, note): first matching line per sample; an
optional regex titleMatch on the ENA sample title splits a study by sample (PRJNA895081: fluids of
ovarian cancer patients go to their fluid rows); a non-empty group replaces the row, a non-empty
status the donor status. Every sample of the other body fluids and tissue rows must match a line.
Output: sample, group, sub (miRnaAtlas2025ToHeatmap.py --sampleGroups --keepSubOrder), rows in ORDER,
sub rows healthy, cancer, disease classes (alphabetical), other disease, status unknown.
"""
import sys, re, collections
import pandas as pd

srcFile, diseaseFile, enaFile, subFile, outFile = sys.argv[1:6]

ORDER = ["plasma", "serum", "whole blood", "cerebrospinal fluid", "milk", "saliva", "urine",
         "follicular fluid", "other body fluids", "tissue surface", "tissue"]
STATUS_ROWS = {"plasma", "serum", "whole blood", "cerebrospinal fluid", "saliva", "urine",
               "follicular fluid"}
CURATED_ROWS = {"other body fluids", "tissue surface", "tissue"}
SKIP = {"exclude", "notEV", "unknown", "cell culture"}
MIN_DISEASE = 10
STATUS_LABEL = {"healthy": "healthy", "cancer": "cancer", "normalAdjacent": "normal adjacent",
                "cardiovascular": "cardiovascular disease", "infection": "infection",
                "inflammatory": "inflammatory disease", "kidney": "kidney disease",
                "metabolic": "metabolic disease", "neuro": "neurological disease",
                "reproductive": "reproductive disorder", "unknown": "status unknown"}
NOT_DISEASE = {"healthy", "cancer", "normalAdjacent", "unknown"}

src = pd.read_csv(srcFile, sep='\t', dtype=str)
src = src[~src.group.isin(SKIP)]
cat = pd.read_csv(diseaseFile, sep='\t', dtype=str).set_index('sample').category
ena = pd.read_csv(enaFile, sep='\t', dtype=str, usecols=['run_accession', 'study_accession',
                                                          'sample_title']).set_index('run_accession')
rules = pd.read_csv(subFile, sep='\t', dtype=str, keep_default_na=False)

out, err = [], collections.Counter()
for smp, grp in zip(src['sample'], src.group):
    study = ena.study_accession.get(smp)
    title = ena.sample_title.get(smp)
    title = '' if pd.isna(title) else title
    status = cat.get(smp, 'unknown')
    sub = None
    for r in rules.itertuples():
        if r.study == study and (not r.titleMatch or re.search(r.titleMatch, title)):
            grp = r.group or grp
            sub = r.sub or None
            status = r.status or status
            break
    if grp in STATUS_ROWS:
        sub = status
    elif grp == "milk":
        sub = "milk"
    elif grp in CURATED_ROWS and sub is None:
        err[(grp, study)] += 1
        continue
    out.append((smp, grp, sub))
if err:
    sys.exit("samples without a line in evSubRows.tsv: " +
             ", ".join(f"{g} {s} ({n})" for (g, s), n in err.items()))

df = pd.DataFrame(out, columns=['sample', 'group', 'sub'])
# pool the small disease classes of each status row
isStatus = df.group.isin(STATUS_ROWS)
size = df[isStatus].groupby(['group', 'sub']).size()
small = {k for k, n in size.items() if k[1] not in NOT_DISEASE and n < MIN_DISEASE}
df['sub'] = [("other disease" if (g, s) in small else STATUS_LABEL.get(s, s)) if g in STATUS_ROWS
             else s for g, s in zip(df.group, df['sub'])]
unknownRows = set(df.group) - set(ORDER)
if unknownRows:
    sys.exit(f"rows not in ORDER: {sorted(unknownRows)}")
# sample order = row and sub row order (miRnaAtlas2025ToHeatmap.py --keepSubOrder): donor status
# rows healthy, cancer, disease classes alphabetically, other disease, status unknown; other rows
# alphabetically
FIRST = {"healthy": 0, "cancer": 1, "other disease": 3, "status unknown": 4}
def subKey(g, s):
    return (FIRST.get(s, 2), s) if g in STATUS_ROWS else (0, s)
df['o'] = [(ORDER.index(g),) + subKey(g, s) for g, s in zip(df.group, df['sub'])]
df = df.sort_values('o', kind='stable').drop(columns='o')
df.to_csv(outFile, sep='\t', index=False)
for (g, s), n in df.groupby(['group', 'sub'], sort=False).size().items():
    print(f"{g}\t{s}\t{n}", file=sys.stderr)
