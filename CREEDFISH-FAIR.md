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
