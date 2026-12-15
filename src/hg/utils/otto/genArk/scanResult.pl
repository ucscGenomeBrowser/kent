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
my @topDirs = ("./RR", "./asiaNode", "./euroNode");
open (FH, "-|", "find", @topDirs, "-type", "f") or die "can not run find";
while (my $line = <FH>) {
  chomp $line;
  next if ($line !~ m/error_log/);
  $line =~ s#^\./##;
  next if (! -s "$line");
  push @fileList, $line;
#   printf STDERR "# %s\n", $line;
}
close (FH) or die "find failed (exit " . ($? >> 8) . "), run from the hogExit work directory?\n";
die "no error_log files found under @topDirs\n" if (0 == scalar(@fileList));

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


  open (FH, "-|", "grep", "hogExit", $file) or die "can not grep $file";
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
  # grep exit 1 is "no hogExit lines", which is normal; 2 or more is an error
  close (FH) or (($? >> 8) == 1) or die "grep failed on $file (exit " . ($? >> 8) . ")\n";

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
