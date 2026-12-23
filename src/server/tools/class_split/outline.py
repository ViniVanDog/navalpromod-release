"""Outline of run_battle's statements from clang's JSON AST: each one's
kind and byte range, and for declarations the names, types and whether
the initializer is a lambda (with its call type).

    python3 outline.py LOCAL_BATTLE_CPP AST_JSON OUTLINE_JSON

AST_JSON is clang's -ast-dump=json with -ast-dump-filter=run_battle
(split.sh makes it). Prints a count of the statement kinds and every
statement that is not a declaration, which convert.py keeps in run().
"""
import json
import sys
from pathlib import Path

source_path, ast_path, outline_path = sys.argv[1:4]
src = Path(source_path).read_text(encoding='utf-8')
raw = Path(ast_path).read_text(encoding='utf-8')
dec = json.JSONDecoder()
fn, _ = dec.raw_decode(raw)
body = next(c for c in fn['inner'] if c['kind'] == 'CompoundStmt')
def off(r): return r['offset']
def end(r): return r['offset'] + r.get('tokLen', 0)
out = []
for st in body['inner']:
    b = st['range']['begin']; e = st['range']['end']
    item = {'kind': st['kind'], 'begin': off(b), 'end': end(e)}
    if st['kind'] == 'DeclStmt':
        decls = []
        for d in st.get('inner', []):
            dd = {'dkind': d['kind'], 'name': d.get('name'), 'type': d.get('type', {}).get('qualType'),
                  'desugared': d.get('type', {}).get('desugaredQualType'), 'init': d.get('init')}
            inits = d.get('inner', [])
            def find_lambda(n):
                if n.get('kind') == 'LambdaExpr': return n
                for c in n.get('inner', []) or []:
                    r = find_lambda(c)
                    if r: return r
                return None
            lam = None
            for c in inits:
                lam = find_lambda(c)
                if lam: break
            if lam:
                rec = next(c for c in lam['inner'] if c['kind'] == 'CXXRecordDecl')
                meth = [m for m in rec.get('inner', []) if m['kind'] in ('CXXMethodDecl', 'FunctionTemplateDecl') and m.get('name') == 'operator()']
                dd['lambda'] = True
                dd['generic'] = any(m['kind'] == 'FunctionTemplateDecl' for m in meth)
                if meth and meth[0]['kind'] == 'CXXMethodDecl':
                    dd['optype'] = meth[0]['type']['qualType']
            decls.append(dd)
        item['decls'] = decls
    out.append(item)
Path(outline_path).write_text(json.dumps(out, indent=1), encoding='utf-8')
kinds = {}
for it in out:
    k = it['kind']
    if k == 'DeclStmt':
        k = 'Decl-lambda' if any(d.get('lambda') for d in it['decls']) else 'Decl-var'
    kinds[k] = kinds.get(k, 0) + 1
print(kinds)
print('generic lambdas:', [d['name'] for it in out if it['kind']=='DeclStmt' for d in it['decls'] if d.get('generic')])
print('non-decl stmts:')
for it in out:
    if it['kind'] != 'DeclStmt':
        line = src.count('\n', 0, it['begin']) + 1
        print(line, it['kind'], src[it['begin']:it['begin']+60].replace('\n', ' '))
