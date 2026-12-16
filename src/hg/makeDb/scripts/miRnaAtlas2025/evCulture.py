#!/usr/bin/env python
"""Group the cell culture EV samples of the miRNATissueAtlas 2025 (vesicles from conditioned medium)
by the anatomical groups of the tissue tracks; sub rows are the cells.

Usage: evCulture.py <evSourceSamples.tsv> <atlas_meta.parquet> <ena.tsv> <biosample.tsv>
                    <cellLineGroups.tsv> <anatomyGroups.py> <evCultureFixes.tsv> <out.tsv>

Per sample, first rule that applies:
  1. evCultureFixes.tsv (hand-checked per study; optional regex 'match' on the BioSample cell_type and ENA cell_line
     for studies with several cell types). Required for samples whose atlas label is a body fluid
     (blood, plasma, saliva): there the label says nothing about the cells.
  2. LABEL_FIX: atlas labels anatomyGroups.py has no or a different group for (cells, not tissue)
  3. atlas label is a cell line with a Cellosaurus entry (cellLineGroups.py output): its cell line
     group, translated to the anatomical group (CELLLINE_TO_ANATOMY); sub row = Cellosaurus name
  4. anatomyGroups.groupOf(atlas organ, atlas label)
Output: sample, group, sub (miRnaAtlas2025ToHeatmap.py --sampleGroups), groups in anatomyGroups ORDER.
"""
import sys, re, csv, importlib.util
import pandas as pd

(srcFile, metaFile, enaFile, bsFile, clgFile, agFile, fixFile, outFile) = sys.argv[1:9]

spec = importlib.util.spec_from_file_location("anatomyGroups", agFile)
ag = importlib.util.module_from_spec(spec); spec.loader.exec_module(ag)

IMMUNE = "immune cells and lymphoid organs"
FLUID_LABELS = {"blood", "plasma", "saliva", "serum", "urine"}
LABEL_FIX = {  # atlas label -> (group, sub row)
    "PBMC": (IMMUNE, "PBMC"),
    "podocyte": ("kidney and urinary tract", "podocyte"),
    "paraspinal_muscle": ("muscle", "paraspinal muscle"),
    "umbilical_cord": ("placenta and umbilical cord", "umbilical cord"),
    "embryo": ("stem cells", "hESC"),
    "ltNES": ("nervous system", "neural stem cells"),                # lt-NES cells: neural stem cell line (2026-12-15)
    "amniotic_fluid": ("stem cells", "amniotic fluid stem cells"),   # EVs of hAFS cells, not of the fluid
}
CELLLINE_TO_ANATOMY = {
    "nervous system": "nervous system", "eye": "eye", "thyroid": "thyroid",
    "heart and vessels": "blood vessels", "blood and immune": IMMUNE,
    "lung and airways": "lung and airways", "GI tract": "GI tract",
    "liver and pancreas": "liver and gallbladder", "kidney (embryonic)": "kidney and urinary tract",
    "kidney and urinary tract": "kidney and urinary tract", "male reproductive": "male reproductive",
    "female reproductive": "female reproductive", "breast": "breast",
    "bone and connective tissue": "bone and connective tissue", "skin": "skin",
    "pluripotent stem cells": "stem cells", "somatic stem cells": "stem cells",
    "oral cavity": "oral cavity", "placenta and umbilical cord": "placenta and umbilical cord",
    "muscle": "muscle", "adipose": "adipose",   # CellLine rows added 2026-12-15
}

src = pd.read_csv(srcFile, sep='\t', dtype=str)
cc = src.loc[src.group == 'cell culture', 'sample'].tolist()
m = pd.read_parquet(metaFile).set_index('Sample')
ena = pd.read_csv(enaFile, sep='\t', dtype=str, keep_default_na=False).set_index('run_accession')
bs = pd.read_csv(bsFile, sep='\t', dtype=str, keep_default_na=False)
cellType = bs[bs.attribute == 'cell_type'].drop_duplicates('sample_accession').set_index('sample_accession').value
clg = pd.read_csv(clgFile, sep='\t', dtype=str, keep_default_na=False).set_index('label')
fixes = list(csv.DictReader(open(fixFile), delimiter='\t'))

out = []
for smp in cc:
    org, lab = str(m.Organ_system[smp]), str(m.Tissue[smp])
    sd = ena.study_accession.get(smp, '')
    fx = [f for f in fixes if f['study'] == sd]
    if fx:
        ct = cellType.get(ena.sample_accession[smp], '') + ' | ' + str(ena.cell_line.get(smp, ''))
        fx = [f for f in fx if not f['match'] or re.search(f['match'], ct, re.I)]
        if len(fx) != 1:
            sys.exit(f"{smp} ({sd}, cell_type '{ct}'): {len(fx)} matching rows in {fixFile}")
        grp, sub = fx[0]['group'], fx[0]['sub']
    elif lab in FLUID_LABELS:
        sys.exit(f"{smp} ({sd}): atlas label {lab}, study not in {fixFile}")
    elif lab in LABEL_FIX:
        grp, sub = LABEL_FIX[lab]
    elif (lab in clg.index and clg.rule[lab] != 'atlas label'
          and clg.group[lab] in CELLLINE_TO_ANATOMY and clg.evidence[lab].startswith('CVCL_')):
        grp, sub = CELLLINE_TO_ANATOMY[clg.group[lab]], clg.evidence[lab].split(' ', 1)[1]
    else:
        grp, sub = ag.groupOf(org, lab), ag.SUB_LABEL.get((org, lab), lab.replace('_', ' '))
        if grp is None:
            sys.exit(f"{smp} ({sd}): no anatomical group for {org}/{lab}")
    if grp not in ag.ORDER:
        sys.exit(f"{smp}: group '{grp}' not in anatomyGroups ORDER")
    out.append((ag.ORDER.index(grp), sub, smp, grp))

with open(outFile, 'w') as f:
    f.write('sample\tgroup\tsub\n')
    for _, sub, smp, grp in sorted(out):
        f.write(f"{smp}\t{grp}\t{sub}\n")
print(f"{len(out)} cell culture EV samples in {len({o[3] for o in out})} groups, "
      f"{len({(o[3], o[1]) for o in out})} sub rows", file=sys.stderr)
