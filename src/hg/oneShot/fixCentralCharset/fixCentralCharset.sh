#!/bin/bash
# Convert text stored as latin1 since v475 to UTF-8, refs #38874.
# Usage: fixCentralCharset.sh hgcentral        - only show what would change
#        fixCentralCharset.sh hgcentral run    - change it
set -beEu -o pipefail
db=$1
mode=${2:-}

# the columns where the CGIs store text that users typed or that came from a hub.
# A user name is in several tables and must be converted in all of them, or the user
# no longer finds their sessions, hubs or files.
columns="gbMembers.userName gbMembers.realName gbMembers.email gbMembers.recovEmail
    gbMemberIdentity.email namedSessionDb.userName namedSessionDb.sessionName
    hubSpace.userName hubSpace.fileName hubSpace.location hubSpace.parentDir
    hubSpaceQuotas.userName apiKeys.userName namedHub.name namedHub.ownerUser
    hubStatus.shortLabel hubStatus.longLabel
    myVariantsProjects.userName myVariantsProjects.label myVariantsShares.ownerUser"

for tc in $columns; do
    table=${tc%.*}
    col=${tc#*.}
    if [ -z "$(hgsql -N $db -e "show tables like '$table'")" ]; then
        continue
    fi
    notUtf8="hex($col) <> hex(convert(binary $col using utf8mb4))"
    count=$(hgsql -N $db -e "select count(*) from $table where $notUtf8")
    echo "$table.$col: $count"
    if [ "$mode" = run ] && [ "$count" != 0 ]; then
        hgsql $db -e "update $table set $col = convert(binary convert($col using utf8mb4) using latin1) where $notUtf8"
    fi
done
