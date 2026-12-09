#!/bin/bash
#
# Otto update script for two tracks of the TP53 VCEP hub (RM #37399): VCEP Curated
# Variants (classifications from the ClinGen Evidence Repository and ClinVar) and the
# PS1/PM5 helper, which is built from the curated variant table.
#
# Builds both into a dated directory. If the curated table and the BED files are
# byte-identical to the live ones, deletes the directory and exits silently. Otherwise
# checks that no item count moved by more than 10 percent and copies the new files in.
#
# Output (for cron): silent when nothing changed, prints on update or error.
#
# Live data: /hive/users/lrnassar/claude/RM37399/{vcepCuratedVars,ps1pm5}
# Build scripts: tp53VCEPClinVar.py and tp53PS1PM5.py in otto's read-only kent mirror
# ($HOME/kent, master), src/hg/makeDb/scripts/tp53/. They import tp53FuncLib.py from
# the same directory.
#

set -o errexit -o pipefail -o errtrace   # errtrace: the ERR trap also fires inside functions

HUBDIR="/hive/users/lrnassar/claude/RM37399"
LIVEDIR="$HUBDIR/vcepCuratedVars"
PS1PM5LIVE="$HUBDIR/ps1pm5"
SCRIPTS="$HOME/kent/src/hg/makeDb/scripts/tp53"
PYTHON=/cluster/software/bin/python3   # has openpyxl; /usr/bin/python3 does not
MAX_DIFF=0.10
today=$(date +%F)

BUILDDIR="/hive/data/outside/otto/tp53/$today"
mkdir -p "$BUILDDIR"
LOG="$BUILDDIR/build.log"

trap 'echo "ERROR: TP53 VCEP otto update failed (line $LINENO). Build log $LOG:"; tail -20 "$LOG" 2>/dev/null' ERR

"$PYTHON" "$SCRIPTS/tp53VCEPClinVar.py" --output-dir "$BUILDDIR" > "$LOG" 2>&1
"$PYTHON" "$SCRIPTS/tp53PS1PM5.py" --curated-tsv "$BUILDDIR/tp53_vcep_clinvar_variants.tsv" \
    --output-dir "$BUILDDIR/ps1pm5" >> "$LOG" 2>&1

# Compare content, not counts: a reclassification keeps the item count.
# evrepo_tp53.json is not compared; EvRepo reorders the codes on every download.
changed=no
for f in tp53_vcep_clinvar_variants.tsv TP53VCEPCuratedVars_hg38.bed TP53VCEPCuratedVars_hg19.bed; do
    cmp -s "$BUILDDIR/$f" "$LIVEDIR/$f" || changed=yes
done
for f in TP53PS1PM5_hg38.bed TP53PS1PM5_hg19.bed; do
    cmp -s "$BUILDDIR/ps1pm5/$f" "$PS1PM5LIVE/$f" || changed=yes
done
if [ "$changed" = no ]; then
    rm -rf "$BUILDDIR"
    exit 0
fi

itemCount() {
    bigBedInfo "$1" | awk '$1 == "itemCount:" {gsub(",", "", $2); print $2}'
}

validate_diff() {
    local label=$1 old=$2 new=$3
    echo "$old $new" | awk -v lbl="$label" -v max="$MAX_DIFF" '{
        if ($1 == 0) { print "ERROR: old " lbl " count is 0"; exit 1 }
        diff = ($2 - $1) / $1
        if (diff > max || diff < -max) {
            printf "ERROR: %s item count change %.1f%% exceeds %.0f%% tolerance (old=%d new=%d)\n", lbl, diff*100, max*100, $1, $2
            exit 1
        }
    }'
}

summary=""
for pair in "curated-hg38 $LIVEDIR/TP53VCEPCuratedVarsHg38.bb $BUILDDIR/TP53VCEPCuratedVarsHg38.bb" \
            "curated-hg19 $LIVEDIR/TP53VCEPCuratedVarsHg19.bb $BUILDDIR/TP53VCEPCuratedVarsHg19.bb" \
            "ps1pm5-hg38 $PS1PM5LIVE/TP53PS1PM5Hg38.bb $BUILDDIR/ps1pm5/TP53PS1PM5Hg38.bb" \
            "ps1pm5-hg19 $PS1PM5LIVE/TP53PS1PM5Hg19.bb $BUILDDIR/ps1pm5/TP53PS1PM5Hg19.bb"; do
    set -- $pair
    old=$(itemCount "$2")
    new=$(itemCount "$3")
    validate_diff "$1" "$old" "$new"
    summary="$summary $1=$new (was $old)"
done

# Copy next to the live file, then rename, so the browser never reads a half-copied file
install_file() {
    cp "$1" "$2.otto.$$"
    mv -f "$2.otto.$$" "$2"
}
for f in TP53VCEPCuratedVarsHg38.bb TP53VCEPCuratedVarsHg19.bb TP53VCEPCuratedVars_hg38.bed \
         TP53VCEPCuratedVars_hg19.bed TP53VCEPCuratedVars.as tp53_vcep_clinvar_variants.tsv \
         evrepo_tp53.json; do
    install_file "$BUILDDIR/$f" "$LIVEDIR/$f"
done
for f in TP53PS1PM5Hg38.bb TP53PS1PM5Hg19.bb TP53PS1PM5_hg38.bed TP53PS1PM5_hg19.bed TP53PS1PM5.as; do
    install_file "$BUILDDIR/ps1pm5/$f" "$PS1PM5LIVE/$f"
done

echo "TP53 VCEP curated variants and PS1/PM5 helper updated $today:$summary"
grep -E '^[[:space:]]*WARNING' "$LOG" || true   # the build scripts indent their warnings
