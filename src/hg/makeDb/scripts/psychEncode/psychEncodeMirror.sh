#!/bin/bash
# Mirror the data files of the PsychENCODE track hub (Weng lab) into the current directory.
# usage: psychEncodeMirror.sh fileList.txt [parallelJobs]
#   fileList.txt: one path per line, relative to the hub's hg38 directory (data/PEC1/...),
#   as written by psychEncodeTrackDb.py. Pass a shorter list to refresh only some files.
# Each file is downloaded into <file>.part and moved into place only once its size matches
# the server's. A file that is already there with the server's size is skipped, so the
# script can simply be rerun after an interruption.
set -euo pipefail

list=$1
jobs=${2:-8}
base=https://users.wenglab.org/phanh/PsychENCODE/hg38

getOne() {
    local rel=$1 base=$2
    # strip data/ and normalize the double slashes that some hub paths have
    local out=$(echo "$rel" | sed -e 's#^data/##' -e 's#//*#/#g')
    local url="$base/$rel"
    local srvSize=$(curl -sS --retry 5 -r 0-0 -D - -o /dev/null "$url" | tr -d '\r' \
        | awk -F/ 'tolower($0) ~ /^content-range/ {print $NF}')
    if [ -z "$srvSize" ]; then
        echo "ERROR: $rel: cannot get size from server" >&2
        return 1
    fi
    if [ -s "$out" ] && [ "$(stat -c %s "$out")" == "$srvSize" ]; then
        return 0
    fi
    mkdir -p "$(dirname "$out")"
    local try
    for try in 1 2 3 4 5; do
        # a part file larger than the server file means the file was replaced, start over
        if [ -s "$out.part" ] && [ "$(stat -c %s "$out.part")" -gt "$srvSize" ]; then
            rm -f "$out.part"
        fi
        curl -sS --retry 5 -C - -o "$out.part" "$url" || true
        if [ -s "$out.part" ] && [ "$(stat -c %s "$out.part")" == "$srvSize" ]; then
            mv "$out.part" "$out"
            return 0
        fi
    done
    echo "ERROR: $rel: download failed after 5 tries" >&2
    return 1
}
export -f getOne

parallel -j "$jobs" --halt never getOne {} "$base" < "$list"
