# ESP-Claw emoji assets

Borrowed from `xiaoling-s31` `main/resource/assets/emoji`.

The original folders use Chinese names. This copy renames them to ASCII so
FATFS long-name handling does not depend on code page 437:

| Original | ASCII | Frames |
| --- | --- | --- |
| 待机 | idle | 5 |
| 聆听 | wakeup | 28 |
| 说话 | speaking | 16 |
| 等待 | wait | 8 |
| 休眠 | sleepy | 41 |
| 充电 | charge | 22 |
| 开心 | happy | 21 |
| 伤心 | sad | 19 |
| 生气 | angry | 16 |
| 撒娇 | coquettish | 24 |
| 大笑 | laugh | 23 |

Copy this whole directory to the device DATA root (SD card `/sdcard/emoji`,
or `/fatfs/emoji` without a card). The build also bakes a copy into
`/system/emoji` from this same directory:

```text
<DATA root>/emoji/
  idle/blink_000.png ...
  wakeup/wakeup_000.png ...
  ...
```

Important: the current player checks `/system/emoji` first and only falls back
to `/sdcard/emoji`, so an SD copy is a backup/override candidate rather than the
active source while SYSTEM contains the baked copy. To make DATA win, swap the
two branches in `system_ui_emoji_create_locked()` and rebuild.

The player in `components/common/system_ui/src/emoji_player.c` uses only
`idle`, `wakeup`, `wait`, `speaking`, and `sad`; the rest are kept for later
state mapping. It reads PNGs directly from the chosen root; no JSON parse and
no pre-decode are needed for the first version.
See [`../README.md`](../README.md) for the full asset and provisioning table.
