#!/bin/bash
# Download the BT Genomics Virtual Geneticist - Variant bigBed, check it against the
# current file and install it for the hg38 track vgVariant. refs #38936
#
# usage: vgVariantUpdate.sh <version> [url]
#   version: the provider's release string, e.g. 2026-10-28, written to vgVariantVersion.txt
#   url:     the bigBed URL, if it has moved from the default below
# usage: vgVariantUpdate.sh --reconvert
#   converts the installed provider file again, after a change to vgVariantToBed.py or .as
#
# The provider's file is kept as vgVariant.orig.bb. vgVariantToBed.py converts it into
# vgVariant.bb, the file the track uses: publication counts of 0 become empty fields and a
# mouseover with the non-zero counts is added.
# Exits non-zero without touching the live files if the new file looks wrong.
# Each installed release stays in archive/ as hard links, the provider's file and ours.

set -euo pipefail

if [ "$#" -lt 1 ]; then
    sed -n '5,10p' "$0" | sed 's/^# \?//'
    exit 1
fi

version=$1
url=${2:-https://genome.ucsc.edu/hubspace/68/zhang8870/VGVariant/vgVariant.bb}
# percent of rows that may differ between releases, and percent change of the item count
maxDiffPerc=20

scriptDir=$(dirname "$(readlink -f "$0")")
dir=/hive/data/genomes/hg38/bed/vgVariant
chromSizes=/hive/data/genomes/hg38/chrom.sizes
cd $dir

if [ "$version" == "--reconvert" ]; then
    version=$(cat vgVariantVersion.txt)
    trap 'rm -f vgVariant.new.bb vgVariant.new.bed' EXIT
    bigBedToBed vgVariant.orig.bb stdout | $scriptDir/vgVariantToBed.py > vgVariant.new.bed
    bedToBigBed -tab -type=bed9+17 -as=$scriptDir/vgVariant.as vgVariant.new.bed $chromSizes vgVariant.new.bb
    ln -f vgVariant.new.bb archive/vgVariant.$version.bb
    mv vgVariant.new.bb vgVariant.bb
    echo "vgVariant: converted version $version again, archived as archive/vgVariant.$version.bb"
    exit 0
fi

newOrig=vgVariant.orig.new.bb
new=vgVariant.new.bb
# on success these have been moved into place, after an error they are not needed
trap 'rm -f $newOrig $newOrig.part $new vgVariant.new.bed' EXIT
# download into .part so an interrupted or resumed transfer never lands on a finished file
curl -sS --fail -o $newOrig.part "$url"
expSize=$(curl -sS --fail -r 0-0 -D - -o /dev/null "$url" | tr -d '\r' | awk -F/ 'tolower($0) ~ /^content-range/ {print $2}')
gotSize=$(stat -c %s $newOrig.part)
if [ -n "$expSize" ] && [ "$expSize" != "$gotSize" ]; then
    echo "Error: downloaded $gotSize bytes, server says $expSize"
    exit 1
fi
mv $newOrig.part $newOrig

if [ -e vgVariant.orig.bb ] && cmp -s $newOrig vgVariant.orig.bb; then
    echo "vgVariant: file at $url has not changed"
    rm $newOrig
    exit 0
fi

# every installed release is kept as archive/vgVariant.<version>.orig.bb and .bb
archived=archive/vgVariant.$version
if [ -e $archived.orig.bb ]; then
    echo "Error: $archived.orig.bb exists but the file has changed, use a new version string"
    rm $newOrig
    exit 1
fi

# the converter and the trackDb settings use the field names, so they must not change
# silently. Only names are compared: a count field that changes from uint to string is fine.
asNames() { bigBedInfo -as $1 | sed -n '/^as:/,/^)/p' | awk 'NF>=2 && $2 ~ /;$/ {print $2}'; }
if [ -e vgVariant.orig.bb ] && ! cmp -s <(asNames vgVariant.orig.bb) <(asNames $newOrig); then
    echo "Error: the field names of the new file differ, check vgVariantToBed.py and trackDb:"
    diff <(asNames vgVariant.orig.bb) <(asNames $newOrig) || true
    exit 1
fi

# all chromosomes must be hg38 names, all ends inside the chromosome
bigBedToBed $newOrig stdout | awk -F'\t' -v cs=$chromSizes '
    BEGIN {while ((getline < cs) > 0) size[$1]=$2}
    !($1 in size) {badChrom[$1]++; next}
    $3 > size[$1] {pastEnd++}
    $2 >= $3 {empty++}
    END {
        err=0
        for (c in badChrom) {print "Error: unknown chromosome " c ", " badChrom[c] " rows"; err=1}
        if (pastEnd) {print "Error: " pastEnd " rows end past the chromosome end"; err=1}
        if (empty) {print "Error: " empty " rows with start >= end"; err=1}
        exit err
    }'

# convert: blank the zero counts, add the mouseover
bigBedToBed $newOrig stdout | $scriptDir/vgVariantToBed.py > vgVariant.new.bed
bedToBigBed -tab -type=bed9+17 -as=$scriptDir/vgVariant.as vgVariant.new.bed $chromSizes $new
rm vgVariant.new.bed

origCount=$(bigBedInfo $newOrig | awk '/^itemCount/ {gsub(",", "", $2); print $2}')
newCount=$(bigBedInfo $new | awk '/^itemCount/ {gsub(",", "", $2); print $2}')
echo "vgVariant: provider file has $origCount items, converted file $newCount"
if [ "$origCount" != "$newCount" ]; then
    echo "Error: the conversion changed the number of items"
    exit 1
fi

if [ -e vgVariant.bb ]; then
    oldCount=$(bigBedInfo vgVariant.bb | awk '/^itemCount/ {gsub(",", "", $2); print $2}')
    echo "vgVariant: current file has $oldCount items"

    countChange=$(awk -v o=$oldCount -v n=$newCount 'BEGIN {d=(n-o)*100/o; if (d<0) d=-d; printf "%.1f", d}')
    echo "vgVariant: item count changed by $countChange%"
    if awk -v d=$countChange -v m=$maxDiffPerc 'BEGIN {exit !(d > m)}'; then
        echo "Error: item count changed by more than $maxDiffPerc%"
        exit 1
    fi

    # rows that differ in any field. The converted files are compared, so that a provider
    # file that writes empty fields instead of zeros does not count as a change.
    bigMaxPercDiff $maxDiffPerc vgVariant.bb $new
fi

mkdir -p archive
ln $newOrig $archived.orig.bb
ln $new $archived.bb
mv $newOrig vgVariant.orig.bb
mv $new vgVariant.bb
echo "$version" > vgVariantVersion.txt
echo "vgVariant: installed version $version, $newCount items, archived as $archived.orig.bb and $archived.bb"
