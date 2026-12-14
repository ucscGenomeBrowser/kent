#!/bin/bash
# Call the RLBase consensus R-loop peaks from the RLBase consensus signal
# bigWigs, the same way RLBase did (RLBase-data scripts/rlregions.smk:
# "macs3 bdgpeakcall -g 1000 -c <cutoff>").
#
# usage: rlBaseConsensusPeaks.sh <consensusDir> <outDir>
#
# RLBase's own rlregions_S96.bb and rlregions_dRNH.bb lack the first six peaks
# on chr1 (their buildGenomeBrowserHub.R rewrites the narrowPeak file in place
# and drops lines each time it runs). Calling with macs2 2.1.1 and the cutoffs
# below gives exactly the peaks in their files plus these six.
# The cutoff is the number of samples with a peak (15% of the samples in the
# group, see rlregions.smk) and equals the lowest score in RLBase's files.

set -euo pipefail
inDir=$1
outDir=$2
macs2=/cluster/software/bin/macs2
as=$HOME/kent/src/hg/lib/bigNarrowPeak.as
sizes=/hive/data/genomes/hg38/chrom.sizes
mkdir -p "$outDir"

for grpCut in S96:29 dRNH:9; do
    grp=${grpCut%:*}
    cut=${grpCut#*:}
    bigWigToBedGraph "$inDir/rlregions_$grp.bw" "$outDir/rlregions_$grp.bdg"
    # macs2 prints a harmless hashlib error on this python, check the output instead
    $macs2 bdgpeakcall -i "$outDir/rlregions_$grp.bdg" -c "$cut" -g 1000 \
        -o "$outDir/rlregions_$grp.macs.narrowPeak" 2> "$outDir/rlregions_$grp.macs.log" || true
    # drop the track line, name peaks <grp>__<n> in macs order, score = maximum
    # number of samples with a peak (macs writes it times 10)
    tail -n +2 "$outDir/rlregions_$grp.macs.narrowPeak" \
        | awk -v g="$grp" 'BEGIN{OFS="\t"} {$4=g"__"NR; $5=int($5/10); print}' \
        | sort -k1,1 -k2,2n > "$outDir/rlBase${grp}Peaks.narrowPeak"
    bedToBigBed -type=bed6+4 -as="$as" "$outDir/rlBase${grp}Peaks.narrowPeak" \
        $sizes "$outDir/rlBase${grp}Peaks.bb"
    rm "$outDir/rlregions_$grp.bdg"
    echo "$grp: $(wc -l < "$outDir/rlBase${grp}Peaks.narrowPeak") peaks"
done
