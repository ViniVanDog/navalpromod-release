"""The mixes of rates a team grows by are written twice: in the lobby
(draft.cpp, kSteps, for format.autoGrow) and in the client's Offline / LAN
page (LocalRules.cs, Steps). A size must mean the same ships in both."""
from __future__ import annotations
from pathlib import Path
import re
import unittest

SRC = Path(__file__).resolve().parents[2]


def table(path: str, start: str) -> dict[str, list[int]]:
    text = (SRC / path).read_text(encoding='utf-8').split(start, 1)[1].split('};', 1)[0]
    return {name: [int(rate) for rate in steps.split(',')]
            for name, steps in re.findall(r'"(\w+)",\s*(?:new\[\]\s*)?\{([\d,\s]+)\}', text)}


class GrowthTable(unittest.TestCase):
    def test_the_lobby_and_the_client_grow_a_team_alike(self):
        lobby = table('server/lobby/draft.cpp', 'kSteps{')
        client = table('client/loader/LocalRules.cs', 'int[]> Steps =')
        self.assertEqual(set(lobby), {'line', 'frigates', 'coastal'})
        self.assertEqual(lobby, client)
        for name, steps in lobby.items():
            self.assertEqual(len(steps), 13, name)


if __name__ == '__main__':
    unittest.main()
