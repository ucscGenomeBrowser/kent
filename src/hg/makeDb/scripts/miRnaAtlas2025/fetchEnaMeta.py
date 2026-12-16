#!/usr/bin/env python
"""Fetch ENA run/sample/study metadata for the SRA/ENA runs of the miRNATissueAtlas 2025.

Usage: fetchEnaMeta.py <atlas_meta.parquet> <out.tsv>
Runs whose id is not an SRR/ERR/DRR accession (PPMI, internal ids) are skipped.
Resumable: runs already in out.tsv are not fetched again.
"""
import sys, os, time, re, io
import pandas as pd, requests

metaFile, outFile = sys.argv[1:3]
fields = ("run_accession,study_accession,study_title,sample_accession,sample_title,sample_alias,"
          "sample_description,disease,host_status,tissue_type,cell_line,cell_type,"
          "experimental_factor,isolation_source,age,dev_stage,"
          # added 2026-11-02: tell lane splits (same experiment) from separate libraries,
          # and read counts for depth-weighted merging of runs
          "experiment_accession,experiment_title,library_name,library_strategy,library_source,"
          "library_selection,library_layout,instrument_model,read_count,base_count,first_public")
url = "https://www.ebi.ac.uk/ena/portal/api/search"

m = pd.read_parquet(metaFile)
runs = sorted(s for s in m.Sample if re.match(r'^[SED]RR\d+$', s))
done = set()
if os.path.exists(outFile):
    done = set(pd.read_csv(outFile, sep='\t', usecols=['run_accession']).run_accession)
todo = [r for r in runs if r not in done]
print(f"{len(runs)} runs, {len(done)} already fetched, {len(todo)} to fetch", file=sys.stderr)

batch = 500
for i in range(0, len(todo), batch):
    acc = ",".join(todo[i:i + batch])
    for attempt in range(5):
        r = requests.post(url, data={"result": "read_run", "includeAccessions": acc,
                                     "fields": fields, "format": "tsv", "limit": 0})
        if r.status_code == 200:
            break
        time.sleep(10 * (attempt + 1))
    else:
        sys.exit(f"ENA error {r.status_code} at batch {i}: {r.text[:200]}")
    df = pd.read_csv(io.StringIO(r.text), sep='\t', dtype=str)
    df.to_csv(outFile, sep='\t', index=False, mode='a', header=not os.path.exists(outFile))
    print(f"batch {i // batch + 1}: {len(df)} rows", file=sys.stderr)

got = set(pd.read_csv(outFile, sep='\t', usecols=['run_accession']).run_accession)
missing = [r for r in runs if r not in got]
print(f"fetched {len(got)}; missing from ENA: {len(missing)} {' '.join(missing[:20])}", file=sys.stderr)
