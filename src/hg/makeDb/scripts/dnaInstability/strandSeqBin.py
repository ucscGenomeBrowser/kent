#!/usr/bin/env python3
"""Count Strand-seq reads per strand in fixed-size genome bins, in the style of BreakPointR.

Reads a coordinate-sorted, duplicate-marked paired-end Strand-seq BAM and counts each
fragment once, by its first mate, like BreakPointR does by default for paired-end data: only
the first mate (flag 0x40) of a proper pair (0x2) is used, and duplicates (0x400), secondary
and supplementary alignments are skipped. Mapping quality is not filtered here, the input
BAMs only contain reads with MAPQ >= 10, the BreakPointR default. The fragment is assigned to
the bin that contains the leftmost aligned base of the first mate. A first mate on the plus
strand of the reference is a Crick read, one on the minus strand a Watson read.

Writes two bedGraphs with one line per bin, including empty bins:
  <outPrefix>.watson.bedGraph  counts as positive values
  <outPrefix>.crick.bedGraph   counts as negative values, so they draw below the axis,
                               as in the BreakPointR plots
Bins start at position 0 of each chromosome; the last bin of a chromosome is shorter.
Only the chromosomes in the BAM header are binned, using the lengths from the header.
"""

import argparse
import subprocess
import sys

def parseArgs():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("bam", help="coordinate-sorted Strand-seq BAM with duplicates marked")
    p.add_argument("outPrefix", help="prefix for the two output bedGraph files")
    p.add_argument("--binSize", type=int, default=200000, help="bin size in bp, default %(default)s")
    p.add_argument("--samtools", default="samtools", help="samtools binary, default %(default)s")
    return p.parse_args()

def chromSizesFromHeader(samtools, bam):
    " return list of (chrom, size) in header order "
    out = subprocess.run([samtools, "view", "-H", bam], check=True, capture_output=True, text=True).stdout
    sizes = []
    for line in out.splitlines():
        if not line.startswith("@SQ"):
            continue
        tags = dict(f.split(":", 1) for f in line.split("\t")[1:])
        sizes.append((tags["SN"], int(tags["LN"])))
    return sizes

def main():
    args = parseArgs()
    sizes = chromSizesFromHeader(args.samtools, args.bam)
    sizeOf = dict(sizes)
    counts = {c: ([0] * (s // args.binSize + 1), [0] * (s // args.binSize + 1)) for c, s in sizes}  # (crick, watson)

    # -f 0x42: first mate of a proper pair; -F 0xD0C: unmapped, mate unmapped, secondary,
    # duplicate, supplementary
    cmd = [args.samtools, "view", "-f", "0x42", "-F", "0xD0C", args.bam]
    proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, text=True)
    nCrick = nWatson = nBeyondEnd = 0
    for line in proc.stdout:
        flag, chrom, pos = line.split("\t", 4)[1:4]
        start = int(pos) - 1
        if start >= sizeOf[chrom]:
            nBeyondEnd += 1
            continue
        b = start // args.binSize
        if int(flag) & 0x10:
            counts[chrom][1][b] += 1
            nWatson += 1
        else:
            counts[chrom][0][b] += 1
            nCrick += 1
    if proc.wait() != 0:
        sys.exit("samtools view failed on %s" % args.bam)
    if nBeyondEnd:
        sys.exit("%d reads start beyond the chromosome end in %s" % (nBeyondEnd, args.bam))

    with open(args.outPrefix + ".crick.bedGraph", "w") as cOut, open(args.outPrefix + ".watson.bedGraph", "w") as wOut:
        for chrom, size in sizes:
            crick, watson = counts[chrom]
            for b in range(len(crick)):
                start = b * args.binSize
                end = min(start + args.binSize, size)
                if start >= end:
                    continue
                cOut.write("%s\t%d\t%d\t%d\n" % (chrom, start, end, -crick[b]))
                wOut.write("%s\t%d\t%d\t%d\n" % (chrom, start, end, watson[b]))

    print("%s\tcrick=%d\twatson=%d\ttotal=%d" % (args.bam, nCrick, nWatson, nCrick + nWatson))

if __name__ == "__main__":
    main()
