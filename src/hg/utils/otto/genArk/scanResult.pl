#!/usr/bin/env perl

# from source tree: kent/src/hg/utils/otto/genArk/scanResult.pl
# running in a cron job on Hiram's hgwdev account:
# 57 23 * * 0 /hive/data/inside/wwwstats/graphing/hogExit/update.sh

use strict;
use warnings;
use FindBin qw($Bin);
use lib "$Bin";
use CalDate;

my @fileList;

# botScan/RR/2019/hgw1/access_log.20190707.txt
# open (FH, "find ./botScan/RR/2019/hgw1 -type f | grep access_log.20190707 | grep \".txt\$\" | sed -e 's#^./##;'|") or die "can not create fileList";
open (FH, "find ./RR ./asiaNode ./euroNode -type f | grep \"error_log\" | sed -e 's#^./##;'|") or die "can not create fileList";
while (my $line = <FH>) {
  chomp $line;
  next if (! -s "$line");
  push @fileList, $line;
#   printf STDERR "# %s\n", $line;
}
close (FH);

# RR/2019/hgw1/error_log.20191027.txt

my %weeklyHits;	# key is yyyy-mm-dd value is total for the week
my %weeklyGetData;	# key is yyyy-mm-dd value is total for the week
my %weeklyList;	# key is yyyy-mm-dd value is total for the week
my %weeklyIP;	# key is yyyy-mm-dd value is a hash pointer to
                # a key of IP address and value total counts for that week
my %weeklyCGI;	# key is yyyy-mm-dd value is a hash pointer to
                # a key of CGI name and value total counts

my $fileCount = 0;
my $totalHits = 0;
foreach my $file (@fileList) {
  ++$fileCount;
  my $dateStamp = $file;
  $dateStamp =~ s/.*.log.//;
  $dateStamp =~ s/.txt//;
  my %jd;
  $jd{'YEAR'} = substr($dateStamp, 0, 4);
  $jd{'MONTH'} = substr($dateStamp, 4, 2);
  $jd{'DAY'} = substr($dateStamp, 6, 2);
  $jd{'HOUR'} = 12;
  $jd{'MINUTE'} = 0;
  $jd{'SECOND'} = 0;
  &JulDate(\%jd);
  &CalDate(\%jd);
  $jd{'J_DATE'} += 7 - $jd{'WEEKDAY'};
  &CalDate(\%jd);
  my $newDateStamp = sprintf("%04d-%02d-%02d", $jd{'YEAR'}, $jd{'MONTH'}, $jd{'DAY'});
#  printf STDERR "# %s becomes %s\n", $dateStamp, $newDateStamp if (0 == ($fileCount % 10));
#  printf STDERR "# %s becomes %s\n", $dateStamp, $newDateStamp;

# [Tue Oct 29 06:12:07.683764 2019] [cgi:error] [pid 74745] [client 52.91.125.54:42656] AH01215: CGI_TIME: hgRenderTracks hogExit: Overall total time: 4 millis
# [Tue Oct 29 06:12:08.850837 2019] [cgi:error] [pid 73795] [client 52.91.125.54:42758] AH01215: CGI_TIME: hgTracks hogExit: Overall total time: 3 millis


  open (FH, "grep hogExit $file|") or die "can not grep $file";
  while (my $line = <FH>) {
    chomp $line;
    $weeklyHits{$newDateStamp} += 1;
    my $ipAddr = $line;
    $ipAddr =~ s/.*client //;
    $ipAddr =~ s/:.*//;
    if (! exists($weeklyIP{$newDateStamp})) {
       my %h;
       $weeklyIP{$newDateStamp} = \%h;
    }
    my $ipPointer = $weeklyIP{$newDateStamp};
    $ipPointer->{$ipAddr} += 1;
    # three line formats:
    #   C CGIs:  ... CGI_TIME: hgTracks hogExit: Overall total time ...
    #   python, 2025+:  ... stderr from /data/apache/cgi-bin/hgGeneGraph: hgLib.py hogExit
    #   python, 2024 and earlier:  ... AH01215: hgLib.py hogExit  (no CGI name)
    my $cgiName = "unknown";
    if ($line =~ m/CGI_TIME: (\S+) hogExit/) {
      $cgiName = $1;
    } elsif ($line =~ m#cgi-bin/(\S+): hgLib\.py hogExit#) {
      $cgiName = $1;
    } elsif ($line =~ m/hgLib\.py hogExit/) {
      $cgiName = "hgLib.py";
    }
    if (! exists($weeklyCGI{$newDateStamp})) {
       my %h;
       $weeklyCGI{$newDateStamp} = \%h;
    }
    my $cgiPointer = $weeklyCGI{$newDateStamp};
    $cgiPointer->{$cgiName} += 1;
  }
  close (FH);

}	#	foreach my $file (@fileList)

printf "# weekly hogExit counts\n";
foreach my $ymd (sort keys %weeklyHits) {
  printf "%s\t%d\n", $ymd, $weeklyHits{$ymd};
}
printf "# weekly hogExit counts\n###\n";

printf "# weekly count of offending ipAddr and top 2 each week(hogExit count)\n";
foreach my $ymd (sort keys %weeklyHits) {
  my $ipPointer = $weeklyIP{$ymd};
  my $ipCount = 0;
  foreach my $ipAddr (keys %$ipPointer) {
    ++$ipCount;
  }
  my $count = 0;
  printf "%s %4d\t", $ymd, $ipCount;
  foreach my $ipAddr (sort {$ipPointer->{$b} <=> $ipPointer->{$a}} keys %$ipPointer) {
    printf "\t%s (%d)", $ipAddr, $ipPointer->{$ipAddr};
    ++$count;
    last if ($count > 1);
  }
  printf "\n";
}
printf "# weekly count of offending ipAddr and top 2 each week(hogExit count)\n###\n";

printf "# weekly count of offending CGIs top 3 each week(hogExit count)\n";
foreach my $ymd (sort keys %weeklyHits) {
  my $cgiPointer = $weeklyCGI{$ymd};
  my $cgiCount = 0;
  foreach my $cgiName (keys %$cgiPointer) {
    ++$cgiCount;
  }
  my $count = 0;
  printf "%s %4d", $ymd, $cgiCount;
  foreach my $cgiName (sort {$cgiPointer->{$b} <=> $cgiPointer->{$a}} keys %$cgiPointer) {
    printf " %s (%d)", $cgiName, $cgiPointer->{$cgiName};
    ++$count;
    last if ($count > 2);
  }
  printf "\n";
}
printf "# weekly count of offending CGIs top 3 each week(hogExit count)\n###\n";

__END__

  open (FH, "zgrep -w hitCount $file | cut -f 1|") or die "can not zgrep $file";
  while (my $count = <FH>) {
    chomp $count;
    if (($count + 0) > 0) {
    $totalHits += $count + 0;
    $weeklyHits{$newDateStamp} += $count + 0;
    printf STDERR "# %d %s %d %s\n", $fileCount, $file, $totalHits, $dateStamp if (0 == ($fileCount % 10));
    my $getData = 0;
    open (GD, "zgrep '/getData/' $file | cut -f 1|") or die "can not zgrep getData $file";
    while (my $line = <GD>) {
      chomp $line;
      $getData += $line + 0;
    }
    close (GD);
    if ($getData > 0) {
      $weeklyGetData{$newDateStamp} += $getData;
    }
# 2974    /getData/track
# 450     /list/ucscGenomes
    my $listCount = 0;
    open (GD, "zgrep '/list/' $file | cut -f 1|") or die "can not zgrep list $file";
    while (my $line = <GD>) {
      chomp $line;
      $listCount += $line + 0;
    }
    close (GD);
    if ($listCount > 0) {
      $weeklyList{$newDateStamp} += $listCount;
    }

    if (! exists($weeklyIP{$newDateStamp})) {
       my %h;
       $weeklyIP{$newDateStamp} = \%h;
    }
    my $ipPointer = $weeklyIP{$newDateStamp};
    open (IP, "zgrep '^ipAddr' $file | cut -f 2,3|") or die "can not zgrep ipAddr $file";
    while (my $line = <IP>) {
      chomp $line;
      my ($ipHits, $ip) = split('\s+', $line);
      $ipPointer->{$ip} += $ipHits;
    }
    close (IP);
    }	#	if (($count + 0) > 0) {
  }
  close (FH);
}

printf "#    week      total    endpoint function\n";
printf "#  ending\thits\t/getData/ /list/  unique IPs\n";
foreach my $week (sort keys %weeklyHits) {
  my $getData = 0;
  $getData = $weeklyGetData{$week} if (exists($weeklyGetData{$week}));
  my $listCount = 0;
  $listCount = $weeklyList{$week} if (exists($weeklyList{$week}));
  my $uniqueIp = 0;
  my $ipPointer = $weeklyIP{$week};
  foreach my $ip (keys %$ipPointer) {
     $uniqueIp += 1;
  }
  printf "%s\t%7d\t%7d\t%7d\t%7d\n", $week, $weeklyHits{$week}, $getData, $listCount, $uniqueIp;
}

exit 0;
__END__

hitCount

# these 'daily' variables are actually 'weekly'

my %dailyBandwidth;	# key is yyyymmdd value is sum of bandwidth
my %dailyBotBandwidth;	# key is yyyymmdd value is sum of bot bandwidth
my %dailyHits;	# key is yyyymmdd value is daily hit count
my %dailyBotHits;	# key is yyyymmdd value is daily bot hit count
my %dailyCgiBandwidth;	# key is yyyymmdd value is daily CGI bandwidth
my %dailyCgiHits;	# key is yyyymmdd value is daily CGI hit count
my %dailyBotCgiBandwidth;	# key is yyyymmdd value is CGI bot bandwidth
my %dailyBotCgiHits;	# key is yyyymmdd value is CGI bot hits
my %weeklyHtmlHits;	# key is yyyymmdd value is hash pointer with
                       # a key of URI for html request (non-CGI), value is count
my %weeklyHtmlBandwidth;	# key is yyyymmdd value is hash pointer with
                       # a key of URI for html request (non-CGI), value is sum
                       # of bandwidth

my $fileCount = 0;

foreach my $file (@fileList) {
  ++$fileCount;
  printf STDERR "%d %s\n", $fileCount, $file if (0 == ($fileCount % 500));
  my $dateStamp = $file;
  my $fileDateStamp = $dateStamp;
  if ($file =~ m/access_log.20/) {
    $dateStamp =~ s/.*access_log.//;
    $dateStamp =~ s/.txt//;
    $fileDateStamp =~ s/.txt//;
  } else {
    warn "# no date in file name $file\n";
    next;
  }
  # get the date stamp up to the next Sunday to normalize dates
  # to get everything in one week into the same dateStamp
  my %jd;
  $jd{'YEAR'} = substr($dateStamp, 0, 4);
  $jd{'MONTH'} = substr($dateStamp, 4, 2);
  $jd{'DAY'} = substr($dateStamp, 6, 2);
  $jd{'HOUR'} = 12;
  $jd{'MINUTE'} = 0;
  $jd{'SECOND'} = 0;
  &JulDate(\%jd);
  &CalDate(\%jd);
#  printf STDERR "# %.6f\t%d\t%d\t%04d-%02d-%02d\n", $jd{'J_DATE'}, $jd{'WEEKDAY'}, $jd{'DAY_OF_YEAR'}, $jd{'YEAR'}, $jd{'MONTH'}, $jd{'DAY'};
  $jd{'J_DATE'} += 7 - $jd{'WEEKDAY'};
  &CalDate(\%jd);
#  printf STDERR "# %.6f\t%d\t%d\t%04d-%02d-%02d\n", $jd{'J_DATE'}, $jd{'WEEKDAY'}, $jd{'DAY_OF_YEAR'}, $jd{'YEAR'}, $jd{'MONTH'}, $jd{'DAY'};
  my $newDateStamp = sprintf("%04d-%02d-%02d", $jd{'YEAR'}, $jd{'MONTH'}, $jd{'DAY'});
  printf STDERR "# %s becomes %s\t%s\n", $dateStamp, $newDateStamp, $file;
  $dateStamp = sprintf("%04d-%02d-%02d", $jd{'YEAR'}, $jd{'MONTH'}, $jd{'DAY'});
#	WEEKDAY	integer range (0..6)
#	DAY_OF_YEAR	integer range (1..366)
#	J_DATE	float range (0 to the limit of perl installation)
##  open (FH, "egrep \"Everybody|All Bots\" $file | sed -e 's#.txt: *Everybody *#\t#; s#.txt: *All Bots *#\t#;' | egrep -v \" 0% bot hits| 0% bot bandwidth\" | sed -e 's#.*access_log.##;'|") or die "can not egrep $file";
# head -5 botScan/RR/2019/hgw1/access_log.20190707.txt
# ---------------------------Bandwidth-------Hits---robot-measures----
#                 Everybody    546163M    7553362     4 % bot hits
#                  All Bots     27273M     357034     4 % bot bandwidth
#              CGI Everyone    408231M    2937330     4 % bot cgi hits
#                   BotsCgi     25345M     333308     4 % bot cgi bandwidth

  my $htmlFileProfile = "${fileDateStamp}.html.profile";
  my $hitPointer;
  my $bandWidthPointer;
  if (exists($weeklyHtmlHits{$dateStamp})) {
     $hitPointer = $weeklyHtmlHits{$dateStamp};
     $bandWidthPointer = $weeklyHtmlBandwidth{$dateStamp};
  } else {
     my %h;
     $weeklyHtmlHits{$dateStamp} = \%h;
     $hitPointer = $weeklyHtmlHits{$dateStamp};
     my %b;
     $weeklyHtmlBandwidth{$dateStamp} = \%b;
     $bandWidthPointer = $weeklyHtmlBandwidth{$dateStamp};
  }

  open (HF, "<$htmlFileProfile") or die "can not open $htmlFileProfile";
  while (my $line = <HF>) {
    chomp $line;
    my ($hits, $bandWidth, $URI) = split('\t', $line);
    $hitPointer->{$URI} += $hits;
    $bandWidthPointer->{$URI} += $bandWidth;
  }
  close (HF);

  open (FH, "head -5 $file | sed -e 's#^ *##;'|") or die "can not head -5 $file";
  while (my $line = <FH>) {
    next if ($line =~ m/^------/);
    chomp $line;
    my @a = split('\s+', $line);
    $a[1] =~ s/M//;
    $a[2] =~ s/M//;
#    printf STDERR "# %s\n", $line;
    if ($line =~ m/ bot hits/) {
#       printf "%s\t%s\t%s\t%s\tEverybody\n", $dateStamp, $a[1], $a[2], $a[3];
       $dailyBandwidth{$dateStamp} += $a[1];
       $dailyHits{$dateStamp} += $a[2];
    } elsif ($line =~ m/ bot bandwidth/) {
#       printf "%s\t%s\t%s\t%s\tall bots\n", $dateStamp, $a[2], $a[3], $a[4];
       $dailyBotBandwidth{$dateStamp} += $a[2];
       $dailyBotHits{$dateStamp} += $a[3];
    } elsif ($line =~ m/ bot cgi hits/) {
#       printf "%s\t%s\t%s\t%s\tCGI Everybody\n", $dateStamp, $a[2], $a[3], $a[4];
       $dailyCgiBandwidth{$dateStamp} += $a[2];
       $dailyCgiHits{$dateStamp} += $a[3];
    } elsif ($line =~ m/ bot cgi bandwidth/) {
#       printf "%s\t%s\t%s\t%s\tCGI all bots\n", $dateStamp, $a[1], $a[2], $a[3];
       $dailyBotCgiBandwidth{$dateStamp} += $a[1];
       $dailyBotCgiHits{$dateStamp} += $a[2];
    }
  }
  close (FH);
}

open (BW, ">bandWidth.tsv") or die "can not write to bandWidth.tsv";
open (HC, ">hitCount.tsv") or die "can not write to hitCount.tsv";

foreach my $dateStamp (sort keys %dailyBandwidth) {
  my $hitPointer = $weeklyHtmlHits{$dateStamp};
  my $bandWidthPointer = $weeklyHtmlBandwidth{$dateStamp};
  my $nonCGIFile = "nonCGI/hitsBandwidth.$dateStamp.tsv";
  open (HT, ">$nonCGIFile") or die "can not write to $nonCGIFile";
  foreach my $URI (sort {$bandWidthPointer->{$b} <=> $bandWidthPointer->{$a}} keys %$hitPointer) {
    printf HT "%s\t%d\t%d\t%s\n", $dateStamp, $hitPointer->{$URI}, $bandWidthPointer->{$URI}, $URI;
  }
  close (HT);
  printf BW "%s\t%d\n", $dateStamp, $dailyBandwidth{$dateStamp};
  printf HC "%s\t%d\n", $dateStamp, $dailyHits{$dateStamp};
  if (exists($dailyBotBandwidth{$dateStamp})) {
     if ($dailyBandwidth{$dateStamp} > 0) {
       printf "%s\t%d\t%d\t%d\t%d %%", $dateStamp, $dailyBandwidth{$dateStamp}, $dailyBotBandwidth{$dateStamp}, $dailyBandwidth{$dateStamp}-$dailyBotBandwidth{$dateStamp}, 100.0 * $dailyBotBandwidth{$dateStamp} / $dailyBandwidth{$dateStamp};
       if (exists($dailyBotHits{$dateStamp})) {
          if ($dailyHits{$dateStamp} > 0) {
             printf "\t%d\t%d\t%d\t%d %%", $dailyHits{$dateStamp}, $dailyBotHits{$dateStamp}, $dailyHits{$dateStamp} - $dailyBotHits{$dateStamp}, 100.0 * $dailyBotHits{$dateStamp} / $dailyHits{$dateStamp};
          }
       }
     }
  if (exists($dailyBotCgiBandwidth{$dateStamp})) {
     if ($dailyCgiBandwidth{$dateStamp} > 0) {
       printf "\t%d\t%d\t%d\t%d %%", $dailyCgiBandwidth{$dateStamp}, $dailyBotCgiBandwidth{$dateStamp}, $dailyCgiBandwidth{$dateStamp}-$dailyBotCgiBandwidth{$dateStamp}, 100.0 * $dailyBotCgiBandwidth{$dateStamp} / $dailyCgiBandwidth{$dateStamp};
       if (exists($dailyBotCgiHits{$dateStamp})) {
          if ($dailyCgiHits{$dateStamp} > 0) {
             printf "\t%d\t%d\t%d\t%d %%", $dailyCgiHits{$dateStamp}, $dailyBotCgiHits{$dateStamp}, $dailyCgiHits{$dateStamp} - $dailyBotCgiHits{$dateStamp}, 100.0 * $dailyBotCgiHits{$dateStamp} / $dailyCgiHits{$dateStamp};
          }
       }
     }
  }
  }
  printf "\n";
}

close (BW);
close (HC);


__END__
#                 Everybody     10776M     107569     7% bot hits
#                  All Bots       126M       7838     1% bot bandwidth

# open (FH, "find ./botScan -type f | grep \".txt\$\" | xargs egrep \"Everybody|All Bots\" | sed -e 's#.txt: *Everybody *#\t#; s#.txt: *All Bots *#\t#;' | egrep -v \" 0% bot hits| 0% bot bandwidth\" | sed -e 's#.*access_log.##;' | sort |") or die "can not find botScan egrep . . .";
