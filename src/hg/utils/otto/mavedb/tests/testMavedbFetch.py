#!/usr/bin/env python3
"""Unit tests of the catalogue rules in mavedbFetch.py (no network)."""

import os
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
import mavedbFetch as mf   # noqa: E402


def sequenceTarget(organism):
    return {'targetSequence': {'sequenceType': 'protein', 'sequence': 'MA',
                               'taxonomy': {'organismName': organism}}}


def accessionTarget(accession, assembly=None):
    return {'targetAccession': {'accession': accession, 'assembly': assembly}}


class HumanTargets(unittest.TestCase):

    def testSequenceTargets(self):
        self.assertTrue(mf.isHumanTarget(sequenceTarget('Homo sapiens')))
        self.assertFalse(mf.isHumanTarget(sequenceTarget('artificial sequences')))
        self.assertFalse(mf.isHumanTarget(sequenceTarget('Saccharomyces cerevisiae')))

    def testAccessionTargets(self):
        """Accession targets carry no organism; the search's organism filter drops them."""
        for acc in ('NC_000017.11', 'NM_007294.3', 'NP_000537.3', 'ENST00000460680.6',
                    'ENSG00000141510'):
            self.assertTrue(mf.isHumanTarget(accessionTarget(acc)), acc)
        self.assertTrue(mf.isHumanTarget(accessionTarget('chr17', 'GRCh38')))
        self.assertFalse(mf.isHumanTarget(accessionTarget('NC_001133.9')))   # yeast chrI

    def testAnyTargetCounts(self):
        sets = [{'urn': 'b', 'targetGenes': [sequenceTarget('Mus musculus'),
                                             accessionTarget('NM_1.1')]},
                {'urn': 'a', 'targetGenes': [sequenceTarget('Mus musculus')]}]
        self.assertEqual([s['urn'] for s in mf.humanScoreSets(sets)], ['b'])


class Fingerprints(unittest.TestCase):

    def testRoundTrip(self):
        s = {'urn': 'urn:mavedb:1-a-1', 'modificationDate': '2026-01-02', 'numVariants': 7,
             'experiment': {'modificationDate': '2025-12-01'}}
        fp = mf.fingerprint(s)
        with tempfile.TemporaryDirectory(dir=os.environ.get('TMPDIR', '/data/tmp')) as d:
            path = os.path.join(d, 'fetched.tsv')
            mf.writeFingerprints(path, {s['urn']: fp})
            self.assertEqual(mf.readFingerprints(path), {s['urn']: fp})
        self.assertEqual(mf.readFingerprints('/nonexistent/fetched.tsv'), {})


class FailureRate(unittest.TestCase):

    def testRepeatFailuresNotCounted(self):
        # a quiet month: only last month's failure is retried, and fails again
        self.assertIsNone(mf.tooManyFailures({'x'}, {'x'}, {'x'}))
        # a newly failing score set among a few tried is reported
        self.assertIsNotNone(mf.tooManyFailures({'x', 'y'}, {'x', 'y', 'z'}, {'x'}))
        # one new failure in a full download of 1,287 is not
        tried = {str(i) for i in range(1287)}
        self.assertIsNone(mf.tooManyFailures({'1'}, tried, set()))
        self.assertIsNotNone(mf.tooManyFailures({str(i) for i in range(65)}, tried, set()))


class Downloads(unittest.TestCase):
    """A download is only cached when it is what it claims to be."""

    class FakeApi(object):
        def __init__(self, body):
            self.body = body

        def request(self, url, data=None, delay=0, timeout=0):
            return self.body

    def fetch(self, body, expected):
        with tempfile.TemporaryDirectory(dir=os.environ.get('TMPDIR', '/data/tmp')) as d:
            path = os.path.join(d, 'x.csv')
            mf.fetchVariants(self.FakeApi(body), 'urn:mavedb:1-a-1', path, expected)
            return open(path, 'rb').read()

    def testVariantRowCount(self):
        body = b'accession,score\nurn:mavedb:1-a-1#1,0.1\nurn:mavedb:1-a-1#2,0.2\n'
        self.assertEqual(self.fetch(body, 2), body)
        with self.assertRaises(mf.FetchError):
            self.fetch(body, 3)
        with self.assertRaises(mf.FetchError):
            self.fetch(b'<html>busy</html>', None)

    def testRecordMustBeJson(self):
        with tempfile.TemporaryDirectory(dir=os.environ.get('TMPDIR', '/data/tmp')) as d:
            path = os.path.join(d, 'r.json')
            with self.assertRaises(mf.FetchError):
                mf.fetchScoreSetRecord(self.FakeApi(b'<html>'), 'urn:mavedb:1-a-1', path)
            self.assertFalse(os.path.exists(path))


class MappedTermsGuard(unittest.TestCase):
    """A download that has lost MaveDB's mapped terms must not replace a cached copy that
    had them (December 2026, about 170 score sets)."""

    URNS = ['urn:mavedb:%08d-a-1' % i for i in range(1, 31)]

    class FakeApi(object):
        """The whole API for a few score sets; those in blank have no mapped terms."""
        def __init__(self, urns, modDate, blank=(), rows=20):
            self.urns, self.modDate, self.blank, self.rows = urns, modDate, set(blank), rows
            self.log = open(os.devnull, 'w')

        def json(self, url, data=None, delay=0):
            if url.endswith('/api/version'):
                return {'version': '1'}
            sets = [{'urn': u, 'modificationDate': self.modDate, 'numVariants': self.rows,
                     'targetGenes': [sequenceTarget('Homo sapiens')]} for u in self.urns]
            return {'numScoreSets': len(sets),
                    'scoreSets': sets[data['offset']:data['offset'] + data['limit']]}

        def request(self, url, data=None, delay=0, timeout=0):
            urn = mf.urllib.parse.unquote(url.split('/score-sets/')[1].split('/')[0])
            if '/variants/' not in url:
                return b'{}'
            p = 'NA' if urn in self.blank else 'NP_1.1:p.Met1Val'
            lines = ['accession,mavedb.post_mapped_hgvs_g,mavedb.post_mapped_hgvs_c,'
                     'mavedb.post_mapped_hgvs_p']
            lines += ['%s#%d,NA,NA,%s' % (urn, i, p) for i in range(self.rows)]
            return ('\n'.join(lines) + '\n').encode()

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(dir=os.environ.get('TMPDIR', '/data/tmp'))
        self.realApi = mf.Api

    def tearDown(self):
        mf.Api = self.realApi
        self.tmp.cleanup()

    def run_(self, modDate, blank=(), rows=20, urns=None):
        api = self.FakeApi(urns or self.URNS, modDate, blank, rows)
        mf.Api = lambda log=None: api
        try:
            return mf.fetch(self.tmp.name, log=api.log)
        finally:
            api.log.close()

    def cached(self, urn):
        with open(os.path.join(self.tmp.name, 'variants', mf.fileStem(urn) + '.csv')) as fh:
            return fh.read()

    def testBlankCopyRefusedAndAskedForAgain(self):
        urn = self.URNS[0]
        self.run_('2026-11-01')
        good = self.cached(urn)
        self.assertEqual(self.run_('2026-12-03', blank=[urn])['failed'], [urn])
        self.assertEqual(self.cached(urn), good)
        # filled in later, with nothing changed in the catalogue
        self.assertEqual(self.run_('2026-12-03')['fetched'], [urn])

    def testManyBlankStopOneRunThenKeepTheCachedCopies(self):
        self.run_('2026-11-01')
        with self.assertRaises(mf.FetchError):
            self.run_('2026-12-03', blank=self.URNS[:10])
        # still blank a week later: known failures no longer stop the run
        self.assertEqual(self.run_('2026-12-03', blank=self.URNS[:10])['failed'],
                         self.URNS[:10])
        self.assertIn('NP_1.1', self.cached(self.URNS[0]))

    def testNewScoreSetWithoutTermsIsWritten(self):
        self.assertEqual(self.run_('2026-11-01', blank=self.URNS[:1])['failedNew'], [])
        self.assertNotIn('NP_1.1', self.cached(self.URNS[0]))

    def testFewStrayTermsAreNotJudged(self):
        urn = self.URNS[0]
        few = mf.MIN_MAPPED_TERMS - 1
        self.run_('2026-11-01', rows=few, urns=[urn])
        self.assertEqual(self.run_('2026-12-03', blank=[urn], rows=few, urns=[urn])['failed'],
                         [])


if __name__ == '__main__':
    unittest.main()
