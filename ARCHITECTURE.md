# ESP-Claw 架构与插件边界

> 状态：2026-12-02。本文以当前工作区代码为准。系统壳交互、对话页、音量/亮度 HUD、按键重映射和 Wi‑Fi 插件属于新增代码，尚未编译、未烧录；文中会明确标出“已落地”和“已知例外”。

本文回答三个问题：

1. 内核和应用边界怎么划。
2. “一切皆插件”在本项目里具体意味着什么。
3. 当前代码哪些地方已经做到，哪些地方仍是过渡态。

## 1. 一句话架构

ESP-Claw 是“端侧 Agent Runtime + 通用能力 + 独立 Lua App + 原生系统壳”的组合：

- **Agent Runtime** 负责模型请求、上下文、工具调用、记忆、会话和事件路由。
- **通用能力** 负责可被多个 App 复用的原子操作，例如 Wi‑Fi、文件、相机、Lua 执行、App 发布。
- **Lua App** 负责用户可见的业务界面和交互，是“一切皆插件”的主要落点。
- **系统壳** 只负责全局显示会话、首页/Launcher、触摸边缘手势、覆盖层和硬件按键路由。
- **Skill** 负责 Agent 的工作流和知识，不是用户点击启动的 App，也不拥有 App 私有文件。

目标边界：

```text
用户可见业务  ->  Lua App
模型可调用能力 ->  Capability / Skill
全局壳行为    ->  system_ui
板级硬件差异   ->  board / board manager
Agent 主循环   ->  claw_core
```

## 2. 分层模型

| 层 | 目录 / 组件 | 职责 | 不应承担 |
|---|---|---|---|
| 应用层 | `application/edge_agent/fatfs_image/system/apps/`、`plugin_apps/`、DATA `apps/` | 用户可见页面、交互流程、App 私有资源 | 读写其他 App/Skill 的文件，依赖其他 App 的私有实现 |
| 系统壳 | `components/common/system_ui/` | 首页、Launcher、任务面板、音量/亮度 HUD、全局触摸手势、硬件按键路由 | 具体业务页面和某个 App 的业务规则 |
| 运行时装配 | `components/common/app_claw/`、`application/edge_agent/main/main.c`、`application/edge_agent/components/claw_ui_ext/` | 启动顺序、模块装配、配置注入、能力注册；fork 自有按键/对话/音量交互 | 兼任业务控制器，或把产品交互写进装配层 |
| Agent 核心 | `components/claw_modules/claw_core/`、`claw_memory/`、`claw_skill/`、`claw_event_router/` | 上下文构建、LLM 调用、工具循环、记忆、会话、事件路由 | 具体 UI、板级引脚、App 私有逻辑 |
| 通用能力 | `components/claw_capabilities/` | 可被多个 App 调用的原子能力，例如 `wifi_control`、`cap_files`、`cap_lua`、`cap_app_mgr` | 只服务某一个 App 的私有页面或业务规则 |
| 平台服务 | `components/common/display_service/`、`audio_hub/`、`wifi_manager/`、`app_registry/`、`button_service/` | 显示会话仲裁、音频混音、Wi‑Fi 管理、App 元数据、按键输入 | 业务页面、Agent 决策 |
| Lua 模块 | `components/lua_modules/` | 给 Lua App 的通用硬件/系统封装，例如 `lvgl`、`display`、`audio`、`storage`、`capability` | 板级业务假设、某个 App 的私有逻辑 |
| 板级 | `application/edge_agent/boards/`、`board_peripherals.yaml`、`board_devices.yaml` | 引脚、外设实例、板级默认配置 | 业务状态机、App UI |

### 2.1 依赖方向

允许：

```text
App        -> Capability / Lua module
Capability -> Platform service / driver
system_ui  -> display_service / app_registry / lvgl
claw_ui_ext -> system_ui / button_service / audio_hub
app_claw   -> 所有运行时模块（仅限装配和注入）
main       -> app_claw / system_ui / http_server / wifi_manager（仅限启动装配）
```

禁止：

```text
App        -> 另一个 App 的文件或私有实现
Skill      -> App 私有文件
system_ui  -> wifi_manager / voice_chat / Agent 业务实现
claw_core  -> system_ui / App UI
board      -> App 业务状态
```

注意：上游基线的 `system_ui` 本身还带着 `claw_cap`、`claw_core`、`esp_board_manager` 依赖。这是上游现状，不是本项目新增的耦合。当前策略是**保留上游依赖图，不为了“看起来干净”去拆它**；我们只在自定义层避免新增跨层依赖。

判断标准：**一个变化源应该只命中一组文件。** 换板只改 board；换 Wi‑Fi 交互只改 App；改 Agent 循环只改 `claw_core`；加一个全局 HUD 才改 `system_ui`。

## 3. “一切皆插件”的准确含义

本项目里的“插件”不是指动态链接库，而是指**可独立安装、独立运行、独立删除的 Lua App 包**。

### 3.1 五条硬约束

1. **内核只提供通用接口。** 不为某个产品页面新增 `claw_core` 分支，也不为某个 App 在系统壳里开专用接口。
2. **业务优先做成 App。** 用户能打开、能操作、有自己页面的功能，优先放 `plugin_apps/<id>/` 或 DATA `apps/<id>/`。
3. **App 自包含。** 每个 App 拥有自己的 `launcher.json`、`scripts/`、`assets/`；不读其他 App 的文件，不依赖其他 App 的内部实现。
4. **App 可删除。** 删除一个 App 后，系统壳、其他 App 和 Agent Runtime 仍能正常启动。
5. **Skill 和 App 分家。** Skill 是 Agent 的工作流/知识，App 是用户可见的界面；两者 id 命名空间独立，生命周期独立。

### 3.2 归属判断表

| 需求 | 应该放哪 | 例子 |
|---|---|---|
| 用户点击打开一个页面 | Lua App | Wi‑Fi、游戏、App Store、Voice |
| 模型调用一个原子函数 | Capability | `wifi_control`、`publish_app`、`camera_snapshot` |
| 模型需要一套工作流/知识 | Skill | `camera_vision`、`app_creator` |
| 所有界面都要有的覆盖层/手势 | `system_ui` | 音量 HUD、亮度 HUD、任务面板、底部退出手势 |
| 某个板子的引脚/外设 | board / board manager | LCD、触摸、ADC 按键、背光 |
| 多个 App 共用的硬件封装 | Lua module / platform service | `display`、`audio`、`storage` |
| Agent 主循环/上下文/工具调用 | `claw_core` | 请求队列、LLM backend、tool loop |

### 3.3 当前 App 清单

固件内置 App（SYSTEM，只读）：

- `app_store`（`lvgl`）
- `voice`（`lvgl`）
- `dino`、`flappybird`、`cloud_catch`、`cloud_whack`（`display`，即时绘制）

项目自有插件（`plugin_apps/`，安装到 DATA）：

- `wifi`

运行时安装 App：

- DATA 根目录下的 `apps/<id>/`
- 同名 id 时 DATA 覆盖 SYSTEM；删除 DATA 版本后，SYSTEM 版本重新可见

## 4. App 包契约

目录结构：

```text
apps/
└── app_id/
    ├── launcher.json
    ├── scripts/
    │   └── main.lua
    └── assets/
        └── icon.jpg
```

`launcher.json` 最小示例：

```json
{
  "schema_version": 1,
  "id": "light_switch",
  "display_name": "Light",
  "entry": "scripts/main.lua",
  "icon": "assets/icon.jpg",
  "args": {},
  "order": 10,
  "visible": true
}
```

关键规则：

- `schema_version` 必须为 `1`，manifest 不超过 4096 字节。
- `id` 为 1–63 个 ASCII 字母、数字、下划线或连字符，必须与目录名一致。
- `entry` 必须是包内真实存在的 `.lua` 相对路径。
- `icon` 可选，只接受包内 `.jpg` / `.jpeg`；缺失时 Launcher 用默认图标。
- `display_name` 缺省为 `id`；`args` 必须是对象；`order` 必须是整数；`visible` 必须是布尔值。
- 包内相对路径不能是绝对路径、不能包含 `..`、不能包含反斜杠。
- 未知字段会被忽略，保证向前兼容。
- 无效包会被记录并跳过，不影响其他 App。

发布顺序：

1. 先写 `scripts/` 和 `assets/`。
2. 最后写 `launcher.json`，避免半成品被当成完整 App。
3. 调 `publish_app` 校验并重载 registry。
4. 运行时删除只删 DATA App；SYSTEM App 只读。

## 5. 系统壳边界

`system_ui` 是原生层，存在理由只有一个：**它要处理跨 App 的全局显示和输入**。

它负责：

- 首页、下滑 Launcher、App 图标和启动回调。
- 全局触摸边缘手势：顶部任务面板、底部退出应用、左右边缘 HUD。
- 音量/亮度 HUD 的覆盖层和自动收起。
- 任务面板、App 切换、硬件按键到 UI 事件的路由。
- 显示会话仲裁后的页面切换。

它不负责：

- 某个 App 的内部页面和业务状态。
- Wi‑Fi 扫描/连接的业务流程（应走 `wifi_control` capability + App）。
- Agent 对话内容、记忆、工具调用。
- 板级引脚和外设初始化。

### 5.1 覆盖层权限

HUD 画在 `lv_layer_top()`，但只在当前显示会话允许系统覆盖层时显示：

- 共享 LVGL 会话：允许。
- 独占 LVGL 且带 `DISPLAY_SERVICE_SESSION_FLAG_ALLOW_SYSTEM_OVERLAY`：允许。
- 独占 RAW 或不允许 overlay 的独占会话：不允许。

因此“全局手势”准确说是：**所有允许系统覆盖层的界面**。如果某个 App 的独占会话不允许 overlay，HUD 无法画在它上面，边缘手势也不会触发；要支持它，应改该 App 的 display session flags，而不是在 `system_ui` 里强行覆盖。

两条显示栈是并列的，不是新旧替代：`display`（RAW，即时绘制）适合游戏、仪表盘和每帧重绘的界面，`lvgl`（控件树）适合表单、列表、设置页。Skills Lab 的包同样两种都在用（现有包多数走 `display`），所以不要把 `display` 当成待淘汰的旧路径。选择规则写在 [`app-package-spec.md`](./components/claw_capabilities/cap_app_mgr/skills/app_creator/references/app-package-spec.md)，`check_app_packages.py` 会拒绝同包混用两者。

RAW 会话的实际代价是 `lv_layer_top()` 不参与合成：音量/亮度 HUD、任务面板在这些界面不显示；底部退出手势不受影响，由会话的 `exit_request` 回调处理。要让 RAW 界面也支持覆盖层，需要在 dummy draw 路径把 LVGL 顶层合成进帧缓冲，属于内核级改动，暂不做。

### 5.2 为什么音量/亮度不做成普通 App

普通 Lua App 会开自己的独占显示会话，替换当前页面，无法覆盖在其他 App 之上。音量/亮度是系统级 HUD，需要覆盖任何允许 overlay 的界面，所以放在系统壳的顶层覆盖层，而不是普通 App。

亮度在 S31-Korvo-1 上是软件调光：该板 `BSP_LCD_BACKLIGHT == GPIO_NUM_NC`，没有 PWM 背光通道；HUD 用全屏黑色遮罩实现 0–100%，与 `s31_korvo_driver_demo` 的 fallback 一致。带 LEDC/`lcd_brightness` 的板子后续通过硬件 ops 接入。

## 6. 启动与运行链路

```mermaid
flowchart TB
    BOOT[main.c 启动] --> BOARD[board manager / 存储 / app_config]
    BOARD --> CLAW[app_claw 装配]
    CLAW --> CORE[claw_core / memory / skill / router]
    CLAW --> CAP[capability registry]
    CLAW --> UI[system_ui 系统壳]
    UI --> REG[app_registry]
    REG --> LAUNCHER[Launcher]
    LAUNCHER --> LUA[cap_lua 启动 Lua App]
    LUA --> SESSION[display_service 独占会话]
    LUA --> CAPCALL[capability.call]
    CAPCALL --> CAP
    CORE --> CAP
    UI --> HUD[音量/亮度 HUD 覆盖层]
```

典型流程：

1. `main.c` 初始化板级、存储、NVS、`app_config` 和 `app_claw`。
2. `app_claw` 解析 DATA/SYSTEM 路径，启动 memory、skill、router、scheduler、capability 和 App registry。
3. `system_ui` 启动首页和 Launcher，读取 `app_registry`。
4. 用户点 App，Launcher 回调 `cap_lua_run_script_async()`，Lua App 取得独占显示会话并渲染自己的页面。
5. App 需要硬件能力时调 `capability.call()`；系统壳只在允许 overlay 时叠加 HUD。
6. 退出 App 时关闭显示会话，系统壳回到首页或 Launcher。

## 7. 当前已知例外与债务

这些是当前代码的真实状态，不是目标设计。写在这里是为了避免后续开发继续扩大例外。

| 项 | 现状 | 目标 |
|---|---|---|
| 对话页 | 原生 `system_ui/chat_screen.c`，语音仍走原生 `voice_chat` | 语音 A 方案落地后，拆成通用 `audio_transcribe` / `audio_tts` + Lua App |
| Wi‑Fi | 已收敛：`plugin_apps/wifi` 是唯一实现，首页 WIFI 卡片按 App id 启动；原生 `system_ui/wifi_screen.c` 与 `system_ui_wifi_ops_t` 已删除；包随 SD 资产部署 | 保持单一 Lua App；SYSTEM 空间允许时再考虑内置 |
| 首页快捷卡片 | `home_screen.c` 硬编码“对话 / WIFI / 应用管理”三张卡 | 改为从 App registry 取固定 id 或收藏列表 |
| Launcher 应用管理 | 已删除不可达的 `system_ui_miniapp_*` 管理弹层；Launcher 只保留读 registry、画网格、加载图标、按 id 启动 | 保持现状；管理能力由 Lua `app_store` 承担 |
| 系统壳依赖 | `system_ui` 的 `claw_cap` / `claw_core` / `esp_board_manager` 来自上游基线 | 保留，不做依赖图重构；自定义能力放新文件或新组件，不继续扩散到壳 |
| 路径硬编码 | `SYSTEM_UI_EMOJI_ROOT` 仍写 `/sdcard/emoji`（自定义代码） | 改走 `claw_paths` 或 `system_ui_config_t` |
| 共享状态 | 所有 screen 共用 `system_ui_state_t s_ui`，其中一部分是上游基线，一部分是自定义 screen | 不重构上游 `s_ui`；新功能不再往 `s_ui` 加字段，自定义 screen 尽量自带状态 |
| `app_claw` | 装配逻辑保留；按键、对话开关、音量与重复计时器已移到 `application/edge_agent/components/claw_ui_ext/` | `app_claw.c` 回到贴近上游的装配职责，fork 交互逻辑集中在自有组件 |
| App Store | 直接读 `/system/apps`、直接写 `apps/<id>/`，再调 `publish_app` | 作为“特权安装器”保留并记录例外；不为它新增内核 capability，除非后续确实需要 |
| 解耦约束 | App 包已有静态检查脚本 `plugin_apps/tools/check_app_packages.py` | 检查范围只限 App 包，不去重构上游 C 层 |

## 8. 新增功能的边界检查

提交前按顺序问：

1. 这是用户可见页面吗？是 → 优先 Lua App。
2. 这是模型可调用的原子能力吗？是 → Capability；需要工作流再配 Skill。
3. 这是所有界面都要有的全局行为吗？是 → `system_ui`；否则不要进壳。
4. 这是板级引脚/外设差异吗？是 → board / board manager。
5. 这个 App 会读其他 App 的文件吗？会 → 停下来，改成 capability 或 App 内自带资源。
6. 删除这个 App 后系统壳还能启动吗？不能 → 说明边界没划对。
7. 这个改动是否让 `claw_core` 知道了具体产品页面？是 → 放回 capability 或 App。

### 8.1 反模式

- 在 `claw_core` 里加“打开某个 App”的分支。
- 在 `system_ui` 里新增一个具体业务页面，而不是 App。
- App 里写 `../other_app/...` 或直接读 `/system/apps/<other>/...`。
- Skill 的脚本引用某个 App 的私有资源。
- 板级目录里写业务状态机。
- 为了复用，直接把两个 App 合成一个“万能 App”。

## 9. 验证与护栏

当前已有：

- `app_registry` 校验 manifest 和 entry，无效包跳过，不阻塞其他 App。
- `publish_app` / `remove_app` 只操作 DATA App，SYSTEM App 只读。
- Lua App 通过 `capability.call()` 访问通用能力，不直接链接 C 实现。

建议补上：

```powershell
# 编译
cd application/edge_agent
idf.py --preview build

# 前端
cd components/http_server/frontend_source
pnpm typecheck
pnpm build

# App 包静态检查（待补）
python tools/check_app_packages.py
```

`check_app_packages.py` 至少应检查：

- 每个 `launcher.json` 的 schema、id、entry 是否存在。
- App 脚本中是否出现 `../`、`/system/apps`、其他 App 的 id 或私有资源路径。
- 是否存在跨 App 的 `dofile` / `loadfile`。

护栏范围只放在 fork 能控制的层：

- App 包：manifest、entry、跨目录引用、跨 App 私有文件。
- fork 扩展组件：新增代码不直接 include 上游私有头；需要上游数据时走公开 API。
- 上游区：不改 `claw_modules` / `claw_capabilities` / `display_service` / `wifi_manager` 的既有结构；只修必要 bug 或加最小挂接点。

不建议做的“洁癖式重构”：

- 拆 `claw_paths`、重排 `system_ui` CMake 依赖、给 `system_ui` 注入 haptic ops、拆 `s_ui` 状态。
- 这些都能让代码更漂亮，但会持续制造上游 merge 冲突，不符合“随时跟上游改进”的目标。

## 10. 上游同步策略

目标：**esp-claw 上游代码随时能合进来，fork 的改动尽量集中在应用层和自有扩展层。**

### 10.1 三区划分

| 区域 | 目录 | 策略 |
|---|---|---|
| 上游区 | `components/claw_modules/`、`components/claw_capabilities/`、`components/lua_modules/`、`components/common/display_service/`、`wifi_manager/` | 尽量不改结构；只修必要 bug 或加最小挂接点；不做依赖图重排 |
| fork 扩展区 | `plugin_apps/`、`application/edge_agent/fatfs_image/system/apps/`、`application/edge_agent/components/voice_chat/`、`button_service/`、`assets/`、`tools/`、`secrets/` | 可以自由演进；每个 App 包自包含；新增业务优先放这里 |
| fork 修补区 | `components/common/system_ui/`、`components/common/app_claw/`、`application/edge_agent/main/`、`application/edge_agent/components/http_server/`、`app_config/`、少量 `wifi_manager` / `lua_module_audio` 修改 | 控制 patch 面积；只做 UI 挂接、启动装配、配网/中控台等 fork 必需改动；每次改动记录原因 |

`system_ui` 是上游基线 + fork 自定义 UI 的混合区。自定义 screen、HUD、手势可以继续放在这里，但**新增功能不要再重写上游已有函数**；优先新增文件、加最小 hook。

### 10.2 Patch 规则

1. **新增业务先问能不能做 App。** 能做 App 就不改 C。
2. **必须改上游文件时，只加 hook，不重排结构。** 例如新增一个回调注册点，而不是把上游模块拆成三层。
3. **不为上游基线做“洁癖式”清理。** 上游 `system_ui` 自带 `claw_cap` / `claw_core` / `esp_board_manager` 依赖，保留；拆它只会增加 merge 冲突。
4. **自定义代码尽量新文件。** 新 screen、新 overlay、新 controller 放独立 `.c`；上游 `.c` 只加初始化和事件挂接。
5. **每次改上游文件都记账。** 在 PR/commit 说明或本节 patch 表里写清“为什么必须改这里”。
6. **上游合并后先编译，再验收 App。** 顺序：`idf.py --preview build` → 启动 → Launcher → Wi‑Fi App → 对话/HUD。

### 10.3 当前 patch 热点

| 文件 | 改了什么 | 合并风险 |
|---|---|---|
| `components/common/system_ui/src/system_ui.c` | 自定义 HUD、手势、事件、App Store 入口 | 高：上游事件/生命周期变动会冲突 |
| `components/common/system_ui/src/home_screen.c` | 首页布局、固定卡片、chat/Wi‑Fi 切换 | 高：上游首页布局变动会冲突 |
| `components/common/system_ui/src/launcher.c` | App 网格、图标、按 id 启动；管理弹层已删除 | 中：上游 Launcher 逻辑变动仍会冲突，但 fork 面积已缩小 |
| `components/common/system_ui/src/font_assets.c` | SD 字体加载/回退 | 中：上游字体策略变动会冲突 |
| `components/common/app_claw/app_claw.c` | 仅保留 UI 回调装配与启动调用；按键/对话/音量已移出 | 中：上游装配逻辑变动仍会冲突 |
| `application/edge_agent/components/claw_ui_ext/` | fork 自有按键、对话开关、音量与重复计时器 | 低：应用层组件，不修改上游内核 |
| `application/edge_agent/CMakeLists.txt` | `EXCLUDE_COMPONENTS` 排除未启用的 `lua_module_lcd` 和两个 IDF 6 不兼容的 LCD 驱动；配置期调用驱动补丁 | 低：只影响构建组合，不改上游组件 |
| `tools/cmake/patch_legacy_lcd_drivers.cmake` | Component Manager 恢复 `gc9107` / `gc9d01` 源码后，自动改写为 IDF 6 的 `rgb_ele_order` API | 低：幂等补丁，只修这两个未使用的驱动 |
| `application/edge_agent/partitions_16MB.csv` | `system` 2600K → 3000K，`storage` 3M → 2600K；SYSTEM 镜像含字体、Skill 文档和 Lua 测试后超出 2.6 MB | 低：分区表是应用层配置，设备 DATA 走 SD |
| `application/edge_agent/main/main.c` | 语音键、系统 UI 启动 | 中：上游启动顺序变动会冲突 |
| `components/common/display_service/src/display_service.c` | 系统 overlay 权限/会话相关小改动 | 中：显示会话是核心路径 |
| `components/common/wifi_manager/` | `set_enabled` / `connect_sta` | 中：上游 Wi‑Fi 状态机变动会冲突 |
| `components/lua_modules/lua_module_audio/` | 播放/录音相关小改动 | 低：接口变动时需回归 |
| `application/edge_agent/components/http_server/` | AP 配网、HTTPS 中控台、安全页 | 高：fork 自有功能，但上游 HTTP 结构变动会冲突 |

当前可优先做的“减少 patch 面积”动作：

- ~~删除自定义但已不可达的 `system_ui_miniapp_*` 管理弹层。~~（已完成）
- ~~删除自定义原生 Wi‑Fi 页，收敛到 Lua `wifi` App。~~（已完成）
- ~~把 `app_claw.c` 里的按键/对话/音量代码移到 fork 扩展组件，`app_claw.c` 回到装配职责。~~（已完成，组件为 `application/edge_agent/components/claw_ui_ext/`）
- ~~增加 App 包静态检查脚本。~~（已完成，`plugin_apps/tools/check_app_packages.py`）
- 首页固定卡片改为按 App id 启动，不再把业务回调硬编码进 `home_screen.c`。

这些动作的共同点：**减少 fork 在 upstream 文件里的业务代码，而不是重构 upstream 本身。**

## 11. 相关文档

- 设计约束：`.agents/design.md`
- App 包规范：`components/claw_capabilities/cap_app_mgr/skills/app_creator/references/app-package-spec.md`
- Skill 包规范：`components/common/skill_builder/skills/skill_creator/references/skill-package-spec.md`
- 插件目录说明：`plugin_apps/README.md`
- 项目 README：`README.md`
