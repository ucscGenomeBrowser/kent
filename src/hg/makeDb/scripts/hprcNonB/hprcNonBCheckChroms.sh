#!/bin/bash
# Check that every hprcNonB bigBed only uses sequence names, with matching sizes,
# from its GenArk assembly's chrom.sizes. Catches a file put on the wrong haplotype
# (HPRC pat/mat swaps) or a wrong sequence naming scheme.
# usage: hprcNonBCheckChroms.sh   (prints one line per bad file, then a summary)
set -beEu -o pipefail
hub=/hive/data/genomes/asmHubs/contrib/hprcNonB
bad=0; n=0
for accDir in $hub/GCA_*; do
    acc=$(basename $accDir)
    p=$(echo $acc | sed -E 's/^(GC[AF])_([0-9]{3})([0-9]{3})([0-9]{3}).*/\1\/\2\/\3\/\4/')
    sizes=$(ls /hive/data/genomes/asmHubs/genbankBuild/$p/${acc}_*/${acc}_*.chrom.sizes)
    for bb in $accDir/*.bb; do
        n=$((n+1))
        # chroms in the bigBed that are not in chrom.sizes with the same size
        nBad=$(bigBedInfo -chroms $bb | awk 'NF==3 && $1 !~ /:$/ {print $1"\t"$3}' \
            | sort | comm -23 - <(sort $sizes) | wc -l)
        if [ $nBad -gt 0 ]; then
            echo "BAD $bb: $nBad sequences not in $sizes"
            bad=$((bad+1))
        fi
    done
done
echo "checked $n bigBeds, $bad bad"
