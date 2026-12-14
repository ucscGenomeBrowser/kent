#!/usr/bin/env perl

# ncbiRefSeqArchive.pl - archive one ncbiRefSeq build (the files the
#   doNcbiRefSeq.pl assembly hub path makes) under its NCBI release name,
#   with an md5sum.txt and a hub.txt so the archived release can be
#   displayed as a track hub on the same assembly.
#
# Shared by:
#   - curated hubs with a goldenPath layout (hs1): called from doLoad.bash
#     in -mode=link, the archive entries are symlinks into the build
#     directory, which is kept, as with the native goldenPath/archive
#   - GenArk assembly hubs (planned): -mode=copy, called before a rebuild
#     overwrites trackData/ncbiRefSeq/ in place

use strict;
use warnings;
use Getopt::Long;
use File::Basename;
use File::Copy;
use File::Path qw(make_path remove_tree);
use Digest::MD5;
use Cwd qw(abs_path getcwd);

sub usage {
  my ($exitCode) = @_;
  print STDERR <<_EOF_;
usage: ncbiRefSeqArchive.pl -db=<name> -archiveDir=<dir> [options]
options:
  -db=<name>          file name prefix of the build files (hs1, or asmId)
  -genome=<name>      'genome' line in hub.txt (default: -db), for GenArk
                      the bare accession (GCF_000001405.40)
  -buildDir=<dir>     the ncbiRefSeq build directory (default: cwd)
  -archiveDir=<dir>   parent directory, the archive goes in
                      <archiveDir>/<release>/
  -metaDir=<dir>      optional parent directory for the real md5sum.txt
                      and hub.txt (<metaDir>/<release>/), symlinked into
                      the archive; default: written in the archive itself
  -mode=link|copy     link: symlinks into buildDir (default)
                      copy: copies, for a buildDir that will be rebuilt
                      in place; skipped when <release> is already archived
  -release=<string>   release name (default: from the build's
                      ncbiRefSeqVersion.txt, reduced as doLoad does)
_EOF_
  exit $exitCode;
}

my ($db, $genome, $buildDir, $archiveTop, $metaTop, $release);
my $mode = "link";
GetOptions("db=s" => \$db, "genome=s" => \$genome,
  "buildDir=s" => \$buildDir, "archiveDir=s" => \$archiveTop,
  "metaDir=s" => \$metaTop, "mode=s" => \$mode, "release=s" => \$release)
  or usage(255);
usage(255) if (!defined($db) || !defined($archiveTop));
usage(255) if ($mode ne "link" && $mode ne "copy");
$genome = $db if (!defined($genome));
$buildDir = getcwd() if (!defined($buildDir));
$buildDir = abs_path($buildDir);

#########################################################################
# the release string, the same reduction doNcbiRefSeq.pl doLoad applies
sub releaseFromVersionFile {
  my $versionFile = "$buildDir/$db.ncbiRefSeqVersion.txt";
  $versionFile = "$buildDir/process/ncbiRefSeqVersion.txt" if (! -s $versionFile);
  die "ERROR: no ncbiRefSeqVersion.txt in $buildDir\n" if (! -s $versionFile);
  open(my $fh, "<", $versionFile) or die "can not read $versionFile: $!";
  my $verString = <$fh>;
  close($fh);
  chomp $verString;
  $verString =~ s/.*elease //;
  if ($verString =~ m/(GC[AF]_\S+)/) {
    $verString = $1;
  } else {
    $verString =~ s/^[^0-9]*//;
    $verString =~ s/ .*//;
  }
  die "ERROR: empty release string from $versionFile\n" if (length($verString) < 1);
  return $verString;
}

$release = releaseFromVersionFile() if (!defined($release) || length($release) < 1);

#########################################################################
# archive name => source file in buildDir.  The first existing candidate
# is used; the later candidates are the names older builds used.
my @archiveList;   # list of [archiveName, sourcePath]

sub addFile {
  my ($archiveName, @candidates) = @_;
  foreach my $candidate (@candidates) {
    my $path = "$buildDir/$candidate";
    if (-s $path) {
      push @archiveList, [$archiveName, $path];
      return 1;
    }
  }
  return 0;
}

my @trackNames = qw( ncbiRefSeq ncbiRefSeqCurated ncbiRefSeqSelectCurated
  ncbiRefSeqHgmd ncbiRefSeqPredicted ncbiRefSeqOther );
my %haveTrack;
foreach my $trackName (@trackNames) {
  $haveTrack{$trackName} = addFile("$db.$trackName.bb", "$db.$trackName.bb");
  addFile("$db.$trackName.ix", "$db.$trackName.ix");
  addFile("$db.$trackName.ixx", "$db.$trackName.ixx");
}
die "ERROR: no $db.ncbiRefSeq.bb in $buildDir\n" if (!$haveTrack{"ncbiRefSeq"});

$haveTrack{"ncbiRefSeqPsl"} = addFile("$db.ncbiRefSeqPsl.bb",
  "$db.ncbiRefSeqPsl.bb", "$db.bigPsl.bb");
$haveTrack{"ncbiRefSeqGenomicDiff"} = addFile("$db.ncbiRefSeqGenomicDiff.bb",
  "$db.ncbiRefSeqGenomicDiff.bb", "ncbiRefSeqGenomicDiff.bb");
addFile("$db.ncbiRefSeqVersion.txt", "$db.ncbiRefSeqVersion.txt",
  "process/ncbiRefSeqVersion.txt");

# the GTF keeps its dated build name, the latest one when several exist
my @gtfFiles = sort glob("$buildDir/$db.*.ncbiRefSeq.gtf.gz");
if (scalar(@gtfFiles) > 0) {
  my $gtfName = basename($gtfFiles[-1]);
  addFile($gtfName, $gtfName);
}

#########################################################################
# where everything goes
my $archiveDir = "$archiveTop/$release";
my $metaDir = defined($metaTop) ? "$metaTop/$release" : "";

if ($mode eq "copy" && -d $archiveDir) {
  print STDERR "# ncbiRefSeqArchive: $archiveDir exists, release $release already archived\n";
  exit 0;
}

# copy mode builds under a .partial name, renamed into place only when
# complete, so a failure never leaves a half-made archive that would
# then be skipped as 'already archived'
my $workDir = ($mode eq "copy") ? "$archiveDir.partial" : $archiveDir;
remove_tree($workDir) if ($mode eq "copy" && -d $workDir);
make_path($workDir);
make_path($metaDir) if (length($metaDir));

foreach my $entry (@archiveList) {
  my ($archiveName, $sourcePath) = @$entry;
  my $dest = "$workDir/$archiveName";
  unlink($dest) if (-e $dest || -l $dest);
  if ($mode eq "link") {
    symlink($sourcePath, $dest) or die "can not symlink $dest -> $sourcePath: $!";
  } else {
    copy($sourcePath, $dest) or die "can not copy $sourcePath to $dest: $!";
  }
}

#########################################################################
# md5sum.txt and hub.txt: real files in metaDir when given, symlinked
# into the archive, otherwise written in the archive directly
sub placeFile {
  my ($fileName, $content) = @_;
  my $realPath = length($metaDir) ? "$metaDir/$fileName" : "$workDir/$fileName";
  open(my $fh, ">", $realPath) or die "can not write $realPath: $!";
  print $fh $content;
  close($fh);
  if (length($metaDir)) {
    my $link = "$workDir/$fileName";
    unlink($link) if (-e $link || -l $link);
    symlink($realPath, $link) or die "can not symlink $link -> $realPath: $!";
  }
}

my $md5Text = "";
foreach my $entry (sort { $a->[0] cmp $b->[0] } @archiveList) {
  my $archiveName = $entry->[0];
  open(my $fh, "<", "$workDir/$archiveName") or die "can not read $workDir/$archiveName: $!";
  binmode($fh);
  $md5Text .= Digest::MD5->new->addfile($fh)->hexdigest . "  $archiveName\n";
  close($fh);
}
placeFile("md5sum.txt", $md5Text);

#########################################################################
# hub.txt, the stanzas follow the asmHubTrackDb.sh ncbiRefSeq composite,
# with paths relative to the hub.txt and no idXref (no database tables)
my $geneUrls = 'urls name2="https://www.ncbi.nlm.nih.gov/gene/?term=$$" geneName="https://www.ncbi.nlm.nih.gov/gene/$$" geneName2="https://www.ncbi.nlm.nih.gov/nuccore/$$"';
my $otherUrls = 'urls GeneID="https://www.ncbi.nlm.nih.gov/gene/$$" MIM="https://www.ncbi.nlm.nih.gov/omim/$$" HGNC="http://www.genenames.org/cgi-bin/gene_symbol_report?hgnc_id=$$" FlyBase="http://flybase.org/reports/$$" WormBase="http://www.wormbase.org/db/gene/gene?name=$$" RGD="https://rgd.mcw.edu/rgdweb/search/search.html?term=$$" SGD="https://www.yeastgenome.org/locus/$$" miRBase="http://www.mirbase.org/cgi-bin/mirna_entry.pl?acc=$$" ZFIN="https://zfin.org/$$" MGI="http://www.informatics.jax.org/marker/$$"';

my %geneLabels = (
  "ncbiRefSeq" => ["RefSeq All", "NCBI RefSeq genes, curated and predicted sets (NM_*, XM_*, NR_*, XR_*, NP_* or YP_*)"],
  "ncbiRefSeqCurated" => ["RefSeq Curated", "NCBI RefSeq genes, curated subset (NM_*, NR_*, NP_* or YP_*)"],
  "ncbiRefSeqSelectCurated" => ["RefSeq Select", "NCBI RefSeq/MANE Select: one representative transcript per protein-coding gene"],
  "ncbiRefSeqHgmd" => ["RefSeq HGMD", "NCBI RefSeq HGMD subset: transcripts with clinical variants in HGMD"],
  "ncbiRefSeqPredicted" => ["RefSeq Predicted", "NCBI RefSeq genes, predicted subset (XM_* or XR_*)"],
);

my $hubText = <<_EOF_;
hub ${genome}_ncbiRefSeq_${release}
shortLabel NCBI RefSeq $release
longLabel NCBI RefSeq gene annotations on $genome, archived release $release
useOneFile on
email genome-www\@soe.ucsc.edu

genome $genome

track refSeqComposite
compositeTrack on
shortLabel RefSeq $release
longLabel RefSeq gene predictions from NCBI, archived release $release
group genes
visibility pack
type bigBed
dragAndDrop subTracks
allButtonPair on
dataVersion $release

_EOF_

my $priority = 0;
foreach my $trackName (qw( ncbiRefSeq ncbiRefSeqCurated ncbiRefSeqSelectCurated ncbiRefSeqHgmd ncbiRefSeqPredicted )) {
  next if (!$haveTrack{$trackName});
  $priority += 1;
  my ($shortLabel, $longLabel) = @{$geneLabels{$trackName}};
  my $onOff = ($trackName eq "ncbiRefSeq" || $trackName eq "ncbiRefSeqCurated") ? "on" : "off";
  my $searchTrix = (-s "$workDir/$db.$trackName.ix") ? "\n    searchTrix $db.$trackName.ix" : "";
  $hubText .= <<_EOF_;
    track $trackName
    parent refSeqComposite $onOff
    color 12,12,120
    shortLabel $shortLabel
    longLabel $longLabel ($release)
    type bigGenePred
    $geneUrls
    labelFields name2,geneName,geneName2
    defaultLabelFields name2
    searchIndex name$searchTrix
    bigDataUrl $db.$trackName.bb
    baseColorUseCds given
    baseColorDefault genomicCodons
    priority $priority

_EOF_
}

if ($haveTrack{"ncbiRefSeqOther"}) {
  $priority += 1;
  my $searchTrix = (-s "$workDir/$db.ncbiRefSeqOther.ix") ? "\n    searchTrix $db.ncbiRefSeqOther.ix" : "";
  $hubText .= <<_EOF_;
    track ncbiRefSeqOther
    parent refSeqComposite off
    color 32,32,32
    shortLabel RefSeq Other
    longLabel NCBI RefSeq other annotations (not NM_*, NR_*, XM_*, XR_*, NP_* or YP_*) ($release)
    type bigBed 12 +
    labelFields name
    skipEmptyFields on
    $otherUrls
    searchIndex name$searchTrix
    bigDataUrl $db.ncbiRefSeqOther.bb
    priority $priority

_EOF_
}

if ($haveTrack{"ncbiRefSeqPsl"}) {
  $priority += 1;
  $hubText .= <<_EOF_;
    track ncbiRefSeqPsl
    parent refSeqComposite off
    shortLabel RefSeq Alignments
    longLabel RefSeq Alignments of RNAs ($release)
    type bigPsl
    searchIndex name
    bigDataUrl $db.ncbiRefSeqPsl.bb
    indelDoubleInsert on
    indelQueryInsert on
    showDiffBasesAllScales .
    showDiffBasesMaxZoom 10000.0
    showCdsMaxZoom 10000.0
    showCdsAllScales .
    baseColorDefault diffCodons
    pslSequence no
    baseColorUseSequence lfExtra
    baseColorUseCds table given
    color 0,0,0
    priority $priority

_EOF_
}

if ($haveTrack{"ncbiRefSeqGenomicDiff"}) {
  $priority += 1;
  $hubText .= <<_EOF_;
    track ncbiRefSeqGenomicDiff
    parent refSeqComposite off
    shortLabel RefSeq Diffs
    longLabel Differences between NCBI RefSeq Transcripts and the Reference Genome ($release)
    type bigBed 9 +
    itemRgb on
    skipEmptyFields on
    bigDataUrl $db.ncbiRefSeqGenomicDiff.bb
    priority $priority

_EOF_
}

placeFile("hub.txt", $hubText);

if ($mode eq "copy") {
  rename($workDir, $archiveDir) or die "can not rename $workDir to $archiveDir: $!";
}

printf STDERR "# ncbiRefSeqArchive: %d files %s into %s\n",
  scalar(@archiveList), ($mode eq "link") ? "linked" : "copied", $archiveDir;
exit 0;
