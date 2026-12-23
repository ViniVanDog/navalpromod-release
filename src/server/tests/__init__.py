"""Shared test helpers.

Tests that read the game's extracted data (tools/prepare.py) skip with a
reason when it is absent, so the rest of the suite runs anywhere, CI included.
"""
import unittest

from promod_server import paths

HAS_GAMEDATA = paths.game('extracted/economy/item_templates.json').exists()
requires_gamedata = unittest.skipUnless(HAS_GAMEDATA, 'requires game data (PROMOD_GAMEDATA)')


def rules_without_minimum():
    """The shipped rules for made-up fleets, which total less than Coastal's
    minimum (tests.test_draft has its own test)."""
    from promod_server.drafting import load_rules
    rules = load_rules()
    for spec in rules['sets'].values():
        spec.pop('brSpread', None)
    return rules
