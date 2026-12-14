#!/bin/bash
# Rebuild the MRC Holland probe bigBeds (MLPA, digitalMLPA, SALSA Melt) for hg18, hg19 and hg38.
# MRC Holland sends one bigBed per product line and assembly, named
# SALSA_MLPA_<db>_transformed_sorted.bb, NXtec_<db>_transformed_sorted.bb (digitalMLPA) and
# MC_<db>_transformed_sorted.bb (SALSA Melt Assays).
# We keep their rows and colors as they are and only rebuild the files with our own
# autoSql (shorter labels for the details page) and an index on the probe name.
#
# usage: mrcHollandBuild.sh <dirWithTheirBigBeds>
# output: /hive/data/genomes/<db>/bed/mrcHolland/{mrcHollandMlpa,mrcHollandDigitalMlpa,mrcHollandMelt}.bb
set -beEu -o pipefail

inDir=$(realpath "$1")
asFile=$(dirname $(realpath "$0"))/mrcHolland.as

for db in hg18 hg19 hg38; do
    outDir=/hive/data/genomes/$db/bed/mrcHolland
    mkdir -p $outDir
    for pair in SALSA_MLPA:mrcHollandMlpa NXtec:mrcHollandDigitalMlpa MC:mrcHollandMelt; do
        src=$inDir/${pair%%:*}_${db}_transformed_sorted.bb
        out=$outDir/${pair##*:}
        bigBedToBed $src stdout | sort -k1,1 -k2,2n > $out.bed
        # check: every row has 11 fields and lies within the chromosome
        awk -F'\t' 'NR==FNR {size[$1]=$2; next}
            NF!=11 || !($1 in size) || $3>size[$1] || $2>=$3 {bad++; print "bad row: " $0 > "/dev/stderr"}
            END {exit bad>0}' /hive/data/genomes/$db/chrom.sizes $out.bed
        bedToBigBed -tab -type=bed9+2 -as=$asFile -extraIndex=name \
            $out.bed /hive/data/genomes/$db/chrom.sizes $out.bb
        echo "$db ${pair##*:} $(bigBedInfo $src | awk '/itemCount/{print $2}') in, $(bigBedInfo $out.bb | awk '/itemCount/{print $2}') out"
    done
done
