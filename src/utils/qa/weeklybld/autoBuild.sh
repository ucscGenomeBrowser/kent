#!/bin/bash
#
# autoBuild.sh - Fully automated CGI build process
#
# Runs the appropriate build phase (preview1, preview2, final build,
# or wrap-up) based on the Google Calendar build schedule.
#
# Exits non-zero (and loudly) at the first sign of anything wrong.
# Designed to be run from cron or manually with no human interaction.
#
# Usage:
#   autoBuild.sh              # auto-detect phase from schedule
#   autoBuild.sh preview1     # force a specific phase
#   autoBuild.sh preview2
#   autoBuild.sh final
#   autoBuild.sh wrapup
#   autoBuild.sh patchtickets [<id>...]  # build patch driven off the Redmine tickets
#   autoBuild.sh cherrypick [<sha>...]   # build patch: cherry-pick onto v${NN}_branch
#                                        # (ids given here are written fresh to
#                                        #  CherryPickCommits.conf; with none, the
#                                        #  existing conf is used and confirmed if stale)
#   autoBuild.sh beta-arm64              # rebuild + refresh + smoke kent-beta-arm64 on demand
#   autoBuild.sh markdone <phase> <step> # record a step as done by hand (state file)
#   autoBuild.sh --dry-run [phase]   # show what would happen
#
# BUILD PATCHES -- the `cherrypick` phase (autoBuild.sh cherrypick):
#   A build patch cherry-picks approved bugfix commit(s) from master onto
#   v${NN}_branch after the weekly build. Give the commit id(s) on the command
#   line -- `autoBuild.sh cherrypick <sha>...` -- and they are validated and
#   written fresh to CherryPickCommits.conf; or run `autoBuild.sh cherrypick` with
#   no ids to reuse the existing conf, which is then confirmed interactively (y/N)
#   if it looks stale (lists commits already on the branch). Each id is checked to
#   exist and to not be a merge commit (NO merge commits in a cherry-pick).
#   It is a forced-only phase (never auto-detected from the calendar) and is
#   repeatable: each run is one patch round ($BUILDHOME/logs/weekly/v${NN}.patch<N>.log), and the
#   checkpoint state file is cleared on success so the next round starts fresh.
#
#   The phase branches on pushedToRR.flag (written by tagBeta at wrap-up, removed
#   by tagNewBranch at the final build -- so "present" == release already shipped):
#     PRE-RR  (flag absent, QA window ~days 16-19): cherry-pick onto the branch,
#       rebuild beta + deploy to hgwbeta so QA can re-test, then git-reports.
#       Wrap-up does all the tagging + artifacts later.
#     POST-RR (flag present, release shipped): additionally re-run the relevant
#       wrap-up steps to regenerate the already-public artifacts -- tagBeta, the
#       next v${NN}_branch.<N> subversion tag (same logic wrap-up uses), doZip,
#       userApps, and the docker release images -- then refresh kent-rel. A
#       reminder to update the Redmine build-patch ticket is emailed BEFORE the
#       long artifact builds.
#   (Reverts are NOT a separate phase: a revert is a revert-commit made on master,
#   reviewed like any change, then cherry-picked onto the branch through this path.)
#
#   The docker release build does NOT depend on the RR push: buildReleaseDocker.sh
#   seeds the amd64 image's CGIs straight from the local hgwdev beta build
#   (/usr/local/apache/cgi-bin-beta) as an overlay -- the same seed overlay-cgi.sh
#   uses for the kent-beta QA container -- so the image carries the just-built beta
#   code immediately, without waiting for that code to propagate to
#   hgdownload.soe.ucsc.edu::cgi-bin via the external RR/production push. arm64
#   compiles the beta branch from source, so it is patched too. (Earlier versions
#   waited on hgdownload; see commit cc9fa7b4ea1 if you ever need that gate back.)
#
#   COMMON.MK CHERRY-PICK GOTCHA: cherryPickCommits.csh does a `git pull` in the
#   64-bit build sandbox ($BUILDDIR/v${NN}_branch/kent) after pushing the cherry-pick.
#   configureSandbox.csh (run at branch creation) PREPENDS USE_BAM=1 / KNETFILE_HOOKS=1
#   to that sandbox's src/inc/common.mk as a permanent uncommitted working-tree change.
#   So if the cherry-picked commit touches inc/common.mk, the pull aborts ("local
#   changes would be overwritten") and the script prints "error updating 64-bit sandbox"
#   -- but the cherry-pick + push to origin/v${NN}_branch ALREADY SUCCEEDED; only the
#   sandbox refresh failed. Fix in the sandbox:
#       git stash push src/inc/common.mk && git pull --ff-only && git stash pop
#   (the flag lines and the incoming change are in different parts of the file, so the
#   pop is clean). This sandbox is not used by doZip or the docker build, so this is
#   hygiene, not a blocker.
#
set -eEu -o pipefail

##############################################################################
# Configuration
##############################################################################
SCRIPT_NAME="$(basename "$0")"
WEEKLYBLD="/hive/groups/browser/newBuild/kent/src/utils/qa/weeklybld"
BUILDENV="$WEEKLYBLD/buildEnv.csh"
# Logs and build state live outside the kent tree (buildEnv.csh BUILDLOGS /
# BUILDSTATE), so they never show up in the build checkout's git status.
BUILDHOME_DIR="/hive/groups/browser/newBuild"
LOGDIR="$BUILDHOME_DIR/logs/weekly"
STATEDIR="$BUILDHOME_DIR/state"
LOCKFILE="/tmp/autoBuild.lock"
GCAL_ICAL_URL="https://calendar.google.com/calendar/ical/ucsc.edu_vaaiq62mh73n78jonljfrnoof4%40group.calendar.google.com/public/basic.ics"
DRY_RUN=false
FORCED_PHASE=""
CHERRYPICK_ARGS=()   # commit ids given on the command line: autoBuild.sh cherrypick <sha>...
PATCHTICKET_ARGS=()  # ticket ids given on the command line: autoBuild.sh patchtickets <id>...
MARKDONE_ARGS=()     # <phase> <step> given to: autoBuild.sh markdone
PATCHTICKETS_ASSUME_YES=false   # --yes: skip the patchtickets go/no-go prompt

##############################################################################
# Helpers
##############################################################################

log() {
    echo "[$(date '+%Y-%m-%d %H:%M:%S')] [$SCRIPT_NAME] $*"
}

die() {
    log "FATAL: $*" >&2
    log "Build ABORTED." >&2
    if ! $DRY_RUN; then
        log "Sending alert email." >&2
        local subject="AUTOBUILD FAILED: $*"
        echo "$subject" | mail -s "$subject" "${BUILDMEISTEREMAIL:-braney@ucsc.edu}" 2>/dev/null || true
    fi
    exit 1
}

# Run a command, die if it fails. Log the command.
run() {
    log "RUN: $*"
    if $DRY_RUN; then
        log "(dry-run, skipped)"
        return 0
    fi
    "$@"
}

# Run a tcsh command in the WEEKLYBLD directory with buildEnv sourced.
# This is the core mechanism: all the existing .csh scripts expect tcsh
# with buildEnv.csh sourced and $WEEKLYBLD as cwd.
run_tcsh() {
    local cmd="$1"
    log "RUN(tcsh): $cmd"
    if $DRY_RUN; then
        log "(dry-run, skipped)"
        return 0
    fi
    /bin/tcsh -c "source $BUILDENV && cd $WEEKLYBLD && $cmd"
}

# Verify that a file exists and was modified recently (within N minutes).
check_file_fresh() {
    local file="$1"
    local max_age_min="${2:-120}"
    if [[ ! -f "$file" ]]; then
        die "Expected file does not exist: $file"
    fi
    local age_min
    age_min=$(( ($(date +%s) - $(stat -c %Y "$file")) / 60 ))
    if (( age_min > max_age_min )); then
        die "File $file is $age_min minutes old (expected < $max_age_min min)"
    fi
    log "OK: $file exists and is ${age_min}m old"
}

# Register QEMU binfmt_misc handlers so `docker build --platform linux/arm64`
# works on an amd64 host. Handlers are kernel state and are cleared on reboot,
# so we re-register on every build. The container is idempotent and fast (~1s)
# when handlers are already registered.
#
# POST-REBOOT DOCKER FRAGILITY (two separate failure modes; both surface only in
# the docker-testing / docker-release steps after an hgwdev reboot):
#   1. binfmt handlers cleared -> arm64 build dies at the first RUN with
#      "exec /bin/sh: exec format error". ensure_binfmt() below fixes this.
#   2. docker bridge networking broken -> containers on docker0 (172.17.0.0/16)
#      can't reach DNS or the outside, so `apt-get update` inside the build fails
#      with "Temporary failure resolving 'archive.ubuntu.com'" and then
#      "E: Unable to locate package wget/rsync". The reboot leaves docker's
#      iptables MASQUERADE/FORWARD rules uninstalled. Diagnose (no sudo):
#          docker run --rm alpine sh -c "nc -zv 10.1.1.10 53; nc -zv 8.8.8.8 443"
#      If both time out but the host pings 10.1.1.10 fine, it's the bridge.
#      Fix (needs sudo): `sudo systemctl restart docker` reinstalls the rules.
#      Then re-run the failed docker step.
ensure_binfmt() {
    log "Registering QEMU binfmt handlers for cross-arch docker builds..."
    if run docker run --privileged --rm tonistiigi/binfmt --install all >/dev/null 2>&1; then
        log "OK: binfmt handlers registered"
    else
        log "WARNING: binfmt registration failed; arm64 docker builds may fail"
    fi
}

# Verify the GitHub CLI is authenticated. doZip.csh uses `gh release create/upload`
# to attach the submodule-complete source archives to the GitHub release (#37741);
# if the build user's gh token has expired, that step fails LATE (after the ~1hr of
# hgcentral/userApps/tag/zip work) and only WARNS, so the release silently ships
# without its assets. Checking up front turns that into a clear, immediate stop.
# Called at the start of do_wrapup and the post-RR cherry-pick regen path (both run
# doZip). Not a checkpointed step -- it is a cheap precondition that must re-verify
# on every (re-)run.
#
# Being logged in is not enough: in v505 a valid token passed `gh auth status` and
# then got HTTP 403 from `gh release create`. kent is public, so any token can read
# it, and a read proves nothing. Without making a write, check what we can:
#   - classic token (ghp_): the X-OAuth-Scopes header must include repo/public_repo.
#   - fine-grained token (github_pat_): the collaborator-permission endpoint, which
#     GitHub serves only to tokens with access to the repo beyond public reads. A
#     token still pending org approval should fail it (untested). This cannot see
#     whether the token was granted Contents: write -- doZip's warning still covers that.
ensure_gh_auth() {
    if $DRY_RUN; then
        log "(dry-run) would verify gh auth status and write access"
        return 0
    fi
    local repo="ucscGenomeBrowser/kent"
    local fix="Run 'gh auth login' as the build user with a classic token that has
    the 'repo' and 'read:org' scopes, then re-run. doZip.csh needs gh to create the
    GitHub release and attach the source archives ($WEEKLYBLD/doZip.csh, refs #37741)."
    if ! gh auth status >/dev/null 2>&1; then
        die "gh is not authenticated (gh auth status failed). $fix"
    fi
    # The `|| true` on each gh api call is load-bearing under `set -e`: gh exits
    # non-zero on any HTTP error, which would abort here with no FATAL line and no
    # alert email. An empty result falls through to the die() below instead.
    local scopes
    scopes=$(gh api -i "repos/$repo" 2>/dev/null | tr -d '\r' \
        | sed -n 's/^[Xx]-[Oo][Aa]uth-[Ss]copes: *//p') || true
    if [[ -n "$scopes" ]]; then
        if [[ ",$scopes," =~ [,\ ](public_)?repo, ]]; then
            log "OK: gh authenticated (classic token, scopes: $scopes)"
        else
            die "gh token lacks the 'repo' scope (scopes: $scopes). $fix"
        fi
        return 0
    fi
    local login perm
    login=$(gh api user --jq .login 2>/dev/null) || true
    perm=$(gh api "repos/$repo/collaborators/$login/permission" --jq .permission 2>/dev/null) \
        || true
    case "$perm" in
        admin|maintain|write)
            log "OK: gh authenticated (fine-grained token, $login has $perm on $repo;"
            log "    cannot verify the token itself has Contents: write)" ;;
        *)
            die "gh token cannot see $repo beyond public reads (fine-grained token
    not approved by the org, or not granted this repo?). $fix" ;;
    esac
}

# Check that we are on the master branch (in the WEEKLYBLD git repo).
ensure_master_branch() {
    local branch
    branch=$(cd "$WEEKLYBLD" && git branch --show-current)
    if [[ "$branch" != "master" ]]; then
        die "WEEKLYBLD git repo is on branch '$branch', expected 'master'"
    fi
    log "OK: on master branch"
}

# Pull latest and check for uncommitted changes.
#
# NOT THE ONLY WRITER IN THIS TREE any more, which matters when this function is
# what fails.  nightlyRegister.sh (hg/utils/hgConfCatalog, refs #37925) runs from
# the build account's crontab, writes rows for hg.conf settings the tree reads
# that the registry is missing, and commits and pushes that one file from
# $BUILDHOME/kent.  So `hgConfCatalog: register ...` commits on master with
# nobody behind them are expected, not a stray edit somebody left here.
#
# It is written to stay out of the way and should never be what trips the check
# below: it acts only when HEAD is master (cherryPickCommits.csh and tagBeta.csh
# both check out release branches in this tree), it restores the file on any exit
# that did not commit, and it stands aside entirely while $LOCKFILE is held.  If
# this function ever does report hgConfCatalog.py as dirty, that script died
# between writing and committing; `git checkout -- <file>` is the whole fix, and
# the next run redoes the work from scratch.
ensure_clean_git() {
    cd "$WEEKLYBLD"
    local status_out
    status_out=$(git status --porcelain | grep -v '^??' || true)
    if [[ -n "$status_out" ]]; then
        die "Uncommitted changes in $WEEKLYBLD:\n$status_out"
    fi
    log "OK: git working tree clean"
    run git pull
    log "OK: git pulled"
}

# Acquire lockfile (prevent concurrent builds).
acquire_lock() {
    if [[ -f "$LOCKFILE" ]]; then
        local lock_pid
        lock_pid=$(cat "$LOCKFILE")
        if kill -0 "$lock_pid" 2>/dev/null; then
            die "Another autoBuild is running (PID $lock_pid, lockfile $LOCKFILE)"
        else
            log "WARNING: Stale lockfile from PID $lock_pid, removing."
            rm -f "$LOCKFILE"
        fi
    fi
    echo $$ > "$LOCKFILE"
    trap 'rm -f "$LOCKFILE"' EXIT
    log "Lock acquired (PID $$)"
}

# Read current buildEnv.csh values into bash variables.
read_buildenv() {
    eval "$(tcsh -c "source $BUILDENV && echo BRANCHNN=\$BRANCHNN && echo TODAY=\$TODAY && echo LASTWEEK=\$LASTWEEK && echo REVIEWDAY=\$REVIEWDAY && echo LASTREVIEWDAY=\$LASTREVIEWDAY && echo REVIEW2DAY=\$REVIEW2DAY && echo LASTREVIEW2DAY=\$LASTREVIEW2DAY && echo BUILDMEISTEREMAIL=\$BUILDMEISTEREMAIL && echo BUILDHOME=\$BUILDHOME")"
    export BRANCHNN TODAY LASTWEEK REVIEWDAY LASTREVIEWDAY REVIEW2DAY LASTREVIEW2DAY BUILDMEISTEREMAIL BUILDHOME
    log "Current buildEnv: BRANCHNN=$BRANCHNN TODAY=$TODAY REVIEWDAY=$REVIEWDAY REVIEW2DAY=$REVIEW2DAY"
}

##############################################################################
# Checkpoint / resume framework
#
# Each phase is a sequence of named steps. Completed steps are appended to a
# per-phase, per-version state file under $LOGDIR. On restart, completed steps
# are skipped and the phase resumes at the first incomplete step, so a re-run
# after a mid-build failure runs the non-idempotent steps (version bump,
# CGI-version commit, branch tag, team emails) exactly once. As a second safety
# net, the buildEnv bump self-detects an already-applied bump by date, so it can
# never double-increment even if the state file is lost.
#
# The state file is NOT removed on success: it doubles as a per-build record,
# and re-running a fully-completed phase is then a harmless all-steps-skipped
# no-op rather than a dangerous fresh start.
##############################################################################

STATE_FILE=""

# Version (NN) the current phase produces. preview1/preview2 produce BRANCHNN+1
# (BRANCHNN is not bumped until the final build), final/wrapup produce BRANCHNN.
# Each do_* sets this so the success email reports the right version.
PHASE_VER=""

# Docker smoke-test failures are NON-FATAL (the beta instances are QA aids, not
# release artifacts), but must not be missed. Each failure drops a marker file so
# it survives the checkpoint/resume model -- the smoke step checkpoints and is
# skipped on a re-run, so a global variable alone would forget an earlier failure
# by the end-of-phase summary / completion email. smoke_marker names the file;
# smoke_failed_list globs the markers for the current build and echoes the failed
# instance names (empty if none).
smoke_marker() { echo "$LOGDIR/.smoke-failed.v${BRANCHNN}.$1"; }
smoke_failed_list() {
    local m base names=""
    for m in "$LOGDIR"/.smoke-failed.v${BRANCHNN}.*; do
        [[ -e "$m" ]] || continue          # no-match glob stays literal; skip it
        base="${m##*/}"
        names="${names:+$names }${base#.smoke-failed.v${BRANCHNN}.}"
    done
    echo "$names"
}

state_init() {
    # $1 = phase name, $2 = version (NN) this phase produces
    mkdir -p "$LOGDIR" "$STATEDIR"
    STATE_FILE="$LOGDIR/.autobuild.state.v${2}.${1}"
    if [[ -f "$STATE_FILE" ]]; then
        local done_steps
        done_steps=$(tr '\n' ' ' < "$STATE_FILE")
        log "Resuming phase '$1' for v$2 (state file: $STATE_FILE)"
        log "Already-completed steps: ${done_steps:-(none)}"
    else
        $DRY_RUN || : > "$STATE_FILE"
        log "Starting phase '$1' for v$2 (state file: $STATE_FILE)"
    fi
}

step_is_done() { grep -qxF "$1" "$STATE_FILE" 2>/dev/null; }

# step <id> <function> [args...]
# Run the step once. If already recorded as done, skip it. On success, record
# it; on failure, die (the state file keeps every step completed before this
# one, so re-running resumes here). NOTE: because the step body runs in an `if`
# condition, `set -e` does not abort inside it -- each step function below is
# written so its RETURN VALUE reflects success (critical command last, or
# `|| return 1`, or an explicit die on a checked failure).
step() {
    local id="$1"; shift
    if step_is_done "$id"; then
        log "SKIP (already done): $id"
        return 0
    fi
    log ">>> STEP START: $id"
    if "$@"; then
        $DRY_RUN || echo "$id" >> "$STATE_FILE"
        log "<<< STEP DONE:  $id"
    else
        die "step '$id' failed. Fix the problem and re-run autoBuild.sh to resume from this step."
    fi
}

##############################################################################
# Determine which phase to run from Google Calendar
##############################################################################

detect_phase() {
    local ds_dash
    ds_dash=$(date "+%F")           # YYYY-MM-DD for logs
    local ds_ical
    ds_ical=$(date "+%Y%m%d")       # YYYYMMDD for iCal DTSTART matching

    # Primary source: Google Calendar iCal feed
    local entry=""
    log "Fetching build schedule from Google Calendar..." >&2
    local ical_data
    ical_data=$(curl -sS --max-time 30 "$GCAL_ICAL_URL" 2>/dev/null) || true

    if [[ -n "$ical_data" ]]; then
        # Parse iCal: find VEVENT whose DTSTART matches today, extract SUMMARY
        entry=$(echo "$ical_data" | awk -v date="$ds_ical" '
            /^BEGIN:VEVENT/ { in_event=1; summary=""; dtstart="" }
            /^END:VEVENT/ {
                if (in_event && dtstart == date && summary != "") print summary
                in_event=0
            }
            in_event && /^DTSTART/ {
                gsub(/.*:/, ""); gsub(/\r/, ""); dtstart=$0
            }
            in_event && /^SUMMARY/ {
                gsub(/^SUMMARY:/, ""); gsub(/\r/, ""); summary=$0
            }
        ' | head -1)

        if [[ -n "$entry" ]]; then
            log "Google Calendar entry for $ds_dash: $entry" >&2
        else
            log "WARNING: No Google Calendar entry for today ($ds_dash)" >&2
        fi
    else
        log "WARNING: Could not fetch Google Calendar iCal feed" >&2
    fi

    if [[ -z "$entry" ]]; then
        die "No entry for today ($ds_dash) in Google Calendar. Is the calendar up to date?"
    fi

    log "Schedule entry for $ds_dash: $entry" >&2

    # Match digit or Roman-numeral forms ("Preview 1"/"Preview I", "Preview 2"/"Preview II").
    # Check II/2 before I/1 so "Preview II" does not fall through to preview1.
    if echo "$entry" | grep -qiE 'preview (2|ii)\b'; then
        echo "preview2"
    elif echo "$entry" | grep -qiE 'preview (1|i)\b'; then
        echo "preview1"
    elif echo "$entry" | grep -qi "final build"; then
        echo "final"
    else
        die "Unrecognized schedule entry: '$entry'"
    fi
}

##############################################################################
# Phase: Preview 1 (Day 1)
##############################################################################

# --- Preview 1 steps (decomposed from doNewReview.csh for resumability) ---

preview1_buildenv_bump() {
    read_buildenv
    if [[ "$REVIEWDAY" == "$(date +%F)" ]]; then
        log "buildEnv already bumped for today (REVIEWDAY=$REVIEWDAY) - skipping bump"
        return 0
    fi
    local NEXTNN=$((BRANCHNN + 1))
    local new_REVIEWDAY; new_REVIEWDAY=$(date "+%F")
    local new_LASTREVIEWDAY="$REVIEWDAY"
    log "Updating buildEnv.csh: LASTREVIEWDAY=$new_LASTREVIEWDAY -> REVIEWDAY=$new_REVIEWDAY (v${NEXTNN} preview)"
    if [[ "$new_REVIEWDAY" < "$new_LASTREVIEWDAY" ]]; then
        die "Date sanity check failed: new REVIEWDAY ($new_REVIEWDAY) < new LASTREVIEWDAY ($new_LASTREVIEWDAY)"
    fi
    if ! $DRY_RUN; then
        sed -i \
            -e "s|^setenv LASTREVIEWDAY .*|setenv LASTREVIEWDAY ${new_LASTREVIEWDAY}                     # v${BRANCHNN} preview|" \
            -e "s|^setenv REVIEWDAY .*|setenv REVIEWDAY ${new_REVIEWDAY}                     # v${NEXTNN} preview|" \
            "$BUILDENV"
        grep -q "setenv REVIEWDAY ${new_REVIEWDAY}" "$BUILDENV" || die "buildEnv.csh edit verification failed for REVIEWDAY"
        grep -q "setenv LASTREVIEWDAY ${new_LASTREVIEWDAY}" "$BUILDENV" || die "buildEnv.csh edit verification failed for LASTREVIEWDAY"
    fi
    run_tcsh "source $BUILDENV && env | egrep VIEWDAY" || return 1
    run_tcsh "cd $WEEKLYBLD && git add buildEnv.csh && git commit -m 'v${NEXTNN} preview1 (automated)' buildEnv.csh && git push" || return 1
    read_buildenv
    return 0
}

preview1_tag_preview() {
    run_tcsh "./tagPreview.csh real >& $LOGDIR/v$((BRANCHNN + 1)).tagPreview.log"
}

preview1_git_reports() {
    run_tcsh "./buildGitReports.csh review real >& $LOGDIR/v$((BRANCHNN + 1)).gitReports.review.log"
}

preview1_email_pairings() {
    local NEXTNN=$((BRANCHNN + 1))
    if $DRY_RUN; then
        log "(dry-run) would email 'Ready for pairings (day 2, v${NEXTNN} preview)' to $BUILDMEISTEREMAIL clayfischer jnavarr5"
        return 0
    fi
    echo "Ready for pairings, day 2, Git reports completed for v${NEXTNN} preview http://genecats.gi.ucsc.edu/git-reports/ (history at http://genecats.gi.ucsc.edu/git-reports-history/)." \
        | mail -s "Ready for pairings (day 2, v${NEXTNN} preview)." "$BUILDMEISTEREMAIL" clayfischer@ucsc.edu jnavarr5@ucsc.edu
}

do_preview1() {
    log "========== PHASE: PREVIEW 1 =========="
    read_buildenv
    # Preview produces v(BRANCHNN+1); BRANCHNN is unchanged by a preview bump.
    PHASE_VER=$((BRANCHNN + 1))
    state_init preview1 "$PHASE_VER"

    step buildenv-bump   preview1_buildenv_bump
    step tag-preview     preview1_tag_preview
    step git-reports     preview1_git_reports
    step email-pairings  preview1_email_pairings

    log "Preview 1 complete."
}

##############################################################################
# Phase: Preview 2 (Day 8)
##############################################################################

# --- Preview 2 steps (decomposed from doNewReview2.csh for resumability) ---

preview2_buildenv_bump() {
    read_buildenv
    if [[ "$REVIEW2DAY" == "$(date +%F)" ]]; then
        log "buildEnv already bumped for today (REVIEW2DAY=$REVIEW2DAY) - skipping bump"
        return 0
    fi
    local NEXTNN=$((BRANCHNN + 1))
    local new_REVIEW2DAY; new_REVIEW2DAY=$(date "+%F")
    local new_LASTREVIEW2DAY="$REVIEW2DAY"
    log "Updating buildEnv.csh: LASTREVIEW2DAY=$new_LASTREVIEW2DAY -> REVIEW2DAY=$new_REVIEW2DAY (v${NEXTNN} preview2)"
    if [[ "$new_REVIEW2DAY" < "$new_LASTREVIEW2DAY" ]]; then
        die "Date sanity check failed: new REVIEW2DAY ($new_REVIEW2DAY) < new LASTREVIEW2DAY ($new_LASTREVIEW2DAY)"
    fi
    if ! $DRY_RUN; then
        sed -i \
            -e "s|^setenv LASTREVIEW2DAY .*|setenv LASTREVIEW2DAY  ${new_LASTREVIEW2DAY}               # v${BRANCHNN} preview2|" \
            -e "s|^setenv REVIEW2DAY .*|setenv REVIEW2DAY  ${new_REVIEW2DAY}               # v${NEXTNN} preview2|" \
            "$BUILDENV"
        grep -q "setenv REVIEW2DAY  ${new_REVIEW2DAY}" "$BUILDENV" || die "buildEnv.csh edit verification failed for REVIEW2DAY"
    fi
    run_tcsh "source $BUILDENV && env | grep 2DAY" || return 1
    run_tcsh "cd $WEEKLYBLD && git add buildEnv.csh && git commit -m 'v${NEXTNN} preview2 (automated)' buildEnv.csh && git push" || return 1
    read_buildenv
    return 0
}

preview2_tag_preview2() {
    run_tcsh "./tagPreview2.csh real >& $LOGDIR/v$((BRANCHNN + 1)).tagPreview2.log"
}

preview2_git_reports() {
    run_tcsh "./buildGitReports.csh review2 real >& $LOGDIR/v$((BRANCHNN + 1)).gitReports.review2.log"
}

preview2_email_pairings() {
    local NEXTNN=$((BRANCHNN + 1))
    if $DRY_RUN; then
        log "(dry-run) would email 'Ready for pairings (day 9, v${NEXTNN} preview2)' to $BUILDMEISTEREMAIL clayfischer jnavarr5"
        return 0
    fi
    echo "Ready for pairings, day 9, Git reports completed for v${NEXTNN} preview2 http://genecats.gi.ucsc.edu/git-reports/ (history at http://genecats.gi.ucsc.edu/git-reports-history/)." \
        | mail -s "Ready for pairings (day 9, v${NEXTNN} preview2)." "$BUILDMEISTEREMAIL" clayfischer@ucsc.edu jnavarr5@ucsc.edu
}

preview2_tables_robot() {
    local NEXTNN=$((BRANCHNN + 1))
    log "Running preview2TablesTestRobot.csh (takes ~1h40m)..."
    # Capture the robot's own messages in their OWN file.  It must not be
    # v${NEXTNN}.preview2.hgTables.log: hgTablesTest writes its structured report
    # there itself, and a second fd on that file has its own offset, so these
    # writes would land on top of the report rather than after it.
    run_tcsh "time ./preview2TablesTestRobot.csh >& $LOGDIR/v${NEXTNN}.preview2.robot.log"
}

do_preview2() {
    log "========== PHASE: PREVIEW 2 =========="
    read_buildenv
    PHASE_VER=$((BRANCHNN + 1))
    state_init preview2 "$PHASE_VER"

    step buildenv-bump   preview2_buildenv_bump
    step tag-preview2    preview2_tag_preview2
    step git-reports     preview2_git_reports
    step email-pairings  preview2_email_pairings
    step tables-robot    preview2_tables_robot

    log "Preview 2 complete."
}

##############################################################################
# Phase: Final Build (Day 15)
##############################################################################

# --- Final build steps (decomposed from doNewBranch.csh + the robots/docker
#     tail of the original do_final, so a mid-build failure resumes here) ---

final_checklogins() {
    log "Checking SSH logins to remote hosts..."
    run bash "$WEEKLYBLD/checkLogins.sh" 2>&1 | tee /tmp/autoBuild_checkLogins.log || true
    if grep -qi "failed" /tmp/autoBuild_checkLogins.log 2>/dev/null; then
        die "SSH login check failed. Fix SSH keys before proceeding. See /tmp/autoBuild_checkLogins.log"
    fi
    log "OK: All SSH logins successful"
}

final_buildenv_bump() {
    read_buildenv
    if [[ "$TODAY" == "$(date +%F)" ]]; then
        log "buildEnv already bumped for today (BRANCHNN=$BRANCHNN, TODAY=$TODAY) - skipping bump"
        return 0
    fi
    local new_BRANCHNN=$((BRANCHNN + 1))
    local new_TODAY; new_TODAY=$(date "+%F")
    local new_LASTWEEK="$TODAY"
    log "Updating buildEnv.csh: BRANCHNN=$BRANCHNN -> $new_BRANCHNN, LASTWEEK=$new_LASTWEEK, TODAY=$new_TODAY"
    if [[ "$new_TODAY" < "$new_LASTWEEK" ]]; then
        die "Date sanity check failed: new TODAY ($new_TODAY) < new LASTWEEK ($new_LASTWEEK)"
    fi
    if [[ $new_BRANCHNN -le $BRANCHNN ]]; then
        die "BRANCHNN sanity check failed: $new_BRANCHNN <= $BRANCHNN"
    fi
    if ! $DRY_RUN; then
        sed -i \
            -e "s|^setenv BRANCHNN .*|setenv BRANCHNN ${new_BRANCHNN}                    # increment for new build|" \
            -e "s|^setenv TODAY .*|setenv TODAY ${new_TODAY}                     # v${new_BRANCHNN} final|" \
            -e "s|^setenv LASTWEEK .*|setenv LASTWEEK ${new_LASTWEEK}                     # v${BRANCHNN} final|" \
            "$BUILDENV"
        grep -q "setenv BRANCHNN ${new_BRANCHNN}" "$BUILDENV" || die "BRANCHNN edit verification failed"
        grep -q "setenv TODAY ${new_TODAY}" "$BUILDENV" || die "TODAY edit verification failed"
        grep -q "setenv LASTWEEK ${new_LASTWEEK}" "$BUILDENV" || die "LASTWEEK edit verification failed"
    fi
    run_tcsh "source $BUILDENV && env | egrep 'DAY|NN|WEEK'" || return 1
    run_tcsh "cd $WEEKLYBLD && git add buildEnv.csh && git commit -m 'v${new_BRANCHNN} final build (automated)' buildEnv.csh && git push" || return 1
    read_buildenv
    log "After bump: BRANCHNN=$BRANCHNN"
    return 0
}

# updateCgiVersion.csh / tagNewBranch.csh are NOT idempotent on their own (a
# re-run would hit "nothing to commit" / "tag exists"), so the checkpoint must
# ensure each runs exactly once -- which it does.
final_cgi_version() {
    run_tcsh "./updateCgiVersion.csh real >& $LOGDIR/v${BRANCHNN}.updateCgiVersion.log"
}

final_tag_branch() {
    run_tcsh "./tagNewBranch.csh real >& $LOGDIR/v${BRANCHNN}.tagNewBranch.log"
}

final_git_reports() {
    if ! $DRY_RUN && [[ -e "$STATEDIR/GitReports.ok" ]]; then
        rm -f "$STATEDIR/GitReports.ok"
    fi
    run_tcsh "./buildGitReports.csh branch real >& $LOGDIR/doNewGit.log" || return 1
    if ! $DRY_RUN && [[ ! -e "$STATEDIR/GitReports.ok" ]]; then
        die "git-reports completed but GitReports.ok not found. See $LOGDIR/doNewGit.log"
    fi
    return 0
}

final_cobranch() {
    run_tcsh "./coBranch.csh"
}

# If this dies with a missing htslib header (e.g.
# "../../inc/bamFile.h: htslib/sam.h: No such file or directory"), it is a
# transient parallel-make (-j) race -- htslib hadn't finished building when a
# dependent target needed its header. It is NOT a real environment/header
# problem: do not investigate htslib setup or compare sandboxes. Just re-run
# autoBuild.sh; the checkpoint resumes here and the make succeeds.
final_build_utils() {
    run_tcsh "./buildUtils.csh"
}

final_build_beta() {
    run_tcsh "./buildBeta.csh"
}

final_deploy_beta() {
    if $DRY_RUN; then
        log "(dry-run) would rsync cgi-bin-beta + htdocs-beta to qateam@hgwbeta"
        return 0
    fi
    rsync -rLptgoD -P --exclude=hg.conf --exclude=hg.conf.private \
        /usr/local/apache/cgi-bin-beta/ qateam@hgwbeta:/data/apache/cgi-bin/ && \
    rsync -a -P --exclude=hg.conf --exclude=hg.conf.private \
        /usr/local/apache/htdocs-beta/ qateam@hgwbeta:/data/apache/htdocs/ && \
    rsync -a -P --exclude=hg.conf --exclude=hg.conf.private --delete \
        /usr/local/apache/htdocs-beta/js/ qateam@hgwbeta:/data/apache/htdocs/js/ && \
    rsync -a -P --exclude=hg.conf --exclude=hg.conf.private --delete \
        /usr/local/apache/htdocs-beta/style/ qateam@hgwbeta:/data/apache/htdocs/style/
}

final_email_build_complete() {
    if $DRY_RUN; then
        log "(dry-run) would email 'v${BRANCHNN} Build complete on beta (day 16)' to $BUILDMEISTEREMAIL browser-qa"
        return 0
    fi
    echo "v${BRANCHNN} built successfully on beta (day 16)." \
        | mail -s "v${BRANCHNN} Build complete on beta (day 16)." \
        "$BUILDMEISTEREMAIL" browser-qa@soe.ucsc.edu
}

final_email_pairings() {
    if $DRY_RUN; then
        log "(dry-run) would email 'Ready for pairings (day 16, v${BRANCHNN} review)' to $BUILDMEISTEREMAIL clayfischer jnavarr5"
        return 0
    fi
    echo "Ready for pairings, day 16, Git reports completed for v${BRANCHNN} branch http://genecats.gi.ucsc.edu/git-reports/ (history at http://genecats.gi.ucsc.edu/git-reports-history/)." \
        | mail -s "Ready for pairings (day 16, v${BRANCHNN} review)." \
        "$BUILDMEISTEREMAIL" clayfischer@ucsc.edu jnavarr5@ucsc.edu
}

# Emails every v(BRANCHNN) committer a request for their code summaries. Kept a
# separate checkpoint so a resume never re-spams the whole committer list.
final_committer_emails() {
    local LASTNN=$((BRANCHNN - 1))
    run_tcsh "./sendLogEmail.pl $LASTNN $BRANCHNN"
}

final_robots() {
    if $DRY_RUN; then
        log "(dry-run) would launch doRobots.csh in background (6+ hours)"
        return 0
    fi
    local robotlog="$LOGDIR/v${BRANCHNN}.robots.log"
    nohup /bin/tcsh -c "source $BUILDENV && cd $WEEKLYBLD && ./doRobots.csh >& $robotlog" >/dev/null 2>&1 &
    log "doRobots.csh launched in background (PID $!). Log: $robotlog"
    return 0
}

# Build the amd64 beta image locally on hgwdev; do NOT push to Docker Hub.
# kent-beta runs from this image and is torn down again on do_wrapup. refs #37655.
# The arm64 beta is a separate step (final_docker_beta_arm64) below. Neither is
# pushed, so there is no manifest dance. Fatal-on-failure (was a warning): the
# checkpoint model makes a retry just a re-run that resumes at this step.
final_docker_beta() {
    local dockerdir="$BUILDHOME/v${BRANCHNN}_branch/kent/src/product/installer/docker"
    if [[ ! -d "$dockerdir" ]]; then
        die "Docker directory not found at $dockerdir"
    fi
    run_tcsh "cd $dockerdir && docker build --no-cache --platform linux/amd64 -t kent:beta . >& $LOGDIR/v${BRANCHNN}.docker-beta.log"
}

final_refresh_beta() {
    run "$WEEKLYBLD/refresh-instance.sh" beta
}

# Build the arm64 beta image locally on hgwdev; do NOT push to Docker Hub.
# Unlike the amd64 kent:beta (public CGIs baked in, then overlay-cgi.sh streams
# hgwdev's amd64 cgi-bin-beta into the running container), an arm64 image cannot
# run those amd64 binaries, so it COMPILES from source inside the image.
#
# CRITICAL -- which source: browserSetup.sh hardcodes `git clone -b beta`, but the
# public `beta` branch does NOT advance to this build's version until wrap-up
# (tagBeta.csh does `git checkout -b beta origin/v${NN}_branch; git push origin
# beta`). So a stock arm64 build here at final would compile the PREVIOUS release,
# not the version we just built. Instead we build from v${BRANCHNN}_branch, which
# final_tag_branch has already pushed to GitHub: we generate a patched build
# context -- a copy of browserSetup.sh with its clone pointed at v${BRANCHNN}_branch,
# and a copy of the Dockerfile that COPYs that patched script instead of ADDing
# master's from GitHub. browserSetup only clones when ~/kent is absent, so
# redirecting its clone branch is all that is needed; the arm64 beta then reflects
# this build, matching the amd64 beta, and the smoke step's version check holds.
#
# Needs the QEMU binfmt handlers (cleared on reboot); the cross-arch compile under
# emulation is slow. kent-beta-arm64 is torn down at do_wrapup alongside kent-beta.
# Fatal-on-failure like the amd64 build: the checkpoint model makes a retry just a
# re-run that resumes at this step. refs #37655
final_docker_beta_arm64() {
    local srcdir="$BUILDHOME/v${BRANCHNN}_branch/kent/src/product/installer"
    local dockerdir="$srcdir/docker"
    [[ -d "$dockerdir" ]]            || die "Docker directory not found at $dockerdir"
    [[ -f "$srcdir/browserSetup.sh" ]] || die "browserSetup.sh not found at $srcdir"
    ensure_binfmt

    local ctx="$LOGDIR/.beta-arm64-ctx"
    local log="$LOGDIR/v${BRANCHNN}.docker-beta-arm64.log"
    if $DRY_RUN; then
        log "(dry-run) would build kent:beta-arm64 from v${BRANCHNN}_branch"
        return 0
    fi
    rm -rf "$ctx"; mkdir -p "$ctx"
    # patch the clone branch: beta -> v${BRANCHNN}_branch
    sed "s|git clone -b beta |git clone -b v${BRANCHNN}_branch |" \
        "$srcdir/browserSetup.sh" > "$ctx/browserSetup.sh"
    grep -q "git clone -b v${BRANCHNN}_branch " "$ctx/browserSetup.sh" \
        || die "arm64 beta: failed to patch browserSetup.sh clone branch to v${BRANCHNN}_branch"
    # Dockerfile: same as the release one, but COPY the patched browserSetup.sh
    # from the context instead of ADDing master's copy from GitHub.
    sed -E "s|^ADD [^ ]*browserSetup.sh /root/browserSetup.sh|COPY browserSetup.sh /root/browserSetup.sh|" \
        "$dockerdir/Dockerfile" > "$ctx/Dockerfile"
    grep -q "^COPY browserSetup.sh /root/browserSetup.sh" "$ctx/Dockerfile" \
        || die "arm64 beta: failed to rewrite Dockerfile browserSetup line to COPY"

    docker build --no-cache --platform linux/arm64 -t kent:beta-arm64 \
        -f "$ctx/Dockerfile" "$ctx" >& "$log" \
        || die "arm64 beta docker build failed; see $log"
    rm -rf "$ctx"
}

final_refresh_beta_arm64() {
    run "$WEEKLYBLD/refresh-instance.sh" beta-arm64
}

# Smoke-test a freshly started beta instance: hgGateway, an hg38 + hg19 hgTracks
# render (real drawn image, not just HTTP 200), hgBlat, hgTables, and that the
# CGI version served matches the version this phase built ($PHASE_VER). Output is
# teed to a per-step log.
#
# NON-FATAL: a smoke failure does NOT halt the build (the beta instances are QA
# aids, not release artifacts), so this always returns 0 and the step checkpoints.
# The failure is made obvious instead: a loud banner here, a marker file so it
# survives a resume, and it is re-surfaced in the end-of-phase summary and the
# completion email. refs #37655
smoke_instance() {
    local name="$1"
    local logf="$LOGDIR/v${BRANCHNN}.smoke-${name}.log"
    local marker; marker="$(smoke_marker "$name")"
    local rc=0
    # A dry run must not truncate the log of a real failure (the v502 arm64
    # HTTP 000 log was lost that way), so it tees nowhere.
    local teeto="$logf"
    $DRY_RUN && teeto=/dev/null
    if run "$WEEKLYBLD/smoke-instance.sh" "$name" --version "$PHASE_VER" 2>&1 | tee "$teeto"; then
        rc=0
    else
        rc=$?
    fi
    if [[ "$rc" -ne 0 ]]; then
        $DRY_RUN || : > "$marker"
        log "!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!"
        log "!!! DOCKER SMOKE TEST FAILED for kent-${name} (exit $rc)"
        log "!!! Build CONTINUES (smoke failures are non-fatal), but this"
        log "!!! instance is broken -- investigate before using it for QA."
        log "!!! Log: $logf"
        log "!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!"
    else
        $DRY_RUN || rm -f "$marker"      # clear any stale marker from a prior run
        log "docker smoke test PASSED for kent-${name}"
    fi
    return 0
}

final_smoke_beta()       { smoke_instance beta; }
final_smoke_beta_arm64() { smoke_instance beta-arm64; }
final_smoke_mirror()     { smoke_instance mirror; }

# Update the long-lived kent-mirror container in place, as a real mirror would:
# the new v${BRANCHNN}_branch browserSetup.sh runs cgiUpdate inside it, then the
# beta CGIs are copied on top, leaving its carried-forward hg.conf and MariaDB
# alone. This catches update-path breakage (a CGI that needs a new hg.conf
# setting or table, a broken browserSetup.sh update) that the fresh-install
# beta instances cannot see. See update-mirror.sh.
#
# NON-FATAL like the smoke tests: a failure leaves a marker that the end-of-phase
# summary and completion email report, and the build carries on. refs #37655
final_update_mirror() {
    local setup="$BUILDHOME/v${BRANCHNN}_branch/kent/src/product/installer/browserSetup.sh"
    local logf="$LOGDIR/v${BRANCHNN}.update-mirror.log"
    local marker; marker="$(smoke_marker mirror-update)"
    [[ -f "$setup" ]] || die "browserSetup.sh not found at $setup"
    if $DRY_RUN; then
        log "(dry-run) would update kent-mirror in place with $setup"
        return 0
    fi
    if "$WEEKLYBLD/update-mirror.sh" "$setup" >& "$logf"; then
        rm -f "$marker"
        log "kent-mirror updated in place. Log: $logf"
    else
        : > "$marker"
        log "!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!"
        log "!!! kent-mirror IN-PLACE UPDATE FAILED -- a mirror updating to"
        log "!!! v${BRANCHNN} may hit the same problem. Build CONTINUES."
        log "!!! Log: $logf"
        log "!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!"
    fi
    return 0
}

do_final() {
    log "========== PHASE: FINAL BUILD =========="
    read_buildenv
    # If TODAY already == today, the bump ran on a prior (failed) attempt and
    # BRANCHNN is already the new version; otherwise this run will bump to +1.
    local FINAL_VER
    if [[ "$TODAY" == "$(date +%F)" ]]; then
        FINAL_VER=$BRANCHNN
    else
        FINAL_VER=$((BRANCHNN + 1))
    fi
    PHASE_VER=$FINAL_VER
    state_init final "$FINAL_VER"

    step checklogins          final_checklogins
    step buildenv-bump        final_buildenv_bump
    step cgi-version          final_cgi_version
    step tag-branch           final_tag_branch
    step git-reports          final_git_reports
    step cobranch             final_cobranch
    step build-utils          final_build_utils
    step build-beta           final_build_beta
    step deploy-beta          final_deploy_beta
    step email-build-complete final_email_build_complete
    step email-pairings       final_email_pairings
    step committer-emails     final_committer_emails
    step robots               final_robots
    step docker-beta          final_docker_beta
    step refresh-beta         final_refresh_beta
    step smoke-beta           final_smoke_beta
    step update-mirror        final_update_mirror
    step smoke-mirror         final_smoke_mirror
    step docker-beta-arm64    final_docker_beta_arm64
    step refresh-beta-arm64   final_refresh_beta_arm64
    step smoke-beta-arm64     final_smoke_beta_arm64

    log "Final Build complete. Robots running in background."
    log "Next steps: QA tests on hgwbeta, then cherry-picks as needed, then push."

    local smoke_failed; smoke_failed="$(smoke_failed_list)"
    if [[ -n "$smoke_failed" ]]; then
        log "############################################################"
        log "##  WARNING: docker smoke test FAILED for:$smoke_failed"
        log "##  The build completed, but the above beta instance(s) are"
        log "##  broken and must be investigated before QA. Per-instance"
        log "##  logs: $LOGDIR/v${BRANCHNN}.smoke-<name>.log (mirror-update: v${BRANCHNN}.update-mirror.log)"
        log "############################################################"
    fi
}

##############################################################################
# Generate markdown release notes from the versions page
##############################################################################

generate_release_markdown() {
    local ver="$1"
    local outdir="$STATEDIR/markdownReleaseNotes"
    local outfile="$outdir/v${ver}_markdown.txt"
    local url="https://genecats.gi.ucsc.edu/builds/versions-all/v${ver}.html"

    mkdir -p "$outdir"

    log "Generating markdown release notes for v${ver}..."

    local html
    # -f: a missing versions page (404) must fail here; without it the 404 page
    # was taken as the notes and an empty file was written (v505).
    html=$(curl -sf "$url") || {
        log "WARNING: Could not fetch $url (versions page not written yet?) - skipping markdown generation"
        return 0
    }

    if [[ -z "$html" ]]; then
        log "WARNING: Empty response from $url - skipping markdown generation"
        return 0
    fi

    # Extract code changes <li> items, strip HTML tags, redmine links, and author names
    echo "$html" \
        | sed -n '/<H2>Code changes:<\/H2>/,/<H2>/p' \
        | grep '<li>' \
        | sed 's|<li>||g; s|</li>||g' \
        | sed 's|<a [^>]*>[^<]*</a>||g' \
        | sed 's| ([^)]*)\. [A-Z][a-z]*$||' \
        | sed 's|\. [A-Z][a-z]*$||' \
        | sed 's|[[:space:]]*$||' \
        | sed "s|&lt;|<|g; s|&gt;|>|g; s|&quot;|\"|g; s|&#x27;|'|g; s|&#39;|'|g; s|&amp;|\\&|g" \
        | sed 's|^|- |' \
        > "$outfile.tmp"

    # Replace the notes only with a non-empty result, so an earlier run's notes for this
    # version survive a page with no code changes, and doZip.csh never gets an empty file.
    if [[ ! -s "$outfile.tmp" ]]; then
        log "WARNING: No code changes found in $url - skipping markdown generation"
        rm -f "$outfile.tmp"
        return 0
    fi
    mv -f "$outfile.tmp" "$outfile"

    log "Markdown release notes written to $outfile"
}

##############################################################################
# Phase: Wrap-up (Day 23, after push to RR)
##############################################################################

# --- Wrap-up steps (decomposed for resumability) ---
#
# do_wrapup was historically a straight-line sequence with NO checkpointing. If
# it died partway through, re-running `autoBuild.sh wrapup` re-did every earlier
# step: it re-pushed hgcentral, rebuilt userApps, re-tagged beta, and -- worst --
# created a DUPLICATE release tag (v${NN}_branch.2). The fix was to finish the
# remaining steps by hand. These steps now run under the same checkpoint
# framework as preview1/preview2/final: the non-idempotent steps (hgcentral push,
# tagBeta, tag-release) run exactly once, and a re-run resumes at the first
# incomplete step instead of redoing committed work.

wrapup_hgcentral_sql() {
    log "Building hgcentral SQL (dry run first)..."
    local hgclog="$LOGDIR/v${BRANCHNN}.buildHgCentralSql.log"
    run_tcsh "./buildHgCentralSql.csh >& $hgclog"
    log "hgcentral dry-run complete. Checking for differences..."
    if grep -q "No differences" "$hgclog" 2>/dev/null; then
        log "No hgcentral differences - skipping real hgcentral push."
    else
        log "hgcentral differences found. Running for real..."
        run_tcsh "./buildHgCentralSql.csh real >>& $hgclog" || \
            die "buildHgCentralSql.csh real failed. See $hgclog"
        log "hgcentral SQL built and pushed."
    fi
    return 0
}

# Build userApps (takes ~50 minutes)
wrapup_userapps_utils() {
    log "Building userApps via doHgDownloadUtils.csh (takes ~50 min)..."
    local utilslog="$LOGDIR/v${BRANCHNN}.doHgDownloadUtils.log"
    run_tcsh "time ./doHgDownloadUtils.csh >& $utilslog" || \
        die "doHgDownloadUtils.csh failed. See $utilslog"
    log "userApps build complete."
    return 0
}

# Before tag-beta: check every commit the beta push will carry against origin's
# file-size hook, by running the hook's own checker read-only in the bare repo.
# The update hook checks file sizes when an existing branch is UPDATED but not
# when one is CREATED, so an oversized file rides into v${NN}_branch at final and
# only fails here, when beta takes the whole release (v504: methbase2-subtracks.ra,
# 9.2 MB). The beta push stops at the first big file; this checks every commit and
# lists every commit that has one. files-size-check itself stops at the first big
# file within a commit, so a commit that adds two shows only the first and needs a
# second round. Also checks the hook's 1536-commit limit. Read-only: git log, diff-tree and cat-file.
KENT_ORIGIN_REPO="/data/git/kent.git"
wrapup_size_scan() {
    local repo="$KENT_ORIGIN_REPO" range="beta..v${BRANCHNN}_branch"
    if $DRY_RUN; then
        log "(dry-run) would check $range in $repo against origin's file-size hook"
        return 0
    fi
    [[ -x "$repo/hooks/files-size-check" ]] || die "size scan: $repo/hooks/files-size-check not found"
    local commits n limit
    commits=$(git -C "$repo" log --full-history --pretty=%H "$range") \
        || die "size scan: git log $range failed in $repo"
    n=$(grep -c . <<<"$commits" || true)
    limit=$(git -C "$repo" config hooks.filesizelimit)
    log "Checking $n commit(s) in $range against origin's file-size hook (limit $limit bytes)..."
    # tagBeta.csh pushes a 'git merge -s ours origin/beta' commit on top, so the
    # hook counts one more commit than this range holds.
    if (( n + 1 > 1536 )); then
        die "size scan: $range has $n commits (+1 merge from tagBeta); origin's update hook refuses a push of more than 1536. Get help before tag-beta."
    fi
    local c out bad=""
    while read -r c; do
        [[ -z "$c" ]] && continue
        if ! out=$(cd "$repo" && hooks/files-size-check "$c^!" 2>&1); then
            bad+="${c:0:11}: $(tail -1 <<<"$out")"$'\n'
        fi
    done <<<"$commits"
    if [[ -n "$bad" ]]; then
        log "origin's hook would refuse the beta push for:"
        while IFS= read -r c; do [[ -n "$c" ]] && log "  $c"; done <<<"$bad"
        die "size scan: oversized file(s) above. With the user's OK, add each exact path to $repo/hooks/pig-exceptions.list, then re-run (it resumes here)."
    fi
    log "No oversized files; the beta push will pass the size check."
}

# After zip: confirm the GitHub release really has both submodule-complete source
# archives, at this release's commit. doZip.csh only WARNS when gh fails (the zip
# is already on hgdownload), so without this a release could ship without its
# assets while wrap-up reported success. If an asset is missing or its size does
# not match the local file, upload once more (what doZip does for an existing
# release) and check again; die only if it is still wrong.
wrapup_verify_release() {
    local tag relsha ghsha
    # Before the tag lookup: in a dry run tag-release made no tag, and the fetch
    # would change the checkout.
    if $DRY_RUN; then
        log "(dry-run) would check the latest v${BRANCHNN}_branch.N GitHub release for kent.src.zip and kent.src.tar.gz"
        return 0
    fi
    cd "$WEEKLYBLD"
    git fetch --tags -q
    tag=$(git tag | grep "v${BRANCHNN}_branch" | sort -t. -k2 -n | tail -1)  # same as doZip.csh
    [[ -n "$tag" ]] || die "verify-release: no v${BRANCHNN}_branch.N tag found"
    relsha=$(git rev-list -n 1 "$tag")
    ghsha=$(gh api "repos/ucscGenomeBrowser/kent/commits/$tag" --jq .sha 2>/dev/null || true)
    [[ "$ghsha" == "$relsha" ]] || die "verify-release: GitHub's $tag is at '${ghsha:-nothing}', local is $relsha"
    local zipdir="$BUILDHOME/zips" try f want have missing
    for try in 1 2; do
        missing=""
        for f in kent.src.zip kent.src.tar.gz; do
            want=$(stat -c %s "$zipdir/$f" 2>/dev/null) || die "verify-release: $zipdir/$f not found"
            have=$(gh release view "$tag" --repo ucscGenomeBrowser/kent --json assets \
                     --jq ".assets[] | select(.name==\"$f\") | .size" 2>/dev/null || true)
            [[ "$have" == "$want" ]] || missing+=" $f(github:${have:-none} local:$want)"
        done
        if [[ -z "$missing" ]]; then
            log "GitHub release $tag ($relsha) has kent.src.zip and kent.src.tar.gz."
            return 0
        fi
        (( try == 2 )) && break
        log "GitHub release $tag is missing or has the wrong size for:$missing -- uploading again"
        gh release upload "$tag" "$zipdir/kent.src.zip" "$zipdir/kent.src.tar.gz" \
            --repo ucscGenomeBrowser/kent --clobber || log "WARNING: gh release upload failed"
    done
    die "verify-release: GitHub release $tag still wrong after a re-upload:$missing. See $LOGDIR/v${BRANCHNN}.doZip.log"
}

wrapup_tag_beta() {
    log "Tagging beta (dry run first)..."
    local taglog="$LOGDIR/v${BRANCHNN}.tagBeta.log"
    run_tcsh "./tagBeta.csh >& $taglog"
    log "Tagging beta for real..."
    run_tcsh "./tagBeta.csh real >>& $taglog" || \
        die "tagBeta.csh real failed. See $taglog"
    log "Beta tagged."
    return 0
}

# Push the next v${BRANCHNN}_branch.<N> release subversion tag, pointing at the
# current tip of origin/v${BRANCHNN}_branch. Shared by wrap-up (initial release
# tag) and the cherry-pick phase (post-RR patch re-tag). NOT idempotent on its
# own (a re-run would create a duplicate .<N> tag), so every caller runs it under
# the checkpoint framework so it fires exactly once per phase.
tag_next_subversion() {
    if $DRY_RUN; then
        log "(dry-run) would create the next v${BRANCHNN}_branch.N release tag"
        return 0
    fi
    cd "$WEEKLYBLD"
    git fetch

    # Find next available subversion tag
    local existing_tags
    existing_tags=$(git tag | grep "v${BRANCHNN}_branch" | sort -t. -k2 -n | tail -1) || true
    local next_sub=1
    if [[ -n "$existing_tags" ]]; then
        local last_sub
        last_sub=$(echo "$existing_tags" | grep -oP '\.\K[0-9]+$') || true
        if [[ -n "$last_sub" ]]; then
            next_sub=$((last_sub + 1))
        fi
    fi
    log "Creating release tag v${BRANCHNN}_branch.${next_sub}"
    run git push origin "origin/v${BRANCHNN}_branch:refs/tags/v${BRANCHNN}_branch.${next_sub}" || \
        die "Failed to push release tag v${BRANCHNN}_branch.${next_sub}"
    run git fetch
    return 0
}

# Tag the official release. NOT idempotent on its own (a re-run would create a
# duplicate v${NN}_branch.<next> tag), so the checkpoint must ensure it runs
# exactly once -- which it now does.
wrapup_tag_release() {
    log "Tagging official release..."
    tag_next_subversion
}

# Zip source code (takes ~4 min)
wrapup_zip() {
    log "Zipping source code..."
    local ziplog="$LOGDIR/v${BRANCHNN}.doZip.log"
    run_tcsh "time ./doZip.csh >& $ziplog" || \
        die "doZip.csh failed. See $ziplog"
    log "Source zip complete."
    return 0
}

# Wait 10 minutes for rsync, then package userApps source
wrapup_userapps_src() {
    log "Waiting 10 minutes before userApps.sh (as specified in wiki)..."
    if ! $DRY_RUN; then
        sleep 600
    fi
    log "Running userApps.sh..."
    local uaLog="$LOGDIR/v${BRANCHNN}.userApps.log"
    run_tcsh "time ./userApps.sh >& $uaLog" || \
        die "userApps.sh failed. See $uaLog"
    log "userApps.sh complete."
    return 0
}

# Build release Docker images via buildReleaseDocker.sh.
# amd64 = base image (browserSetup public CGIs) + a local beta-CGI overlay from
# /usr/local/apache/cgi-bin-beta, so the image carries the just-built beta code
# WITHOUT waiting for the RR/production push to propagate to hgdownload -- the same
# seed overlay-cgi.sh uses for the kent-beta QA container. arm64 compiles the beta
# branch from source. See the BUILD PATCHES note in the header. buildReleaseDocker.sh
# verifies the overlay landed (in-image hgTracks == cgi-bin-beta) before pushing.
# Fatal on failure: wrap-up is checkpointed, so a retry resumes at this step, and
# buildReleaseDocker.sh is idempotent (--no-cache rebuild + re-push + manifest
# recreate). On apt-get DNS errors or an arm64 "exec format error", see the
# post-reboot docker fragility note at ensure_binfmt.
wrapup_docker_release() {
    log "Building release Docker images (amd64 beta-overlay + arm64 beta-source)..."
    ensure_binfmt
    local dockerlog="$LOGDIR/v${BRANCHNN}.docker-release.log"
    # The redirect is outside run(), so a dry run would truncate the real build
    # log (v507's was lost that way). Return before it is opened.
    if $DRY_RUN; then
        log "(dry-run) would run $WEEKLYBLD/buildReleaseDocker.sh v${BRANCHNN} >& $dockerlog"
        return 0
    fi
    "$WEEKLYBLD/buildReleaseDocker.sh" "v${BRANCHNN}" >& "$dockerlog" || \
        die "Docker release build failed. See $dockerlog"
    log "Docker release build complete."
    return 0
}

# Refresh kent-rel against the just-pushed release image, then tear down the beta
# container/image now that v${BRANCHNN} has shipped. refs #37655. Container
# hygiene only, so a failure here warns but does not abort the phase.
# The second kent-mirror update of the cycle (the first is final_update_mirror):
# a plain cgiUpdate from hgdownload with no beta overlay, i.e. exactly what a
# real mirror gets for this release. If the release has not reached hgdownload
# yet, update-mirror.sh changes nothing and exits 3; that is flagged for a
# manual re-run rather than treated as a breakage. Non-fatal either way.
# refs #37655
wrapup_update_mirror() {
    local setup="$BUILDHOME/v${BRANCHNN}_branch/kent/src/product/installer/browserSetup.sh"
    local logf="$LOGDIR/v${BRANCHNN}.update-mirror-release.log"
    local marker; marker="$(smoke_marker mirror-update)"
    [[ -f "$setup" ]] || die "browserSetup.sh not found at $setup"
    if $DRY_RUN; then
        log "(dry-run) would update kent-mirror from hgdownload with $setup --release"
        return 0
    fi
    local rc=0
    "$WEEKLYBLD/update-mirror.sh" --release "$setup" >& "$logf" || rc=$?
    if [[ $rc -eq 0 ]]; then
        rm -f "$marker"
        log "kent-mirror updated from hgdownload to the v${BRANCHNN} release. Log: $logf"
    elif [[ $rc -eq 3 ]]; then
        : > "$marker"
        log "WARNING: v${BRANCHNN} is not on hgdownload yet, so kent-mirror was NOT updated."
        log "         When it is: $WEEKLYBLD/update-mirror.sh --release $setup"
        log "         then: $WEEKLYBLD/smoke-instance.sh mirror --version ${BRANCHNN}"
    else
        : > "$marker"
        log "!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!"
        log "!!! kent-mirror RELEASE UPDATE FAILED -- real mirrors updating to"
        log "!!! v${BRANCHNN} may hit the same problem. Wrap-up CONTINUES."
        log "!!! Log: $logf"
        log "!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!"
    fi
    return 0
}

wrapup_refresh_containers() {
    log "Refreshing local kent-rel container..."
    run "$WEEKLYBLD/refresh-instance.sh" rel || \
        log "WARNING: kent-rel refresh failed; container may be stale"
    log "Removing local kent-beta container and image (v${BRANCHNN} has shipped)..."
    run "$WEEKLYBLD/remove-instance.sh" beta || \
        log "WARNING: kent-beta teardown failed; check container/image manually"
    log "Removing local kent-beta-arm64 container and image (v${BRANCHNN} has shipped)..."
    run "$WEEKLYBLD/remove-instance.sh" beta-arm64 || \
        log "WARNING: kent-beta-arm64 teardown failed; check container/image manually"
    # The instances are gone, so a smoke failure recorded against them is moot.
    # Left in place, a marker made every later phase until the next BRANCHNN bump
    # report the failure again (v502).
    $DRY_RUN || rm -f "$(smoke_marker beta)" "$(smoke_marker beta-arm64)"
    return 0
}

# Report the hg.conf release gates whose deletion deadline passed during this
# release cycle (refs #37925). Release gates are the boolean flags added so a
# feature can ship dark behind cfgOptionBooleanDefault(name, FALSE); once the
# default is flipped they are supposed to be deleted, and nobody does that step.
# The release is the moment the deadline arithmetic changes, so it is the moment
# worth printing. Nobody is expected to act during wrap-up: this is config
# hygiene, not part of shipping, so every failure path here warns and returns 0.
#
# --sunset-new, not --sunset: --sunset reprints the whole standing backlog every
# week (wallpaper in a build log), --sunset-new prints a summary line plus only
# what crossed a deadline since hgConfGateBacklog.txt was last accepted. Its
# exit 1 means "there is news", NOT "the tool broke".
#
# Deliberately no --update-baseline: accepting the new backlog produces a
# committed diff and is a human decision. A build that accepted its own findings
# would report all clear forever.
#
# The age cache is rebuilt into $LOGDIR, not in place: the committed
# hgConfAges.json lives inside the source tree and refreshing it there would
# leave the build tree's checkout dirty. The rebuild walks git history and takes
# ~4 minutes. $LOGDIR is outside the tree, so the cache adds no git noise.
wrapup_sunset_report() {
    local catalog="$BUILDHOME/kent/src/hg/utils/hgConfCatalog/hgConfCatalog.py"
    local slog="$LOGDIR/v${BRANCHNN}.hgConfSunset.log"
    local cache="$LOGDIR/v${BRANCHNN}.hgConfAges.json"

    if [[ ! -x "$catalog" ]]; then
        log "WARNING: $catalog not found; skipping the hg.conf release gate report"
        return 0
    fi

    # Feature-detect the flags instead of trusting the exit code: --sunset-new,
    # --cache and --refresh postdate the rest of the catalog, and an older copy
    # answers an unknown flag with argparse's exit 2 -- which the news-vs-failure
    # logic below could not tell apart from the meaningful exit 1.
    if ! "$catalog" --help 2>&1 | grep -q -- '--sunset-new'; then
        log "WARNING: $catalog predates --sunset-new (refs #37925);" \
            "skipping the hg.conf release gate report"
        return 0
    fi

    # Every deadline is dated from the CGI_VERSION of the tree being scanned.
    # versionInfo.h is bumped on final day, so at wrap-up it normally equals
    # BRANCHNN; if it does not, this wrap-up is running late enough that the next
    # release already bumped it and every deadline is measured against the wrong
    # release. The harvester guards against being pointed at the wrong tree (it
    # fails on implausibly few settings); the version arithmetic does not.
    # The `|| true` on both greps here is load-bearing under `set -e`: a grep
    # that matches nothing exits 1, and this step must never abort wrap-up.
    local treever
    treever=$(grep -oP 'CGI_VERSION\s+"\K[0-9]+' \
        "$BUILDHOME/kent/src/hg/inc/versionInfo.h" 2>/dev/null) || true
    if [[ "$treever" != "$BRANCHNN" ]]; then
        log "WARNING: tree CGI_VERSION=$treever but BRANCHNN=$BRANCHNN;" \
            "hg.conf gate deadlines will be measured against v$treever"
    fi

    log "Checking hg.conf release gates (rebuilds the age cache, ~4 min)..."
    if $DRY_RUN; then
        log "(dry-run, skipped)"
        return 0
    fi
    if ! KENT_SRC="$BUILDHOME/kent/src" "$catalog" \
            --cache "$cache" --refresh --sunset-new >& "$slog"; then
        log "hg.conf release gates need attention:"
        while IFS= read -r line; do log "  $line"; done < "$slog"
        log "Full list: $catalog --sunset"
        return 0
    fi
    # Match the summary line rather than taking the first line: --refresh
    # announces the cache rebuild on stderr, which >& puts ahead of it.
    local summary
    summary=$(grep -m1 'release gates at v' "$slog") || true
    log "${summary:-hg.conf release gates: no summary line; see $slog}"
    return 0
}

# Email each engineer the overdue and stalled release gates they own, cc the
# build meister (refs #37925).  sunsetNotify.py takes the gate list from
# hgConfCatalog.py itself, so it agrees with the sunset-report step above, and
# reads the age cache that step just rebuilt.  It mails the full standing list,
# not just what is new, every release: the point is that it keeps arriving
# until the gate is gone.  Like the report this is hygiene, not shipping, so a
# failure warns and returns 0.  Preview: sunsetNotify.py --cache <ages.json>
wrapup_sunset_notify() {
    local notify="$WEEKLYBLD/sunsetNotify.py"
    local cache="$LOGDIR/v${BRANCHNN}.hgConfAges.json"
    local nlog="$LOGDIR/v${BRANCHNN}.sunsetNotify.log"
    local cc="${BUILDMEISTEREMAIL:-braney@ucsc.edu}"

    if $DRY_RUN; then
        log "(dry-run) would email each owner of an overdue/stalled hg.conf" \
            "gate, cc $cc"
        return 0
    fi
    if [[ ! -f "$cache" ]]; then
        log "WARNING: no age cache at $cache (sunset-report skipped?);" \
            "not sending hg.conf gate notices"
        return 0
    fi
    if KENT_SRC="$BUILDHOME/kent/src" "$notify" --cache "$cache" \
            --cc "$cc" --send >& "$nlog"; then
        log "hg.conf gate notices:"
    else
        log "WARNING: some hg.conf gate notices failed; to resend:" \
            "$notify --cache $cache --cc $cc --send"
    fi
    while IFS= read -r line; do log "  $line"; done < <(grep -E '^(sent|FAILED|no overdue)' "$nlog")
    return 0
}

# Generate markdown release notes for GitHub
wrapup_release_markdown() {
    if ! $DRY_RUN; then
        generate_release_markdown "$BRANCHNN"
    fi
    return 0
}

do_wrapup() {
    log "========== PHASE: WRAP-UP =========="
    read_buildenv
    PHASE_VER=$BRANCHNN

    log "Running wrap-up for v${BRANCHNN}"

    # Precondition: gh must be authenticated now, so a stale token fails here
    # rather than after the ~1hr of work leading up to doZip's GitHub upload.
    ensure_gh_auth

    state_init wrapup "$PHASE_VER"

    step hgcentral-sql    wrapup_hgcentral_sql
    step userapps-utils   wrapup_userapps_utils
    step size-scan        wrapup_size_scan
    step tag-beta         wrapup_tag_beta
    step tag-release      wrapup_tag_release
    # release-markdown must run before zip: doZip.csh attaches the curated
    # markdown notes to the GitHub release it creates, so they must exist first.
    step release-markdown wrapup_release_markdown
    step zip              wrapup_zip
    step verify-release   wrapup_verify_release
    step userapps-src     wrapup_userapps_src
    step docker-release   wrapup_docker_release
    step refresh-containers wrapup_refresh_containers
    step update-mirror    wrapup_update_mirror
    step smoke-mirror     final_smoke_mirror
    # Last: a report, so nothing that matters waits on its ~4 minutes.
    step sunset-report    wrapup_sunset_report
    # Its own step so a re-run of wrap-up does not mail the engineers twice.
    step sunset-notify    wrapup_sunset_notify

    log "Wrap-up complete for v${BRANCHNN}."
    log "Manual steps remaining:"
    log "  - Push to genome browser store: sudo /cluster/bin/scripts/gbib_gbic_push"
    log "  - GitHub release (assets checked by verify-release): https://github.com/ucscGenomeBrowser/kent/releases"
    log "    Edit its notes if needed; source: $STATEDIR/markdownReleaseNotes/v${BRANCHNN}_markdown.txt"
    log "    Note: GitHub's own auto-generated 'Source code' zip/tar.gz omit submodules;"
    log "    users should download the attached kent.src.zip / kent.src.tar.gz instead."
    log "  - Wait 1 day for nightly rsync, then verify hgdownload: https://hgdownload.soe.ucsc.edu/admin/exe/"
    log "  - Send mirror announcement email to genome-mirror@soe.ucsc.edu"
}

##############################################################################
# Phase: Cherry-pick (build patch)
#
# Forced-only (never calendar-detected) and repeatable: each invocation is one
# "patch round". See the BUILD PATCHES note in the header for the pre-RR vs
# post-RR behavior. The commits to apply live in CherryPickCommits.conf, one SHA
# per line, no merge commits.
##############################################################################

# Log file for the current patch round (set in do_cherrypick).
CHERRYPICK_LOG=""

# Dry-run pass: cherryPickCommits.csh with no "real" arg verifies each commit in
# CherryPickCommits.conf exists and shows its diffstat; it makes no changes and
# errors out if the conf file is missing or empty.
cherrypick_apply_dryrun() {
    run_tcsh "./cherryPickCommits.csh >& $CHERRYPICK_LOG"
}

# Real pass: cherry-pick each commit onto v${BRANCHNN}_branch, push the branch to
# origin, log to cherryPicks.log, email, and pull the 64-bit build sandbox.
cherrypick_apply_commits() {
    run_tcsh "./cherryPickCommits.csh real >>& $CHERRYPICK_LOG" || \
        die "cherryPickCommits.csh real failed. See $CHERRYPICK_LOG.
    - If it stopped on a CONFLICT: resolve + commit + 'git push origin v${BRANCHNN}_branch'
      by hand, then (since the pick already landed) run
      '$SCRIPT_NAME markdone cherrypick apply-commits' and re-run to resume at the next step.
    - If it said 'error updating 64-bit sandbox' and the commit touched inc/common.mk:
      the cherry-pick + push ALREADY SUCCEEDED (only the sandbox refresh failed). Fix in
      the sandbox with: git stash push src/inc/common.mk && git pull --ff-only && git stash
      pop  -- then run '$SCRIPT_NAME markdone cherrypick apply-commits' and re-run.
    - Otherwise fix CherryPickCommits.conf and re-run."
}

# Email the build-meister a reminder to update the Redmine build-patch ticket.
# The script runs unattended, so it cannot post to Redmine itself (posting needs
# human approval per the redmine skill) -- it just reminds. Sent BEFORE the long
# artifact builds, per the documented build-patch ordering.
cherrypick_redmine_reminder() {
    if $DRY_RUN; then
        log "(dry-run) would email a reminder to update the Redmine build-patch ticket"
        return 0
    fi
    echo "Cherry-pick(s) applied to v${BRANCHNN}_branch (see $CHERRYPICK_LOG). REMINDER: update the Redmine build-patch ticket with the cherry-picked commit(s), per the redmine skill (echo the comment for approval before posting)." \
        | mail -s "REMINDER: update Redmine build-patch ticket (v${BRANCHNN})" "${BUILDMEISTEREMAIL:-braney@ucsc.edu}" 2>/dev/null || true
    return 0
}

# Post-RR only: refresh the kent-rel container against the just-rebuilt release
# image. (kent-beta was already torn down at wrap-up, so it is not touched here.)
cherrypick_refresh_rel() {
    run "$WEEKLYBLD/refresh-instance.sh" rel || \
        log "WARNING: kent-rel refresh failed; container may be stale"
    return 0
}

# Preflight (fresh round only): settle exactly which commit ids will be applied
# and sanity-check them, so cherryPickCommits.csh isn't handed a stale or bad list.
#
#   - Command-line ids (autoBuild.sh cherrypick <sha>...) are authoritative: they
#     are validated and written FRESH to CherryPickCommits.conf (overwriting any
#     leftover contents). An id already on the branch is a hard error here (it was
#     typed explicitly, so it's a mistake, not ambiguity).
#   - No command-line ids => use the existing CherryPickCommits.conf, but treat it
#     as suspect: if any listed commit is already on v${BRANCHNN}_branch the file
#     "looks stale", and we ask for interactive y/N confirmation before proceeding
#     (refusing rather than hanging if there is no terminal).
#
# Every id is also checked to exist and to not be a merge commit either way.
cherrypick_prepare_commits() {
    local conf="$STATEDIR/CherryPickCommits.conf"
    local -a shas=()
    local from_cmdline=false

    if (( ${#CHERRYPICK_ARGS[@]} > 0 )); then
        from_cmdline=true
        shas=("${CHERRYPICK_ARGS[@]}")
        log "Commit id(s) from the command line: ${shas[*]}"
    else
        [[ -s "$conf" ]] || die "No commit ids given and $conf is missing/empty. Run: $SCRIPT_NAME cherrypick <sha>..."
        local tok
        for tok in $(grep -vE '^[[:space:]]*(#|$)' "$conf" || true); do shas+=("$tok"); done
        (( ${#shas[@]} > 0 )) || die "$conf has no commit ids. Run: $SCRIPT_NAME cherrypick <sha>..."
        log "Commit id(s) from $conf: ${shas[*]}"
    fi

    cd "$WEEKLYBLD"
    run git fetch -q origin || log "WARNING: git fetch failed; staleness check uses possibly-stale refs"
    local branchref="origin/v${BRANCHNN}_branch"
    local have_branch=false
    if git rev-parse -q --verify "$branchref" >/dev/null 2>&1; then
        have_branch=true
    else
        log "WARNING: $branchref not found; cannot check whether commits are already on the branch."
    fi

    local stale=false sha short subj
    for sha in "${shas[@]}"; do
        git cat-file -e "${sha}^{commit}" 2>/dev/null || \
            die "Commit '$sha' not found in the repo. Fetch/pull master, or fix the id."
        if git rev-parse -q --verify "${sha}^2" >/dev/null 2>&1; then
            die "Commit '$sha' is a MERGE commit -- do not cherry-pick merges (see cherryPickCommits.csh). Use the underlying non-merge commit(s)."
        fi
        short=$(git rev-parse --short "$sha")
        subj=$(git log -1 --format=%s "$sha")
        if $have_branch && git merge-base --is-ancestor "$sha" "$branchref" 2>/dev/null; then
            log "  STALE  $short  (already on v${BRANCHNN}_branch)  $subj"
            stale=true
        else
            log "  new    $short  $subj"
        fi
    done

    if $stale; then
        if $from_cmdline; then
            die "Commit id(s) above are already on v${BRANCHNN}_branch. Nothing to do, or fix the list."
        fi
        log "CherryPickCommits.conf looks STALE (lists commit(s) already on v${BRANCHNN}_branch)."
        if [[ ! -t 0 ]]; then
            die "Refusing to proceed with a stale conf non-interactively. Re-run in a terminal, or pass fresh ids: $SCRIPT_NAME cherrypick <sha>..."
        fi
        if $DRY_RUN; then
            log "(dry-run) would prompt y/N to proceed with the stale conf"
        else
            local ans=""
            read -r -p "Proceed with this list anyway? [y/N] " ans || true
            case "$ans" in
                [yY]|[yY][eE][sS]) log "Proceeding at user confirmation." ;;
                *) die "Aborted (stale CherryPickCommits.conf). Update it, or pass ids: $SCRIPT_NAME cherrypick <sha>..." ;;
            esac
        fi
    fi

    # Command-line ids become the conf that cherryPickCommits.csh reads.
    if $from_cmdline; then
        if $DRY_RUN; then
            log "(dry-run) would write ${#shas[@]} commit id(s) to $conf"
        else
            printf '%s\n' "${shas[@]}" > "$conf"
            log "Wrote ${#shas[@]} commit id(s) to $conf"
        fi
    fi
    return 0
}

do_cherrypick() {
    log "========== PHASE: CHERRY-PICK (build patch) =========="
    read_buildenv
    PHASE_VER=$BRANCHNN
    state_init cherrypick "$PHASE_VER"

    # Repeatable phase: pick the next patch-round number for log names and persist
    # it in the state file so a resume reuses the same round (and log file).
    local patchn
    patchn=$(grep -oP '^patchn=\K[0-9]+' "$STATE_FILE" 2>/dev/null | head -1 || true)
    if [[ -z "$patchn" ]]; then
        local n=1
        while [[ -e "$LOGDIR/v${BRANCHNN}.patch${n}.log" ]]; do n=$((n + 1)); done
        patchn=$n
        $DRY_RUN || echo "patchn=${patchn}" >> "$STATE_FILE"
    fi
    CHERRYPICK_LOG="$LOGDIR/v${BRANCHNN}.patch${patchn}.log"
    log "Build-patch round ${patchn} for v${BRANCHNN}; log: $CHERRYPICK_LOG"

    # pushedToRR.flag present => release already shipped => regenerate the public
    # artifacts (re-run the relevant wrap-up steps). Absent => still in the QA
    # window; just land the patch + rebuild beta, wrap-up tags/artifacts later.
    local post_rr=false
    if [[ -e "$STATEDIR/pushedToRR.flag" ]]; then
        post_rr=true
        log "pushedToRR.flag present -> POST-RR patch: will regenerate release artifacts."
        # This path re-runs doZip (GitHub upload), so require gh auth up front too.
        ensure_gh_auth
    else
        log "pushedToRR.flag absent -> PRE-RR patch (QA window): landing patch + rebuilding beta only."
    fi

    # Settle + validate the commit list before applying -- but only on a FRESH
    # round. On a resume, apply-commits may already have landed commits, which
    # would make the "already on the branch" staleness check fire on our own work.
    if step_is_done apply-commits; then
        log "Resuming after apply-commits; skipping commit-list validation."
    else
        cherrypick_prepare_commits
    fi

    # --- Core patch: applies in both cases ---
    step apply-dryrun     cherrypick_apply_dryrun
    step apply-commits    cherrypick_apply_commits
    step redmine-reminder cherrypick_redmine_reminder    # before the long builds
    step build-beta       final_build_beta               # reused from the final phase
    step deploy-beta      final_deploy_beta               # rsync cgi-bin-beta -> hgwbeta
    step git-reports      final_git_reports

    if $post_rr; then
        # Re-run the relevant wrap-up steps to regenerate already-public artifacts.
        step size-scan        wrapup_size_scan
        step tag-beta         wrapup_tag_beta
        step tag-subversion   tag_next_subversion
        step release-markdown wrapup_release_markdown
        step zip              wrapup_zip
        step verify-release   wrapup_verify_release
        step userapps-utils   wrapup_userapps_utils
        step userapps-src     wrapup_userapps_src
        step docker-release   wrapup_docker_release
        step refresh-rel      cherrypick_refresh_rel
    else
        step refresh-beta     final_refresh_beta          # refresh kent-beta for QA
    fi

    # Repeatable phase: clear the state file on FULL success so the next patch
    # round starts fresh. (A failed round leaves it in place so a re-run resumes
    # at the first incomplete step -- same as every other phase.)
    $DRY_RUN || rm -f "$STATE_FILE"

    log "Cherry-pick build patch (round ${patchn}) complete for v${BRANCHNN}."
    if $post_rr; then
        log "Public artifacts regenerated. Remaining manual steps: verify the GitHub"
        log "release, push to the genome browser store, and confirm hgdownload."
    else
        log "Patch is on v${BRANCHNN}_branch and beta; wrap-up will tag + build artifacts later."
    fi
}

##############################################################################
# Phase: Patch tickets (Redmine-driven build patch)
#
# Forced-only and repeatable. This is the `cherrypick` phase with the Redmine
# bookkeeping on both ends: it asks Redmine which Build Patch tickets QA has
# handed over, cherry-picks their commits in one round, then comments on each
# ticket and sets it to Patched.
#
# The eligibility gate lives in `redmineCli patch-queue` (status Approved +
# assigned to Build Meister + right target version + a usable commit hash).
# Nothing here second-guesses it.
#
# Two things are deliberately left to a human:
#   - CONFLICTS. A conflict means master and the branch have diverged on that
#     code and picking the right resolution needs someone who knows what the fix
#     was for. cherryPickCommits.csh stops, and because the ticket updates come
#     after the cherry-pick, no ticket is touched -- the round is re-runnable
#     once the conflict is resolved by hand.
#   - THE BETA DEPLOY. This phase rebuilds and deploys to hgwbeta, which QA is
#     actively testing on. Landing that unannounced pulls the floor out from
#     under whoever is mid-test-case, so the plan is shown and confirmed first
#     (--yes to skip, for a scheduled run).
#
# The per-ticket comment is templated on purpose. It says the same thing every
# time and carries no findings or judgment, so it does not need drafting or
# approval the way a substantive ticket comment does.
##############################################################################

REDMINECLI="/cluster/home/build/kent/src/utils/redmineCli"

# Worklist for the current round: "<ticket-id><TAB><comma-separated-shas>" per
# line. Written by the query step and re-read by later steps so a resume does
# not depend on re-querying Redmine (whose answer may have changed by then).
PATCHTICKETS_WORKLIST=""

# Ask Redmine which tickets are ready, log the ones that are not, and write the
# eligible ones to the worklist. Dies if nothing is eligible -- that is not a
# failure exactly, but there is no work to do and continuing would rebuild beta
# for no reason.
patchtickets_query() {
    local out ver_arg=("--target-version" "$BRANCHNN")
    local tickets_arg=()
    if (( ${#PATCHTICKET_ARGS[@]} > 0 )); then
        tickets_arg=("--tickets" "${PATCHTICKET_ARGS[@]}")
        log "Restricting to ticket(s) given on the command line: ${PATCHTICKET_ARGS[*]}"
    fi

    # The build tree routinely lags origin/master, so the ticket commits may not
    # be local yet. Fetch before anything tries to resolve them -- the confirm
    # step prints commit subjects, well before the cherrypick phase's own fetch.
    cd "$WEEKLYBLD"
    run git fetch -q origin || log "WARNING: git fetch failed; ticket commits may not resolve below"

    out=$("$REDMINECLI" patch-queue --tsv "${ver_arg[@]}" "${tickets_arg[@]}") || \
        die "redmineCli patch-queue failed. Check the API key in ~/.hg.conf and that Redmine is reachable."

    [[ -n "$out" ]] || die "No Build Patch tickets found for v${BRANCHNN} at all. Nothing to patch."

    # Field order is verdict/id/commits/subject/notes -- notes last because bash
    # `read` collapses an empty tab-delimited field in the middle of a line.
    local verdict tid commits note subject eligible=0
    local -a lines=()
    while IFS=$'\t' read -r verdict tid commits subject note; do
        [[ -n "$verdict" ]] || continue
        case "$verdict" in
            ELIGIBLE)
                eligible=$((eligible + 1))
                log "  READY    #${tid}  ${commits}  ${subject}"
                [[ -z "$note" ]] || log "           ^ ${note}"
                lines+=("${tid}"$'\t'"${commits}")
                ;;
            *)
                log "  SKIP     #${tid}  ${subject}"
                log "           ^ ${note}"
                ;;
        esac
    done <<< "$out"

    (( eligible > 0 )) || die "No Build Patch ticket for v${BRANCHNN} is ready to patch (see the SKIP reasons above). Nothing to do."

    if $DRY_RUN; then
        # Later dry-run steps still need the list, so keep it in a temp file
        # rather than writing the real worklist under $LOGDIR.
        log "(dry-run) would write ${eligible} ticket(s) to $PATCHTICKETS_WORKLIST"
        PATCHTICKETS_WORKLIST=$(mktemp)
        printf '%s\n' "${lines[@]}" > "$PATCHTICKETS_WORKLIST"
        log "(dry-run) using temp worklist $PATCHTICKETS_WORKLIST"
    else
        printf '%s\n' "${lines[@]}" > "$PATCHTICKETS_WORKLIST"
        log "Wrote ${eligible} ticket(s) to $PATCHTICKETS_WORKLIST"
    fi
    return 0
}

# Every commit from the worklist, ordered oldest-first by commit date on master.
# Order matters: two patches touching the same file apply cleanly in the order
# they were originally committed, and not necessarily in ticket-number order.
patchtickets_commits_in_order() {
    local tid commits
    local -a all=()
    while IFS=$'\t' read -r tid commits; do
        [[ -n "$tid" ]] || continue
        local sha
        for sha in ${commits//,/ }; do all+=("$sha"); done
    done < "$PATCHTICKETS_WORKLIST"
    (( ${#all[@]} > 0 )) || return 1
    cd "$WEEKLYBLD"
    # Trailing "--" so an id can never be taken for a pathname. A hash that does
    # not resolve makes git fail the whole list rather than silently dropping it;
    # that is caught by the caller's emptiness check and by cherrypick's own
    # per-commit validation.
    git log --no-walk --format='%ct %H' "${all[@]}" -- 2>/dev/null | sort -n | awk '{print $2}'
}

# Show the plan and get a go/no-go before anything is pushed or deployed.
patchtickets_confirm() {
    local tid commits
    log "----------------------------------------------------------------"
    log "Build-patch plan for v${BRANCHNN}:"
    while IFS=$'\t' read -r tid commits; do
        [[ -n "$tid" ]] || continue
        log "  #${tid}  ${commits}"
    done < "$PATCHTICKETS_WORKLIST"
    log ""
    log "Apply order (oldest commit on master first):"
    local sha
    while read -r sha; do
        [[ -n "$sha" ]] || continue
        log "  $(git -C "$WEEKLYBLD" log -1 --format='%h  %s' "$sha")"
    done < <(patchtickets_commits_in_order)
    log ""
    log "This pushes v${BRANCHNN}_branch to origin, rebuilds the affected CGIs,"
    log "and deploys to hgwbeta -- which QA is testing on right now."
    log "----------------------------------------------------------------"

    if $PATCHTICKETS_ASSUME_YES; then
        log "--yes given; proceeding without confirmation."
        return 0
    fi
    if $DRY_RUN; then
        log "(dry-run) would prompt y/N to proceed"
        return 0
    fi
    [[ -t 0 ]] || die "Refusing to patch and deploy to beta unattended. Re-run in a terminal, or pass --yes."
    local ans=""
    read -r -p "Proceed? [y/N] " ans || true
    case "$ans" in
        [yY]|[yY][eE][sS]) log "Proceeding at user confirmation."; return 0 ;;
        *) die "Aborted at confirmation. No commits applied, no tickets touched." ;;
    esac
}

# Run one cherry-pick round for the worklist commits by delegating to the
# existing phase, which owns branch handling, validation, the push, the beta
# rebuild/deploy, git-reports and the docker refresh (and pre-RR vs post-RR).
#
# do_cherrypick runs state_init, which repoints the global STATE_FILE at its own
# state file and deletes it on success -- so save and restore ours around the
# call. The nesting is deliberate: the cherry-pick round stays independently
# resumable, and if it dies partway, re-running patchtickets re-enters
# do_cherrypick, which picks up at its own first incomplete step.
patchtickets_cherrypick() {
    local saved_state="$STATE_FILE"
    CHERRYPICK_ARGS=()
    local sha
    while read -r sha; do
        [[ -n "$sha" ]] || continue
        CHERRYPICK_ARGS+=("$sha")
    done < <(patchtickets_commits_in_order)
    (( ${#CHERRYPICK_ARGS[@]} > 0 )) || die "No commits to apply (worklist is empty or its hashes are not in git)."

    log "Handing ${#CHERRYPICK_ARGS[@]} commit(s) to the cherrypick phase: ${CHERRYPICK_ARGS[*]}"
    do_cherrypick
    local rc=$?
    STATE_FILE="$saved_state"
    return $rc
}

# Comment on one ticket and set it to Patched. Templated text -- see the phase
# header for why this one does not need approval.
patchtickets_update_ticket() {
    local tid="$1" commits="$2"
    local msg="Cherry-picked onto v${BRANCHNN}_branch and deployed to hgwbeta.

Commit(s): <code>${commits//,/, }</code>

Ready for verification on beta."

    if $DRY_RUN; then
        log "(dry-run) would comment on #${tid} and set it to Patched"
        return 0
    fi
    "$REDMINECLI" comment "$tid" --message "$msg" || \
        die "Failed to comment on #${tid}. The patch is already on the branch and beta -- fix the ticket by hand, or re-run to resume (earlier tickets are recorded as done)."
    "$REDMINECLI" update "$tid" --status Patched || \
        die "Commented on #${tid} but could not set it to Patched. Set it by hand, then run '$SCRIPT_NAME markdone patchtickets ticket-${tid}' and re-run."
    log "#${tid}: commented and set to Patched"
    return 0
}

do_patchtickets() {
    log "========== PHASE: PATCH TICKETS (Redmine-driven build patch) =========="
    read_buildenv
    PHASE_VER=$BRANCHNN
    state_init patchtickets "$PHASE_VER"
    local my_state="$STATE_FILE"

    # Round number, persisted so a resume reuses the same worklist file.
    local roundn
    roundn=$(grep -oP '^roundn=\K[0-9]+' "$my_state" 2>/dev/null | head -1 || true)
    if [[ -z "$roundn" ]]; then
        local n=1
        while [[ -e "$LOGDIR/.patchtickets.v${BRANCHNN}.round${n}" ]]; do n=$((n + 1)); done
        roundn=$n
        $DRY_RUN || echo "roundn=${roundn}" >> "$my_state"
    fi
    PATCHTICKETS_WORKLIST="$LOGDIR/.patchtickets.v${BRANCHNN}.round${roundn}"
    log "Patch-ticket round ${roundn} for v${BRANCHNN}; worklist: $PATCHTICKETS_WORKLIST"

    step query-tickets  patchtickets_query
    STATE_FILE="$my_state"
    [[ -s "$PATCHTICKETS_WORKLIST" ]] || \
        die "Worklist $PATCHTICKETS_WORKLIST is missing or empty. Delete $my_state and start a fresh round."

    step confirm-plan   patchtickets_confirm
    STATE_FILE="$my_state"

    # Applies the commits and does everything downstream of them (push, beta
    # rebuild + deploy, git-reports, docker). Tickets are untouched until this
    # succeeds, so a conflict leaves Redmine consistent with the branch.
    step cherrypick-round patchtickets_cherrypick
    STATE_FILE="$my_state"

    # Per-ticket steps so a Redmine hiccup partway through resumes cleanly
    # instead of double-commenting the tickets that already went through.
    local tid commits
    while IFS=$'\t' read -r tid commits; do
        [[ -n "$tid" ]] || continue
        step "ticket-${tid}" patchtickets_update_ticket "$tid" "$commits"
        STATE_FILE="$my_state"
    done < "$PATCHTICKETS_WORKLIST"

    $DRY_RUN || rm -f "$my_state"

    log "Patch-ticket round ${roundn} complete for v${BRANCHNN}."
    log "Tickets patched: $(cut -f1 "$PATCHTICKETS_WORKLIST" | sed 's/^/#/' | tr '\n' ' ')"
    log "Hand back to QA for verification on hgwbeta."
}

##############################################################################
# Phase: beta-arm64 (forced-only, repeatable)
#
# Rebuild kent-beta-arm64 (:8084) from v${NN}_branch, refresh and smoke it. Build
# patches deliberately leave it stale (a --no-cache cross-arch compile under QEMU
# would gate every patch), so run this only when it matters: the patch touches
# arch-sensitive code, or someone is chasing an arm64 bug on :8084. Uses the same
# functions as the final build, so the two cannot drift apart.
##############################################################################

# The arm64 image clones v${NN}_branch from GitHub, not from origin, so wait
# (up to ~10 min, like doZip.csh) until GitHub's branch tip matches origin's.
beta_arm64_github_tip() {
    cd "$WEEKLYBLD"
    run git fetch -q origin "v${BRANCHNN}_branch"
    local want have tries=0
    want=$(git rev-parse "origin/v${BRANCHNN}_branch") || die "no origin/v${BRANCHNN}_branch"
    if $DRY_RUN; then
        log "(dry-run) would wait for GitHub's v${BRANCHNN}_branch to reach $want"
        return 0
    fi
    while :; do
        have=$(git ls-remote https://github.com/ucscGenomeBrowser/kent.git "refs/heads/v${BRANCHNN}_branch" | cut -f1)
        [[ "$have" == "$want" ]] && { log "GitHub v${BRANCHNN}_branch is at $want"; return 0; }
        (( ++tries >= 20 )) && die "GitHub v${BRANCHNN}_branch is at '${have:-nothing}', origin at $want, after ~10 min"
        log "GitHub v${BRANCHNN}_branch at '${have:-nothing}', want $want; waiting 30s [try $tries/20]"
        sleep 30
    done
}

do_beta_arm64() {
    log "========== PHASE: BETA-ARM64 (on-demand rebuild) =========="
    read_buildenv
    PHASE_VER=$BRANCHNN
    if [[ -e "$STATEDIR/pushedToRR.flag" ]]; then
        die "v${BRANCHNN} has shipped (pushedToRR.flag); wrap-up tore down the beta instances. Nothing to rebuild until the next final build."
    fi
    state_init beta-arm64 "$PHASE_VER"
    step github-tip          beta_arm64_github_tip
    step docker-beta-arm64   final_docker_beta_arm64
    step refresh-beta-arm64  final_refresh_beta_arm64
    step smoke-beta-arm64    final_smoke_beta_arm64
    # Repeatable: clear the state on success so the next run rebuilds.
    $DRY_RUN || rm -f "$STATE_FILE"
    log "kent-beta-arm64 rebuilt from v${BRANCHNN}_branch."
}

##############################################################################
# markdone <phase> <step>: record a step as done by hand
#
# For a step that should not run again: a preview2 tables robot that failed only
# on known soft errors, or a patchtickets ticket whose comment posted but whose
# status change failed. Checks the step name against the phase's own step list
# (read from its do_<phase> function), so a typo cannot quietly leave a step to
# re-run. Writes to the newest state file for that phase, which a failed run
# leaves behind.
##############################################################################

do_markdone() {
    # A typo here is not a build failure: print it, no alert email.
    md_fail() { log "markdone: $*" >&2; exit 1; }
    local phase="${MARKDONE_ARGS[0]:-}" id="${MARKDONE_ARGS[1]:-}"
    [[ -n "$phase" && -n "$id" && ${#MARKDONE_ARGS[@]} -eq 2 ]] \
        || md_fail "usage: $SCRIPT_NAME markdone <phase> <step>"
    local fn="do_${phase//-/_}"
    declare -F "$fn" >/dev/null && [[ "$phase" != markdone ]] || md_fail "unknown phase '$phase'"
    local steps
    steps=$(declare -f "$fn" | grep -oP '^\s*step \K[a-z0-9-]+' | sort -u | tr '\n' ' ')
    if [[ " $steps " != *" $id "* ]] && ! [[ "$phase" == patchtickets && "$id" =~ ^ticket-[0-9]+$ ]]; then
        md_fail "'$id' is not a step of $phase. Its steps: $steps"
    fi
    local sf
    sf=$(ls -t "$LOGDIR"/.autobuild.state.v*."$phase" 2>/dev/null | head -1 || true)
    [[ -n "$sf" ]] || md_fail "no state file for $phase in $LOGDIR (nothing to resume)"
    if grep -qxF "$id" "$sf"; then
        log "$id is already recorded in $sf"
        return 0
    fi
    if $DRY_RUN; then
        log "(dry-run) would append '$id' to $sf"
    else
        echo "$id" >> "$sf"
        log "Recorded '$id' as done in $sf. The next '$SCRIPT_NAME $phase' skips it."
    fi
}

##############################################################################
# Main
##############################################################################

main() {
    # Parse arguments
    while [[ $# -gt 0 ]]; do
        case "$1" in
            --dry-run)
                DRY_RUN=true
                log "DRY RUN MODE - no changes will be made"
                shift
                ;;
            preview1|preview2|final|wrapup|cherrypick|patchtickets|beta-arm64|markdone)
                [[ "$FORCED_PHASE" == markdone ]] && { MARKDONE_ARGS+=("$1"); shift; continue; }
                FORCED_PHASE="$1"
                shift
                ;;
            --yes|-y)
                PATCHTICKETS_ASSUME_YES=true
                shift
                ;;
            --help|-h)
                echo "Usage: $SCRIPT_NAME [--dry-run] [preview1|preview2|final|wrapup]"
                echo "       $SCRIPT_NAME [--dry-run] cherrypick [<sha>...]"
                echo "       $SCRIPT_NAME [--dry-run] beta-arm64"
                echo "       $SCRIPT_NAME [--dry-run] markdone <phase> <step>"
                echo ""
                echo "Runs the CGI build phase for today's date (per Google Calendar),"
                echo "or a forced phase if specified. Stops on any error."
                echo ""
                echo "cherrypick is forced-only (never auto-detected): it applies build-patch"
                echo "commit(s) onto v\${NN}_branch. Give the commit id(s) on the command line"
                echo "(they are written fresh to CherryPickCommits.conf), or run it with no ids"
                echo "to use the existing CherryPickCommits.conf -- in which case, if that file"
                echo "looks stale (lists commits already on the branch), it asks for y/N first."
                echo ""
                echo "patchtickets is forced-only too: it asks Redmine which Build Patch tickets"
                echo "QA has handed over for v\${NN} (status Approved, assigned to Build Meister),"
                echo "cherry-picks their commits in one round, then comments on each ticket and"
                echo "sets it to Patched. Name ticket id(s) to restrict it to those; with none it"
                echo "takes every eligible ticket. It shows the plan and asks y/N before pushing"
                echo "and deploying to beta -- pass --yes to skip that for a scheduled run."
                echo ""
                echo "beta-arm64 rebuilds kent-beta-arm64 (:8084) from v\${NN}_branch, then"
                echo "refreshes and smoke-tests it. Build patches leave it stale on purpose."
                echo ""
                echo "markdone <phase> <step> records a step as done by hand in that phase's"
                echo "newest state file, after checking <step> is one of the phase's steps."
                exit 0
                ;;
            *)
                # After 'cherrypick' / 'patchtickets', remaining non-flag args are
                # commit ids / ticket ids respectively.
                if [[ "$FORCED_PHASE" == "cherrypick" ]]; then
                    CHERRYPICK_ARGS+=("$1")
                    shift
                elif [[ "$FORCED_PHASE" == "patchtickets" ]]; then
                    PATCHTICKET_ARGS+=("${1#\#}")
                    shift
                elif [[ "$FORCED_PHASE" == "markdone" ]]; then
                    MARKDONE_ARGS+=("$1")
                    shift
                else
                    die "Unknown argument: $1. Use --help for usage."
                fi
                ;;
        esac
    done

    log "============================================"
    log "UCSC Genome Browser Automated CGI Build"
    log "============================================"

    # Preflight checks
    acquire_lock

    if [[ "$(hostname -s)" != "hgwdev" ]]; then
        die "Must run on hgwdev (current host: $(hostname -s))"
    fi

    if [[ "$(whoami)" != "build" ]]; then
        die "Must run as 'build' user (current user: $(whoami))"
    fi

    if [[ ! -f "$BUILDENV" ]]; then
        die "buildEnv.csh not found: $BUILDENV"
    fi

    # Read current environment
    read_buildenv

    # Determine phase
    local phase
    if [[ -n "$FORCED_PHASE" ]]; then
        phase="$FORCED_PHASE"
        log "Phase forced to: $phase"
    else
        phase=$(detect_phase)
        log "Auto-detected phase: $phase"
    fi

    # markdone only appends to a state file: no pull, no checks, no email.
    if [[ "$phase" == markdone ]]; then
        do_markdone
        exit 0
    fi

    # Ensure clean state (except for wrapup which may run on a branch)
    ensure_master_branch
    ensure_clean_git

    # Dispatch
    case "$phase" in
        preview1)
            do_preview1
            ;;
        preview2)
            do_preview2
            ;;
        final)
            do_final
            ;;
        wrapup)
            do_wrapup
            ;;
        cherrypick)
            do_cherrypick
            ;;
        patchtickets)
            do_patchtickets
            ;;
        beta-arm64)
            do_beta_arm64
            ;;
        *)
            die "Unknown phase: $phase"
            ;;
    esac

    log "============================================"
    log "BUILD PHASE '$phase' COMPLETED SUCCESSFULLY"
    log "============================================"

    # Non-fatal docker smoke failures completed the phase but must be flagged in
    # the completion banner and email so they are not missed.
    local smoke_failed; smoke_failed="$(smoke_failed_list)"
    if [[ -n "$smoke_failed" ]]; then
        log "*** NOTE: docker smoke test FAILED for:$smoke_failed -- see the WARNING above ***"
    fi

    # Send success notification. Use PHASE_VER (the version this phase produces),
    # not BRANCHNN, since preview1/preview2 run before BRANCHNN is bumped.
    local ver="${PHASE_VER:-$BRANCHNN}"
    if ! $DRY_RUN; then
        local subj="AUTOBUILD OK: $phase v${ver}"
        local body="autoBuild.sh completed phase '$phase' for v${ver} successfully at $(date)"
        if [[ -n "$smoke_failed" ]]; then
            subj="AUTOBUILD OK (SMOKE FAILED:$smoke_failed): $phase v${ver}"
            body="$body"$'\n\n'"WARNING: docker smoke test FAILED for:$smoke_failed"$'\n'"Those beta instance(s) are broken; investigate before QA. See $LOGDIR/v${ver}.smoke-<name>.log"
        fi
        echo "$body" | mail -s "$subj" "${BUILDMEISTEREMAIL:-braney@ucsc.edu}" 2>/dev/null || true
    fi
}

main "$@"
