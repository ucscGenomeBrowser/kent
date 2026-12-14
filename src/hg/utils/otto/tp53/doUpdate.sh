#!/bin/bash
# Weekly otto entry point for the TP53 VCEP hub (RM #37399).
# Kept in the kent tree at src/hg/utils/otto/tp53/; runs from /hive/data/outside/otto/tp53.
set -o errexit -o pipefail
umask 002
export PATH=/cluster/bin/x86_64:$PATH

cd /hive/data/outside/otto/tp53
mkdir -p log
./checkTP53ClinVar.sh 2>&1 | tee -a log/tp53.$(date +%F).log
