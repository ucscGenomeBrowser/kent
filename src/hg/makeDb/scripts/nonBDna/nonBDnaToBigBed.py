#!/usr/bin/env python3
"""Convert the Makova lab (Penn State) non-B DNA motif BED9 files for GRCh38
(HPRC submission PSU-nonBDNA) to one bigBed per motif type.

usage: nonBDnaToBigBed.py inDir outDir chromSizes

The source name field packs the motif details, e.g. IR:6:1:1, see the
README.nonBmotifs.md of the submission. This script splits it into separate
fields with a per-type autoSql, removes the PanSN prefix (GRCh38#0#) of the G4
file and skips chrEBV, which is part of the analysis set but not of hg38.
Writes outDir/nonBDna<Type>.{bed,as,bb}.
"""

import glob
import os
import subprocess
import sys
from collections import Counter

# type: (input file suffix, list of (autoSql type, field name, label), parser)
# parser gets the source name and returns (score, list of extra field values)

def parseG4(name):
    # GQ:HUNTER=-1.71, the bed score column is the pqsfinder score
    hunter = name.split("=")[1]
    return [hunter]

def parseApr(name):
    # APR:<repeat length>:<spacer>:<number of tracts>; only the tract count
    # is unambiguous (the first value equals it in all rows checked)
    f = name.split(":")
    return [f[3]]

def parseDr(name):
    f = name.split(":")
    return [f[1], f[2], f[3]]

def parseStr(name):
    # STR:<unit length>:<?>:X<copies>+<extra bp>; the middle value is not a
    # spacer (4 within a 12 bp homopolymer), so it is not shown
    f = name.split(":")
    return [f[1], f[3]]

def parseIrMr(name):
    f = name.split(":")
    return [f[1], f[2], f[3]]

def parseTri(name):
    # no type prefix: <arm>:<spacer>:<permutations>:<purine fraction>
    f = name.split(":")
    return [f[0], f[1], f[2], f[3]]

def parseZ(name):
    f = name.split(":")
    return [f[1], f[3]]

types = {
    "G4": ("g4Discovery.bed", "G-quadruplex motif", True,
           [("float", "g4Hunter", "G4Hunter score|Negative: G4 on minus strand")], parseG4),
    "Apr": ("gfa.APR.bed", "A-phased repeat", False,
           [("uint", "tracts", "Number of A-tracts")], parseApr),
    "Dr": ("gfa.DR.bed", "Direct repeat", False,
           [("uint", "unitLength", "Repeat unit length"),
            ("uint", "spacer", "Spacer length"),
            ("string", "copies", "Repeat copies|gfa notation X(copies)+(extra bp)")], parseDr),
    "Str": ("gfa.STR.bed", "Short tandem repeat", False,
           [("uint", "unitLength", "Repeat unit length"),
            ("string", "copies", "Repeat copies|gfa notation X(copies)+(extra bp)")], parseStr),
    "Ir": ("gfa.IR.bed", "Inverted repeat", False,
           [("uint", "armLength", "Arm length"),
            ("uint", "spacer", "Spacer (loop) length"),
            ("uint", "permutations", "Permutations|Alternative arm/spacer pairings")], parseIrMr),
    "Mr": ("gfa.MR.bed", "Mirror repeat", False,
           [("uint", "armLength", "Arm length"),
            ("uint", "spacer", "Spacer (loop) length"),
            ("uint", "permutations", "Permutations|Alternative arm/spacer pairings")], parseIrMr),
    "Tri": ("gfa.TRI.bed", "Triplex motif", False,
           [("uint", "armLength", "Arm length"),
            ("uint", "spacer", "Spacer (loop) length"),
            ("uint", "permutations", "Permutations|Alternative arm/spacer pairings"),
            ("float", "purineFraction", "Purine fraction|On the plus strand")], parseTri),
    "Z": ("gfa.Z.bed", "Z-DNA motif", False,
           [("uint", "motifLength", "Motif length"),
            ("uint", "kvScore", "Z-DNA score|KV score from gfa")], parseZ),
}

def writeAs(path, typ, desc, hasScore, fields):
    scoreLabel = "pqsfinder score" if hasScore else "Not used, always 0"
    with open(path, "w") as f:
        f.write('table nonBDna%s\n"%s, Makova lab non-B DNA annotation"\n    (\n' % (typ, desc))
        f.write('    string chrom;       "Chromosome"\n')
        f.write('    uint   chromStart;  "Start position"\n')
        f.write('    uint   chromEnd;    "End position"\n')
        f.write('    string name;        "Motif type"\n')
        f.write('    uint   score;       "%s"\n' % scoreLabel)
        f.write('    char[1] strand;     "Strand"\n')
        f.write('    uint   thickStart;  "Same as chromStart"\n')
        f.write('    uint   thickEnd;    "Same as chromEnd"\n')
        f.write('    uint   reserved;    "Color"\n')
        for asType, name, label in fields:
            f.write('    %s %s; "%s"\n' % (asType, name, label))
        f.write('    )\n')

def main():
    inDir, outDir, chromSizes = sys.argv[1:4]
    sizes = dict(l.split()[:2] for l in open(chromSizes))
    os.makedirs(outDir, exist_ok=True)
    for typ, (suffix, desc, hasScore, fields, parser) in types.items():
        inFile = glob.glob(os.path.join(inDir, "*." + suffix))
        assert len(inFile) == 1, inFile
        skipped = Counter()
        n = 0
        outBed = os.path.join(outDir, "nonBDna%s.bed" % typ)
        with open(outBed, "w") as out:
            for line in open(inFile[0]):
                row = line.rstrip("\n").split("\t")
                chrom = row[0].replace("GRCh38#0#", "")
                if chrom not in sizes:
                    skipped[chrom] += 1
                    continue
                start, end = int(row[1]), int(row[2])
                if not (0 <= start < end <= int(sizes[chrom])):
                    sys.exit("bad coordinates: %s" % line)
                extra = parser(row[3])
                score = row[4] if hasScore else "0"
                shortName = "TRI" if typ == "Tri" else row[3].split(":")[0]
                if shortName == "GQ":
                    shortName = "G4"
                out.write("\t".join([chrom, str(start), str(end), shortName, score,
                                     row[5], str(start), str(end), row[8]] + extra) + "\n")
                n += 1
        asFile = os.path.join(outDir, "nonBDna%s.as" % typ)
        writeAs(asFile, typ, desc, hasScore, fields)
        subprocess.run("sort -k1,1 -k2,2n -o %s %s" % (outBed, outBed), shell=True, check=True)
        subprocess.run(["bedToBigBed", "-tab", "-type=bed9+%d" % len(fields), "-as=" + asFile,
                        outBed, chromSizes, os.path.join(outDir, "nonBDna%s.bb" % typ)],
                       check=True, stdout=subprocess.DEVNULL)
        sys.stderr.write("%s: %d written, skipped (not in hg38): %s\n" % (typ, n, dict(skipped)))

main()
