# Promod's texts

Every text the Promod screens show, one JSON file per language: `en.json`
(English, which holds every key), `pt.json` (Portuguese), `es.json`
(Spanish), `fr.json` (French), `de.json` (German), `ru.json` (Russian) and
`pl.json` (Polish). They are built into
the loader (`Promod.Client.csproj`) and read by `Lang.cs`.

The language confirmed in the installer (`NAPromod/language.txt`,
`LanguageChoice.cs`) picks the file until the player changes the game's own.
Without one, the game's own language picks the file (Options in Naval Action): the whole
code first (`pt-BR.json`), then the language (`pt.json`), then English. A key
a file lacks reads in English.

## Adding a language

1. Copy `en.json` to `<code>.json`, with the code the game uses for that
   language (`de`, `fr`, `es`, `ru`, `zh`, `pl`…; a regional one like
   `pt-BR` only when it differs from the language's).
2. Translate the values. Keep the keys, every `{0}`, `{1}`… (a name or number
   goes there; move it where the sentence needs it) and the tags in angle
   brackets (`<b>`, `<color=grey>`), which the game draws as bold or colour.
3. Add the installer's few texts too (`src/client/installer/lang/<code>.json`) and
   the language to `Texts.Languages` in `src/client/installer/Texts.cs`.
4. Run `src/client/tests/run.sh`: it checks that every language has every
   key with the same `{0}`, `{1}`… as English.

## Keys

- `browser.*`: the server browser and the Captain page;
- `link.*`: server links: the join dialog, the line over the lobby and the
  invite button;
- `lobby.*`: the lobby panel in port and in battle, its team pick included;
- `fitting.*`, `loadout.*`: the ship card, slots and guns, shared by the
  lobby and the Captain page, and the Captain page's loadouts;
- `guns.*`: gun family names the lobby sends in Portuguese;
- `chat.*`: the battle chat window;
- `update.*`, `connection.*`: the updater and connection errors;
- `slot.*`: fitting slot names;
- `server.*`: the lobby's refusals and reasons, by the id it sends beside its
  English (`client_text` in `src/server/lobby/`). A lobby id the client has no
  text for shows the lobby's own English;
- `common.*`: texts used on more than one screen.

A new text gets its key in `en.json` and every other file, and the tests check
that each key the loader uses exists and that each text is used.

## Words

Each language uses one word for each thing. For bans: Portuguese *banir* /
*banimento* (not *vetar*), Spanish *vetar* / *veto*, French *bannir* /
*bannissement*, German *bannen* / *Bann*, Russian *бан* / *забанить*, Polish
*ban* / *zbanować*. For a team: Portuguese *equipe* (not *time*), Spanish
*equipo*, French *équipe*, German *Team*, Russian *команда*, Polish *drużyna*.
Perks stay *perk* (Russian *перк*), the draft stays *draft* (Russian *драфт*)
and BR stays BR.

Russian and Polish counts are written as a label and a number ("Потеряно
кораблей: 3"), so that one text fits every number without plural forms.

The Spanish, French, German, Russian and Polish files were written from the
English without the game's own translations at hand: a native speaker's
corrections, and the game's own names for its terms, are welcome.
