#!/bin/bash
# sqlBedToBigBed.sh - convert bed-type SQL track tables to bigBed files.  refs #39003, #38991
#
# usage: sqlBedToBigBed.sh <db> <batchFile> <outDir>
#
# batchFile has one line per table, tab-separated:
#   table  bedType  asFile  extraIndex  trix  scoreToField
# bedType is what bedToBigBed -type= takes (bed6, bed12+4).  asFile is a path relative
# to kent/src, or "-" for a plain bedN, which uses the standard bed field names.
# extraIndex is a comma-separated list for bedToBigBed -extraIndex, or "-".
# trix is "name" to also write <table>.ix/.ixx, a trix index of the name field for
# trackDb searchTrix, or "-".  hgFind expands trix words as prefixes, so a trix keeps a
# search spec that matched the start of a name (query ... like '%s%%') working.
# scoreToField, when not "-", is for a table whose score column holds values above 1000,
# which a bigBed does not allow: the raw score is appended as one more field and the
# score itself is capped at 1000.  The asFile must declare that last field.
#
# The table is read in full, the bin column is dropped when the table has one, and the
# rows are sorted by chrom and start.  Each line of <outDir>/counts.tsv has the table,
# its row count and the item count of the bigBed; the script stops if the two differ.
# Each bigBed gets its table's update time as its modification time.

set -beEu -o pipefail

if [ $# -ne 3 ]; then
    sed -n '2,22p' "$0" | sed 's/^# \{0,1\}//'
    exit 255
fi

db=$1
batch=$2
outDir=$3
kentSrc=$(cd "$(dirname "$0")/../../../.." && pwd)
bedToBigBed=/cluster/bin/x86_64/bedToBigBed
bigBedInfo=/cluster/bin/x86_64/bigBedInfo
chromSizes=/hive/data/genomes/$db/chrom.sizes

mkdir -p "$outDir"
: > "$outDir/counts.tsv"

grep -v '^#' "$batch" | while IFS=$'\t' read -r table bedType asFile extraIndex trix scoreToField; do
    [ -z "$table" ] && continue
    cols=$(hgsql -N "$db" -e "describe $table" | cut -f1 | grep -vx bin | paste -sd, -)
    bed="$outDir/$table.bed"
    if [ "$scoreToField" != "-" ]; then
        hgsql -N "$db" -e "select $cols from $table" \
            | awk 'BEGIN {FS=OFS="\t"} {raw=$5; if ($5 > 1000) {$5 = 1000; capped++}
                   print $0, raw} END {print capped+0 > "/dev/stderr"}' 2> "$outDir/$table.capped" \
            | sort -s -k1,1 -k2,2n > "$bed"
        echo "$table: score capped at 1000 in $(cat "$outDir/$table.capped") rows," \
             "raw value kept in $scoreToField" >&2
        rm -f "$outDir/$table.capped"
    else
        hgsql -N "$db" -e "select $cols from $table" | sort -s -k1,1 -k2,2n > "$bed"
    fi
    rows=$(hgsql -N "$db" -e "select count(*) from $table")
    lines=$(wc -l < "$bed")
    if [ "$rows" -ne "$lines" ]; then
        echo "$table: table has $rows rows, dump has $lines lines" >&2
        exit 1
    fi
    opts=(-tab -type="$bedType")
    if [ "$asFile" != "-" ]; then
        opts+=(-as="$kentSrc/$asFile")
    fi
    if [ "$extraIndex" != "-" ]; then
        opts+=(-extraIndex="$extraIndex")
    fi
    "$bedToBigBed" "${opts[@]}" "$bed" "$chromSizes" "$outDir/$table.bb"
    # hgc prints "Data last updated" from the table's update time on the SQL track and from
    # the file's time on the bigBed, so give the file the table's time.
    updated=$(hgsql -N "$db" -e "select update_time from information_schema.tables
        where table_schema='$db' and table_name='$table'")
    if [ -n "$updated" ] && [ "$updated" != "NULL" ]; then
        touch -d "$updated" "$outDir/$table.bb"
    fi
    items=$("$bigBedInfo" "$outDir/$table.bb" | awk '$1=="itemCount:" {gsub(",","",$2); print $2}')
    printf "%s\t%s\t%s\n" "$table" "$rows" "$items" >> "$outDir/counts.tsv"
    if [ "$rows" -ne "$items" ]; then
        echo "$table: table has $rows rows, bigBed has $items items" >&2
        exit 1
    fi
    if [ "$trix" = "name" ]; then
        cut -f4 "$bed" | sort -u | awk -F'\t' '{print $1 "\t" $1}' > "$outDir/$table.ixInput"
        /cluster/bin/x86_64/ixIxx "$outDir/$table.ixInput" "$outDir/$table.ix" "$outDir/$table.ixx"
        rm -f "$outDir/$table.ixInput"
    elif [ "$trix" != "-" ]; then
        echo "$table: trix must be name or -, not $trix" >&2
        exit 1
    fi
    rm -f "$bed"
done
