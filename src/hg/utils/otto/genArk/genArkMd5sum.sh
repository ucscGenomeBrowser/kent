#!/bin/bash

# genArkMd5sum.sh - write md5sum.txt into a GenArk build directory,
#   covering the files in that assembly's hgdownload symlink delivery
#   directory.
#
# usage: genArkMd5sum.sh <accession | asmId>
#   e.g.: genArkMd5sum.sh GCA_963662255.1
#         genArkMd5sum.sh GCA_963662255.1_bCinCin1.1
#
# reads:  /hive/data/genomes/asmHubs/GCA/963/662/255/GCA_963662255.1/
# writes: /hive/data/genomes/asmHubs/genbankBuild/GCA/963/662/255/GCA_963662255.1_bCinCin1.1/md5sum.txt
#   (GCF accessions use refseqBuild instead of genbankBuild)

set -beEu -o pipefail

if [ $# -ne 1 ]; then
  printf "usage: genArkMd5sum.sh <accession | asmId>\n" 1>&2
  printf "  e.g.: genArkMd5sum.sh GCA_963662255.1\n" 1>&2
  printf "    or: genArkMd5sum.sh GCA_963662255.1_bCinCin1.1\n" 1>&2
  exit 255
fi

asmHubs="/hive/data/genomes/asmHubs"
arg="$1"

if [[ ! "${arg}" =~ ^(GC[AF])_([0-9]{3})([0-9]{3})([0-9]{3})\.([0-9]+)(_.+)?$ ]]; then
  printf "ERROR: '%s' does not look like a GCA_/GCF_ accession or asmId\n" "${arg}" 1>&2
  exit 255
fi

gcX="${BASH_REMATCH[1]}"
d0="${BASH_REMATCH[2]}"
d1="${BASH_REMATCH[3]}"
d2="${BASH_REMATCH[4]}"
accession="${gcX}_${d0}${d1}${d2}.${BASH_REMATCH[5]}"
asmSuffix="${BASH_REMATCH[6]:-}"

case "${gcX}" in
  GCA) buildTop="genbankBuild" ;;
  GCF) buildTop="refseqBuild" ;;
esac

buildParent="${asmHubs}/${buildTop}/${gcX}/${d0}/${d1}/${d2}"

if [ -n "${asmSuffix}" ]; then
  buildDir="${buildParent}/${arg}"
else
  # only the accession given, find the one build directory for it
  shopt -s nullglob
  matches=( "${buildParent}/${accession}"_* )
  shopt -u nullglob
  if [ "${#matches[@]}" -ne 1 ]; then
    printf "ERROR: expected exactly one build directory %s/%s_*, found %d\n" \
      "${buildParent}" "${accession}" "${#matches[@]}" 1>&2
    exit 255
  fi
  buildDir="${matches[0]}"
fi

deliveryDir="${asmHubs}/${gcX}/${d0}/${d1}/${d2}/${accession}"

if [ ! -d "${buildDir}" ]; then
  printf "ERROR: can not find build directory: %s\n" "${buildDir}" 1>&2
  exit 255
fi
if [ ! -d "${deliveryDir}" ]; then
  printf "ERROR: can not find delivery directory: %s\n" "${deliveryDir}" 1>&2
  exit 255
fi

# write to temporary files first so a failure never leaves a
# partial md5sum.txt in place
md5File="${buildDir}/md5sum.txt"
tmpFile="${buildDir}/md5sum.txt.tmp.$$"
listFile="${buildDir}/md5sum.list.tmp.$$"
trap 'rm -f "${tmpFile}" "${listFile}"' EXIT

cd "${deliveryDir}"
find -L . -type f | grep -E -v "md5sum\.txt|hub\.txt" | sed -e 's#^\./##;' \
  | sort -f > "${listFile}" || true

if [ ! -s "${listFile}" ]; then
  printf "ERROR: no files found to checksum in %s\n" "${deliveryDir}" 1>&2
  exit 255
fi

# skip the rebuild when md5sum.txt exists, no file is newer than it,
# and the file list is unchanged (catches added/removed/renamed files
# whose targets are older than md5sum.txt)
if [ -s "${md5File}" ]; then
  newerCount=$(find -L . -type f -newer "${md5File}" \
    | grep -E -v "md5sum\.txt|hub\.txt" | grep -c . || true)
  if [ "${newerCount}" -eq 0 ] \
     && cut -c35- "${md5File}" | cmp -s - "${listFile}"; then
    printf "# up to date, not rebuilt: %s\n" "${md5File}" 1>&2
    exit 0
  fi
fi

xargs -r -d '\n' md5sum < "${listFile}" > "${tmpFile}"

mv "${tmpFile}" "${md5File}"
printf "# wrote %s/md5sum.txt (%d files)\n" "${buildDir}" \
  "$(grep -c . "${buildDir}/md5sum.txt")" 1>&2
