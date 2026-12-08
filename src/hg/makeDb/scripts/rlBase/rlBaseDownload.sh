#!/bin/bash
# Mirror files from the RLBase S3 bucket (https://rlbase-data.s3.amazonaws.com/).
# usage: rlBaseDownload.sh <keyList> <outDir>
#   keyList: one S3 key per line, e.g. coverage/SRX1070676_hg38.bw
#   outDir:  files are written as outDir/<basename of key>
# To refresh only some files, pass a shorter key list.
# Each file is downloaded into <file>.part, resumed if interrupted, checked
# against the size on the server and only then moved into place, so an
# interrupted run never leaves a truncated or mixed file behind.

set -euo pipefail

keyList=$1
outDir=$2
baseUrl=https://rlbase-data.s3.amazonaws.com

mkdir -p "$outDir"

# remote size via a one-byte range request (content-range: bytes 0-0/<size>)
remoteSize() {
    curl -sS -r 0-0 -D - -o /dev/null "$1" | tr -d '\r' \
        | awk -F/ 'tolower($0) ~ /^content-range:/ {print $NF}'
}

fetchOne() {
    local key=$1 outDir=$2
    local url=$baseUrl/$key
    local out=$outDir/$(basename "$key")
    local size
    size=$(remoteSize "$url")
    if [ -z "$size" ]; then
        echo "ERROR: cannot get size of $url" >&2
        return 1
    fi
    if [ -s "$out" ] && [ "$(stat -c %s "$out")" = "$size" ]; then
        return 0
    fi
    if [ -s "$out" ]; then
        echo "size changed on server, refetching $key" >&2
    fi
    curl -sS --retry 5 -C - -o "$out.part" "$url" || true
    if [ "$(stat -c %s "$out.part" 2>/dev/null || echo 0)" != "$size" ]; then
        # resume did not give the right size: start over once
        rm -f "$out.part"
        curl -sS --retry 5 -o "$out.part" "$url"
    fi
    if [ "$(stat -c %s "$out.part")" != "$size" ]; then
        echo "ERROR: $key has size $(stat -c %s "$out.part"), expected $size" >&2
        return 1
    fi
    mv "$out.part" "$out"
    echo "ok $key"
}
export -f fetchOne remoteSize
export baseUrl

grep -v '^#' "$keyList" | grep . | parallel -j 8 --halt never fetchOne {} "$outDir"
