#!/usr/bin/env python
"""Map the cell line labels of the miRNATissueAtlas 2025 (Biotype cell_line) to Cellosaurus.

Usage: cellosaurusMap.py <atlas_meta.parquet> <cellosaurus.txt> <out.tsv>

For every atlas (Organ_system, Tissue) of biotype cell_line, the Tissue label is matched to the
ID and synonyms (SY) of human Cellosaurus entries, ignoring case and the characters - _ space
/ . ( ). Output, one row per atlas label, most samples first:
  organ, tissue, samples, match (unique, ambiguous, none), ac, id, category, site, uberon,
  cellType, cl, disease, otherHits (AC=ID;... of further entries with the same name)
Labels without a hit are generic (lung, neuron, plasma): primary cells or wrong biotype.
"""
import sys, re, collections
import pandas as pd

metaFile, celloFile, outFile = sys.argv[1:4]

def norm(s):
    return re.sub(r'[-_ /.()]', '', s).lower()

# Cellosaurus flat file: entries separated by //, two-letter line codes
entries = []
cur = None
for line in open(celloFile, encoding='utf-8'):
    code, val = line[:2], line[5:].rstrip('\n')
    if code == 'ID':
        cur = {'ID': val, 'SY': [], 'site': '', 'uberon': '', 'cellType': '', 'cl': '',
               'DI': [], 'OX': [], 'CA': '', 'AC': ''}
    elif cur is None:
        continue
    elif code == 'AC':
        cur['AC'] = val
    elif code == 'SY':
        cur['SY'] += [s.strip() for s in val.split(';') if s.strip()]
    elif code == 'CA':
        cur['CA'] = val
    elif code == 'OX':
        cur['OX'].append(val.split(';')[0])
    elif code == 'DI':
        cur['DI'].append(val.split(';')[-1].strip())
    elif code == 'CC' and val.startswith('Derived from site:'):
        # Derived from site: In situ; Fetal kidney; UBERON=UBERON_0002113.
        parts = [p.strip() for p in val[len('Derived from site:'):].rstrip('.').split(';')]
        cur['site'] = parts[1] if len(parts) > 1 else ''
        cur['uberon'] = next((p.split('=')[1] for p in parts if p.startswith('UBERON=')), '')
    elif code == 'CC' and val.startswith('Cell type:'):
        parts = [p.strip() for p in val[len('Cell type:'):].rstrip('.').split(';')]
        cur['cellType'] = parts[0]
        cur['cl'] = next((p.split('=')[1] for p in parts if p.startswith('CL=')), '')
    elif code == '//':
        if 'NCBI_TaxID=9606' in cur['OX']:
            entries.append(cur)
        cur = None

byName = collections.defaultdict(list)
for e in entries:
    for key in set(norm(name) for name in [e['ID']] + e['SY']):   # spellings normalize alike
        byName[key].append(e)
print(f"{len(entries)} human Cellosaurus entries", file=sys.stderr)

m = pd.read_parquet(metaFile)
cl = m[m.Biotype == 'cell_line']
counts = cl.groupby(['Organ_system', 'Tissue']).size().sort_values(ascending=False)

cols = ['organ', 'tissue', 'samples', 'match', 'ac', 'id', 'category', 'site', 'uberon',
        'cellType', 'cl', 'disease', 'otherHits']
stats = collections.Counter()
with open(outFile, 'w') as out:
    out.write('\t'.join(cols) + '\n')
    for (organ, tissue), n in counts.items():
        hits = byName.get(norm(tissue), [])
        # prefer entries whose ID itself matches over synonym-only matches
        exact = [e for e in hits if norm(e['ID']) == norm(tissue)]
        best = exact if exact else hits
        match = 'none' if not hits else ('unique' if len(best) == 1 else 'ambiguous')
        stats[match] += 1
        stats[match + ' samples'] += n
        e = best[0] if best else None
        other = ';'.join(f"{h['AC']}={h['ID']}" for h in hits if h is not e)
        row = [organ, tissue, n, match] + ([e['AC'], e['ID'], e['CA'], e['site'], e['uberon'],
               e['cellType'], e['cl'], '; '.join(e['DI'])] if e else [''] * 8) + [other]
        out.write('\t'.join(map(str, row)) + '\n')
for k in ('unique', 'ambiguous', 'none'):
    print(f"{k}: {stats[k]} labels, {stats[k + ' samples']} samples", file=sys.stderr)
