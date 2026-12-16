#!/usr/bin/env python3
"""Lay out the hprcNonB GenArk contrib collection from the downloaded hub files.

Input: the build area written by the download step (see the makeDoc
kent/src/hg/makeDb/doc/contrib/hprcNonB/hprcNonB.txt):
    <build>/files.tsv               accession <tab> bigBed file name
    <build>/dl/<acc>/<file>.bb      the downloaded bigBeds
Output, in the layout that 'genark addContrib hprcNonB' expects:
    <hub>/<acc>/nonB.<TYPE>.bb      the bigBeds, moved here and renamed
    <hub>/<acc>/trackDb.txt         a copy of the stanza template
    <hub>/docs/hprcNonB.html        a copy of the description page

The template and the page live in kent/src/hg/makeDb/trackDb/contrib/hprcNonB
and are the master copies. The hub gets real copies, not symlinks, because it is
pushed to hgdownload and must not depend on a home directory.

Idempotent: a bigBed already in place is left alone. Run with -n to only report.
"""
import os
import re
import shutil
import sys

BUILD = "/hive/data/genomes/asmHubs/contrib/hprcNonB.build"
HUB = "/hive/data/genomes/asmHubs/contrib/hprcNonB"
TDB = os.path.expanduser("~/kent/src/hg/makeDb/trackDb/contrib/hprcNonB")
TYPES = ["G4", "APR", "DR", "STR", "IR", "MR", "TRI", "Z"]


def main():
    dryRun = "-n" in sys.argv[1:]
    template = os.path.join(TDB, "hprcNonB.trackDb.txt")
    # the hub trackDb does not need the template's comment header
    tdbText = "".join(l for l in open(template) if not l.startswith("#")).lstrip("\n")

    byAcc = {}
    for line in open(os.path.join(BUILD, "files.tsv")):
        acc, fname = line.rstrip("\n").split("\t")
        m = re.search(r"\.([A-Z0-9]+)\.bb$", fname)
        if m is None or m.group(1) not in TYPES:
            sys.exit("unexpected file name %s for %s" % (fname, acc))
        byAcc.setdefault(acc, {})[m.group(1)] = fname

    moved = present = missing = 0
    for acc in sorted(byAcc):
        files = byAcc[acc]
        if sorted(files) != sorted(TYPES):
            sys.exit("%s does not have exactly the eight motif files: %s"
                     % (acc, sorted(files)))
        dest = os.path.join(HUB, acc)
        if not dryRun:
            os.makedirs(dest, exist_ok=True)
        for t in TYPES:
            src = os.path.join(BUILD, "dl", acc, files[t])
            dst = os.path.join(dest, "nonB.%s.bb" % t)
            if os.path.exists(dst):
                present += 1
            elif os.path.exists(src) and not os.path.exists(src + ".aria2"):
                moved += 1
                if not dryRun:
                    os.rename(src, dst)
            else:
                missing += 1
                print("missing %s" % src)
        if not dryRun:
            with open(os.path.join(dest, "trackDb.txt"), "w") as fh:
                fh.write(tdbText)

    if not dryRun:
        os.makedirs(os.path.join(HUB, "docs"), exist_ok=True)
        shutil.copyfile(os.path.join(TDB, "hprcNonB.html"),
                        os.path.join(HUB, "docs", "hprcNonB.html"))
    print("%d assemblies: %d bigBeds moved, %d already in place, %d missing"
          % (len(byAcc), moved, present, missing))
    if missing:
        sys.exit(1)


if __name__ == "__main__":
    main()
