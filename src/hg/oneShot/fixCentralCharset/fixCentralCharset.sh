#!/bin/bash
# Convert text stored as latin1 since v475 to UTF-8, refs #38874.
# Usage: fixCentralCharset.sh hgcentral        - only show what would change
#        fixCentralCharset.sh hgcentral run    - change it
#
# All reading is done first.  Then every UPDATE runs in one hgsql session that holds a write
# lock on all the tables, so no CGI sees a user converted in gbMembers but not yet in
# namedSessionDb.  Most tables are MyISAM, so a crash during the updates cannot be rolled back:
# run the script again, it only touches values that are not UTF-8 yet.
set -beEu -o pipefail
db=$1
mode=${2:-}

# the columns where the CGIs store text that users typed or that came from a hub.
# A user name is in several tables and must be converted in all of them, or the user
# no longer finds their sessions, hubs or files.
columns="gbMembers.userName gbMembers.realName gbMembers.email gbMembers.recovEmail
    gbMemberIdentity.email
    hubSpace.userName hubSpace.fileName hubSpace.location hubSpace.parentDir
    hubSpaceQuotas.userName apiKeys.userName namedHub.name namedHub.ownerUser
    hubStatus.shortLabel hubStatus.longLabel
    myVariantsProjects.userName myVariantsProjects.label myVariantsShares.ownerUser"

# Converting gbMembers.userName must not give two accounts the same name: the column has no
# unique key, so nothing else would stop it.
notUtf8="hex(a.userName) <> hex(convert(binary a.userName using utf8mb4))"
dups=$(hgsql -N $db -e "select a.userName from gbMembers a join gbMembers b
    on b.userName = convert(binary convert(a.userName using utf8mb4) using latin1)
    where $notUtf8")
if [ -n "$dups" ]; then
    echo "gbMembers.userName: these names exist in both forms, merge the accounts first:"
    echo "$dups"
    if [ "$mode" = run ]; then
        exit 1
    fi
fi

sqlFile=$(mktemp)
trap 'rm -f $sqlFile' EXIT
tables="namedSessionDb"
for tc in $columns; do
    table=${tc%.*}
    col=${tc#*.}
    if [ -z "$(hgsql -N $db -e "show tables like '$table'")" ]; then
        continue
    fi
    notUtf8="hex($col) <> hex(convert(binary $col using utf8mb4))"
    count=$(hgsql -N $db -e "select count(*) from $table where $notUtf8")
    echo "$table.$col: $count"
    if [ "$count" != 0 ]; then
        echo "update $table set $col = convert(binary convert($col using utf8mb4) using latin1) where $notUtf8;" >> $sqlFile
        case " $tables " in
            *" $table "*) ;;
            *) tables="$tables $table" ;;
        esac
    fi
done

# namedSessionDb stores its names cgi-encoded, so they need decoding first
$(dirname $0)/fixSessionNames.py $db sql >> $sqlFile

if [ "$mode" = run ]; then
    lock=$(echo $tables | sed 's/ / write, /g')
    (echo "lock tables $lock write;"; cat $sqlFile; echo "unlock tables;") | hgsql $db
    echo "$(grep -c '^update' $sqlFile) update statements run"
fi
