# Dino

A runner game on the device display: the dino runs automatically, obstacles scroll in, and the player jumps to survive. Gameplay geometry (sprite, cactus obstacles, spawn distance, gravity and scroll speed) scales from a 320×240 baseline, so the same package plays proportionally on smaller and larger panels; background art keeps its pixel detail. Explicit `args` overrides stay absolute.

## Requirements

- A display.
- Touch input, a GPIO button, or both. Default input mode follows the touch capability; pass `input_mode: "button"` with `button_gpio` in `launcher.json.args` for button-only boards.

## Controls

- Tap the screen or press the configured GPIO button to start, jump, and retry after a game over.
- Pause and exit use the on-screen controls; the exit control returns to the Launcher.
- Runs continuously unless `args.run_ms` is set above 0.

## Launch options

Defined at the top of `scripts/dino.lua` and read from `launcher.json.args`: `run_ms`, `frame_ms`, `scale`, `gravity`, `jump_v`, `scroll_v0`, `scroll_max`, `scroll_acc`, `spawn_min`, `spawn_max`, `input_mode`, `button_gpio` / `key_gpio`, `button_active_level`, `button_long_press_ms`, `button_short_press_ms`, `enable_touch`, `enable_button`.

## Installation and launch

Install the complete `dino/` package under `apps/` in the device's DATA root, then publish it with `publish_app`. Resolve the DATA root through the device storage API rather than assuming `/fatfs`. Write scripts and assets first, then `launcher.json`.

`launcher.json` contains launch settings and an embedded `catalog` object for the site listing; the device ignores `catalog`.

## Implementation

`scripts/dino.lua` draws with the plain `display` module, reads touch snapshots or a `button` handle, and paces frames with `delay`. It reads no other App's files and calls no capability.
