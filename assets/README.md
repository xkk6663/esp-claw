# 设备资产清单

这个目录只放**要随仓库分发、最终落到设备上**的静态资产。运行期产生的
`sessions/`、`memory/`、`inbox/`、`scripts/`、用户安装的 App、拍照生成的
`camera.jpg` 都属于用户数据，**不要提交到 git**。

## 资产总表

| 资产 | 仓库路径 | 设备目标路径 | 构建时烘焙 | 大小 | 缺失时行为 |
| --- | --- | --- | --- | --- | --- |
| 表情帧 | `assets/emoji/` | `DATA/emoji/`（SD 优先），否则 `/system/emoji/` | 是，`/system/emoji` | 451 KB / 224 张 PNG | 回退到 SYSTEM 烘焙副本；两者都没有时表情区为空 |
| 全量 CJK 字体 | `assets/fonts/esp-claw-cjk-regular.ttf` | `DATA/fonts/esp-claw-cjk-regular.ttf` | 否（8.2 MB 放不进 SYSTEM） | 8.24 MB / 32,943 码点 | 回退旧名 `NotoSansSC-CJK.ttf`，再回退 SYSTEM 1.18 MB 子集 |
| 旧版简中字体 | `assets/fonts/NotoSansSC-CJK.ttf` | `DATA/fonts/NotoSansSC-CJK.ttf` | 否 | 7.04 MB | 可选兼容项；不入库，本地保留即可 |
| Lua/图标字体 | `assets/fonts/NotoSansSC-Regular-sub.ttf` | `DATA/fonts/NotoSansSC-Regular-sub.ttf` | 是，`/system/fonts` 1.18 MB 子集 | 3.17 MB | 使用 SYSTEM 子集，图标和 GB2312 仍可用 |
| WiFi App | `plugin_apps/wifi/` | `DATA/apps/wifi/` | 是，`/system/apps/wifi` | 12 KB / 4 文件 | 回退 SYSTEM 内置副本 |
| 相机 Skill | `application/edge_agent/fatfs_image/system/skills/camera_vision/` | `DATA/skills/camera_vision/` | 是，`/system/skills` | 3 KB | 回退 SYSTEM 内置副本 |
| 存储区种子 Skill | `application/edge_agent/fatfs_image/storage/` | `DATA/skills/`、`DATA/static/` | 是，烧进 `storage` 分区 | 31 KB | 无 SD 时由 storage 分区提供；有 SD 时需投放脚本补齐 |
| 内置 App | `application/edge_agent/fatfs_image/system/apps/` | 只读 `/system/apps/` | 是 | 136 KB | 随固件提供；DATA 根下同名 App 优先，可用于覆盖调试，SYSTEM 副本不可删除 |

`DATA` 是 `claw_paths` 在启动时决定的根：有 SD 卡时是 SD 挂载点（例如
`/sdcard`），没有 SD 卡时是 flash 的 `/fatfs`。仓库里任何可复用代码都不应
写死 `/sdcard` 或 `/fatfs`。

## clone 之后的即用路径

### 只编译烧录

```powershell
git clone <repo>
. C:\esp\v6.1\esp-idf\export.ps1
cd application/edge_agent
idf.py bmgr -c ./boards -b esp32_s31_korvo1
idf.py --preview build flash
```

这样会得到：系统壳、表情、WiFi App、相机 Skill、内置 App、回退字体。
**没有全量 CJK 字体**，中文可用，日文假名和韩文会走回退字模。

### 补齐全量字体（推荐，有 SD 卡）

```powershell
# -Root 可以是 SD 卡根、U 盘根，或任何准备作为 DATA 根的目录
pwsh -File tools\provision_assets.ps1 -Root E:\
```

脚本会复制字体、表情、WiFi App、相机 Skill和 storage 种子 Skill，并在结尾
打印每个文件的大小和总占用。重复执行是幂等的。

### 没有 SD 卡的 32 MB 布局

`partitions_32MB.csv` 的 storage 有 12 MB，可以把
`assets/fonts/esp-claw-cjk-regular.ttf` 放到
`application/edge_agent/fatfs_image/storage/fonts/` 后重新 `idf.py flash`，
让字体随 storage 分区一起烧录。16 MB 布局的 storage 只有 1.4 MB，不能这样做。

## 路径与兼容性说明

- 系统壳字体按候选链加载，每一步先查 `CLAW_PATH_DATA` 再查
  `CLAW_PATH_SYSTEM`，因此字体可以放在任意 DATA 根下的 `fonts/`。详见
  [`fonts/README.md`](fonts/README.md)。
- 表情播放器仍保留 `/sdcard/emoji` 的硬编码，并有 `/system/emoji` 兜底。
  如果 DATA 根不是 `/sdcard`（例如纯 flash 或自定义挂载点），表情会走
  SYSTEM 烘焙副本；要支持自定义 DATA 根下的表情覆盖，需要把
  `SYSTEM_UI_EMOJI_ROOT` 改成 `claw_paths` 拼接。
- `DATA/apps/` 和 `DATA/skills/` 的优先级高于 `/system/` 同名目录，所以
  投放脚本复制 WiFi App 和相机 Skill 到 SD 会覆盖内置版本，适合调试。
- 旧版 `NotoSansSC-CJK.ttf` 只作为兼容候选，不进入 git；需要时从旧 SD 卡
  或字体生成工具重新导出。

## 字体授权

`esp-claw-cjk-regular.ttf` 由 Noto Sans SC 与 Nanum Gothic 合并而成，两者均为
SIL OFL 1.1。完整授权文本和版权声明见
[`fonts/LICENSE-OFL.txt`](fonts/LICENSE-OFL.txt)。
