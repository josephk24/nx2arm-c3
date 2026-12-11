---
name: gamespec-harvest
description: Turn every old-format fix case on this phone into a build pack (a config under configs/), in one bulk run. Use when the player asks to convert/harvest all fixed games into build packs (the "Fixes to build packs" chip pre-fills exactly that task). Not for a single fix package somebody sent - that is gamespec-import; not for fixing a game - that is the gamespec case worker.
---

# Harvest old fix cases into build packs

Cases worked before the config folders carry `files/` + `fix.md` under
`$NX2A_HOME/gamespec/<title ID>/`. The fix of a case like that never made it into a config,
so the build page cannot use it. The harvest lands each one as a build pack - the player
then picks it on the build page like any other config.

The tool is `gamespec_migrate.py`; your job is the orchestration and the report. The
migration is a copy, not a move: cases stay where they are, and a case already migrated
carries a `MIGRATED` marker the tool skips on a re-run - the whole run is safe to repeat.

## The rules

- **One config per game.** A game that already has a config folder (`configs/<tid>--*`)
  must not get a second one: merge the case into it with `--ingest <case dir> --update`
  (clean hunks land, conflicts keep the local version and the report lists them).
- **Never edit the tool tree** (`$NX2A_REPO`): the migration writes configs only.
- **Never touch the case's own files**: `events.jsonl` and `spec.md` stay as they are.
- A refusal from the tool (red lines: keys, game files, paths outside the tree) is the
  answer for that game - relay it in the report and move on; do not work around it.

## The run

1. List the cases: `ls $NX2A_HOME/gamespec/`. A directory that holds `files/` or `fix.md`
   is an old-format case; one that holds only `spec.md` and `events.jsonl` is a case of
   the new flow (its fix already lives in a config) - skip those.
2. For each old-format case, in order:
   - the game has no config yet: `python3 $NX2A_REPO/tools/gamespec_migrate.py --game <tid>`
   - the game already has a config (`ls $NX2A_CONFIGS | grep <tid>`):
     `python3 $NX2A_REPO/tools/gamespec_migrate.py --ingest $NX2A_HOME/gamespec/<tid> --update`
   - `--game <tid> --json` gives you the result as JSON when you want it structured.
3. `python3 $NX2A_REPO/tools/gamespec_migrate.py --all` is the shortcut for step 2's first
   branch (every not-yet-migrated case at once) - but it never merges, so run your
   `--update` passes for the games that already had configs first.

## The report

One line per game, in the player's language:

```
<game name> (<tid>): migrated -> configs/<folder>   (or: merged into the existing config / skipped: <why>)
```

End with the totals (how many migrated, how many merged, how many skipped) and one pointer:
the configs are on the build page (构建包 dropdown) and in 设置 → 构建包.
