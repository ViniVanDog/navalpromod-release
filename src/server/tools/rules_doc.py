"""Fills the rule numbers in docs/players/Game rules.md and README.md from the files
the servers read, so the docs cannot drift from the game:

* data/draft_rules.json: battle sets, bans, pick order, phase times, guns,
  engagement countdown and mercy;
* data/class_rules.json: modules, books and officer perks per class;
* rulesets/match and rulesets/public: the format, clock and battle values;
* server.cfg.example: the host's defaults (players on the server).

In docs/hosts/Hosting a server.md it fills the ruleset tables' Match and
Public columns from the shipped rulesets; the keys, ranges and words for
each value are in REQUIRED_ROWS and OPTIONAL_ROWS below.

Each generated part sits between ``<!-- rules:NAME -->`` and
``<!-- /rules:NAME -->``; everything else in the files is written by hand.

    python3 tools/rules_doc.py           # rewrite the blocks
    python3 tools/rules_doc.py --check   # exit 1 if a block is out of date
"""
from __future__ import annotations

import argparse
import configparser
import json
import re
import sys
from pathlib import Path

SERVER = Path(__file__).resolve().parents[1]
# A server archive holds server/ beside docs/; the repository has src/server/.
TOP = SERVER.parent if (SERVER.parent / 'docs').is_dir() else SERVER.parent.parent
DOCS = [TOP / 'docs' / 'players' / 'Game rules.md', TOP / 'README.md', TOP / 'docs' / 'hosts' / 'Hosting a server.md']

SET_NAMES = {'line': 'Line', 'frigates': 'Frigates', 'coastal': 'Coastal'}
CLASS_NAMES = {'largest': 'Largest (the two biggest ships)', 'middle': 'Middle (the next two)',
               'smallest': 'Smallest (the fifth ship)'}
SAILING = {'nostalgia': 'NOSTALGIA (the game\'s retired sailing values)', 'legacy': 'the live game\'s sailing'}
CLASS_INDEX = {'largest': 0, 'middle': 1, 'smallest': 2}
# Names for draft_rules.json's excludedPresets; an excluded preset missing
# here stops the tool, so the page never names a ship wrongly.
PRESET_NAMES = {'Victory': 'the Victory (the Victory 1765 is offered)', 'BrigMR': 'the Mortar Brig',
                'Hercules': 'the Hercules', 'Surprise': 'the Surprise',
                'Pandora': 'the Pandora'}
COUNTS = (2, 2, 1)  # the 2-2-1 of every set (draft.py checks it)


def ordinal(n: int) -> str:
    return f'{n}{ {1: "st", 2: "nd", 3: "rd"}.get(n, "th")}'


def number(value) -> str:
    """1.0 -> 1, 0.25 -> 0.25, 1075 -> 1,075."""
    if isinstance(value, float) and value.is_integer():
        value = int(value)
    return f'{value:,}' if isinstance(value, int) else f'{value:g}'


def and_list(items) -> str:
    items = list(items)
    return items[0] if len(items) == 1 else ', '.join(items[:-1]) + ' and ' + items[-1]


def load():
    draft = json.loads((SERVER / 'data' / 'draft_rules.json').read_text(encoding='utf-8'))
    classes = json.loads((SERVER / 'data' / 'class_rules.json').read_text(encoding='utf-8'))
    families = json.loads((SERVER / 'data' / 'gun_families.json').read_text(encoding='utf-8'))['families']
    config = configparser.ConfigParser(inline_comment_prefixes=(';',), comment_prefixes=(';', '#'))
    config.read(SERVER / 'server.cfg.example', encoding='utf-8')
    for ruleset in ('match', 'public'):  # the documented values are the shipped rulesets'
        document = json.loads((SERVER / 'rulesets' / ruleset / 'ruleset.json').read_text(encoding='utf-8'))
        config[ruleset] = {f'{section}.{key}': json.dumps(value)
                           for section in ('format', 'sailing', 'battle') for key, value in document[section].items()}
    return draft, classes, families, config


def rule(config, key, ruleset='match'):
    """A value of a shipped ruleset (match unless named)."""
    return json.loads(config[ruleset][key])


def ban_text(rules, draft) -> str:
    bans = rules.get('bans')
    if bans is None:
        share = draft['banPool']['upperShare']
        return f"{draft['sharedBansPerTeam']}, among the top {number(share * 100)} % of the pool by BR"
    if not bans.get('perTeam'):
        return 'none'
    rates = and_list([ordinal(rules['rates'][CLASS_INDEX[c]]) for c in bans['classes']])
    if bans.get('topCount'):
        return f"{bans['perTeam']}, among the {bans['topCount']} highest-BR {rates} rates"
    return f"{bans['perTeam']}, on {rates} rates"


def br_text(rules) -> str:
    cap = number(rules['teamCap'])
    if rules['mode'] == 'exact':
        return f'exactly {cap}'
    return f"{number(rules['teamCap'] - rules['brSpread'])} to {cap}" if 'brSpread' in rules else f'up to {cap}'


def block_sets(draft, classes, families, config) -> str:
    rows = ['| Set | Ships per team | Team Battle Rating | Bans per team |', '| --- | --- | --- | --- |']
    for key in draft['modeCycle']:
        rules = draft['sets'][key]
        ships = ', '.join(f'{n} × {ordinal(r)}' for n, r in zip(COUNTS, rules['rates']))
        br = br_text(rules)
        rows.append(f"| {SET_NAMES.get(key, key.title())} | {ships} rate | {br} | {ban_text(rules, draft)} |")
    return '\n'.join(rows)


def block_rotation(draft, classes, families, config) -> str:
    sets = []
    for key in draft['modeCycle']:
        rules = draft['sets'][key]
        sets.append(f'{SET_NAMES.get(key, key.title())} ({br_text(rules)} BR)')
    return ('Rounds rotate through ' + and_list(sets) + ', each on its own map, unless the captains vote for another battle after a round. Every team fields two ships of '
            'the set\'s largest rate, two of the middle one and one of the smallest.')


def block_timings(draft, classes, families, config) -> str:
    phases = draft['phaseSeconds']
    return '\n'.join([
        '| Phase | Time |', '| --- | --- |',
        f"| Each ban round | {number(phases['bans'])} s |",
        f"| Each pick | {number(phases['pick'])} s |",
        f"| A late joiner's choice of a free ship | {number(phases['claim'])} s |",
        f"| Loadout | {number(phases['loadout'])} s, or less once everyone is ready |",
        f"| Battle clock | {number(float(rule(config, 'format.roundMinutes')))} min, plus extensions (below) |",
        f"| Scoreboard before the next draft | {number(float(rule(config, 'format.intermission')))} s; then the captains vote on the next set and on its map, up to 15 s each |",
    ])


def block_pick_order(draft, classes, families, config) -> str:
    # The lobby draws each team's pick order among its players; both teams pick
    # at once (draft_rules.json's pickOrder is checked on load but not used).
    pick = number(draft['phaseSeconds']['pick'])
    return (f'Each player picks the ship they will sail, in an order drawn at random inside the team; '
            f'both teams pick at the same time, {pick} s per pick. A player who runs out of time gets the '
            'highest-BR ship that still fits, and so does a seat with no player.')


def block_guns(draft, classes, families, config) -> str:
    guns = draft['gunFamilies']
    names = [families[f]['name'] for f in guns['byRate']]
    fallback = families[guns['fallback']]['name']
    if names[0] == names[1] == names[2]:
        places = f'{names[0]} on every ship'
    elif names[0] == names[1]:
        places = f'{names[0]} on the four largest ships and {names[2]} on the smallest'
    elif names[1] == names[2]:
        places = f'{names[0]} on the two largest ships and {names[1]} on the other three'
    else:
        places = f'{names[0]} on the two largest ships, {names[1]} on the middle two and {names[2]} on the smallest'
    return (f'The default battery follows the ship\'s place in the set: {places}. '
            f'A deck the family cannot fit takes {fallback}.')


def block_loadout(draft, classes, families, config) -> str:
    rows = ['| Class | Upgrades | Books | Officer perks | Blocked |', '| --- | --- | --- | --- | --- |']
    for key in ('largest', 'middle', 'smallest'):
        c = classes['classes'][key]
        perks = c['perks']
        level = f", every perk at level {perks['level']}" if perks.get('level') else f", {perks['points']} points"
        blocked = sorted({g for kind in ('modules', 'books', 'perks') for g in c[kind].get('blockedEffects', [])})
        rows.append(f"| {CLASS_NAMES[key]} | {c['modules']['maxSlots']} | {c['books']['maxSlots']} | "
                    f"{perks['maxPerks']}{level} | {and_list([b + ' upgrades' for b in blocked]) if blocked else '–'} |")
    return '\n'.join(rows)


def block_engagement(draft, classes, families, config) -> str:
    e = draft['engagement']
    mercy = (f'- **Mercy.** A team with no captain left, down to its last ship against {e["mercy"]} or more '
             'enemies afloat, gives the round up at once.') if e['mercy'] else '- **Mercy.** Off.'
    return '\n'.join([
        f'- **Engagement countdown.** Every ship must hit an enemy, or be hit by one, within {number(e["seconds"])} s. '
        f'The first countdown lasts at least {number(e["grace"])} s from the start, while the fleets close. '
        f'Once it runs out the ship loses {number(e["damage"])} % of its structure every 10 s until it '
        'engages again. Hits from allies don\'t count.',
        mercy,
    ])


def bot_row(config) -> str:
    """Bots, on servers that fill empty ships with them (match ruleset)."""
    def value(key, default):
        return rule(config, key) if key in config['match'] else default
    cap = value('battle.botMaxOnPlayer', 0)
    miss = value('battle.botMaxMiss', 0.02)
    return (f"| Bots, where a server has them | skill {number(value('battle.botSkill', 0.7))} of 1, give or take "
            f"{number(value('battle.botSkillSpread', 0.1))}; each player draws a fair share of them plus one"
            + (f" (at most {cap})" if cap else '')
            + ('; they aim as well as the player they fight, when that player aims better' if value('battle.botMatchAim', True) else '')
            + (f"; their aim is never off by more than {number(miss * 100)} % of the range (one sigma)" if miss else '')
            + ('; they repair like players' if value('battle.botRepairs', False) else '; they never repair')
            + ' |')


def block_battle_settings(draft, classes, families, config) -> str:
    server = config['server']
    model = rule(config, 'sailing.model')
    rows = ['| Setting | Default |', '| --- | --- |',
            f"| Sailing model | {SAILING.get(model, model)}, heel ×{number(float(rule(config, 'sailing.heelScale')))}, "
            f"sail handling ×{number(float(rule(config, 'sailing.sailRateScale')))} |",
            f"| Repairs per kit (hull, sails, crew) | {rule(config, 'battle.repairUses')} |",
            f"| Chance of fire | ×{number(float(rule(config, 'battle.fireChanceScale')))} |",
            f"| Leaks | ×{number(float(rule(config, 'battle.floodingScale')))} |",
            f"| Shell flight time | ×{number(float(rule(config, 'battle.cannonFlightScale')))} |",
            f"| Gun dispersion | ×{number(float(rule(config, 'battle.cannonDispersionScale')))} |",
            f"| Captains per team to start a round | Match: {rule(config, 'format.minPerTeam')}, then everyone presses "
            f"Ready"
            + (f" (or {int(server['ready_up_timeout'])} s after half are ready)" if int(server['ready_up_timeout']) > 0 else '')
            + f"; Public: {rule(config, 'format.minPerTeam', 'public')} |",
            f"| Players on the server | {server['max_players']} |",
            bot_row(config)]
    return '\n'.join(rows)


def block_start(draft, classes, families, config) -> str:
    """Starting positions and daylight, from the match ruleset's battle values."""
    def value(key, default):
        return rule(config, key) if key in config['match'] else default
    if value('battle.spawnRandom', True):
        start = ('- **Starting positions.** Each round starts from a new formation the server draws: line ahead, '
                 'line abreast, echelon, a block or a loose group, with ships '
                 f"{number(value('battle.spawnGapMin', 2))} to {number(value('battle.spawnGapMax', 3))} hull lengths "
                 f"apart and the teams {number(value('battle.spawnDistanceMin', 400))} to "
                 f"{number(value('battle.spawnDistanceMax', 800))} m apart. The other team gets the same layout "
                 'mirrored across the wind, so neither side starts upwind of the other. Where in the arena the battle '
                 'starts is drawn too, from up to eight places the arena pack lists.')
    else:
        start = '- **Starting positions.** Both teams start in line ahead, side by side.'
    if value('battle.daylight', 'sweep') == 'hold':
        light = ('- **Daylight.** Every round is fought in daylight, held at an hour between 9:00 and 16:00 '
                 'that the server picks.')
    else:
        light = ('- **Daylight.** Every round is fought in daylight. The sun moves between 9:00 and 16:00 and '
                 'turns back before it sets, from a starting hour the server picks.')
    return '\n'.join([start, light])


def block_excluded(draft, classes, families, config) -> str:
    own = {name: spec.get('excludedPresets', []) for name, spec in draft['sets'].items()}
    missing = [p for p in (*draft['excludedPresets'], *sum(own.values(), [])) if p not in PRESET_NAMES]
    if missing:
        raise SystemExit(f'rules_doc: name the excluded presets {missing} in PRESET_NAMES')
    names = [PRESET_NAMES[p] for p in draft['excludedPresets']]
    sets = ''.join(f' Left out of {SET_NAMES.get(name, name)}: {and_list([PRESET_NAMES[p] for p in presets])}.'
                   for name, presets in own.items() if presets)
    return f'Never offered in any draft: {and_list(names)}.{sets}'


def block_ready_up(draft, classes, families, config) -> str:
    seconds = int(config['server']['ready_up_timeout'])
    if seconds <= 0:
        return 'The round waits for every captain to press Ready.'
    return ('One captain can\'t hold the round up: once both teams are full and at least half the captains '
            f'are ready, the draft starts {seconds} s later even if some never press Ready (the host can '
            'change this, or set it to wait for everyone).')


def block_summary(draft, classes, families, config) -> str:
    """The README's short version of the rules page."""
    e, phases = draft['engagement'], draft['phaseSeconds']
    small = classes['classes']['smallest']
    c = classes['classes']['largest']
    blocked = sorted({g for kind in ('modules', 'books') for g in small[kind].get('blockedEffects', [])})
    no_range = f" (the smallest ship: no {and_list(blocked)} upgrades)" if blocked else ''
    return '\n'.join([
        f"- **Loadout:** {number(phases['loadout'])} s to fit {c['modules']['maxSlots']} upgrades, "
        f"{c['books']['maxSlots']} books and {c['perks']['maxPerks']} officer perks per ship{no_range}.",
        '- **No friendly fire.**',
        f"- **Clock:** {number(float(rule(config, 'format.roundMinutes')))} minutes; each sinking adds half the time "
        'since the previous one. When it runs out, the team that lost fewer ships wins.',
        f"- **No running away:** a ship that doesn't fight for {number(e['seconds'])} s "
        f"({number(e['grace'])} s at the start) loses {number(e['damage'])} % of its structure every 10 s.",
    ])


# The ruleset values a host can set (docs/hosts/Hosting a server.md): the
# key or keys (in backticks, comma-separated), what is allowed and what it does.
REQUIRED_ROWS = [
    ('`format.minPerTeam`', '1–25',
     'Captains each team needs before a round starts, at most the ships of a team (5 unless `teamSize` says otherwise).'),
    ('`format.readyUp`', '`true`, `false`',
     '`true`: once both teams are full, the draft waits until every captain presses Ready, or, once at least half have, for `[server] ready_up_timeout` seconds.'),
    ('`format.roundMinutes`', '1–60',
     'The battle clock at the start of a round, before extensions.'),
    ('`format.intermission`', '3–300',
     'Seconds of scoreboard between rounds.'),
    ('`sailing.model`', '`nostalgia`, `legacy`',
     "`nostalgia`: the game's retired sailing values. `legacy`: today's client values."),
    ('`sailing.heelScale`', 'above 0, up to 10',
     'How far ships heel.'),
    ('`sailing.sailRateScale`', 'above 0, up to 10',
     'How fast sails are set and taken in.'),
    ('`battle.floodingScale`', 'above 0, up to 10',
     'How fast leaks take in water.'),
    ('`battle.leakRepairScale`', 'above 0, up to 100',
     "How fast the Survival crew closes leaks at full speed (1 = the game's own values). Left out: 2.5."),
    ('`battle.leakRepairStopped`', '1–20',
     'How many times faster leaks close when the ship is stopped. Left out: 3.'),
    ('`battle.cannonFlightScale`', 'above 0, up to 5',
     'Shell flight time.'),
    ('`battle.cannonDispersionScale`', 'above 0, up to 2',
     'Gun spread.'),
    ('`battle.fireChanceScale`', '0–10',
     'Chance a hit starts a fire (0 = no fires).'),
    ('`battle.repairUses`', '0–100',
     'Full repairs in each hull, sail and crew kit.'),
]
OPTIONAL_ROWS = [
    ('`format.autoGrow`', '`true`, `false`',
     '`true`: each round is as big as it takes for everyone connected, from your own team size up to half of `[server] max_players` (at most 25v25), and shrinks back when they leave. See [Bigger and smaller battles](#bigger-and-smaller-battles). Left out: `false`.'),
    ('`format.voteSeconds`', '0–120',
     'After a round\'s results, the seated captains vote on the next set, then on one of up to twelve of its maps, by turns a favourite (the most votes on your server when it was offered) and one drawn at random: the seconds each of the two votes may take. A vote ends early once everyone has voted. No votes: the usual rotation. 0: no vote, the rotation always decides. Left out: 15.'),
    ('`format.banSeconds`, `format.pickSeconds`, `format.claimSeconds`', '5–300',
     'Seconds for each ban, each pick, and each captain to take their ship.'),
    ('`format.loadoutSeconds`', '30–900',
     'Seconds to fit ships before the battle.'),
    ('`format.hiddenBans`', '`true`, `false`',
     "`true`: each team's ban stays hidden until both teams have chosen; a ship both teams banned counts once. Left out: bans are shown as soon as they are chosen."),
    ('`format.banner`', '`captain`, `rotating`',
     '`captain`: one player drawn per team bans in every ban round. `rotating`: a new player is drawn each round. Left out: `rotating`. Either way, if that player leaves, the ban passes to the next teammate.'),
    ('`format.banOrder`', '`first`, `interleaved`',
     "`first`: every ban round before the picks. `interleaved`: the ban rounds are spread between the picks; with two rounds, ban, two picks each, ban, the last three picks. A ship already picked can't be banned. Left out: `first`."),
    ('`battle.engageSeconds`', '0–1800',
     'The engagement countdown: a ship must hit or be hit within this many seconds (0 = off).'),
    ('`battle.engageGrace`', '0–1800',
     'Seconds from the start before the countdown runs.'),
    ('`battle.engageDamage`', '0–20',
     'Structure (%) a ship loses every 10 s once its countdown runs out.'),
    ('`battle.mercy`', '0–5',
     'A team with no captains left that is down to its last ship gives up when the other side has at least this many afloat (0 = never).'),
    ('`battle.daylight`', '`sweep`, `hold`',
     'How every round stays in daylight. `sweep`: the clock runs back and forth between 9:00 and 16:00 from a random point, so the sun moves but never sets. `hold`: each round is held at one random hour between them. Left out: `sweep`.'),
    ('`battle.spawnRandom`', '`true`, `false`',
     '`true`: each round the server draws one starting layout (line ahead, line abreast, echelon, a block or a loose group) and mirrors it for the other team across the wind, so both start equally upwind and at the same angle to the wind. `false`: both teams start in line ahead, side by side. Left out: `true`.'),
    ('`battle.spawnDistanceMin`, `battle.spawnDistanceMax`', '100–5000, min first',
     "Metres between the two teams' centres. The server opens it further only if two enemies would start closer than three hull lengths. Left out: 400 and 800."),
    ('`battle.spawnGapMin`, `battle.spawnGapMax`', '1.5–10, min first',
     'Gap between ships in a formation, in lengths of the longest hull. Left out: 2 and 3.'),
    ('`battle.spawnAngle`', '0–90',
     "How far, in degrees, the teams' heading may turn away from straight at the enemy. Left out: 45."),
    ('`battle.botSkill`', '0–1',
     'How sharp the bots are (with `[server] bots = fill`): how fast they decide, how far their shots stray, and which tactics they use. Left out: 0.7.'),
    ('`battle.botSkillSpread`', '0–0.5',
     "Each bot plays at `battle.botSkill` give or take up to this much, so the bots in one battle aren't all alike (0 = all the same). Left out: 0.1."),
    ('`battle.botMaxOnPlayer`', '0–25',
     "A ceiling on the bots that chase one player. Without one, each player draws their fair share of the bots' side plus one (the bots' ships afloat over their enemies', rounded up: 2 in a 5 v 5, every bot against a last enemy) while another enemy is left (0 = no ceiling). Left out: 0."),
    ('`battle.botRepairs`', '`true`, `false`',
     '`true`: bots use their repair kits, with the same kits, cooldowns and rules as players. Left out: `false`.'),
    ('`battle.botMatchAim`', '`true`, `false`',
     "`true`: once a player has fired five shots, a bot fighting them aims as well as that player does (their median aim gap), if that's better than the bot's own skill; it never aims worse than its skill, so missing on purpose doesn't help. Left out: `true`."),
    ('`battle.botMaxMiss`', '0–0.2',
     'The most any bot misses by: its aim error (one sigma, as a share of the range) is never above this, whatever its skill (0 = no limit; never below 0.01). Left out: 0.02.'),
]


def shipped_value(config, ruleset, key) -> str:
    """A ruleset value as the table shows it; 'not set' when the ruleset leaves it out."""
    if key not in config[ruleset]:
        return 'not set'
    value = json.loads(config[ruleset][key])
    if isinstance(value, bool):
        return f"`{'true' if value else 'false'}`"
    if isinstance(value, str):
        return f'`{value}`'
    return number(value)


def ruleset_table(config, rows) -> str:
    lines = ['| Value in `ruleset.json` | Allowed | Match | Public | What it does |',
             '| --- | --- | --- | --- | --- |']
    for keys, allowed, words in rows:
        names = re.findall(r'`([a-zA-Z.]+)`', keys)
        cells = []
        for ruleset in ('match', 'public'):
            values = [shipped_value(config, ruleset, name) for name in names]
            cells.append('not set' if set(values) == {'not set'} else ', '.join(values))
        lines.append(f'| {keys} | {allowed} | {cells[0]} | {cells[1]} | {words} |')
    return '\n'.join(lines)


def block_ruleset_values(draft, classes, families, config) -> str:
    return ruleset_table(config, REQUIRED_ROWS)


def block_ruleset_optional(draft, classes, families, config) -> str:
    return ruleset_table(config, OPTIONAL_ROWS)


BLOCKS = {
    'sets': block_sets, 'rotation': block_rotation, 'timings': block_timings, 'pick-order': block_pick_order,
    'guns': block_guns, 'loadout': block_loadout, 'engagement': block_engagement,
    'battle-settings': block_battle_settings, 'summary': block_summary, 'start': block_start,
    'excluded': block_excluded, 'ready-up': block_ready_up,
    'ruleset-values': block_ruleset_values, 'ruleset-optional': block_ruleset_optional,
}
# A block keeps the indentation of its opening mark (one inside a list item).
MARK = re.compile(r'^([ \t]*)<!-- rules:([a-z-]+) -->\n.*?^[ \t]*<!-- /rules:\2 -->', re.S | re.M)


def render(text: str, data) -> str:
    def fill(match):
        indent, name = match.group(1), match.group(2)
        if name not in BLOCKS:
            raise SystemExit(f'unknown rules block {name!r}')
        body = ''.join(indent + line + '\n' for line in BLOCKS[name](*data).split('\n'))
        return f'{indent}<!-- rules:{name} -->\n{body}{indent}<!-- /rules:{name} -->'
    return MARK.sub(fill, text)


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description='Fill the rule numbers in the docs from the rule files.')
    parser.add_argument('--check', action='store_true', help='only report blocks that are out of date')
    args = parser.parse_args(argv)
    data = load()
    stale = []
    for path in DOCS:
        if not path.exists():
            continue
        text = path.read_text(encoding='utf-8')
        new = render(text, data)
        if new != text:
            stale.append(path)
            if not args.check:
                path.write_text(new, encoding='utf-8')
    for path in stale:
        print(f"{path}: {'out of date; run python3 tools/rules_doc.py' if args.check else 'updated'}")
    return 1 if args.check and stale else 0


if __name__ == '__main__':
    sys.exit(main())
