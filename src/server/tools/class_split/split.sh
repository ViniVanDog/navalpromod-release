#!/usr/bin/env bash
# Rewrites run_battle in native/local_battle.cpp as the BattleServer class
# (see README.md): clang's AST of run_battle, its outline, the conversion.
# Run from anywhere; needs clang++ and python3. FILE defaults to this
# repository's native/local_battle.cpp and is changed in place.
#   bash tools/class_split/split.sh [FILE]
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
server="$(cd "$here/../.." && pwd)"
file="$(realpath "${1:-$server/native/local_battle.cpp}")"
third="$server/third_party"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
clang++ -std=c++17 -fsyntax-only -w -D_RAKNET_SUPPORT_TwoWayAuthentication=0 -I"$(dirname "$file")" \
    -I"$third/RakNet/Source" -I"$third/zlib" -Xclang -ast-dump=json -Xclang -ast-dump-filter=run_battle \
    "$file" >"$work/ast.json"
python3 "$here/outline.py" "$file" "$work/ast.json" "$work/outline.json"
python3 "$here/vars.py" "$file" "$work/outline.json" >"$work/locals.txt"
echo "run_battle's plain locals (check ASSIGN in convert.py against these):"
cat "$work/locals.txt"
python3 "$here/convert.py" "$file" "$work/outline.json"
