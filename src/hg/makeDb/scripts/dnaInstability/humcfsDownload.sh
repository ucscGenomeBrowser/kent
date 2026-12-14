#!/bin/bash
# Download the HumCFS fragile site files and the browse pages that hold the per-site
# cytoband, inducer and frequency (these are not in the BED files).
# usage: humcfsDownload.sh <outDir>
set -beEu -o pipefail

outDir=$1
base=https://webs.iiitd.edu.in/raghava/humcfs
mkdir -p "$outDir"
cd "$outDir"

# -k: the server's certificate chain is incomplete
for f in fragile_site_bed.zip chromosome_bed.zip fragile_site_gene_bed.zip humcfs_fragile.gff3.zip \
         chrom_gene.txt fragile_gene.txt mirna_list.txt download.html; do
    curl -sSf -k -o $f.part "$base/$f"
    mv $f.part $f
done
for z in *.zip; do
    unzip -q -o $z
done
rm -rf __MACOSX

# one gene-level table per frequency class; together they contain every site that has a gene
for freq in Common Rare NA; do
    curl -sSf -k -o browse_$freq.html.part "$base/browse_sub1.php?token=$freq&col=6"
    mv browse_$freq.html.part browse_$freq.html
done
