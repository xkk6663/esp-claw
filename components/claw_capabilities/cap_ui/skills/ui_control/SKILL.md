---
{
  "name": "ui_control",
  "description": "Drive the device screen and running Launcher apps through native UI and semantic app actions: switch system pages, launch/stop/query apps, and invoke named actions such as jump, flap, tap, pause, restart, and state. Use when the user asks the agent to open a screen, launch an app, play a built-in game, or operate an app without screenshots or raw touch injection.",
  "metadata": {
    "cap_groups": [
      "cap_lua",
      "cap_ui"
    ]
  }
}
---

# UI Control

Use this skill when the root agent should act on the device UI. This is native control, not a screenshot-plus-touch loop: pages are switched through System UI APIs and apps expose named semantic actions.

## Tools

| Tool | Purpose |
| --- | --- |
| `ui_show_page` | Switch to `home`, `chat`, or `app_store`. Stops a running display app first. |
| `ui_launch_app` | Launch a visible Launcher app by `app_id`. Replaces the running display app. |
| `ui_active_app` | Report what is on screen: running app, `chat`, `home`, or another system page. |
| `ui_stop_app` | Stop the running display app and return to `home`. |
| `ui_app_action` | Invoke a named action exposed by the running app. Returns the app's JSON result. |

All five tools are root-agent-only. Do not delegate UI control to a sub-agent.

## Workflow

1. Activate this skill.
2. Read `device_capability_map` when the request also needs a new app or a hardware capability.
3. Call `ui_active_app` to see the current page or running app.
4. Call `ui_launch_app` with an exact visible `app_id`. Do not guess an id; use the capability map's built-in App ids or list the Launcher entries.
5. Call `ui_app_action` with `app_id`, `action`, and optional `args`. Start with `state` to learn the app's current state. Use a `timeout_ms` between 1000 and 5000 for a newly launched app.
6. Drive the app by semantic actions: `jump`, `flap`, `tap`, `catch`, `pause`, `restart`, then `state` again.
7. Call `ui_stop_app` or `ui_show_page` when finished.

Example: play one round of Dino.

```json
{"page":"app_store"}
```

```json
{"app_id":"dino"}
```

```json
{"app_id":"dino","action":"state","timeout_ms":3000}
```

```json
{"app_id":"dino","action":"jump"}
```

## Built-In App Actions

Firmware-baked apps currently expose these actions. A DATA app with the same id may shadow the built-in version and must expose the same action names to remain compatible.

### `dino`

- `state` → `{score,best,over,on_ground,y,speed}`
- `jump` → starts a jump when on the ground; returns state
- `restart` → resets the run; returns state

### `flappybird`

- `state` → `{state,score,best,y,vy}` where `state` is `title`, `playing`, or `crashed`
- `flap` → starts a round if needed, then flaps; returns state
- `restart` → starts a playing round; returns state

### `cloud_whack`

- `state` → `{score,time,mole,paused,over,running}` (`mole` is the active hole index 1-6)
- `tap` with `{"index":1}` → hits the active mole if the index matches
- `tap` with no args → hits the current mole directly (preferred for unattended play)
- `pause` → toggles pause
- `restart` → resets score and timer

### `cloud_catch`

- `state` → `{x,y,size,score,paused,over,running}`
- `tap` with `{"x":120,"y":80}` → taps a point; hits the moving brick when inside its padded bounds
- `catch` → hits the brick at its current position without coordinates
- `pause` → toggles pause
- `restart` → resets score and brick position

## Custom App Contract

A custom Launcher app can participate in native control without LVGL object access or touch injection. It must do two things:

1. Register named handlers before entering its main loop.
2. Call `app_control.process()` cooperatively from its own loop.

```lua
local json = require("json")
local control = require("app_control")

local score = 0

local function state()
    return json.encode({ score = score, running = true })
end

control.register({
    state = state,
    score = function(args)
        local data = json.decode(args or "{}")
        score = score + (tonumber(data.points) or 1)
        return state()
    end,
})

while running do
    control.process()
    -- draw one frame
    delay.delay_ms(33)
end
```

Rules:

- Every handler must return a JSON string. Return `state()` after an action so the caller can observe the result.
- `args` arrives as a JSON string, or `nil` when the caller passes no args. Decode it with `json.decode`.
- Actions are cooperative. A handler runs on the app's own Lua task; never call into another Lua state from a capability.
- `control.process()` takes at most one pending action per call. Call it every frame.
- If the app stops, pending actions fail. Do not leave a request waiting without a loop.

## Boundaries

- This skill does not provide screenshots, pixel inspection, or raw touch injection. Use an app action when available.
- It cannot operate arbitrary LVGL widgets inside another app. A custom app must expose an action.
- System C pages (`home`, `chat`, `jobs`) are switched by page name; they are not Lua apps.
- Stopping a display app is required before switching pages. The tools do this automatically.
