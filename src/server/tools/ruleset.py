#!/usr/bin/env python3
"""rulesets/official.json: the hash and values of every shipped ruleset.

  python3 tools/ruleset.py --write   regenerate it after changing a ruleset or a rule file in data/
  python3 tools/ruleset.py --check   exit 1 if it is out of date (test_all.sh runs this)

The master copies this file to decide which servers run an official ruleset.
"""
import argparse
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from promod_server import ruleset  # noqa: E402


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument('--write', action='store_true')
    group.add_argument('--check', action='store_true')
    args = parser.parse_args()
    path = ruleset.ROOT / ruleset.OFFICIAL
    text = ruleset.official_text()
    if args.write:
        path.write_text(text, encoding='utf-8')
        print(f'{path}: {", ".join(ruleset.available())}')
        return 0
    try:
        current = path.read_text(encoding='utf-8')
    except OSError:
        current = ''
    if current != text:
        print(f'{path} is out of date: run python3 tools/ruleset.py --write', file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
