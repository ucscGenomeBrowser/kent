#!/bin/bash
# Convert the All of Us v7.1 Variant Annotation Table (VAT) allele-frequency export
# from Moez Dawood (BCM, Gibbs lab), allofus250k.csv.gz, to a sorted, tabix-indexed
# sites-only VCF for a vcfTabix track.
#
# Input columns: chrom,pos,ref,alt, gvs_all_{ac,an,af}, gvs_max_{af,ac,an,subpop},
#   then gvs_<pop>_{ac,an,af} for afr amr eas eur mid oth sas.
# Alleles are already VCF-style (anchored indels), the rows are not sorted.
#
# About 1.1 billion rows, so in two parallel phases:
#  1. the csv is cut into blocks; each block is converted by awk into VCF lines and
#     written into one zstd part per chromosome and block. awk also checks chrom names
#     and positions against chrom.sizes and writes its counts to a stats file.
#  2. per chromosome, all parts are sorted and bgzipped; then the chromosomes are
#     concatenated in contig order (bgzip members can be concatenated) and indexed.
#
# usage: allOfUsVatToVcf.sh <in.csv.gz> <out.vcf.gz> <workDir> [jobs]
set -euo pipefail
in=$1
out=$2
work=$(realpath -m $3)
jobs=${4:-24}
sizes=/hive/data/genomes/hg38/chrom.sizes
export LC_ALL=C
mkdir -p $work/parts $work/stats $work/chroms $work/sortTmp

# contig order: chr1..22, X, Y, M, then all others alphabetically
contigs=$work/contigs.txt
{ for c in $(seq 1 22) X Y M; do grep -P "^chr$c\t" $sizes || true; done
  grep -vP '^chr([0-9]+|X|Y|M)\t' $sizes | sort -k1,1; } > $contigs

hdr=$work/header.vcf
{
echo '##fileformat=VCFv4.2'
echo '##source=All of Us v7.1 Variant Annotation Table (VAT), allele counts exported by Moez Dawood, Baylor College of Medicine'
awk '{print "##contig=<ID="$1",length="$2">"}' $contigs
echo '##INFO=<ID=AC,Number=A,Type=Integer,Description="Allele count, all samples">'
echo '##INFO=<ID=AN,Number=1,Type=Integer,Description="Allele number, all samples">'
echo '##INFO=<ID=AF,Number=A,Type=Float,Description="Allele frequency, all samples">'
echo '##INFO=<ID=AC_max,Number=A,Type=Integer,Description="Allele count in the population with the highest AF">'
echo '##INFO=<ID=AN_max,Number=1,Type=Integer,Description="Allele number in the population with the highest AF">'
echo '##INFO=<ID=AF_max,Number=A,Type=Float,Description="Highest allele frequency of all populations">'
echo '##INFO=<ID=POP_max,Number=1,Type=String,Description="Population with the highest allele frequency">'
for p in afr:African/African-American amr:Latino/Admixed-American eas:East-Asian eur:European mid:Middle-Eastern oth:Other sas:South-Asian; do
    pop=${p%%:*}; name=${p#*:}; name=${name//-/ }
    echo "##INFO=<ID=AC_$pop,Number=A,Type=Integer,Description=\"Allele count, $name\">"
    echo "##INFO=<ID=AN_$pop,Number=1,Type=Integer,Description=\"Allele number, $name\">"
    echo "##INFO=<ID=AF_$pop,Number=A,Type=Float,Description=\"Allele frequency, $name\">"
done
printf '#CHROM\tPOS\tID\tREF\tALT\tQUAL\tFILTER\tINFO\n'
} > $hdr

# awk program for one block of csv lines (no header); job number is passed as -v job=
awkProg=$work/convert.awk
cat > $awkProg <<'AWK'
BEGIN {
    FS=","; OFS="\t"
    while ((getline line < sizes) > 0) { split(line, a, "\t"); size[a[1]] = a[2] }
    split("afr amr eas eur mid oth sas", pops, " ")
}
{
    if (NF != 32) { print "wrong field count: " $0 > "/dev/stderr"; badNf++; next }
    if (!($1 in size)) { badChrom[$1]++; nBadChrom++; next }
    if ($2 + length($3) - 1 > size[$1]) { print "past chrom end: " $0 > "/dev/stderr"; nPastEnd++; next }
    info = "AC=" $5 ";AN=" $6 ";AF=" $7
    if ($11 != "") info = info ";AC_max=" $9 ";AN_max=" $10 ";AF_max=" $8 ";POP_max=" $11
    for (i = 1; i <= 7; i++) {
        f = 12 + (i-1)*3
        if ($(f+1) != "" && $(f+1) != 0)
            info = info ";AC_" pops[i] "=" $f ";AN_" pops[i] "=" $(f+1) ";AF_" pops[i] "=" $(f+2)
    }
    print $1, $2, ".", $3, $4, ".", ".", info | ("zstd -1 -q -o " work "/parts/" $1 "." job ".zst")
    n++
}
END {
    statFile = work "/stats/" job ".txt"
    print "written\t" n+0 > statFile
    print "badFieldCount\t" badNf+0 > statFile
    print "pastChromEnd\t" nPastEnd+0 > statFile
    for (c in badChrom) print "unknownChrom:" c "\t" badChrom[c] > statFile
}
AWK

# phase 1: check header, then convert blocks in parallel
pigz -dc $in | {
    IFS= read -r header
    [ "$header" = "chrom,pos,ref,alt,gvs_all_ac,gvs_all_an,gvs_all_af,gvs_max_af,gvs_max_ac,gvs_max_an,gvs_max_subpop,gvs_afr_ac,gvs_afr_an,gvs_afr_af,gvs_amr_ac,gvs_amr_an,gvs_amr_af,gvs_eas_ac,gvs_eas_an,gvs_eas_af,gvs_eur_ac,gvs_eur_an,gvs_eur_af,gvs_mid_ac,gvs_mid_an,gvs_mid_af,gvs_oth_ac,gvs_oth_an,gvs_oth_af,gvs_sas_ac,gvs_sas_an,gvs_sas_af" ] \
        || { echo "unexpected header: $header" >&2; exit 1; }
    parallel --pipe -j $jobs --block 300M \
        "awk -v sizes=$sizes -v work=$work -v job={#} -f $awkProg"
}
echo "phase 1 counts:" >&2
cat $work/stats/*.txt | awk -F'\t' '{s[$1]+=$2} END {for (k in s) print "  " k "\t" s[k]}' | sort >&2

# phase 2: sort each chromosome
ls $work/parts | sed 's/\.[0-9]*\.zst$//' | sort -u > $work/chromsSeen.txt
parallel -j 8 "zstd -dcq $work/parts/{}.*.zst | sort -k2,2n -k4,4 -k5,5 -S 20G --parallel=4 \
    --compress-program=zstd -T $work/sortTmp | bgzip -@ 4 > $work/chroms/{}.vcf.gz" \
    :::: $work/chromsSeen.txt

{ bgzip -c $hdr
  for c in $(cut -f1 $contigs); do
      [ -s $work/chroms/$c.vcf.gz ] && cat $work/chroms/$c.vcf.gz
  done; } > $out.part
mv $out.part $out
tabix -p vcf $out
echo "records in output: $(zcat $out | grep -vc '^#')" >&2
