# creedfish-fair

This branch is Creedfish with fair luck, plus a small bridge that lets an outside referee ask
Commander Wars' AIs for moves.

- **Creedfish** (`CoordinatedAi`, AI type `-4`) is TheMasterCreed's whole-turn planning AI for Commander Wars.
- **Commander Wars** is by Robosturm and contributors (https://github.com/Robosturm/Commander_Wars).
- Both are LGPL-3.0, and so is this branch.

The branch starts from Creed's newest Creedfish branch, `v514-on-engine-opt`, at
`780e12c63eb765d16a5783d211dc3fd68e77a7d2` (2026-12-11, v5.15). That's the newest code, it includes his
engine speedups, and it's the build these changes were tested on. `creedfish-v514` (2026-12-08) is an older
squashed snapshot of the same AI. Nothing here is endorsed by Creed or Robosturm. Bugs in these changes
are ours.

## 1. No luck peek

Upstream, Creedfish picks a nonce each turn (`CoordinatedAi::ensureTurnLuckNonce`) and seeds each of its
own attacks from it (`computePeekedShotSeed`). It then plans with the exact damage each seed will roll. A
human or any other AI only knows the luck range, so this is an edge they don't have, and it can't work
anywhere the luck comes from a referee.

Two changes, marked `creedfish-fair:` in the code:

- `ai/coordinator/damageoracle.cpp`, `DamageOracle::setLuckPeek`: now only calls `clearLuckPeek()`.
  Every damage query uses `DamageQueryMode::Average`, the same average-luck estimate Creedfish already
  uses for enemy shots.
- `ai/coordinator/engineactionbuilder.cpp`, `Coordinator::buildEngineAction`: drops the turn's luck nonce,
  so a planned attack never gets a seed (`GameAction::setSeed`).

The coach overlay's copy of the peek (`creedfishcoach.cpp`) builds only with `COW_CREEDFISH_COACH`, which
is off by default, and is left as is.

## 2. The AI bridge (`bridge/`, hooked in `coreengine/workerObject.cpp`)

Set `CW_BRIDGE=1` and the game, once loaded, works as a move server:

1. It reads one JSON position per line on stdin: AWBW terrain ids, buildings and owners, units (hp,
   fuel, ammo, capture, cargo), players (CO, funds, power meter, team), day, the player to move, and
   rules (fog, weather, powers, banned units, funds per property, AI type, AI behavior).
2. It loads the position into a `GameMap` with Commander Wars' own AWBW importer and tables.
3. It asks the chosen AI (`ai`: a `GameEnums::AiTypes` value, `-4` for Creedfish) for its next action
   with `process()`.
4. It writes that action as one JSON line on fd `CW_BRIDGE_FD` (default 3) and doesn't perform it. The
   caller plays the action in its own referee and sends the next position.

Settings:

- `CW_BRIDGE_TRIES` (default 4): how many `process()` calls to wait for an action.
- `CW_BRIDGE_BATCH_BUILDS=1`: plays each build on the bridge's own map and asks the same AI again, then
  returns all the builds in `"actions"`. Builds involve no luck, so this is exact. It saves re-solving
  Creedfish's production for every unit it buys.

The bridge's map gets AWBW's win conditions as victory rules: losing your HQ, or losing all your units,
loses the game (`VICTORYRULE_NOHQ`, `VICTORYRULE_NOUNITS`). Creedfish's HQ-race checks read these rules.
Only actions AWBW has are allowed. Each player gets a single CO, no ranks and no CO units.

## 3. Build fixes for Qt 6.4 (Ubuntu 24.04)

These change no behavior:

- `QString::removeFirst` becomes `remove(0, 1)`.
- `QThread::sleep(chrono)` becomes `msleep`.
- The audio poll timer is built only when `AUDIOSUPPORT` is on.
- The Qt 6.5-only includes `<QtEnvironmentVariables>` and `<QtLogging>` become `<QtGlobal>`.

Build:

    cmake -G Ninja -DCMAKE_BUILD_TYPE=Release -DSCRIPTSOURCESUPPORT=OFF -DAUDIOSUPPORT=OFF \
      -DUPDATESUPPORT=OFF -DPRECOMPILEDOPENSSL=ON -DOPENSSL_USE_STATIC_LIBS=OFF ..
    ninja commander_wars

Run it as `CW_BRIDGE=1 QT_QPA_PLATFORM=offscreen ./commander_wars --noUi --noAudio --mods mods/awds_unit`.

## 4. One AI per game (`CW_BRIDGE_KEEP=1`)

By default the bridge loads every position into a fresh map with a fresh AI. Creedfish plans a whole
turn at once, so a fresh AI re-ran that plan for every single action, and the replans used up the
turn's work pool before the build phase. With `CW_BRIDGE_KEEP=1` and a `"game"` key in the position:

- The bridge keeps the map and one AI per player for the whole game.
- Each new position is synced into the live map: building owners, day, funds, power meters, weather,
  and units, matched by `uid`, then by tile, type and owner; new units are spawned, gone ones removed,
  cargo reloaded.
- So Creedfish keeps its turn plan, its build queue and its memory between actions, as it does in a
  normal Commander Wars game.

## 5. Work and time knobs (environment, all off by default)

Creedfish's search is bounded by work units, not wall-clock time, so a game replays identically on
any machine. These knobs change the bounds and keep that property:

- `CREEDFISH_WORK_SCALE` (default 1): scales the per-turn work pool (`UNIFIED_FULL_SEARCH_WORK_BUDGET`).
- `CREEDFISH_PROD_HORIZON`: caps the production model's lookahead in turns (default 10; at least 2).
  Building the production model takes most of a build decision's time, and its cost grows with the
  horizon.
- `CREEDFISH_MODEL_WORK`: caps the work units the production model may use.
- `CREEDFISH_PROD_RESERVE` (a fraction): holds back part of the turn's pool for production.
- `CREEDFISH_GREEDY_ON_EXHAUST=1`: when the exact build search runs out of work, merge the greedy
  fallback's orders instead of returning a partial plan.
- `CREEDFISH_BUILD_DEADLINE_MS` (off by default; 90000 in `stdio` mode): a wall-clock backstop for one
  build decision. When it runs out, production's work meters refuse every further charge, so the
  searches return what they have; if that is no orders, it plans again on the model already built with
  a small work budget (500k units). Each time it fires it prints `[creedfish-deadline] fired ...` to
  stderr. **This makes that decision depend on the machine's speed**, so it can differ between runs
  on different hardware or under load. Parts of building the production model are not metered at all
  and still run to the end, so the backstop shortens a slow decision without bounding it exactly.
- `CREEDFISH_PROD_LOG=1`: one stderr line a production plan (funds, orders, saved, work, times) and one a
  build order (unit, tile, utility).

What the knobs buy, measured on 2 vCPUs a bot (2026-12-24/25, Andy mirror, 30 days, 5 maps with both
seats, 90 s backstop on throughout):

| Variant | Head to head vs A (same 10 starts) | Backstop fired |
|---|---|---|
| A: scale 0.1, horizon 8 | A against itself: 4-6 | 1.7% of plans |
| B: scale 0.4 | 2-8 | 3.3% |
| C: scale 1.0 | 2-8 (7 of 10 games move for move the same as B) | 3.9% |
| D: horizon 10 | 2-8 | 2.4% |
| E: `COW_DISABLE_DIRTY_DESCENT` | 3-7 | 2.4% |

Against two other bots (6 games each), B and C did no better than A.

- Above scale 0.4 the extra work is not used: the movement and attack search converges first, so B
  and C played the same games. Production does take more work, and the backstop cuts it.
- No variant beat A. Pooled, the variants won 9 of 40 games against it, while A against itself
  split 4-6. B and C played mostly the same games, so those 40 games are not independent, and ten
  paired games resolve only differences of about 30 points of win rate. There is no sign that more
  work helps, and some sign that it hurts.
- So the `stdio` defaults stay at scale 0.1 and horizon 8, the cheapest setting measured.

## 6. Sealed build (`commander_wars stdio`, `sealed/`)

`commander_wars stdio` speaks libaw-arena's sealed bot contract (`libaw-obs-v1` observations in on
stdin, one strict action JSON line out on stdout). It needs the connector linked in at build time
(`CREEDFISH_GLUE_LIB`): observation to position, legality, action to strict JSON. The connector is
open source in libaw-arena,
[`connectors/creedfish`](https://github.com/collinjackson/libaw-arena/tree/main/connectors/creedfish)
(MIT OR Apache-2.0). In this mode:

- stdout carries only replies; everything else goes to stderr.
- The bridge runs with `CW_BRIDGE_KEEP=1` and `CW_BRIDGE_BATCH_BUILDS=1`.
- Nothing is written to disk: no settings file, user data, base directories or console log
  (`Settings::sealedNoWrites`), and the news download, the one network request at start-up, is skipped.
- Unless set in the environment: `CREEDFISH_WORK_SCALE=0.1`, `CREEDFISH_PROD_HORIZON=8`,
  `CREEDFISH_BUILD_DEADLINE_MS=90000`, `COW_UNIFIED_THREADS=2` (measured on 2 vCPUs: median decision
  22 ms, p99 24 s; without the backstop, 6 of 17,636 decisions took over 120 s).
- Without `CREEDFISH_GLUE_LIB` the build is unchanged.

`sealed/Dockerfile` builds it reproducibly. To build it:

    git clone -b creedfish-fair https://github.com/collinjackson/Commander_Wars && cd Commander_Wars
    git checkout 2ca9cae02a17227e6e362b4498aee0c23b7fd6ad
    git submodule update --init 3rd_party/opennn
    # put qtbase- and qtdeclarative-everywhere-src-6.8.3.tar.xz from download.qt.io in sealed/qt-src/
    docker buildx build --target out --output type=local,dest=out -f sealed/Dockerfile .
    sha256sum out/creedfish

It should print `d4c954c093a1221b8239b92c7fd3e60170492e70d6c7a608a917418b6d31a241`: the binary sealed in
Creedfish's verified bundle (libaw-arena bots.json, commitment `sha256:355692e8…`), built from commit
`2ca9cae0`, the commit its registry entry names. Later commits on this branch change only this file.

The commitment in the registry is SHA-256(`awbw-cs-commit-v1` ‖ salt ‖ SHA-256(binary) ‖ SHA-256(env
file)) (libaw-arena `sealed/transcript`). For Creedfish only, both are published, so anyone can match
the rebuilt binary to it:

- salt: `edd9aecf6cd5de06212b3d7a0c5c1275ee9f4dee3c1d79b822af7c3d76f4f20d`
- SHA-256 of the env file (the four settings listed above): `d21166aa1e1ca3b506979a0b4f77e0a2b3ad1a4498549f0c4b96581521ebeaf1`

With the binary built as above, this prints `355692e8eb10cfa1b16de793990c0cf081e47e57964c66ac1a6064e7ecc696b7`:

    python3 -c 'import hashlib; h=lambda b: hashlib.sha256(b).digest(); print(hashlib.sha256(b"awbw-cs-commit-v1" + bytes.fromhex("edd9aecf6cd5de06212b3d7a0c5c1275ee9f4dee3c1d79b822af7c3d76f4f20d") + h(open("out/creedfish","rb").read()) + bytes.fromhex("d21166aa1e1ca3b506979a0b4f77e0a2b3ad1a4498549f0c4b96581521ebeaf1")).hexdigest())'

The stages:

- **qt**: Debian 12 pinned by digest, packages from a dated snapshot.debian.org, Qt 6.8.3 (qtbase,
  qtdeclarative) built static from sha256-checked tarballs (`build-qt-static.sh`).
- **glue**: the connector, a Rust static library, fetched from libaw-arena at a pinned commit and
  built `--locked` with remapped paths.
- **bot**: Commander Wars with `AUDIOSUPPORT=OFF UPDATESUPPORT=OFF SCRIPTSOURCESUPPORT=OFF` (as tested), linked against the
  static Qt, libstdc++ and libgcc. A stub `libGL.a` (`gl-stub.sh`) stands in for libGL, which the
  headless bot never calls. Paths are remapped, timestamps fixed (rcc file times, Qt's mime database
  compressed with `gzip -n`), and there are no build ids.

Two builds from scratch (no cache) gave the same bytes. The binary needs only libc, libm and the
loader (the build checks its `NEEDED` list), which the sandbox's distroless root provides.

## 7. Known weakness: banked funds

Measured over 1,098 production plans (1v1 and 2v2, settings as in `stdio` mode), production often
leaves funds unspent with factories open. This is the model's choice, not a bug in these changes:

- It values combat units far below capturers: a Tank (7k) at 0-1k of utility, a Piperunner (20k) at
  about 1k, against 6-13k for an Infantry that can reach a property.
- So on days with nothing to capture, saving wins: 62 plans (6%) saved everything, and many more kept
  15-55k with factories open. It then spends in bursts on expensive units (Piperunner, Md Tank,
  Battleship).
- In 2v2 Creedfish teams ended day 20 with about 60-70% of a search bot team's army value.
- At work scale 0.1, 142 plans (13%) also ran out of work units.

Against a stronger bot this shows from the first days. In two losses (maps 61748 and 80184), Creedfish had
more properties on day 4 but by day 7 had 9-15k of army against 25-26k. Over 260 plans of one variant,
it held on average 6k of 12k funds through day 8 and 21k of 36k after that. Early plans buy Infantry
for captures. A Mech, Recon or Tank gets a combat value of 0-1.3k until contact, so the rest is
saved, then spent at once on a Mega Tank. The funds and CO (Andy mirror) it plans with match the
referee's. The backstop cut 1.7% of plans, and 1-2% of
plans ended with no orders while funds were available. About 3% of Commander Wars' moves are not
legal in AWBW (movement costs differ) and are cut to the nearest legal tile.

This branch leaves Creed's valuation as it is.
