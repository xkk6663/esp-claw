---
{
  "name": "camera_vision",
  "description": "Capture one photo from the board camera and inspect it with the vision LLM.",
  "metadata": {
    "cap_groups": [
      "cap_lua",
      "cap_llm_inspect"
    ]
  }
}
---

# Camera Vision

Use this skill when the user asks the device to look at something, take a photo,
or answer a question that depends on what the camera sees.

## When to use
- “看看我 / 看看这个 / 镜头里是什么 / 拍张照”
- “我手里拿的是什么 / 桌上有什么 / 识别一下这个”
- Any request where a fresh camera frame is required before answering.

## Workflow
1. Run the capture script with `lua_run_script`:
   ```json
   {
     "path": "{CUR_SKILL_DIR}/scripts/camera_snapshot.lua",
     "timeout_ms": 20000
   }
   ```
2. The script prints one line starting with `CAMERA_PATH=`. Use the absolute
   path after `=` as the `path` argument.
3. Call `inspect_image` with that path and a prompt that includes the user’s
   actual question plus enough scene context:
   ```json
   {
     "path": "/sdcard/camera.jpg",
     "prompt": "Describe what is in front of the camera and read any visible text."
   }
   ```
4. Answer from the returned analysis. If capture fails, say the camera is
   unavailable or busy and do not invent image contents.

## Rules
- Capture only once per user request unless the first frame is clearly unusable.
- Do not call `inspect_image` before a successful capture.
- Do not reuse an old `/sdcard/camera.jpg` if the capture script failed.
- Keep the analysis prompt specific: object, scene, visible text, or a yes/no
  check the user asked for.

## Failure mapping
- `no capture video device` — camera not detected or board has no camera.
- `camera.open` error — camera busy, likely a Lua camera/vision job is running.
- `timeout` — sensor not producing frames; retry once, then report failure.
