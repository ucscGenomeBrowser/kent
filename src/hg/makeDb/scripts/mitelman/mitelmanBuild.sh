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
awk -F'\t' '{split($10, g, "::"); print $4, $10, g[1]"-"g[2], g[1]"_"g[2], $11}' \
    work/mitelmanFusions.bed > work/mitelmanFusions.ix.txt
ixIxx work/mitelmanFusions.ix.txt mitelmanFusions.ix mitelmanFusions.ixx
awk -F'\t' '{print $4, $10}' work/mitelmanGenes.bed > work/mitelmanGenes.ix.txt
ixIxx work/mitelmanGenes.ix.txt mitelmanGenes.ix mitelmanGenes.ixx
