"""Where the server finds its own data and the host's game data.

``server/data/`` ships with this repository: rules, map catalogue, rosters.
The game data is extracted by each host from their own Naval Action install
(``tools/prepare.py``) and is never part of this repository. It defaults to
``server/gamedata/`` and can be moved with ``PROMOD_GAMEDATA`` or
``server.cfg`` (``[paths] gamedata``).
"""
from __future__ import annotations

import os
from pathlib import Path

SERVER = Path(__file__).resolve().parents[1]
DATA = SERVER / 'data'
GAME = Path(os.environ.get('PROMOD_GAMEDATA') or SERVER / 'gamedata')


def configure(gamedata: str | Path | None) -> None:
    global GAME
    if gamedata:
        GAME = Path(gamedata).expanduser().resolve()


RULESET: Path | None = None  # the ruleset's folder (ruleset.py); its rule files replace data/'s


def use_ruleset(folder: Path | None) -> None:
    global RULESET
    RULESET = folder


def rule(name: str) -> Path:
    """A rule file: the ruleset's own copy when it has one, else data/'s."""
    if RULESET is not None and (RULESET / name).is_file():
        return RULESET / name
    return DATA / name


def game(name: str) -> Path:
    """A path inside the host's extracted game data."""
    return GAME / name


def modules_catalogue() -> Path:
    """The battle item catalogue (one module per line)."""
    return game('extracted/items/modules.txt')
