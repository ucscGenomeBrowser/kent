#!/bin/bash
# ncbiTaxonomy.sh - fetch the NCBI taxonomy dump and load the genetic code
#   ids of every taxId into the table genark.taxonomyGeneticCode
#
# usage: ncbiTaxonomy.sh makeItSo
#   called from ncbiRsync.sh in the genArk otto cron, output goes to its log
#
# source copy: kent/src/hg/utils/otto/genArk/ncbiMirror/ncbiTaxonomy.sh
# installed:   /hive/data/outside/ncbi/taxonomy/ncbiTaxonomy.sh
# table def:   kent/src/hg/lib/taxonomyGeneticCode.sql (from .as via autoSql)
#
# Lines starting with '### size ' or 'ERROR:' are grepped out of the
# ncbiRsync.sh log into the cron email.

set -euo pipefail

if [ $# -ne 1 ] || [ "$1" != "makeItSo" ]; then
  printf "usage: ncbiTaxonomy.sh makeItSo\n" 1>&2
  printf "loads NCBI taxonomy genetic code ids into genark.taxonomyGeneticCode\n" 1>&2
  printf "the argument must be the literal word: makeItSo\n" 1>&2
  exit 255
fi

workDir="/hive/data/outside/ncbi/taxonomy/cronUpdate"
taxdumpUrl="https://ftp.ncbi.nlm.nih.gov/pub/taxonomy/taxdump.tar.gz"
sqlDef="${HOME}/kent/src/hg/lib/taxonomyGeneticCode.sql"
db="genark"
table="taxonomyGeneticCode"
hgsql="/cluster/bin/x86_64/hgsql"
hgLoad="/cluster/bin/x86_64/hgLoadSqlTab"
tabFile="${table}.tab"
statsFile="${table}.stats"
lastMd5File="lastLoaded.md5"

tableRows() {
  ${hgsql} -N ${db} -e "select count(*) from $1;" 2>/dev/null || echo 0
}

mkdir -p "${workDir}"
cd "${workDir}"

if [ ! -s "${sqlDef}" ]; then
  printf "ERROR: ncbiTaxonomy.sh: missing table definition %s\n" "${sqlDef}" 1>&2
  exit 255
fi

export beforeRows=$(tableRows "${table}")
LC_NUMERIC=en_US printf "### size before %s.%s: %'d\n" "${db}" "${table}" "${beforeRows}"

########################################################################
# is there a new taxdump at NCBI ?  The .md5 file is small, check it first.
rm -f taxdump.tar.gz.md5
if ! wget -q --timeout=300 --tries=3 -O taxdump.tar.gz.md5 "${taxdumpUrl}.md5"; then
  printf "ERROR: ncbiTaxonomy.sh: can not fetch %s.md5\n" "${taxdumpUrl}" 1>&2
  exit 255
fi
export newMd5=$(awk '{print $1}' taxdump.tar.gz.md5)
export lastMd5=""
if [ -s "${lastMd5File}" ]; then
  lastMd5=$(cat "${lastMd5File}")
fi
if [ "${newMd5}" = "${lastMd5}" ] && [ "${beforeRows}" -gt 0 ]; then
  printf "# taxdump.tar.gz unchanged since the last load, md5 %s\n" "${newMd5}"
  exit 0
fi

rm -f taxdump.tar.gz
if ! wget -q --timeout=1200 --tries=3 -O taxdump.tar.gz "${taxdumpUrl}"; then
  printf "ERROR: ncbiTaxonomy.sh: can not fetch %s\n" "${taxdumpUrl}" 1>&2
  exit 255
fi
# NCBI may replace the dump between the two fetches, a mismatch here
# is not a problem, the next cron run will pick it up
if ! md5sum --quiet -c taxdump.tar.gz.md5; then
  printf "ERROR: ncbiTaxonomy.sh: taxdump.tar.gz md5sum does not match its .md5 file\n" 1>&2
  exit 255
fi

rm -f nodes.dmp merged.dmp readme.txt
tar -xzf taxdump.tar.gz nodes.dmp merged.dmp readme.txt

########################################################################
# find the nodes.dmp column numbers by name from the readme.txt in this
# same dump, NCBI has added columns to nodes.dmp over time.  The nodes.dmp
# section of readme.txt is one line per field, 'field name   -- description',
# ending at the first blank line.
read gcCol mgcCol pgcCol nodesCols < <(awk '
  /^nodes\.dmp file/ { inNodes = 1; next }
  inNodes && /^[ \t\r]*$/ { if (fieldCount) exit; next }
  inNodes && /--/ {
    name = $0
    sub(/--.*/, "", name)
    gsub(/^[ \t\r]+|[ \t\r]+$/, "", name)
    ++fieldCount
    if (name == "genetic code id") gc = fieldCount
    else if (name == "mitochondrial genetic code id") mgc = fieldCount
    else if (name == "plastid genetic code id") pgc = fieldCount
  }
  END { printf "%d %d %d %d\n", gc, mgc, pgc, fieldCount }
' readme.txt)

if [ "${gcCol}" -eq 0 ] || [ "${mgcCol}" -eq 0 ]; then
  printf "ERROR: ncbiTaxonomy.sh: can not find the genetic code columns of nodes.dmp in readme.txt, did NCBI change the format ?\n" 1>&2
  exit 255
fi
printf "# nodes.dmp has %d columns: gc in %d, mgc in %d, pgc in %d (0 == not present)\n" \
  "${nodesCols}" "${gcCol}" "${mgcCol}" "${pgcCol}"

########################################################################
# nodes.dmp and merged.dmp to the tab file:
#   taxId newTaxId gc mgc pgc
# Field terminator is "\t|\t", row terminator is "\t|\n".
# A merged.dmp old id gets the codes of the node it was merged into.
# Stats out to statsFile: nodeRows badRows zeroGc mergedRows mergedSkipped
awk -F'\t[|]\t' -v OFS='\t' -v nodesCols="${nodesCols}" \
    -v gcCol="${gcCol}" -v mgcCol="${mgcCol}" -v pgcCol="${pgcCol}" \
    -v statsFile="${statsFile}" '
  function codeOrZero(x) { return (x ~ /^[0-9]+$/) ? x : 0 }
  FNR == NR {
    sub(/\t[|]$/, "")
    if (NF != nodesCols) { ++badRows; next }
    gc = codeOrZero($gcCol)
    mgc = codeOrZero($mgcCol)
    pgc = (pgcCol > 0) ? codeOrZero($pgcCol) : 0
    if (gc == 0) ++zeroGc
    codes[$1] = gc OFS mgc OFS pgc
    print $1, $1, codes[$1]
    ++nodeRows
    next
  }
  {
    sub(/\t[|]$/, "")
    if (($2 in codes) && !($1 in codes)) {
      print $1, $2, codes[$2]
      ++mergedRows
    } else {
      ++mergedSkipped
    }
  }
  END {
    printf "%d %d %d %d %d\n", nodeRows, badRows, zeroGc, mergedRows, mergedSkipped > statsFile
  }
' nodes.dmp merged.dmp > "${tabFile}"

read nodeRows badRows zeroGc mergedRows mergedSkipped < "${statsFile}"
printf "# nodes.dmp: %d rows loaded, %d rows without %d fields left out, %d with genetic code 0\n" \
  "${nodeRows}" "${badRows}" "${nodesCols}" "${zeroGc}"
printf "# merged.dmp: %d old ids added, %d left out (target missing or id already a node)\n" \
  "${mergedRows}" "${mergedSkipped}"

if [ "${nodeRows}" -eq 0 ]; then
  printf "ERROR: ncbiTaxonomy.sh: no rows with %d fields in nodes.dmp, did NCBI change the format ?\n" \
    "${nodesCols}" 1>&2
  exit 255
fi
# every node should have its nuclear genetic code filled in, inherited or not
if [ $(( zeroGc * 100 )) -gt "${nodeRows}" ]; then
  printf "ERROR: ncbiTaxonomy.sh: %d of %d nodes have genetic code 0, not loading\n" \
    "${zeroGc}" "${nodeRows}" 1>&2
  exit 255
fi

########################################################################
# load into <table>New, check it, then swap into place with one RENAME
# so readers never see a missing or partial table
${hgLoad} ${db} "${table}New" "${sqlDef}" "${tabFile}"
# first-ever run: give RENAME something to move aside
${hgsql} ${db} -e "CREATE TABLE IF NOT EXISTS ${table} LIKE ${table}New;"

export oldCount=$(tableRows "${table}")
export newCount=$(tableRows "${table}New")
export tabCount=$(grep -c . "${tabFile}")
if [ "${newCount}" -ne "${tabCount}" ]; then
  printf "ERROR: ncbiTaxonomy.sh: %s.%sNew has %s rows, its tab file has %s lines, not swapping\n" \
    "${db}" "${table}" "${newCount}" "${tabCount}" 1>&2
  exit 255
fi
# taxonomy only grows a little each day, more than a 1% drop is more
# likely a truncated download or a format change
if [ $(( newCount * 100 )) -lt $(( oldCount * 99 )) ]; then
  printf "ERROR: ncbiTaxonomy.sh: %s.%sNew has %s rows, more than 1%% fewer than %s in %s.%s, not swapping\n" \
    "${db}" "${table}" "${newCount}" "${oldCount}" "${db}" "${table}" 1>&2
  exit 255
fi

${hgsql} ${db} -e "DROP TABLE IF EXISTS ${table}Old;"
${hgsql} ${db} -e "RENAME TABLE ${table} TO ${table}Old, ${table}New TO ${table};"
${hgsql} ${db} -e "DROP TABLE ${table}Old;"

printf "%s\n" "${newMd5}" > "${lastMd5File}"

export afterRows=$(tableRows "${table}")
LC_NUMERIC=en_US printf "### size after  %s.%s: %'d (%+'d)\n" "${db}" "${table}" \
  "${afterRows}" "$((afterRows - beforeRows))"
