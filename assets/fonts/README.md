# 字体资产

系统壳（`components/common/system_ui`）通过 LVGL `tiny_ttf` 直接读 TTF 字形，所以这里的文件必须是 **TrueType（`glyf` 轮廓）**，不能换成 CFF/OTF。

| 文件 | 大小 | 覆盖 | 用途 |
| --- | --- | --- | --- |
| `esp-claw-cjk-regular.ttf` | 8.24 MB | 32,943 个码点：ASCII 95、Latin-1 96、通用标点 34、CJK 标点 64、平假名/片假名 189、CJK 统一汉字 20,976、韩文音节 11,172、韩文兼容字母 93、全角/半角 224 | 系统壳默认字体，中/英/日/韩混排 |
| `NotoSansSC-CJK.ttf` | 7.04 MB | ASCII + CJK 标点 + 20,976 汉字 + 全角符号，无假名、无韩文 | 旧 SD 卡遗留文件，仍被识别为次选字体 |
| `NotoSansSC-Regular-sub.ttf` | 3.17 MB | GB2312 常用汉字 + LVGL/FontAwesome 图标 | Lua App 的 `lvgl.font_load()` 默认字体 |

固件只读 SYSTEM 镜像里还烘焙了一份 `NotoSansSC-Regular-sub.ttf`（1.18 MB，3,945 个码点），作为 SD 卡缺失时的开机回退；源码在 `application/edge_agent/fatfs_image/system/fonts/`。

`NotoSansSC-CJK.ttf` 只作为旧 SD 卡的兼容候选，**不进入 git**（体积 7 MB 且被新字体完全覆盖）；本地保留时会被投放脚本一并复制，删除后系统壳自动跳过这一级。仓库只跟踪 `esp-claw-cjk-regular.ttf`、`NotoSansSC-Regular-sub.ttf`、本说明和授权文本，总约 11.4 MB。全部设备的静态资产清单见 [`../README.md`](../README.md)。

投放后可用 `pwsh -File tools\check_assets.ps1` 校验仓库资产，或用 `pwsh -File tools\check_assets.ps1 -Root <DATA 根> -Strict` 校验 SD/U 盘目标。

## 放在哪里

系统壳按路径 `fonts/esp-claw-cjk-regular.ttf` 依次查 `CLAW_PATH_DATA` 和 `CLAW_PATH_SYSTEM`。DATA 根由 `claw_paths` 在启动时决定：

- 有 SD 卡：SD 挂载点，例如 `/sdcard`；
- 没有 SD 卡：flash 的 FATFS 分区 `/fatfs`。

所以下面三种位置都能生效：

1. `<DATA 根>/fonts/esp-claw-cjk-regular.ttf`（推荐，`tools/provision_assets.ps1 -Root <DATA 根>` 会自动复制）；
2. `<DATA 根>/fonts/...`，即把字体放进 storage 分区的 `fonts/`；需要 storage 分区足够大（8.24 MB 字体放不进当前 1.4 MB 的 16 MB 布局，32 MB 布局的 12 MB storage 可以，源目录是 `application/edge_agent/fatfs_image/storage/`）；
3. `application/edge_agent/fatfs_image/system/fonts/`，随固件烧进只读 SYSTEM 分区；同样受 4.2 MB 分区上限约束，只适合放小回退字模。

也可以在设备联网后，用中控台 Files 页把字体上传到 DATA 根的 `fonts/`，重启系统壳即可加载。

Lua App 走的是 `lvgl.font_load()`，当前实现会把整份 TTF 读进 PSRAM，所以默认只用 `NotoSansSC-Regular-sub.ttf`（GB2312 + 图标）。不要在 App 里用 `lvgl.font_load("fonts/esp-claw-cjk-regular.ttf")` 加载 8.24 MB 全量字模；需要全量字模的 Lua 界面应先改成 LVGL 文件流式加载。

## 缺少字体时的行为

1. 先试调用方传入的 `font_path`；
2. 再试 `fonts/esp-claw-cjk-regular.ttf`；
3. 再试旧名 `fonts/NotoSansSC-CJK.ttf`；
4. 最后回退到 SYSTEM 里的 1.18 MB 子集。

每一步都会先在 DATA 根查、再在 SYSTEM 根查。四步都失败时串口日志会打印 `ui font load failed after N candidate(s)`，UI 仍可启动，只是文字可能缺字。

## 重新生成

`esp-claw-cjk-regular.ttf` 由 Noto Sans SC（CJK/假名/拉丁）与 Nanum Gothic（韩文音节）合并而来，生成脚本见 [`tools/font_full/`](../../tools/font_full/README.md)。两个源字体都是 SIL OFL 1.1，授权与版权见 [`LICENSE-OFL.txt`](./LICENSE-OFL.txt)。
