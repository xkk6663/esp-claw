# 设备资产清单

本目录只放**随仓库分发、最终落到设备上**的静态资产。运行期产生的
`sessions/`、`memory/`、`inbox/`、`scripts/`、用户安装的 App、拍照生成的
`camera.jpg`、语音回复 WAV 都属于用户数据，**不要提交到 git**。

## 资产分三层

| 层 | 位置 | 谁生成 | 典型内容 |
| --- | --- | --- | --- |
| 仓库源资产 | `assets/`、`plugin_apps/`、`fatfs_image/`、`components/*/skills/` | git | 字体、emoji、WiFi App、相机 Skill、storage 种子、`.recovery` 种子 |
| SYSTEM 只读镜像 | `/system` | `idf.py build` 时打包 | 内置 Skill、内置 App、emoji、WiFi App、回退字体、人设、恢复种子、Lua 脚本/文档 |
| DATA 根 | 有 SD 时 `/sdcard`，无 SD 时 `/fatfs` | 烧录 storage 分区，或 SD 投放脚本 | 全量字体、可选覆盖资产、storage 种子、用户数据 |

关键点：**有 SD 卡时 flash 的 storage 分区不会挂载**。因此只烧 `storage`
分区的种子不会出现在 SD 上，需要 `tools/provision_assets.ps1` 显式复制到
SD 根。

## SD / DATA 根需要的资产

| 目标路径 | 仓库源 | 必要性 | 规格 | 缺失时 |
| --- | --- | --- | --- | --- |
| `fonts/esp-claw-cjk-regular.ttf` | `assets/fonts/esp-claw-cjk-regular.ttf` | **必需**（完整体验） | 8,645,468 B / 32,943 码点 | 回退旧名 `NotoSansSC-CJK.ttf`，再回退 SYSTEM 1.18 MB 子集；日文假名/韩文会缺字 |
| `fonts/NotoSansSC-Regular-sub.ttf` | `assets/fonts/NotoSansSC-Regular-sub.ttf` | 建议 | 3,326,176 B / GB2312 + LVGL 图标 | 使用 SYSTEM 的 1.18 MB 子集，常用中文和图标仍可用 |
| `emoji/` | `assets/emoji/` | 可选 | 224 个文件 / 452,059 B（11 个状态 + README） | 回退 `/system/emoji`；当前播放器始终优先 SYSTEM，见下文 |
| `apps/wifi/` | `plugin_apps/wifi/` | 可选 | 4 个文件 / 12,287 B | 回退 `/system/apps/wifi` |
| `skills/camera_vision/` | `application/edge_agent/fatfs_image/system/skills/camera_vision/` | 可选 | 2 个文件 / 3,353 B | 回退 `/system/skills/camera_vision` |
| `skills/light_switch/`、`skills/plan_mode/`、`skills/scheduled_task/` | `application/edge_agent/fatfs_image/storage/skills/` | **功能需要**（用 SD 时） | 6 个文件 / 30,486 B | storage 分区不挂载，这三个 Skill 不会出现在 DATA；SYSTEM 里没有同名副本 |
| `static/ESP-Claw.png` | `application/edge_agent/fatfs_image/storage/static/ESP-Claw.png` | 建议 | 1,071 B | 启动图/Logo 可能缺失；SYSTEM 没有同名静态图 |
| `persona.md` | 无固定仓库源；SYSTEM 有一份 | 可选 | ≤ 4 KB | 回退 `/system/persona.md` |
| `.recovery/memory/`、`.recovery/router_rules/`、`.recovery/scheduler/` | `application/edge_agent/fatfs_image/system/.recovery/` | **不需要手工复制** | 5 个文件 / 7,787 B | 启动时 `app_fs` 自动从 `/system/.recovery` 补到 DATA 根，仅补缺失文件 |

以上除旧版 `NotoSansSC-CJK.ttf` 外合计约 12.47 MB；旧版字体本地存在时会再多
7.38 MB，不影响新字体加载。

说明：

- `light_switch` / `plan_mode` / `scheduled_task` 的源在 `fatfs_image/storage/`，
  只烧进 flash 的 storage 分区。SD 作为 DATA 根时 storage 不挂载，所以必须
  由投放脚本复制到 SD，否则这三个 Skill 不会出现。
- `.recovery` 的 memory、router rules、scheduler 默认项由 `app_fs_init_storage()`
  在启动时递归补齐；已有文件不会被覆盖，因此坏文件不会被自动修复。
- `persona.md` 读取顺序是 DATA 根优先、SYSTEM 回退；想改人设时在 SD 根放一份
  即可，不需要改固件。

投放完成后的 SD 根应至少是这样：

```text
<SD 根>/
  fonts/
    esp-claw-cjk-regular.ttf      # 必需
    NotoSansSC-Regular-sub.ttf    # 建议
  emoji/
    idle/blink_000.png ...
    wakeup/wakeup_000.png ...
    ...
  apps/
    wifi/
      launcher.json
      scripts/main.lua
      assets/icon.jpg
      README.md
  skills/
    camera_vision/
    light_switch/
    plan_mode/
    scheduled_task/
  static/
    ESP-Claw.png
```

`memory/`、`sessions/`、`router_rules/`、`scheduler/`、`inbox/` 会在首次启动时
由运行时创建或由 `.recovery` 补齐，不需要预先放。

## SYSTEM 只读镜像里已经有什么

这些资产由构建自动打包，clone 后只编译烧录就有，不需要手工放进 SYSTEM：

| 内容 | 仓库源 | 构建后路径 |
| --- | --- | --- |
| 组件 Skill（22 个左右） | `components/**/skills/` | `/system/skills/` |
| 相机 Skill | `application/edge_agent/fatfs_image/system/skills/camera_vision/` | `/system/skills/camera_vision/` |
| 内置 App（app_store、cloud_catch、cloud_whack、dino、flappybird、voice） | `application/edge_agent/fatfs_image/system/apps/` | `/system/apps/` |
| WiFi App | `plugin_apps/wifi/` | `/system/apps/wifi/` |
| emoji | `assets/emoji/` | `/system/emoji/` |
| 回退字体 | `application/edge_agent/fatfs_image/system/fonts/NotoSansSC-Regular-sub.ttf` | `/system/fonts/` |
| 人设 | `application/edge_agent/fatfs_image/system/persona.md` | `/system/persona.md` |
| 恢复种子 | `application/edge_agent/fatfs_image/system/.recovery/` | `/system/.recovery/` |
| Lua 内置模块、文档、测试 | `components/lua_modules/`、`components/common/lua_module_builder/` | `/system/scripts/builtin/`、`/system/scripts/docs/` |
| 板级覆盖资产 | `application/edge_agent/boards/**/fatfs_image/`、Lua 模块 `fs_image/` | 覆盖到 `/system/` |

`assets/` 里只有字体、emoji 和说明；`plugin_apps/wifi`、camera Skill、
storage 种子、`.recovery` 都在各自源码位置，不要重复复制进 `assets/`。

## clone 后的部署步骤

### 1. 编译并烧录固件

```powershell
git clone <repo>
. $env:IDF_PATH/export.ps1
cd application/edge_agent
idf.py bmgr -c ./boards -b esp32_s31_korvo1
idf.py --preview build flash
```

烧录后会得到 SYSTEM 只读镜像和 flash storage 种子。此时不插 SD 也能开机：
内置 Skill/App、emoji、回退字体、人设和恢复种子都在 SYSTEM 里。

### 2. 准备 SD 卡

把 SD 卡格式化为 FAT32（或板级驱动支持的 FAT 文件系统），挂载到电脑，然后：

```powershell
pwsh -File tools\provision_assets.ps1 -Root E:\
pwsh -File tools\check_assets.ps1 -Root E:\ -Strict
```

第一条命令会按上表复制字体、emoji、WiFi App、相机 Skill、storage 种子和
`static/ESP-Claw.png`；第二条会校验文件数量、大小和字体 SHA256。`-Strict`
会把“建议”项也当作必需项，适合出卡前做最终检查。若当前 shell 没有可用的
`python`，第一条可加 `-SkipAppCheck` 跳过 App 包结构检查。

也可以先装配到一个目录，再整体拷进卡里：

```powershell
pwsh -File tools\provision_assets.ps1 -Root .\sd_stage
pwsh -File tools\check_assets.ps1 -Root .\sd_stage -Strict
```

`sd_stage/` 不要提交到 git。

### 3. 插卡启动

首次启动时 `app_fs` 会把 `/system/.recovery` 的缺失文件补到 SD 根；
Skill/App 注册表会扫描 `/sdcard/skills` 和 `/sdcard/apps`，同名项覆盖 SYSTEM。
串口正常日志应包含：

```text
Using SD card at '/sdcard' as fatfs storage
system_ui: ui font stream opened: /sdcard/fonts/esp-claw-cjk-regular.ttf
claw_skill: Reloaded registry with ...
app_registry: Reloaded registry with ...
```

### 4. 不拆卡，走局域网补资产

设备联网后可以在中控台 Files 页把文件上传到 DATA 根：

- 字体 → `fonts/esp-claw-cjk-regular.ttf`
- Lua 字体 → `fonts/NotoSansSC-Regular-sub.ttf`
- emoji → `emoji/<state>/...`
- WiFi App → `apps/wifi/...`
- 相机 Skill → `skills/camera_vision/...`
- storage 种子 → `skills/light_switch/`、`skills/plan_mode/`、`skills/scheduled_task/`、`static/ESP-Claw.png`

上传后重启设备，系统壳会重新加载字体。大文件上传较慢，8.24 MB 字体在
局域网环境下约 1–2 分钟，属正常。

## 资产校验

```powershell
# 校验仓库：字体哈希、emoji 数量、storage/camera/wifi/recovery 种子
pwsh -File tools\check_assets.ps1

# 校验已投放的 DATA 根（SD、U 盘或 staging 目录）
pwsh -File tools\check_assets.ps1 -Root E:\
pwsh -File tools\check_assets.ps1 -Root E:\ -Strict
```

脚本退出码为 `0` 表示必需项齐全，`1` 表示有缺失或大小不符。`-SkipHash`
可跳过 8 MB 字体的 SHA256 计算，适合快速检查。

固定校验值：

| 文件 | 字节 | SHA256 |
| --- | --- | --- |
| `esp-claw-cjk-regular.ttf` | 8,645,468 | `68CB99637342F422307DF2F0861F5FD8193BD948F60AE17CAFEAFA1E51E15D8D` |
| `NotoSansSC-Regular-sub.ttf` | 3,326,176 | `DB3D77114BC78C30F534420F354FC36569DCD970E18939A6C9625186393B8D16` |

## 路径与兼容性

- 系统壳字体按 `fonts/esp-claw-cjk-regular.ttf` → 旧名 → SYSTEM 子集的顺序
  加载，每一步先查 `CLAW_PATH_DATA`、再查 `CLAW_PATH_SYSTEM`。详见
  [`fonts/README.md`](fonts/README.md)。
- **emoji 当前是 SYSTEM 优先**：`system_ui_emoji_create_locked()` 先判断
  `/system/emoji`，再判断 `/sdcard/emoji`。因此 SD 上的 emoji 副本目前不会
  覆盖 SYSTEM；如果希望 DATA 优先，需要把这两个分支对调后重新编译。
- `DATA/apps/` 和 `DATA/skills/` 的优先级高于 `/system/` 同名目录，所以
  投放 WiFi App 和相机 Skill 到 SD 会覆盖内置版本，适合调试。
- Lua App 的 `lvgl.font_load()` 会把整份 TTF 读进 PSRAM，默认只用
  `NotoSansSC-Regular-sub.ttf`；不要在 Lua 里加载 8.24 MB 全量字模。
- 16 MB flash 布局的 storage 只有约 1.4 MB，放不下全量字体；32 MB 布局的
  12 MB storage 可以放，但仍建议优先用 SD 或局域网投放。
- 仓库不跟踪 `assets/fonts/NotoSansSC-CJK.ttf`（7.38 MB，旧卡兼容项）。
  本地存在时投放脚本会一并复制，clone 后没有这一项属正常。

## 字体授权

`esp-claw-cjk-regular.ttf` 由 Noto Sans SC 与 Nanum Gothic 合并而成，两者均为
SIL OFL 1.1。完整授权文本和版权声明见
[`fonts/LICENSE-OFL.txt`](fonts/LICENSE-OFL.txt)。
