# Applying an imported fix

## Read the package without spending a turn on the whole case

A case document is tens of kilobytes and every tool call pays for the whole context again:
search for the relevant entry and read that range, plus the last lines (Timeline, Lifecycle).
`fix.md` and the unpacker's JSON are small; read them in full.

## Version baseline

`fix.md` starts with `# based on: app <version>, porter <version>, fixed <date>` when the
author closed the case properly. Compare `porter <version>` with `$NX2A_REPO/porter/__init__.py`
and the app version with `agent/runtime/manifest.json`. A mismatch is a risk statement, not a
refusal: say what could differ, then verify on this phone. A package with no baseline line
still applies; say that the baseline is unknown.

## Apply order

The fix never touches the tool tree: it lands as a build config under `configs/`.

1. Ingest the original zip (the tool unpacks and detects the layout itself - do not unzip
   anything by hand):

   ```sh
   python3 $NX2A_REPO/tools/gamespec_migrate.py ingest "<the zip>" --json
   ```

   The JSON's `config` is the new folder under `configs/`: profile tables in
   `profile/<title ID>/`, the changed files as full copies in `overlay/`, the package's
   `orig/` before-images recorded as the manifest's exact baselines. A refusal (red lines:
   keys, game files, paths outside the tree) is relayed as it is; never work around it by
   copying files into the tree.

2. The game already has a config? Merge into it with `--update` (the same command plus the
   flag). Clean hunks land; conflicts keep the local version and the report lists them -
   name the survivors in your answer.

3. Nothing is applied by `git apply` and nothing is copied into `$NX2A_REPO`: a config build
   stages a copy of the tree and lays the config's overlay over it.

## A local case already exists

The unpacker leaves the local case alone and puts the package in
`$NX2A_HOME/import/unpacked/<title ID>/`. Merge deliberately:
- keep the player's `events.jsonl` and their own case document; do not copy the imported
  `spec.md` over them;
- read the imported entry and, if it applies here, append it to the local case rather than
  replacing it - the local Timeline is the player's own history;
- the config side is the `--update` merge above: conflicts stay local and are named;
- say clearly in the answer what came from the package and what stayed local.

## Verify and close

- Rebuild with the config: `cd $NX2A_REPO && python3 -m porter.phone_cli rebuild-runtime
  <the game's data pack> --config <config name> --progress json`, or tell the player to use
  管理 → 重新构建 and pick the config. The build stages the tree, so the tool tree stays clean.
- Run the game and check the symptom. A failure belongs in the case as `not-fixed` with the
  evidence; success is `fixed` with what showed it.
- Close the case per `gamespec.md`: status, one line naming the config folder (the config's
  manifest is the fix's inventory), the lesson in `local-cases.md` (one line, newest first),
  Lifecycle, and the `## Case index row` JSON.
- Leave the `nx-case` block to the main session; it is the player-facing state card.
