#!/bin/bash
# Build the four Mitelman Database bigBeds and the search index for hg38.
# Run in /hive/data/genomes/hg38/bed/mitelman after mitelman_db.zip was unzipped into orig/
set -beEu -o pipefail

scriptDir=$(dirname $(readlink -f $0))
sizes=/hive/data/genomes/hg38/chrom.sizes

hgsql hg38 -Ne "select chrom,chromStart,chromEnd,name,gieStain from cytoBand" > cytoBand.tab
mkdir -p work
python3 $scriptDir/mitelmanToBed.py orig work --cytoBand cytoBand.tab

for t in mitelmanFusions mitelmanGenes mitelmanCnv mitelmanRecurrent; do
    sort -k1,1 -k2,2n work/$t.bed > work/$t.sorted.bed
    n=$(head -1 work/$t.bed | awk -F'\t' '{print NF-9}')
    index=""
    if [ $t != mitelmanCnv ]; then
        index="-extraIndex=name"
    fi
    bedToBigBed -tab -type=bed9+$n -as=$scriptDir/$t.as $index work/$t.sorted.bed $sizes $t.bb
done

# search index: feature ID -> fusion as A::B, A-B and A_B, plus the gene; gene features -> gene
# fusions with three or more partners: all genes joined; "C17ORF67 (HGNC: C17orf67)" -> two words
awk -F'\t' '{dash = $10; gsub(/::/, "-", dash); us = $10; gsub(/::/, "_", us);
    gene = $11; gsub(/\(HGNC: /, "", gene); gsub(/\)/, "", gene);
    print $4, $10, dash, us, gene}' \
    work/mitelmanFusions.bed > work/mitelmanFusions.ix.txt
ixIxx work/mitelmanFusions.ix.txt mitelmanFusions.ix mitelmanFusions.ixx
awk -F'\t' '{gene = $10; gsub(/\(HGNC: /, "", gene); gsub(/\)/, "", gene); print $4, gene}' work/mitelmanGenes.bed > work/mitelmanGenes.ix.txt
ixIxx work/mitelmanGenes.ix.txt mitelmanGenes.ix mitelmanGenes.ixx
