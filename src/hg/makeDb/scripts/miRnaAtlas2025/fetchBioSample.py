#!/usr/bin/env python
"""Fetch all NCBI BioSample attributes for the samples in an ENA metadata table.

Usage: fetchBioSample.py <ena.tsv> <out.tsv>
Output: long format, one row per sample and attribute: sample_accession, attribute, value.
Title and description of the BioSample are stored as attributes '_title' and '_description'.
Resumable: samples already in out.tsv are skipped.
"""
import sys, os, time, csv
import xml.etree.ElementTree as ET
import pandas as pd, requests

enaFile, outFile = sys.argv[1:3]
url = "https://eutils.ncbi.nlm.nih.gov/entrez/eutils/efetch.fcgi"

samples = sorted(set(pd.read_csv(enaFile, sep='\t', dtype=str).sample_accession.dropna()))
done = set()
if os.path.exists(outFile):
    done = set(pd.read_csv(outFile, sep='\t', dtype=str, usecols=['sample_accession']).sample_accession)
todo = [s for s in samples if s not in done]
print(f"{len(samples)} samples, {len(done)} done, {len(todo)} to fetch", file=sys.stderr)

newFile = not os.path.exists(outFile)
out = open(outFile, 'a', newline='')
w = csv.writer(out, delimiter='\t', lineterminator='\n')
if newFile:
    w.writerow(['sample_accession', 'attribute', 'value'])

def clean(s):
    return " ".join((s or "").split())

batch = 200
for i in range(0, len(todo), batch):
    ids = todo[i:i + batch]
    for attempt in range(5):
        r = requests.post(url, data={"db": "biosample", "id": ",".join(ids)})
        if r.status_code == 200 and r.text.lstrip().startswith('<?xml'):
            break
        time.sleep(5 * (attempt + 1))
    else:
        sys.exit(f"NCBI error {r.status_code} at batch {i}: {r.text[:200]}")
    root = ET.fromstring(r.content)
    for bs in root.iter('BioSample'):
        acc = bs.get('accession')
        w.writerow([acc, '_title', clean(bs.findtext('Description/Title'))])
        w.writerow([acc, '_description', clean(bs.findtext('Description/Comment/Paragraph'))])
        for a in bs.iter('Attribute'):
            w.writerow([acc, a.get('harmonized_name') or a.get('attribute_name'), clean(a.text)])
    out.flush()
    print(f"batch {i // batch + 1}/{(len(todo) - 1) // batch + 1}", file=sys.stderr)
    time.sleep(0.4)
out.close()
