#!/bin/bash
# nightlyGit.sh - git log, show and diff for the Claude pass in nightly.sh, and nothing else.
#
# usage: nightlyGit.sh log|show|diff [arguments]
#
# Refuses the options that write a file, run a program or read a file outside the repository.
# git accepts any unique start of a long option, so whole prefixes are refused.
case "$1" in
  log|show|diff) ;;
  *) echo "usage: nightlyGit.sh log|show|diff [arguments]" >&2; exit 1 ;;
esac
for arg in "$@"; do
  case "$arg" in
    --oneline) ;;
    -S*|-G*|-L*) ;;
    --o*|--ext*|--textc*|--no-i*|-[!-]*O*|-O*)
      echo "nightlyGit.sh: option $arg is not allowed" >&2; exit 1 ;;
  esac
done
cmd=$1; shift
cd "$(dirname "$0")" || exit 1
# git diff compares any two files when one of them is outside the repository, so refuse a path
# that leaves this directory.  A pathspec like :/src/hg/hgTracks names the rest of the tree.
for arg in "$@"; do
  case "$arg" in
    /*|~*|..|../*|*/..|*/../*) echo "nightlyGit.sh: path $arg is not allowed" >&2; exit 1 ;;
  esac
done
exec git --no-pager "$cmd" --no-ext-diff --no-textconv "$@"
