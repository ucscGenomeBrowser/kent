#!/usr/bin/env python
"""Build a bigBed heatmap input (bed12+) from miRNATissueAtlas 2025 per-sample expression.

One item per miRNA precursor. The blocks are its mature arms (5p, 3p or a single mature),
at their genomic positions. One heatmap row per organ system. Cell value: median RPMM per
tissue, then the mean over the tissues of the organ system (each tissue counts equally).
Cells are colored by log2(RPMM+1).

Usage: miRnaAtlas2025ToHeatmap.py [options] <atlas.h5ad> <mirBaseArms.bed> <mirBase.bed> <biotype> <out.bed>
  biotype: tissue, cell_line or EV (the atlas 'Biotype' column)
  --samples FILE: sample table from classifyDisease.py (columns sample, study, status); adds the
    number of studies to the mouseover
  --status STATUS: only use samples with this status in --samples (e.g. healthy, cancer).
    The heatmap keeps the rows of all samples of the biotype, so the heatmaps of different
    status line up; organ systems without samples of this status get empty cells.
  --tissueValues CONFIG: numbers only, no text per cell. Adds field tissueValues (median RPMM
    per tissue and mature, row-major, tissues in the order of CONFIG), leaves _labelArray empty
    and writes CONFIG, the trackDb line `heatmap.mouseOver {json}` with what is the same for
    every item (tissue names, tissue -> row, samples per tissue, studies per row). The mouseover
    and the details page are drawn from these by hg/js/hgc.heatmapTable.js (miRnaAtlas2025.as).
    Without it, _labelArray holds a short text per cell and there is no tissueValues field
    (bigBed as: miRnaAtlas2025.as without its last field).
  --groups FILE: anatomyGroups.py, rows are its anatomical groups instead of the atlas Organ_system
  --sampleGroups FILE: table sample, group, sub (cellLineGroups.py): rows are the groups in the
    order of the file, sub rows (instead of tissues) are the cell lines; samples not in the
    file are left out
  --keepSubOrder: with --sampleGroups, sub rows in the order of the file (evSubRows.py: healthy,
    cancer, diseases, status unknown) instead of alphabetical
  --rowName NAME, --subName SING,PLUR: names of rows and sub rows in mouseover, details and legend
    (default: anatomical group / Cellosaurus origin / organ system, and tissue or cell line)
  --moveSamples FILE: table sample, study, label, biotype, organ, tissue, status (cellLineGroups.py,
    from sampleFixes.tsv): these samples get the given biotype, atlas Organ_system, Tissue and
    status before the biotype is selected (e.g. plasma samples the atlas calls cell lines);
    biotype drop removes them
"""
import sys, math, collections, argparse, json
import numpy as np, pandas as pd, anndata as ad

ap = argparse.ArgumentParser()
ap.add_argument('h5adFile'); ap.add_argument('armsFile'); ap.add_argument('preFile')
ap.add_argument('biotype'); ap.add_argument('outFile')
ap.add_argument('--samples'); ap.add_argument('--status'); ap.add_argument('--tissueValues', metavar='CONFIG')
ap.add_argument('--groups', help="anatomyGroups.py: rows are its anatomical groups (ORDER) instead "
                "of the atlas Organ_system; applies its 'agreed' CORRECTIONS, needs --samples")
ap.add_argument('--sampleGroups', help="table sample, group, sub: rows and sub rows per sample")
ap.add_argument('--keepSubOrder', action='store_true',
                help="with --sampleGroups: sub rows in their order in the file, not alphabetical")
ap.add_argument('--rowName', help="name of the rows (mouseover, legend); default by the options")
ap.add_argument('--subName', help="singular,plural name of the sub rows, e.g. 'tissue,tissues'")
ap.add_argument('--hgnc', help="HGNC hgnc_complete_set.txt: field hgncSymbol from its mirbase column "
                "(MI accession -> approved symbol, e.g. MIR17), empty without a match")
ap.add_argument('--moveSamples', help="table sample, ..., biotype, organ, tissue, status: new labels")
args = ap.parse_args()
h5adFile, armsFile, preFile, biotype, outFile = (args.h5adFile, args.armsFile, args.preFile,
                                                 args.biotype, args.outFile)
if args.groups and args.sampleGroups:
    sys.exit("--groups and --sampleGroups exclude each other")
rowName = ('anatomical group' if args.groups else 'Cellosaurus origin' if args.sampleGroups
           else 'organ system')
subWord = ('cell line', 'cell lines') if args.sampleGroups else ('tissue', 'tissues')
if args.rowName:
    rowName = args.rowName
if args.subName:
    subWord = tuple(args.subName.split(','))
if args.status and not args.samples:
    sys.exit("--status needs --samples")

# color scale for log2(RPMM+1), ColorBrewer YlGnBu (color-blind safe), white for zero
colorBounds = "0,1,4,8,12,16"
colorValues = "#ffffff,#ffffcc,#a1dab4,#41b6c4,#2c7fb8,#253494"
legend = f"log2(RPMM+1) mean of {subWord[0]} medians per {rowName}: 0 white, 4 green, 8 teal, 16 dark blue"

def log(*a):
    print(*a, file=sys.stderr)

a = ad.read_h5ad(h5adFile)
if args.moveSamples:
    mv = pd.read_csv(args.moveSamples, sep='\t', dtype=str, keep_default_na=False).set_index('sample')
    o = a.obs[['Biotype', 'Organ_system', 'Tissue']].astype(str).copy()
    hit = o.index.isin(mv.index)
    if hit.sum() != len(mv):
        sys.exit(f"--moveSamples: {len(mv) - hit.sum()} samples not in {h5adFile}")
    for col, mcol in (('Biotype', 'biotype'), ('Organ_system', 'organ'), ('Tissue', 'tissue')):
        new = mv.loc[o.index[hit], mcol].values
        o.loc[hit, col] = np.where(new != '', new, o.loc[hit, col].values)
    a = ad.AnnData(a.X, obs=o, var=a.var)
    log(f"--moveSamples: {hit.sum()} samples relabelled, "
        f"{(mv.biotype == biotype).sum()} of them to {biotype}")
a = a[a.obs.Biotype == biotype]
if args.samples:
    st = pd.read_csv(args.samples, sep='\t', dtype=str).set_index('sample')
    if args.moveSamples:
        ms = mv[(mv.status != '') & mv.index.isin(st.index)]
        st.loc[ms.index, 'status'] = ms.status.values
    notInTable = set(a.obs_names) - set(st.index)
    if notInTable:
        sys.exit(f"{len(notInTable)} samples not in {args.samples}, e.g. {sorted(notInTable)[:3]}")
if args.groups:
    # replace Organ_system by the anatomical group; relabelled samples keep their atlas tissue
    # name with a note, dropped samples (group None) leave the data set
    if not args.samples:
        sys.exit("--groups needs --samples (study accessions for the label corrections)")
    import importlib.util
    spec = importlib.util.spec_from_file_location("anatomyGroups", args.groups)
    ag = importlib.util.module_from_spec(spec); spec.loader.exec_module(ag)
    obs0 = a.obs[['Organ_system', 'Tissue']].astype(str)
    study0 = st.loc[a.obs_names, 'study'].values
    grp, tis, nCorr = [], [], 0
    for (org, t), sd in zip(obs0.itertuples(index=False), study0):
        corr = ag.CORRECTIONS.get((sd, t))
        if corr and corr[1] == "agreed":
            grp.append(corr[0]); nCorr += 1
            tis.append(corr[2] if len(corr) > 2 else f"{t} relabelled ({sd})")
        else:
            # display name (spaces), so sub rows sort as the reader sees them
            grp.append(ag.groupOf(org, t)); tis.append(ag.SUB_LABEL.get((org, t), t).replace('_', ' '))
    newObs = a.obs[['Organ_system', 'Tissue']].astype(str).copy()
    newObs['Organ_system'] = grp; newObs['Tissue'] = tis
    a = ad.AnnData(a.X, obs=newObs, var=a.var)
    a = a[a.obs.Organ_system.notna().values]
    log(f"--groups: {nCorr} samples relabelled, {len(obs0) - a.n_obs} dropped")
    present = set(a.obs.Organ_system)
    organs = [g for g in ag.ORDER if g in present]   # rows in the decided anatomical order
elif args.sampleGroups:
    # rows = groups in file order, sub rows (column Tissue) = cell lines
    sg = pd.read_csv(args.sampleGroups, sep='\t', dtype=str).set_index('sample')
    keep = a.obs_names.isin(sg.index)
    log(f"--sampleGroups: {keep.sum()} of {a.n_obs} samples in {args.sampleGroups}")
    a = a[keep]
    newObs = a.obs[['Organ_system', 'Tissue']].astype(str).copy()
    newObs['Organ_system'] = sg.loc[a.obs_names, 'group'].values
    newObs['Tissue'] = sg.loc[a.obs_names, 'sub'].values
    a = ad.AnnData(a.X, obs=newObs, var=a.var)
    organs = list(dict.fromkeys(sg.group))
else:
    organs = sorted(a.obs.Organ_system.astype(str).unique())   # rows: all organ systems of the biotype
if args.samples:
    if args.status:
        a = a[st.loc[a.obs_names, 'status'].values == args.status]
X = a.X.toarray() if hasattr(a.X, 'toarray') else np.asarray(a.X)
expr = pd.DataFrame(X, index=a.obs_names, columns=a.var_names)
obs = a.obs[['Organ_system', 'Tissue']].astype(str)
if args.samples:
    obs = obs.assign(study=st.loc[obs.index, 'study'].values)
log(f"{biotype} {args.status or 'all'}: {len(obs)} samples, {expr.shape[1]} matures, "
    f"{obs.Tissue.nunique()} tissues, {obs.Organ_system.nunique()} of {len(organs)} rows")

# per tissue median, then mean over the tissues of each organ system
tisMed = expr.groupby([obs.Organ_system, obs.Tissue]).median()
orgMean = tisMed.groupby(level=0).mean().reindex(organs)   # NaN rows: no samples
nTis = obs.groupby('Organ_system').Tissue.nunique()
nSam = obs.Organ_system.value_counts()
nStudy = obs.groupby('Organ_system').study.nunique() if args.samples else None

# precursors: key chrom:start-end:name -> (chrom, start, end, strand, miRBase MI accession, precursor name)
pre = {}
for l in open(preFile):
    f = l.rstrip('\n').split('\t')
    pre[f"{f[0]}:{f[1]}-{f[2]}:{f[3]}"] = (f[0], int(f[1]), int(f[2]), f[5], f[8], f[6])

# HGNC approved symbol per miRBase MI accession (the mirbase column may list several, '|')
hgncOf = {}
if args.hgnc:
    with open(args.hgnc) as fh:
        head = fh.readline().rstrip('\n').split('\t')
        iSym, iMir, iStat = head.index('symbol'), head.index('mirbase'), head.index('status')
        for l in fh:
            f = l.rstrip('\n').split('\t')
            if len(f) > iMir and f[iStat] == 'Approved':
                for mi in filter(None, f[iMir].split('|')):
                    hgncOf[mi] = f[iSym]

arms = collections.defaultdict(list)
for l in open(armsFile):
    f = l.rstrip('\n').split('\t')
    arms[f[12]].append((int(f[1]), int(f[2]), f[3]))

def quote(s):
    """Labels are a comma-separated list. hgTracks keeps double quotes as literal text,
    so instead of quoting, keep commas and double quotes out of the label."""
    return s.replace(',', ';').replace('"', "'")

nSamTis = obs.groupby(['Organ_system', 'Tissue']).size()

def rpmm(v):
    """RPMM rounded to 3 significant digits, empty for missing."""
    if v is None or (isinstance(v, float) and math.isnan(v)):
        return ""
    return f"{float(f'{v:.3g}'):g}"

# sub rows of the mouseover and details tables: the tissues of each row, in row order
subRows = [(org, tis) for org in organs if org in nSam.index for tis in tisMed.loc[org].index]
if args.keepSubOrder:
    if not args.sampleGroups:
        sys.exit("--keepSubOrder needs --sampleGroups")
    pos = {k: i for i, k in enumerate(dict.fromkeys(zip(sg.group, sg['sub'])))}
    subRows.sort(key=lambda k: (organs.index(k[0]), pos[k]))

def tissueValues(al):
    """autoSql float[tissueValueCount]: count and the median RPMM per tissue (sub row) and
    mature (column), row-major.  Missing values are nan (a float array cannot hold an empty value)."""
    vals = [(rpmm(tisMed.at[(org, tis), m]) if m in tisMed.columns else "") or "nan"
            for org, tis in subRows for _, _, m in al]
    return [len(vals), ",".join(vals) + ","]

def writeConfig(fileName):
    """trackDb setting heatmap.mouseOver: everything the JS needs that is the same for all items."""
    rowIx = {org: i for i, org in enumerate(organs)}
    cfg = {"exportFields": ["tissueValues", "_scoreArray", "_labels", "_colorBounds", "_colorValues",
                            "matures"],
           "colNames": "matures", "subValues": "tissueValues",
           "scoreTransform": "log2p1", "unit": "RPMM", "subName": list(subWord),
           "rowHeader": f"{rowName} / {subWord[0]} (samples)",
           "subLabels": [quote(tis.replace('_', ' ')) for _, tis in subRows],
           "subRow": [rowIx[org] for org, _ in subRows],
           "subN": [int(nSamTis[(org, tis)]) for org, tis in subRows],
           "note": f"RPMM: median per {subWord[0]}; {rowName} (bold): mean of its {subWord[0]} medians"}
    if args.samples:
        cfg["rowNote"] = [f"{nStudy[org]} {'study' if nStudy[org] == 1 else 'studies'}"
                          if org in nSam.index else f"no {args.status or ''} samples".replace('  ', ' ')
                          for org in organs]
    with open(fileName, 'w') as f:
        f.write("heatmap.mouseOver " + json.dumps(cfg, separators=(',', ':')) + "\n")

stats = collections.Counter()
missing = set()
rows = []
for key, al in arms.items():
    if key not in pre:
        sys.exit(f"precursor {key} from arms file not in precursor file")
    chrom, pStart, pEnd, strand, acc, preName = pre[key]
    name = key.rsplit(':', 1)[1]
    al.sort()
    for (s1, e1, _), (s2, e2, _) in zip(al, al[1:]):
        if s2 < e1:
            sys.exit(f"overlapping arms in {name}")
    start, end = al[0][0], al[-1][1]
    scores, labels = [], []
    for org in organs:                        # row-major: rows = organ systems
        for s, e, mat in al:                  # columns = blocks in genomic order
            if mat in orgMean.columns and org not in nSam.index:
                scores.append("")
                labels.append("" if args.tissueValues else
                              quote(f"{mat}<br>{org.replace('_', ' ')}: no {args.status} samples"))
            elif mat in orgMean.columns:
                v = orgMean.at[org, mat]
                scores.append(f"{math.log2(v + 1):.3f}")
                studies = f"; {nStudy[org]} {'study' if nStudy[org] == 1 else 'studies'}" if args.samples else ""
                lab = (f"{mat}<br>{org.replace('_', ' ')}: {v:.1f} RPMM "
                       f"({nTis[org]} {'tissue' if nTis[org] == 1 else 'tissues'}; "
                       f"{nSam[org]} samples{studies})")
                labels.append("" if args.tissueValues else quote(lab))
            else:
                scores.append("")
                labels.append("" if args.tissueValues else quote(f"{mat}: not in miRNATissueAtlas"))
                missing.add(mat)
    if all(x == "" for x in scores):
        stats['precursor without any atlas mature, skipped'] += 1
        continue
    stats[f'precursors with {len(al)} arm(s)'] += 1
    rows.append([chrom, start, end, name, 0, strand, start, end, 0, len(al),
                 ",".join(str(e - s) for s, e, _ in al) + ",",
                 ",".join(str(s - start) for s, e, _ in al) + ",",
                 len(organs), ",".join(quote(o.replace('_', ' ')) for o in organs),
                 colorBounds, colorValues, ",".join(scores),
                 # hgTracks drops a trailing empty value, so an all-empty list ends in a comma
                 ",".join(labels) + ("," if args.tissueValues else ""), legend,
                 acc, preName, hgncOf.get(acc, ""), ",".join(m for _, _, m in al) + ","]
                + (tissueValues(al) if args.tissueValues else []))

rows.sort(key=lambda r: (r[0], r[1]))
with open(outFile, 'w') as out:
    for r in rows:
        out.write("\t".join(map(str, r)) + "\n")

for k, v in sorted(stats.items()):
    log(f"{k}: {v}")
log(f"items written: {len(rows)}")
if args.tissueValues:
    writeConfig(args.tissueValues)
    log(f"{len(subRows)} tissues, trackDb setting in {args.tissueValues}")
log(f"matures on hg38 not in atlas ({len(missing)}): {' '.join(sorted(missing))}")
log(f"atlas matures without hg38 coordinates: "
    f"{' '.join(sorted(set(orgMean.columns) - {m for al in arms.values() for _, _, m in al}))}")
