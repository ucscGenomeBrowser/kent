#!/usr/bin/env python3
"""Unit tests for mavemdLib.py: which calibration's call is shown."""

import os
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
import mavemdLib as lib          # noqa: E402


def call(urn, outcome, ruo=False, primary=False, investigator=False, superseded=False):
    return {'urn': urn, 'title': urn, 'primary': primary, 'investigator': investigator,
            'ruo': ruo, 'superseded': superseded, 'funcClass': 'abnormal',
            'acmgOutcome': outcome, 'acmgCriterion': '', 'acmgStrength': '', 'odds': ''}


class TestPickDisplayCall(unittest.TestCase):
    def testSupersededLosesEvenWhenStronger(self):
        # Both research use only, as for ExCALIBR and its replacement: the old one's
        # stronger code must not win on strength.
        old = call('old', 'PS3_very_strong', ruo=True, superseded=True)
        new = call('new', 'PS3_supporting', ruo=True)
        chosen, _ = lib.pickDisplayCall([old, new], 'Investigator-provided', True)
        self.assertEqual(chosen['urn'], 'new')

    def testSupersededDoesNotOutrankALiveResearchUseOnlyOne(self):
        # A superseded calibration that is not research use only (the IGVF controls) would
        # otherwise sit in a better tier than the live research-use-only one.
        old = call('igvfOld', 'BS3', superseded=True)
        new = call('excalibr', 'PS3_moderate', ruo=True)
        chosen, _ = lib.pickDisplayCall([old, new], None)
        self.assertEqual(chosen['urn'], 'excalibr')

    def testOnlySupersededMeansNoCall(self):
        chosen, source = lib.pickDisplayCall([call('old', 'PS3', superseded=True)], None)
        self.assertIsNone(chosen)
        self.assertEqual(source, 'none')

    def testPrimaryStillWins(self):
        chosen, source = lib.pickDisplayCall(
            [call('p', 'BS3_supporting', primary=True), call('x', 'PS3', ruo=True)], 'p')
        self.assertEqual(chosen['urn'], 'p')
        self.assertEqual(source, 'MaveDB primary calibration')


if __name__ == '__main__':
    unittest.main()
