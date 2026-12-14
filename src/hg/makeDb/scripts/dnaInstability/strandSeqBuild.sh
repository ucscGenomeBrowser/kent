#!/bin/bash
# Bin every Strand-seq BAM in a directory into 200 kb Watson and Crick read counts and
# write one bigWig per cell and strand.
# usage: strandSeqBuild.sh <bamDir> <outDir>
#   reads  <bamDir>/<cell>.processed.bam
#   writes <outDir>/<cell>.crick.bw and <outDir>/<cell>.watson.bw (Crick counts negative)
#   and    <outDir>/readCounts.tsv with the number of reads counted per cell and strand
set -beEu -o pipefail

bamDir=$1
outDir=$2
scriptDir=$(dirname "$(readlink -f "$0")")
chromSizes=/hive/data/genomes/hg38/chrom.sizes

mkdir -p "$outDir"
: > "$outDir/readCounts.tsv"
for bam in "$bamDir"/*.processed.bam; do
    cell=$(basename "$bam" .processed.bam)
    python3 -I "$scriptDir/strandSeqBin.py" "$bam" "$outDir/$cell" >> "$outDir/readCounts.tsv"
    for strand in crick watson; do
        LC_ALL=C sort -k1,1 -k2,2n "$outDir/$cell.$strand.bedGraph" > "$outDir/$cell.$strand.sorted.bedGraph"
        bedGraphToBigWig "$outDir/$cell.$strand.sorted.bedGraph" $chromSizes "$outDir/$cell.$strand.bw"
        rm "$outDir/$cell.$strand.bedGraph" "$outDir/$cell.$strand.sorted.bedGraph"
    done
done
cat "$outDir/readCounts.tsv"
