kentSrc = ../../..
include ../../../inc/common.mk


all:
	mkdir -p out
	# alas, our automated tests cannot output anything to stderr, as otherwise emails will be sent
	python3 ${DESTBINDIR}/trackDbIndexBb uniformDnase in/trackDb.smallExample.ra \
in/hg19.chrom.sizes -o out/ -p /cluster/bin/bedtools/bedtools -m metadata -s lab 2> /dev/null
	# compare what the bigBed holds, not its bytes: the compressed bytes change with the
	# zlib that bedToBigBed was linked with.  refs #38128
	bigBedToBed out/uniformDnase.multiBed.bb out/multiBed.bed
	bigBedToBed expected/uniformDnase.multiBed.bb stdout | diff out/multiBed.bed -
	bigBedInfo -as out/uniformDnase.multiBed.bb | sed -n '/^as:/,/^)/p' > out/multiBed.as
	bigBedInfo -as expected/uniformDnase.multiBed.bb | sed -n '/^as:/,/^)/p' | diff out/multiBed.as -
	diff out/uniformDnase.multiBedSources.tab expected/uniformDnase.multiBedSources.tab

clean:
	rm -f out/*
