# Sprite effects (`qray/sprite_effects.h`)

Replaces sprite effects — steam jets, smoke, sparks, flames, bubbles — by the SDK's
volumetric smoke and GPU particles. Header-only C++20 on top of the public `qray.h`
API; the CPU core (rules, sprite tracking, smoke simulation, emitter routing) needs
no GPU. All values are in meters, seconds and m/s.

## Host integration (about 20 lines)

1. `Runtime::SetRules` / `SetCustomEmitters` / `SetHostCallbacks` on the main thread,
   between frames (map load, editor apply). Tables are published immutable.
2. In the sprite draw: `if (rt.ShouldHide(name, origin, &keepLight)) { draw only the
   sprite's light if keepLight; return; }`. Lock-free, safe from parallel draw tasks.
3. Once per frame, after every sprite has been collected: fill an `Observation` per
   sprite and call `Step(simTime, dt, frozen, camera, obs, n)`, then `Submit(instance)`
   and upload `TakeBursts()` with `qrSpawnParticleBurst`.

## How a sprite becomes an effect

| Sprite behaviour | Tracking | Result |
| --- | --- | --- |
| Short-lived puffs that fly (a QuakeC steam jet) | `PuffStream` / `Auto` | Births within 0.45 m share one virtual **nozzle**; its direction is the puffs' velocity. The nozzle stops 0.35 s after the last birth, so triggers and pulsing work. |
| A sprite that stays (a torch glow) | `Continuous` / `Auto` | An emitter that lives while the sprite is observed. |
| One-shot (an explosion) | `BurstOnSpawn` | One burst when the sprite appears or its animation frame wraps. |

`Auto` decides from the velocity the host reports (`prevOrigin`/`prevDt`) or measures;
a sprite never seen moving becomes continuous after three observations. An id that
was unseen for a step, or jumped more than 2 m, is a new sprite (entity slots are reused).

Direction (`DirMode::Auto`): velocity, then entity forward, then wall normal, then +Z.

## Layers

Each effect has a volumetric **smoke** layer (the existing `SMOKE` raster pipeline,
cluster-lit) and a **GPU particle** layer (emitters/bursts, optional curl-noise field).
Presets: `SteamJet`, `SmokePlume`, `FireEmbers`, `SparksShower`, `WaterBubbles`,
`MagicMist`, `SteamDroplets`.

## Limits

- 2048 smoke puffs (oldest recycled, counted in `DroppedPuffs`), 128 GPU emitters and
  `QR_MAX_VECTOR_FIELD_VOLUMES` curl fields, nearest to the camera first.
- `Submit` replaces the frame's emitter and field lists: a host that uploads emitters or
  fields itself must merge them.
- A per-map override that hides sprites must cover the whole jet with `matchRadius`:
  flying puffs are matched by their own position, not by the nozzle's.
- Smoke puffs are sorted back to front per frame; blended raster order is otherwise the
  host's responsibility (see `api.md`).
