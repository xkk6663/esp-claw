# Flappy Bird

Flap a bird through the gaps between scrolling pipes on the device display, with pixel-art style rendering and simple tone sound effects. Pipe width, gap, ground height, bird size and all velocities scale together from a 320×240 baseline, so the jump arc and spacing stay proportional on any panel; background art keeps its pixel detail.

## Requirements

- A display.
- Touch input, or a GPIO button when `input_mode` is `button`.
- Optional speaker output for flap / score / crash tones; audio failures are ignored.

## Controls

- Tap the screen (or press the configured button) to flap; each flap resets the vertical velocity.
- Colliding with a pipe or the ground ends the run, then tap again to restart.
- Exits after `args.run_time_ms` (default 180000) or when the App is stopped.

## Launch options

Read from `launcher.json.args`: `input_mode` (`touch` or `button`), `button_gpio` / `pin`, `active_level`, `run_time_ms`, `sample_rate_hz`.

## Installation and launch

Install the complete `flappybird/` package under `apps/` in the device's DATA root, then publish it with `publish_app`. Resolve the DATA root through the device storage API rather than assuming `/fatfs`. Write scripts and assets first, then `launcher.json`.

`launcher.json` contains launch settings and an embedded `catalog` object for the site listing; the device ignores `catalog`.

## Implementation

`scripts/flappybird.lua` draws with the plain `display` module, optionally builds short PCM tones through `audio`, and reads touch or a `button` handle. It reads no other App's files and calls no capability.
