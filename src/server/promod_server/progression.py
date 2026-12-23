"""Cosmetic Promod careers, using the open world's rank ladder and XP rules."""
from __future__ import annotations

from .game.battle_results import rewards

COUNTERS = ('rounds', 'wins', 'losses', 'draws', 'kills', 'shipsLost', 'hullDamage')


def rank_profile(ranks, xp):
    rank = max(i for i, row in enumerate(ranks) if xp >= int(row['XP']))
    threshold = int(ranks[rank]['XP'])
    following = int(ranks[rank + 1]['XP']) if rank + 1 < len(ranks) else None
    return dict(rank=rank, title=ranks[rank]['Name'], xp=xp, rankXP=threshold,
                nextRankXP=following, xpToNext=max(0, following - xp) if following is not None else 0,
                progress=(xp - threshold) / (following - threshold) if following is not None else 1,
                maxRank=following is None)


def career_awards(result, identities):
    """Combine result-only archived rows by career; count the outcome once."""
    awards, stats, teams = {}, {}, {}
    for index, row in enumerate(result.ships):
        key = identities.get(row.name)
        if key is None:
            continue
        awards[key] = awards.get(key, 0) + rewards(result, row)[1]
        total = stats.setdefault(key, dict.fromkeys(COUNTERS, 0))
        teams.setdefault(key, set()).add(row.team)
        total['kills'] += row.kills
        total['shipsLost'] += int(row.lost)
        total['hullDamage'] += sum(enemy.damage_from.get(index, 0)
                                   for enemy in result.ships if enemy.team != row.team)
    for key, total in stats.items():
        if len(teams[key]) != 1:
            raise ValueError('one career cannot fight on both teams in a round')
        total['rounds'] = 1
        total['draws' if result.win_team < 0 else
              'wins' if result.win_team in teams[key] else 'losses'] = 1
    return awards, stats
