"""Rewrites run_battle as the BattleServer class, in place: each local a
member, each closure a method of the same name, parameters and body, and
the statements that are neither in run(), in their order.

    python3 convert.py LOCAL_BATTLE_CPP OUTLINE_JSON

Locals set from earlier work (ASSIGN) become members without their
initializer and keep their assignment at the same place in run(); a value
from an immediately invoked lambda does the same. Check ASSIGN and
MEMBER_TYPES against vars.py's list first: a new local of that kind needs
an entry. See README.md for the steps after it.
"""
import json
import re
import sys
from pathlib import Path

path = sys.argv[1]
src = Path(path).read_text(encoding='utf-8')
raw = src.encode('utf-8')
out = json.loads(Path(sys.argv[2]).read_text(encoding='utf-8'))
def b2s(b):  # byte offset -> str index
    return len(raw[:b].decode('utf-8'))
fn_start = src.index('int run_battle(const Config& config) {')
body_open = src.index('{', fn_start)
# function end: the '}' after the last statement
last_end = b2s(out[-1]['end'])
fn_end = src.index('}', last_end)  # closing brace of run_battle

ASSIGN = {'sailing_globals', 'sailing_tuning', 'peer', 'battle_started_at', 'next_step_at',
          'last_environment_at', 'last_status_at', 'last_sync_flush_at', 'spawnable', 'next_generation_check'}
MEMBER_TYPES = {  # members declared without their initializer
    'sailing_globals': 'naval::AttributeMap', 'sailing_tuning': 'naval::NostalgiaSailingTuning',
    'peer': 'RakNet::RakPeerInterface*', 'spawnable': 'std::vector<std::string>',
    'battle_started_at': 'Clock::time_point', 'next_step_at': 'Clock::time_point',
    'last_environment_at': 'Clock::time_point', 'last_status_at': 'Clock::time_point',
    'last_sync_flush_at': 'Clock::time_point', 'next_generation_check': 'Clock::time_point'}

def stmt_end(e):
    # include a trailing ';' for expression statements
    j = e
    while j < len(src) and src[j] in ' \t': j += 1
    if j < len(src) and src[j] == ';': return j + 1
    return e

def matching(s, i, open_c, close_c):
    depth = 0
    for k in range(i, len(s)):
        if s[k] == open_c: depth += 1
        elif s[k] == close_c:
            depth -= 1
            if depth == 0: return k
    raise ValueError('unbalanced')

members, run_body = [], []
prev = body_open + 1
for it in out:
    b, e = b2s(it['begin']), stmt_end(b2s(it['end']))
    lead = src[prev:b]          # comments and blank lines before the item
    text = src[b:e]
    prev = e
    if it['kind'] == 'DeclStmt':
        d = it['decls'][0]
        if d['dkind'] == 'TypeAliasDecl':
            members.append(lead + text); continue
        m = re.match(r'(?:const\s+)?auto\s+(\w+)\s*=\s*\[(&?)\]\s*', text) if d.get('lambda') else None
        if d.get('lambda') and not m:
            # a value from an immediately invoked lambda: set in run(), where it was
            name = d['name']
            typ = re.match(r'(?:const\s+)?(.+?)\s+' + name + r'\s*=', text).group(1)
            members.append(lead + f'    {typ} {name}{{}};')
            run_body.append(f'    {name} = ' + text[text.index('=', text.index(name)) + 1:].strip())
            continue
        if d.get('lambda'):
            name, cap = m.group(1), m.group(2)
            i = m.end()
            params = '()'
            if text[i] == '(':
                j = matching(text, i, '(', ')')
                params = text[i:j+1]; i = j + 1
            k = text.index('{', i)
            between = text[i:k].strip()      # e.g. "-> bool" or "mutable"
            assert 'mutable' not in between, name
            ret = between
            body = text[k:].rstrip()
            assert body.endswith('};'), name
            body = body[:-1]  # drop ';'
            static = '' if cap == '&' else 'static '
            head = f'{static}auto {name}{params}' + (f' {ret}' if ret else '')
            members.append(lead + head + ' ' + body)
            continue
        assert len(it['decls']) == 1, text
        name = d['name']
        if name in ASSIGN:
            members.append(lead + f'    {MEMBER_TYPES[name]} {name}{{}};')
            init = re.match(r'(?:const\s+)?[\w:<>,\s*&]+?\b' + name + r'\s*=\s*(.*);\s*$', text.strip(), re.DOTALL)
            assert init, text
            run_body.append(f'    {name} = {init.group(1)};')
            continue
        # a member with its own initializer: paren-init becomes T x = T(args)
        m = re.match(r'(\s*)((?:const\s+)?)([\w:<>,\s*&]+?)\s+(\w+)\((.*)\);\s*$', text, re.DOTALL)
        if m and '=' not in text.split('(')[0]:
            ind, const, typ, nm, args = m.groups()
            text = f'{ind}{const}{typ} {nm} = {typ.strip()}({args});'
        if text.lstrip().startswith('const ') and name != 'password' and name != 'result_file':
            pass
        members.append(lead + text)
    else:
        run_body.append(lead + text)
tail = src[prev:fn_end]   # anything after the last statement

cls = []
cls.append('// One battle server instance: what run_battle kept in locals and closures,\n'
           '// as members and methods. run() is the old function body: the set-up, then\n'
           '// the loop that steps the battle and answers its clients.\n'
           'class BattleServer {\npublic:\n'
           '    explicit BattleServer(const Config& config_) : config(config_) {}\n'
           '    BattleServer(const BattleServer&) = delete;\n'
           '    BattleServer& operator=(const BattleServer&) = delete;\n'
           '    int run();\n\nprivate:\n    const Config& config;')
cls.extend(members)
cls.append('};\n')
runfn = 'int BattleServer::run() {' + ''.join(x if x.startswith('\n') else '\n' + x for x in run_body) + tail + '}\n\n'
runfn += 'int run_battle(const Config& config) {\n    auto server = std::make_unique<BattleServer>(config);\n    return server->run();\n}'
new = src[:fn_start] + '\n'.join(cls) + '\n' + runfn + src[fn_end+1:]
Path(path).write_text(new, encoding='utf-8')
print('members', len(members), 'run statements', len(run_body))
