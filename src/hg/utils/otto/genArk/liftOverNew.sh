#!/bin/bash

export TOP="/hive/data/inside/GenArk/pushRR"

cd "${TOP}"

export doNotCount="public.hub.txt|beta.hub.txt|alpha.hub.txt|user.hub.txt|hub.txt|/contrib/"

export devCount=`zegrep -c -v "${doNotCount}" dev.today.liftOverList.gz`
export betaCount=`zegrep -c -v "${doNotCount}" hgwbeta.today.liftOverList.gz`
export hgw1Count=`zegrep -c -v "${doNotCount}" hgw1.today.liftOverList.gz`

printf "### excluding the files:\n\t${doNotCount}\nin these counts.\n"

printf "### count of files on hgwdev: ${devCount}, beta: ${betaCount} and hgw1: ${hgw1Count}\n"

printf "### count of common files between hgwbeta and hgwdev,\nnot counting /contrib/ or the hub.txt files:\n"

zegrep -v "${doNotCount}" dev.today.liftOverList.gz | cut -f2 | sort \
  | join -t$'\t' - <(zegrep -v "${doNotCount}" hgwbeta.today.liftOverList.gz | cut -f2 | sort) | wc -l

/cluster/bin/x86_64/hgsql \
  -N -e 'select path from liftOverChain;' hgcentraltest \
    | sed -e 's#/gbdb/##;' |  sort -u > liftOverChain.path.list

rm -f new.liftOver.ready.to.beta.txt
touch new.liftOver.ready.to.beta.txt
zegrep -v "${doNotCount}" dev.today.liftOverList.gz | cut -f2 | sort \
  | join -v1 -t$'\t' - <(zegrep -v "${doNotCount}" hgwbeta.today.liftOverList.gz | cut -f2 | sort) | sort -u \
  | join -t$'\t' - liftOverChain.path.list > new.liftOver.ready.to.beta.txt
if [ -s "new.liftOver.ready.to.beta.txt" ]; then
   export newFiles=$(grep -c . new.liftOver.ready.to.beta.txt)
   printf "### ${newFiles} new files to go out from hgwdev not /contrib/\n"
   head -3 new.liftOver.ready.to.beta.txt
   printf " . . .\n"
   tail -3 new.liftOver.ready.to.beta.txt
fi

printf "### files with different time stamps hgwdev to hgwbeta:\n"

rm -f beta.liftOver.timeStamps.txt
zegrep -v "${doNotCount}" dev.today.liftOverList.gz | sort -k2 \
  | join -t$'\t' -1 2 -2 2 - <(zegrep -v "${doNotCount}" hgwbeta.today.liftOverList.gz | sort -k2) | awk -F$'\t' '$2 != $3' | cut -f1 | sort -u \
  | join -t$'\t' - liftOverChain.path.list > beta.liftOver.timeStamps.txt

if [ -s "beta.liftOver.timeStamps.txt" ]; then
   head -3 beta.liftOver.timeStamps.txt
   printf " . . .\n"
   tail -3 beta.liftOver.timeStamps.txt
fi

printf "### count of common files between hgw1 and hgwbeta,\nnot counting /contrib/ or the hub.txt files:\n"

zegrep -v "${doNotCount}" hgwbeta.today.liftOverList.gz | cut -f2 | sort \
  | join -t$'\t' - <(zegrep -v "${doNotCount}" hgw1.today.liftOverList.gz | cut -f2 | sort) | wc -l

# accumulate list for cluster-admin cron job rsync
#   from hgwbeta out to RR machines
rm -f rsync.gbdb.liftOver.fileList.txt

rm -f new.liftOver.ready.to.go.txt
touch new.liftOver.ready.to.go.txt
zegrep -v "${doNotCount}" hgwbeta.today.liftOverList.gz | cut -f2 | sort \
  | join -v1 -t$'\t' - <(zegrep -v "${doNotCount}" hgw1.today.liftOverList.gz | cut -f2 | sort) | sort -u \
  | join -t$'\t' - liftOverChain.path.list > new.liftOver.ready.to.go.txt
if [ -s "new.liftOver.ready.to.go.txt" ]; then
   export newFiles=$(grep -c . new.liftOver.ready.to.go.txt)
   printf "### ${newFiles} new files to go out from hgwbeta to the RR not /contrib/\n"
   head -3 new.liftOver.ready.to.go.txt
   printf " . . .\n"
   tail -3 new.liftOver.ready.to.go.txt
   touch rsync.gbdb.liftOver.fileList.txt rsync.gbdb.toRR.fileList.txt
   cat new.liftOver.ready.to.go.txt >> rsync.gbdb.liftOver.fileList.txt
   cat new.liftOver.ready.to.go.txt >> rsync.gbdb.toRR.fileList.txt
fi

printf "### files with different time stamps hgwbeta to hgw1:\n"

rm -f new.liftOver.timeStamps.txt
zegrep -v "${doNotCount}" hgwbeta.today.liftOverList.gz | sort -k2 \
  | join -t$'\t' -1 2 -2 2 - <(zegrep -v "${doNotCount}" hgw1.today.liftOverList.gz | sort -k2) | awk -F$'\t' '$2 != $3' | cut -f1 | sort -u \
  | join -t$'\t' - liftOverChain.path.list > new.liftOver.timeStamps.txt

if [ -s "new.liftOver.timeStamps.txt" ]; then
   head -3 new.liftOver.timeStamps.txt
   printf " . . .\n"
   tail -3 new.liftOver.timeStamps.txt
   touch rsync.gbdb.liftOver.fileList.txt rsync.gbdb.toRR.fileList.txt
   cat new.liftOver.timeStamps.txt >>  rsync.gbdb.liftOver.fileList.txt
   cat new.liftOver.timeStamps.txt >> rsync.gbdb.toRR.fileList.txt
fi

exit $?
