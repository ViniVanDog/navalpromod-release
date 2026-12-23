"""Lists run_battle's plain locals (not closures) from outline.py's output:
line, kind, name, type and the declaration's start. Read it before
convert.py to see which locals need ASSIGN (set from earlier work in the
set-up) and which keep their own initializer as members.

    python3 vars.py LOCAL_BATTLE_CPP OUTLINE_JSON
"""
import json
import sys
from pathlib import Path

src = Path(sys.argv[1]).read_bytes()
out = json.loads(Path(sys.argv[2]).read_text(encoding='utf-8'))
for it in out:
    if it['kind']!='DeclStmt' or any(d.get('lambda') for d in it['decls']): continue
    line = src.count(b'\n',0,it['begin'])+1
    text = src[it['begin']-1:it['end']+1].decode('utf-8','replace').replace('\n',' ')
    for d in it['decls']:
        print(line, d['dkind'], d['name'], '|', d['type'], '|', ' '.join(text.split())[:110])
