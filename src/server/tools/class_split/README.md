# BattleServer split helper

These scripts convert the local state of `run_battle` in
`native/local_battle.cpp` into members of `BattleServer`. Closures become
methods with the same parameters and bodies. Review the result before using it:
the scripts handle the mechanical split, not the placement of setup and loop
steps.

- `split.sh [FILE]` makes the changes in place. It defaults to
  `native/local_battle.cpp` and needs `clang++` and `python3`.
- `outline.py` reads the clang JSON AST and lists statements and declarations.
- `vars.py` lists local variables before conversion.
- `convert.py` performs the rewrite.

When running the split on changed source, inspect the local variables printed
by `split.sh`. A variable assigned from earlier setup, rather than initialized
at its declaration, must be listed in `ASSIGN` and `MEMBER_TYPES` in
`convert.py` so the assignment stays at the correct point in the setup.
Review the resulting methods, then build and run the battle server tests.
