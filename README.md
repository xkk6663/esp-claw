<div align="center">

  <a href="https://github.com/xkk6663/esp-claw">
    <img alt="ESP-Claw" src="./docs/src/assets/logos/logo.svg" width="38%" />
  </a>

  <h1>ESP-Claw · 端侧 Agent · 语音 · 硬件控制</h1>
  <p>在 ESP32-S31-KORVO-1 上运行端侧 Agent：中控台配模型，设备端语音对话，用自然语言操控硬件。</p>

  <p>
    <img src="https://img.shields.io/badge/fork-xkk6663%2Fesp--claw-blue?style=flat-square" alt="fork" />
    <img src="https://img.shields.io/badge/board-ESP32--S31--KORVO--1-green?style=flat-square" alt="board" />
    <img src="https://img.shields.io/badge/ESP--IDF-v6.1-orange?style=flat-square" alt="ESP-IDF" />
    <img src="https://img.shields.io/badge/license-Apache--2.0-lightgrey?style=flat-square" alt="license" />
  </p>

  <p>
    <a href="#核心能力">核心能力</a> ·
    <a href="#快速上手">快速上手</a> ·
    <a href="#功能展示">功能展示</a> ·
    <a href="#配网与中控台">配网与中控台</a> ·
    <a href="#安全模型">安全模型</a> ·
    <a href="#常见问题">常见问题</a>
  </p>

</div>

> 本仓库是 [espressif/esp-claw](https://github.com/espressif/esp-claw) 的 fork，基线为上游 `5007277`。默认目标板是 **ESP32-S31-KORVO-1**，改造重点是端侧语音、AP 配网、局域网 HTTPS 中控台和密钥管线。
>
> 当前状态（2026-12-02）：工作区已通过 `idf.py --preview build` 并烧录到 ESP32-S31-KORVO-1（COM9）。`edge_agent.bin` 为 4,454,928 字节（0x43fa10），5 MB app 槽剩余约 15%；串口启动日志已确认系统壳、触摸、Wi‑Fi AP、语音和 Agent 正常启动。设备屏幕图已换为实机抓帧，板卡照片与 AP 配网页仍为占位图。

## 核心能力

- **端侧 Agent**：请求队列、上下文、工具调用、记忆和会话都在设备内完成；模型只是可配置的推理后端，不做云端编排，也不依赖外部 Agent 网关。
- **中控台配置模型**：设备连上局域网后打开 `https://esp-claw.local`，在 HTTPS 中控台配置 LLM、ASR、TTS 的 Base URL、模型、语言和密钥；密钥只显示掩码，保存即生效。
- **设备端语音交互**：对话页按住 MODE 说话、松开结束，录音、VAD 断句、ASR、Agent、句级 TTS 和播放形成端侧闭环；屏幕显示 LISTENING / THINKING / SPEAKING，支持播放打断。
- **自然语言操控硬件**：Agent 通过 capability 和 Skill 调用 GPIO、灯带、相机、定时任务等设备能力；例如“把灯调成暖白”“十点提醒我关灯”，不需要另写云端技能。

## 这个 fork 做了什么

| 能力 | 上游 | 本 fork |
|---|---|---|
| 语音 | Agent 框架已有，ASR/TTS 需自行接 | 端侧闭环：PTT → ASR → Agent → 句级 TTS → 播放，支持 VAD 断句和播放打断；当前仍由原生 `voice_chat` 承载，通用 `audio_transcribe` / `audio_tts` + Lua App 的 A 方案在计划中 |
| 配网 | 通用配置页 | AP 热点只做 Wi-Fi 配网，captive DNS + 80 通配直接返回配网页，不监听 443 |
| 中控台 | HTTP 配置页 | STA 连上且 AP 关闭后启动 HTTPS 443，此后 LAN 的 80 只做跳转；Basic + Cookie，支持网页内改密码 |
| 发现 | 无固定入口 | mDNS 发布 `esp-claw.local`，同时广播 `_http._tcp` 和 `_https._tcp` |
| 密钥 | 容易写进 `sdkconfig` | `secrets.local.json` + `provision.py` 运行时注入 NVS，固件零密钥 |
| 防泄漏 | 无统一检查 | `check_secrets.py` 扫入库文件、暂存区和构建产物 |
| 板级 | 通用开发板 | 适配 Korvo1：ES8389、双麦、800×480 屏、GT1151 触摸、OV3660、SD 卡、WS2812 |
| UI | 基础配置页 | 原生系统壳：首页、下滑 Launcher、对话页、任务面板、全局音量/亮度 HUD；业务界面尽量交给 Lua 插件 |
| 插件化 | 功能堆在系统壳 | `一切皆插件`：`plugin_apps/` + DATA `apps/` 承载业务；Wi‑Fi 已有独立 Lua App，但原生 Wi‑Fi 页仍在，待收敛为单一实现 |
| 交互 | 触摸 TALK / BOOT | SET 开/关对话页；MODE 仅在对话页按住说话、松开结束，其他页面按 MODE 打开应用管理，应用管理中再按退出回首页；VOL± 调音量，长按连续 |

## 设计原则：一切皆插件

这个 fork 不把产品功能继续堆进系统壳。目标是让每个功能、每个应用都能独立安装、独立运行、独立删除，同时让内核尽量贴近上游、方便后续跟进。

| 层 | 职责 | 不应承担 |
|---|---|---|
| 内核 / Runtime | `claw_core`、事件路由、能力注册、记忆、会话、存储路径、显示会话、音频混音、Wi‑Fi 管理 | 具体业务页面、某个 App 的业务规则 |
| 通用能力 | `wifi_control`、文件、HTTP、相机、调度等可被多个 App 复用的原子能力 | 只服务某一个 App 的私有逻辑 |
| 插件 App | `plugin_apps/<id>/` 或 DATA `apps/<id>/`，自带 `launcher.json` + `scripts/` + `assets/` | 读写其他 App 的文件、依赖其他 App 的内部实现 |
| Skill | `SKILL.md` + `scripts/`，描述 Agent 可调用的工作流和知识 | 拥有或引用某个 App 的私有文件 |
| 系统壳 | 首页、下滑 Launcher、对话页、任务面板、音量/亮度 HUD、全局按键路由 | 把业务功能写成新的系统壳页面 |

约束：

- 业务功能优先做成 Lua App 或插件，内核只新增“通用能力接口”，不新增产品专用分支。
- App 之间不互相引用；共享逻辑下沉为 capability 或 Lua module。App 被删除后，系统壳和其他 App 仍能正常启动。
- 固件内置 App 放 `application/edge_agent/fatfs_image/system/apps/`，项目自有插件放 `plugin_apps/`，运行时安装放 DATA 根目录的 `apps/`。项目自有插件的目录约定见 [`plugin_apps/README.md`](./plugin_apps/README.md)。
- 系统壳保留为原生层，是因为它要处理全局显示会话、触摸边缘手势和覆盖层；这部分应保持薄，只做“壳”，不再扩张业务。
- 当前仍有例外：对话页由原生 `system_ui/chat_screen.c` 承载，语音仍走原生 `voice_chat`。Wi‑Fi 已收敛为单一 Lua App：首页 WIFI 卡片按 App id 启动 `apps/wifi`，原生 `wifi_screen.c` 已删除；该包随 SD 资产部署，不烤进已接近写满的 SYSTEM 只读镜像。首页三张固定卡片仍是过渡态。
- 按键、对话开关、音量与长按重复已从 `app_claw.c` 移到应用层自有组件 `application/edge_agent/components/claw_ui_ext/`；`app_claw.c` 只保留装配和启动调用。
- App 包静态检查：`python plugin_apps/tools/check_app_packages.py`，校验 `launcher.json`、id/目录一致性、entry/icon 相对路径与文件存在性，并按 Skills Lab 收录规范检查 `catalog` 元数据、`README.md`、48×48 图标，以及跨 App 的 `/system/apps` 引用。

包规范：App 见 [`app-package-spec.md`](./components/claw_capabilities/cap_app_mgr/skills/app_creator/references/app-package-spec.md)，Skill 见 [`skill-package-spec.md`](./components/common/skill_builder/skills/skill_creator/references/skill-package-spec.md)。

创建或修改运行时 App / Skill 前，先激活 `device_capability_map`。它由构建期从 `sdkconfig.h`、`app_lua_modules.c`、`app_capabilities.c` 和板级 metadata 生成，列出本固件真正编译的 Lua 模块、实际注册的 capability group、板级 GPIO 占用、未编译模块和内置 App id；不要按仓库文档全集猜能力。

## 功能展示

> 设备屏幕画面均为 `GET /api/screen.jpg` 直接抓取的实机帧（800×480，非拍照），中控台为浏览器截图；Wi‑Fi 截图中的 SSID/IP 与中控台顶栏 IP 已替换为示例。板卡照片与 AP 配网页仍是占位图。拍摄清单见 [`docs/images/README.md`](./docs/images/README.md)。

<table>
  <tr>
    <td width="50%">
      <img src="./docs/images/voice-app.jpg" alt="Voice app" width="100%" />
      <br />
      <b>端侧语音</b><br />
      Voice App 首页显示 READY 与 TALK；点按 TALK 或按住 MODE 说话，松开后等待回复。屏幕显示 LISTENING / THINKING / SPEAKING；回复按句排队播放，新 PTT 可打断。
    </td>
    <td width="50%">
      <img src="./docs/images/web-console.png" alt="Web console" width="100%" />
      <br />
      <b>局域网中控台</b><br />
      状态、Wi-Fi、LLM、语音、IM、记忆、Lua 模块、能力、文件、在线聊天、设备屏幕、应用商店、安全页集中管理；密钥只显示掩码。
    </td>
  </tr>
  <tr>
    <td width="50%">
      <img src="./docs/images/home-screen.jpg" alt="Home screen" width="100%" />
      <br />
      <b>系统壳首页</b><br />
      时间与联网状态常驻，下方三张卡片直达对话、Wi‑Fi 和应用管理；下滑进入 Launcher，音量/亮度 HUD 全局可唤出。
    </td>
    <td width="50%">
      <img src="./docs/images/launcher.jpg" alt="Launcher" width="100%" />
      <br />
      <b>Lua 应用 Launcher</b><br />
      App Store、接方块、Dino、打地鼠、WiFi、Voice、Flappy Bird 均为独立包，当前为 1/1 页，每页 3×3 排列；应用数量超出后横向翻页，长按进入编辑模式可拖动排序，MODE 退出。
    </td>
  </tr>
  <tr>
    <td width="50%">
      <img src="./docs/images/app-store.jpg" alt="App Store" width="100%" />
      <br />
      <b>应用生态（Skills Lab）</b><br />
      App Store 打开时优先读取已缓存的应用目录，点刷新才联网拉取 <code>skills-lab.esp-claw.com</code>；刷新失败时保留缓存并提示“已显示离线缓存”，服务器地址可在设置页切换。
    </td>
    <td width="50%">
      <img src="./docs/images/wifi-app.jpg" alt="Wi-Fi app" width="100%" />
      <br />
      <b>Wi‑Fi 插件</b><br />
      项目自有的独立 Lua App：扫描周边热点、显示信号与加密方式，可连接并保存凭据。截图中的 SSID 与设备 IP 已替换为示例。
    </td>
  </tr>
  <tr>
    <td width="50%">
      <img src="./docs/images/provision-portal.png" alt="Provisioning portal" width="100%" />
      <br />
      <b>AP 配网</b><br />
      连上 <code>esp-claw-xxxx</code> 后自动弹 captive portal；也可以打开 <code>http://192.168.4.1</code> 或 <code>http://esp-claw.local/portal</code>。
    </td>
    <td width="50%">
      <img src="./docs/images/security-page.png" alt="Security page" width="100%" />
      <br />
      <b>安全页</b><br />
      校验当前密码后修改中控台密码；HTTPS 生效时显示加密状态。
    </td>
  </tr>
</table>

<img src="./docs/images/board-overview.png" alt="Board" width="60%" />

<b>Korvo1 实机</b>：800×480 RGB 屏、电容触摸、双模拟麦克风、ES8389 codec、OV3660 摄像头、microSD、WS2812。

### 端侧视觉与中文输入

<table>
  <tr>
    <td width="33%">
      <img src="./docs/images/vision-thinking.jpg" alt="Vision thinking" width="100%" />
      <br />
      <b>识图 · 拍摄</b><br />
      在对话页点“看图”，设备摄像头拍摄后先把照片缩略图放进对话，并显示“我在想…”；图像理解在端侧完成。
    </td>
    <td width="33%">
      <img src="./docs/images/vision-answer.jpg" alt="Vision answer" width="100%" />
      <br />
      <b>识图 · 场景回答</b><br />
      模型返回画面里有什么，答复按句进入对话，可继续追问；示例识别出高低床、行李和带图案的床帘。
    </td>
    <td width="34%">
      <img src="./docs/images/ime-zh.png" alt="Chinese IME" width="100%" />
      <br />
      <b>中文输入法</b><br />
      内置拼音候选：输入 <code>你hao</code> 后候选“好 / 号 / 灏 / 豪 / 浩 / 蒿”上屏；英文可直接输入，屏幕键盘与物理按键共用输入框。
    </td>
  </tr>
</table>

### 中控台界面

<table>
  <tr>
    <td width="50%">
      <img src="./docs/images/web-console-llm.png" alt="Console LLM" width="100%" />
      <br />
      <b>LLM 设置</b><br />
      一键套用 OpenAI、阿里云百炼、DeepSeek、Anthropic、Kimi、MiniMax 及兼容 API 预设；密钥只显示掩码，模型名与最大 Token 可直接改。
    </td>
    <td width="50%">
      <img src="./docs/images/web-console-voice.png" alt="Console voice" width="100%" />
      <br />
      <b>语音对话</b><br />
      ASR 与 TTS 独立开关，Base URL / 模型 / 语言 / 采样率分栏配置；既支持 OpenAI 兼容接口，也支持 DashScope。
    </td>
  </tr>
  <tr>
    <td width="50%">
      <img src="./docs/images/web-console-memory.png" alt="Console memory" width="100%" />
      <br />
      <b>记忆管理</b><br />
      “灵魂”（人设）与“身份卡”都是设备上的 Markdown，可在线编辑、保存即生效，Agent 每轮都按它说话。截图中的记忆内容已隐去。
    </td>
    <td width="50%">
      <img src="./docs/images/web-console-webim.png" alt="Console WebIM" width="100%" />
      <br />
      <b>在线聊天</b><br />
      浏览器里和设备共用同一个 Agent：多会话、多轮上下文、支持图片，回答仍由端侧决策与工具链产生。
    </td>
  </tr>
  <tr>
    <td colspan="2">
      <img src="./docs/images/web-console-apps.png" alt="Console Apps store" width="100%" />
      <br />
      <b>应用商店（在线目录）</b><br />
      设备代理拉取 Skills Lab 的 Lua App 目录，支持搜索、分类、可试玩/已安装筛选；<code>simulator: true</code> 的应用可在卡片内在线试玩，安装/卸载直接复用设备 App Store 的下载、校验和发布链路。
    </td>
  </tr>
</table>

### 屏幕抓取（实机）

设备运行中可随时把当前屏幕抓成 JPEG：RGB 屏的整帧就在 PSRAM 里，直接交给硬件 JPEG 编码，不额外占 CPU。下图为 800×480 的 Voice App 首页实际抓帧（约 17 KB）。

<img src="./docs/images/screen-capture.jpg" alt="Screen capture" width="100%" />

```bash
curl -k -u admin:<console 密码> "https://esp-claw.local/api/screen.jpg?q=80" -o screen.jpg
```

- `q` 有效范围 30–90（超出自动夹住），默认 60；`swap=1` 用于 RGB565 字节序相反（画面偏蓝/偏红）时。
- 中控台「设备屏幕」页可直接查看，支持手动抓帧、质量选择和 2 秒自动刷新。
- 覆盖系统壳（首页 / Launcher / 对话页）、lvgl App，以及走 `display` 独占的 App（Dino、Flappy Bird、Cloud Catch、Cloud Whack）；独占 App 抓取的是最近一次提交的完整帧。
- 抓帧与 App 启动/停止共用显示锁，切换会话时会等待当前抓帧完成，避免取到已释放的画面。
- 与中控台共用 console 鉴权，只开在局域网 HTTPS（443）上。

### 当前系统壳交互（已烧录）

- 首页向下滑进入 Launcher；Launcher 分页位于首页下方，横向翻页。
- 音量/亮度 HUD 是全局系统层：在允许系统覆盖层的界面，右边界向左滑唤出音量，左边界向右滑唤出亮度；对话页、Wi‑Fi 页和允许 overlay 的 Lua App 同样适用。两者都可竖向拖动，改动后约 1.2 秒自动收起。
- SET 负责打开/收起对话页；MODE 只在对话页按住说话、松开结束，在其他页面按 MODE 打开应用管理，应用管理中再按 MODE 退出回首页；VOL± 调音量，长按连续加减。
- S31-Korvo-1 没有 PWM 背光通道，亮度采用全屏黑色遮罩的软件调光，和 `s31_korvo_driver_demo` 的 fallback 一致；不是硬件背光。
- 以上改动已编译并烧录到 COM9，串口启动日志确认系统壳、GT1151 触摸、Wi‑Fi AP、语音和 Agent 均正常启动。

## 架构

完整的分层边界、“一切皆插件”约束、当前已知例外和新增功能检查清单见 [`ARCHITECTURE.md`](./ARCHITECTURE.md)。

```mermaid
flowchart TB
    subgraph DEV["ESP32-S31-KORVO-1"]
        MIC["双模拟麦克风 / 4ch ADC"]
        LCD["800x480 RGB LCD + GT1151"]
        KEYS["ADC 四键 + 触摸"]
        SHELL["system_ui 系统壳\n首页 / Launcher / 对话 / HUD"]
        APP["Lua Apps\nplugin_apps / DATA apps"]
        VC["voice_chat 状态机"]
        ASR["ASR client"]
        CORE["claw_core Agent"]
        CAP["capability registry\nwifi_control / file / camera ..."]
        SKILL["Skills\nSKILL.md + scripts"]
        TTS["TTS client"]
        PLAYER["esp_player"]
        SPK["NS4150 / 喇叭"]
        HTTP["HTTPS Console :443"]
        PORTAL["AP Portal :80"]
        CFG["app_config / NVS"]
        MDNS["mDNS esp-claw.local"]
    end

    BROWSER["浏览器"]
    PHONE["手机"]
    LLM["LLM API"]
    ASR_API["ASR API"]
    TTS_API["TTS API"]

    MIC --> VC
    KEYS --> SHELL
    SHELL -->|launch / stop| APP
    SHELL -->|MODE PTT (chat only)| VC
    SHELL --> LCD
    APP --> LCD
    APP -->|voice| VC
    APP --> CAP
    CORE --> CAP
    CORE --> SKILL
    VC -->|WAV| ASR --> ASR_API
    ASR -->|text| CORE
    CORE -->|HTTPS| LLM
    CORE --> TTS --> TTS_API
    TTS -->|MP3| PLAYER --> SPK
    CORE --> CFG
    BROWSER -->|LAN HTTPS + Basic| HTTP --> CFG
    PHONE -->|AP HTTP captive| PORTAL --> WIFI["wifi_manager"]
    HTTP --> MDNS
```

**启动链路**

1. `main.c` 初始化板级外设、存储、`app_config` 和 `app_claw`。
2. `wifi_manager` 优先连已保存的 STA；没有配置就开 AP，并启动 captive DNS。
3. `http_server` 先起 80 明文配网门户；STA 连上且 AP 关闭后，才启动 443 TLS 中控台；此后再让 LAN 的 80 请求 302 到 HTTPS。
4. `mcp_mdns_init` 初始化 mDNS，发布 `esp-claw.local`、`_http._tcp:80`、`_https._tcp:443`。
5. `app_claw` 启动 `system_ui` 原生系统壳，注册音量/亮度 HUD 与 ADC 四键；SET 开/关对话页，MODE 只在对话页 PTT、其他页面开关应用管理（App Store）。
6. Lua App 从 SYSTEM/DATA 的 `apps/` 注册并运行；`plugin_apps/` 里的 Wi‑Fi 等自有插件装到 DATA 后同样由 Launcher 启动。`voice_chat` 当前仍是原生状态机。
7. IM 消息、定时任务、Lua 脚本和事件路由继续走 `claw_core` 与 `claw_event_router`。

**目录速览**

```text
application/edge_agent/
├─ main/                         # 启动、板级、mDNS、captive DNS
├─ components/
│  ├─ http_server/               # 中控台、配网页、HTTPS、前端源码
│  ├─ voice_chat/                # ASR / TTS / VAD / PTT 状态机
│  ├─ app_config/                # NVS 字段与掩码
│  ├─ button_service/            # iot_button ADC 键盘 SET/MODE/VOL±
│  └─ captive_dns/               # AP 阶段 DNS 劫持
├─ fatfs_image/system/
│  ├─ apps/                      # app_store / voice / dino / flappybird / 接方块 / 打地鼠
│  ├─ skills/                    # builtin_lua_modules / device_capability_map / camera_vision
│  └─ persona.md                 # 默认人设
└─ boards/espressif/esp32_s31_korvo1/

components/common/system_ui/     # 原生系统壳：首页/Launcher/对话/任务/音量/亮度
components/claw_modules/         # claw_core / memory / event_router / skill
components/claw_capabilities/    # IM、文件、MCP、搜索、调度、wifi_control 等能力
plugin_apps/                     # 项目自有 Lua 插件，当前为 wifi
assets/fonts/                    # 完整 CJK 字模（中/英/日/韩）与回退子集
tools/                           # provision.py / check_secrets.py / gen_console_cert.py
secrets/                         # 本机私密配置，只入库模板
```

运行时有两套 App 来源：SYSTEM 只读 `/system/apps/` 与 DATA 可写 `apps/`；同名时 DATA 优先。插件 App 不拥有也不引用其他 App/Skill 的文件。

## 硬件

| 项目 | 配置 |
|---|---|
| SoC | ESP32-S31，16 MB Flash，Octal PSRAM |
| 显示 | 800×480 RGB565 LCD，16 位并口，帧缓冲放 PSRAM |
| 触摸 | GT1151，I2C |
| 音频 | ES8389 ADC/DAC；2 路模拟麦克风（4ch 含参考通道）；NS4150 双功放 |
| 摄像头 | OV3660，DVP 8-bit，默认 1280×720 JPEG 12fps |
| 存储 | microSD，SDMMC 4-bit |
| 灯效 | WS2812，GPIO37 |
| 交互 | 触摸；4 个 ADC 键 SET / MODE / VOL− / VOL+（ADC1_CH0，GPIO42） |

### 按键映射

| 按键 | 首页 | 对话页 | 普通 Lua App |
|---|---|---|---|
| SET | 打开对话页 | 收起对话页，回首页 | 先退出 App，再打开对话页 |
| MODE | 打开应用管理 | 按住开始录音，松开结束并等待回复 | 先退出当前 App，再打开应用管理 |
| VOL− / VOL+ | 调小/调大音量并显示 HUD | 同左 | 同左 |

应用管理页再按 MODE 会退出并回首页；对话页内 MODE 始终是按住说话，不会打开应用管理。

音量键按下先走 10%，保持按住 400 ms 后进入连续调节，每 100 ms 调整 5%。四个键共用一条电阻分压 ADC 键盘，不支持同时按两个键当组合键。

## 快速上手

### 0. 准备

- ESP-IDF **v6.1**，并已执行 export；
- Python 3.10+（用 IDF 自带 Python 最稳）；
- Node.js 20+（建议 22 LTS），通过 `corepack` 使用 pnpm；
- 一根能传数据的 USB 线；
- 目标板 ESP32-S31-KORVO-1。

> Windows 建议用 PowerShell 7。若 `objdump` 报 `exit 1114`，先把 PATH 里 `sandbox_runtime`、`sandbox_envs_dir`、`connector_runtime` 这类目录过滤掉，再加载 IDF 环境。

### 1. 克隆并构建前端

前端产物 `dist/index.html.gz` 会被嵌进固件，**先构建前端，再编译固件**。

```powershell
git clone https://github.com/xkk6663/esp-claw.git
cd esp-claw

cd application/edge_agent/components/http_server/frontend_source
corepack pnpm install
corepack pnpm build
corepack pnpm typecheck
cd ../../../../..
```

### 2. 生成板级配置并编译

```powershell
# Linux / macOS
. $IDF_PATH/export.sh

# Windows PowerShell（路径按自己的 IDF 安装位置改）
. C:\esp\v6.1\esp-idf\export.ps1

cd application/edge_agent
idf.py bmgr -c ./boards -b esp32_s31_korvo1
idf.py --preview build
```

> ESP32-S31 在 IDF 6.1 需要 `--preview`；如果你的 IDF 已正式支持 S31，可以去掉。

构建成功后会生成：

```text
application/edge_agent/build/edge_agent.bin
application/edge_agent/build/bootloader/bootloader.bin
application/edge_agent/build/partition_table/partition-table.bin
```

当前分区是 16 MB 方案：两个 5 MB OTA 槽、3 MB SYSTEM、2.6 MB storage。最近一次构建 `edge_agent.bin` 为 4,421,936 字节（0x437930），5 MB 槽剩余约 0.8 MB（16%）。SYSTEM 从 2.6 MB 提到 3 MB，是因为内置字体、Skill 文档和 Lua 测试资产已让只读镜像超过 2.6 MB 的 FAT 可用空间；设备 DATA 走 SD，storage 缩小不影响运行数据。

### 3. 烧录

```powershell
idf.py --preview -p COM9 flash monitor
```

Linux/macOS 把 `COM9` 换成 `/dev/ttyACM0` 或 `/dev/ttyUSB0`。常规 `flash` 不会清空 NVS 里的 Wi-Fi/API key；只有 `erase-flash` 才会。

### 4. 安装设备资产（完整体验必需）

表情、WiFi App、相机 Skill、内置 App 和回退字模都已经烘焙在只读 SYSTEM 镜像里，**只 clone、编译、烧录就能开机使用**。没有随固件提供的是 8.2 MB 的全量中/英/日/韩字模；另外插 SD 后 flash 的 storage 分区不挂载，`light_switch` / `plan_mode` / `scheduled_task` 和 `static` 种子也不会自动出现。有 SD 卡时把卡插到电脑，执行通用投放脚本：

```powershell
# -Root 可以是 SD 卡根、U 盘根，或任何准备作为 DATA 根的目录
pwsh -File tools\provision_assets.ps1 -Root E:\
```

当前 shell 没有 `python` 时，可加 `-SkipAppCheck` 跳过 App 包结构检查。

脚本会复制：

| 目录 | 内容 | 必要性 |
| --- | --- | --- |
| `fonts\esp-claw-cjk-regular.ttf` | 系统壳完整 CJK 字模（32,943 码点，中/英/日/韩、全角符号） | 必需 |
| `fonts\NotoSansSC-Regular-sub.ttf` | Lua App 默认字体（GB2312 + LVGL 图标） | 建议 |
| `fonts\NotoSansSC-CJK.ttf` | 旧版仅简体字模，兼容旧卡 | 可选 |
| `emoji\` | 表情帧（SYSTEM 已有，当前仍是 SYSTEM 优先） | 可选备份 |
| `apps\wifi\` / `skills\camera_vision\` | 插件 App 与相机 Skill（SYSTEM 已有） | 可选覆盖 |
| `skills\light_switch` / `plan_mode` / `scheduled_task`，`static\` | storage 分区种子资产；插 SD 后 storage 不挂载，需要复制到 DATA 根 | 功能需要 |

脚本幂等，重复执行只会覆盖同名文件，并在结尾打印文件数和总字节数。出卡前可以再跑一次完整性检查：

```powershell
pwsh -File tools\check_assets.ps1 -Root E:\ -Strict
```

仓库侧资产可以单独检查：

```powershell
pwsh -File tools\check_assets.ps1
```

资产总表、SD/DATA 必需项、SYSTEM 已烘焙项和缺失时的降级行为见 [`assets/README.md`](./assets/README.md)。


代码不写死 `/sdcard`：字体路径按 `claw_paths` 先查 DATA 根、再查 SYSTEM 根。因此字体也可以放在任何 DATA 根下的 `fonts/`（有 SD 时是 SD 挂载点，没有 SD 时是 flash 的 `/fatfs`），或者放进只读 SYSTEM 镜像 `application/edge_agent/fatfs_image/system/fonts/`。注意 8.2 MB 放不进本板 4.2 MB 的 SYSTEM 分区；16 MB flash 双 OTA 布局也放不进 1.4 MB 的 storage 分区。若要“clone 后只 flash、不插 SD 卡也带完整字模”，需要 32 MB flash 布局（`partitions_32MB.csv`，storage 12 MB），把字体放到 `application/edge_agent/fatfs_image/storage/fonts/`，随 `idf.py flash` 一起烧进 storage 分区。

也可以不进 SD：设备联网后在中控台 Files 页把字体上传到 DATA 的 `fonts/`，重启后系统壳会自动加载。字体来源、覆盖范围和重新生成方法见 [`assets/fonts/README.md`](./assets/fonts/README.md)。注意表情播放器当前先查 `/system/emoji`、再查 `/sdcard/emoji`，所以 SD 上的 emoji 副本不会覆盖 SYSTEM；要让 DATA 优先，需要把 `system_ui_emoji_create_locked()` 里的两个判断分支对调后重编译。

### 5. 首次配网

设备没有保存 Wi-Fi 时会开热点，SSID 形如 `esp-claw-xxxx`，默认无密码。

1. 手机/电脑连上该热点；
2. 等系统自动弹配网页；没弹就打开 `http://192.168.4.1` 或 `http://esp-claw.local/portal`；
3. 填 Wi-Fi SSID/密码，点连接；
4. 设备连上路由器后，AP 热点按 `ap_behavior` 决定保留还是关闭。

也可以命令行注入 Wi-Fi：

```powershell
cd ../..
Copy-Item secrets\secrets.example.json secrets\secrets.local.json
notepad secrets\secrets.local.json
python tools\provision.py --device http://192.168.4.1
```

AP 阶段只写 Wi-Fi，不写 LLM/ASR/TTS/IM 密钥，也不传人设。

### 6. 注入 API key

设备入网后，先查到它的局域网 IP（串口日志、路由器后台或 `ping esp-claw.local`），然后：

```powershell
python tools\provision.py --lan 192.168.1.23 --verify
```

首次 `--lan` 注入会做两件事：

- 如果设备还没设中控台密码，自动调用 `/api/setup`，把 `console.password` 设进去；
- 用 Basic 认证写入其余非空字段，并回读校验。

只想看会写哪些字段，不真正写：

```powershell
python tools\provision.py --dry-run
```

### 7. 打开中控台

设备联网后，浏览器打开：

```text
https://esp-claw.local/
```

或者：

```text
https://192.168.1.23/
```

用户名固定 `admin`，密码是 `secrets.local.json` 里的 `console.password`。首次访问会提示自签证书，确认继续即可。

中控台页面：

| 页面 | 用途 |
|---|---|
| Status | 运行时间、内存、Wi-Fi、任务状态 |
| Basic | Wi-Fi、AP SSID/密码、时区、重启 |
| LLM | 模型、Endpoint、API key |
| Voice | ASR/TTS 开关、供应商、音色、格式 |
| IM | Telegram / QQ / 飞书 / 微信 |
| Memory | 长期记忆与会话 |
| Skills | 设备技能启停与查看 |
| Apps | 联网浏览 Skills Lab 应用目录、在线预览、安装/卸载 Lua 小应用 |
| Capabilities | 能力注册与调试 |
| Files | SYSTEM/DATA 文件浏览与上传 |
| WebIM / WebReq | 网页聊天与请求调试 |
| Security | HTTPS 状态、修改中控台密码 |

Apps 页通过设备代理读取 `skills-lab.esp-claw.com/raw/apps-data.json`，目录里的 `simulator: true` 应用会嵌入 `simulator.esp-claw.com` 在线试玩；安装复用设备端 App Store 的 `store_worker.lua`，与设备 App Store 共用同一套下载、校验和发布流程。依赖 IMU、红外等外设的应用没有在线试玩，只能在设备上运行。

改完密码后，记得同步更新 `secrets.local.json`，否则下次 `provision.py --lan` 会 401。

### 8. 跑第一轮语音

1. 首页按 SET，或点“对话”卡片，打开对话页；
2. 按住 MODE 说话，松开结束录音；
3. 对话页先显示“聆听中…”，ASR 返回后替换成用户原话，再显示“我在想.”；
4. 回复逐字上屏并播放；MODE 再次按下可打断当前播放，开始下一轮。

语音依赖 `asr` 和 `tts` 两组 key。默认模板：

- ASR：SiliconFlow `FunAudioLLM/SenseVoiceSmall`
- TTS：阿里百炼 `qwen-audio-3.1-tts-flash`
- 输出：MP3 24 kHz

也可以在 Voice 页里换成兼容的 endpoint。

### 9. 日常更新

```powershell
# 改 key / 换 Wi-Fi：改 secrets.local.json 后重新注入，不用重编译
python tools\provision.py --lan 192.168.1.23 --verify

# 改 UI 或固件：先构建前端，再编译烧录
cd application/edge_agent/components/http_server/frontend_source
corepack pnpm build
cd ../../../../..
cd application/edge_agent
idf.py --preview build
idf.py --preview -p COM9 flash monitor
```

## 配网与中控台

这是本 fork 和上游差异最大的部分，单独说明。

### AP 阶段：只配 Wi-Fi，只走 HTTP

- AP 阶段只启动 80 明文端口，**不监听 443**；手机和电脑不会在 AP 上遇到 TLS 证书错误；
- AP 下只放行 `/`、`/portal`、静态资源和 `/api/portal/*`；`/setup`、`/api/config`、`/api/files/*`、`/ws/webim` 等中控台接口统一 403/404；
- captive DNS 把探测域名劫持到 AP IP；
- 80 端口对配网请求直接返回配网页，手机系统才会自动弹窗；
- AP 门户不做中控台密码校验；配网页只写 Wi-Fi，不接触 API key 或中控台密码；
- 保存 Wi-Fi 并连上 STA 后，设备自动关闭配网 AP，再启动 LAN HTTPS 中控台；STA 掉线时重新打开 AP，同时关闭 443。

### LAN 阶段：HTTPS 中控台

- 443 跑 TLS，证书由 `tools/gen_console_cert.py` 在 CMake 配置阶段生成到 `secrets/tls/`，编译时嵌入固件；
- 443 只在 STA 已联网且 AP 已关闭时启动；80 对 LAN 请求 302 到 443；
- TLS 启动失败时中控台保持不可用，不会把中控台降级成 80 明文；串口日志会给出原因；
- 中控台接口使用 HTTP Basic + `espclaw_auth` Cookie；
- TLS 生效时 Cookie 带 `Secure`；
- 修改密码接口 `POST /api/console/password` 要求当前密码，成功后重设 Cookie，其他设备旧会话立即失效。

### mDNS

- 主机名：`esp-claw.local`
- 服务：`_http._tcp` 80（AP 配网）、`_https._tcp` 443（LAN 中控台）
- 证书 SAN 包含 `esp-claw.local`、`192.168.4.1`、`127.0.0.1`

mDNS 只解决“不用记 IP”，不会让浏览器在 STA 联网后自动打开页面；自动弹窗只发生在 AP 阶段的 captive portal。

### 关键接口

| 方法 | 路径 | 用途 |
|---|---|---|
| GET | `/api/portal/status` | AP 配网页读取 Wi-Fi 状态 |
| GET | `/api/portal/scan` | 扫描附近 Wi-Fi |
| POST | `/api/portal/connect` | 写入 STA Wi-Fi 并尝试连接 |
| POST | `/api/setup` | LAN 首次设置中控台密码 |
| GET / POST | `/api/config` | 读取（掩码）/写入设备配置 |
| POST | `/api/console/password` | 校验当前密码并修改中控台密码 |
| WS | `/ws/webim` | 中控台网页聊天通道 |

AP 下只有 `/api/portal/*` 等配网接口可用；中控台接口在 AP 下会被 guard 拒绝。

## 配置字段

真实值只写在 `secrets.local.json`，模板见 [`secrets/secrets.example.json`](./secrets/secrets.example.json)。

| 分组 | 关键字段 | 说明 |
|---|---|---|
| `wifi` | `ssid` / `password` / `ap_ssid` / `ap_password` | STA 与 AP；AP 密码留空则开放热点 |
| `console` | `password` | 中控台密码，至少 8 位；首次 LAN 注入自动设置 |
| `llm` | `api_key` / `base_url` / `model` / `backend_type` | OpenAI 兼容、Responses、Anthropic、custom |
| `asr` | `api_key` / `base_url` / `model` / `language` | 默认 SiliconFlow SenseVoiceSmall |
| `tts` | `api_key` / `base_url` / `model` / `voice` / `format` | 默认百炼 qwen-tts，MP3 24 kHz |
| `im` | Telegram / QQ / 飞书 / 微信凭据 | 留空则不启用对应通道 |
| `search` | `provider` / `brave_key` / `bocha_key` / `tavily_key` | Web 搜索能力 |

映射规则：JSON 嵌套路径对应 `app_config` 字段，例如 `wifi.ssid → wifi_ssid`、`llm.api_key → llm_api_key`。完整对照见 [`PLAN_LOCAL_VOICE.md`](./PLAN_LOCAL_VOICE.md) 附录 A。

## 安全模型

| 威胁 | 当前处理 | 边界 |
|---|---|---|
| 密钥进仓库/固件 | `secrets.local.json` 不入库；`check_secrets.py` 扫入库、暂存区、`sdkconfig`、bin | 需要提交前主动跑检查 |
| 同网段抓包 | 中控台 HTTPS 443；LAN 80 只跳转 | 自签证书，首次要手动信任 |
| 网页乱改 key | Basic + Cookie；首次 `/setup`；改密码需当前密码 | 没有登录失败锁定/限速，依赖强密码和网络隔离 |
| AP 被蹭改 Wi-Fi | AP 只开配网接口，不开放中控台；连上 STA 后自动关 AP | AP 配网页仍是 HTTP，同 AP 下可能被嗅探 Wi-Fi 密码 |
| 设备丢失读 Flash | API key 存 NVS，`GET /api/config` 只回掩码 | NVS 目前是设备本地明文，不防物理读 Flash |
| mDNS 冲突 | `esp-claw.local` 固定主机名 | 同一局域网多台设备会冲突，后续按 MAC 后缀区分 |

> AP 配网页之所以保留 HTTP，是为了让手机 captive portal 能直接拿到可读页面；如果 AP 阶段也强制 HTTPS，自签证书会让自动弹窗退化成证书错误页。AP 只用于临时配网，真正的密钥管理在 LAN HTTPS 中控台。
>
> 如果 TLS 启动失败，中控台不会回退到 80 明文；80 仍只保留 AP 配网门户。此时先查串口日志和证书，不要在不信任的局域网里改 key。

## 常见问题

**连上热点没有自动弹配网页？**

先手动打开 `http://192.168.4.1`。部分系统会先探测 `https://.../generate_204`，而 AP 阶段不监听 443，所以探测会显示连接重置；这不影响手动打开 HTTP 配网页。部分系统会缓存 captive portal 状态，关掉 Wi-Fi 再连，或换一个浏览器。仍不行就看串口日志里 captive DNS 是否启动成功。

**`https://esp-claw.local` 打不开？**

mDNS 在 Android/iOS/macOS 上通常可用；Windows 需要系统支持 mDNS，部分环境要装 Bonjour。打不开就直接用设备 IP。

**浏览器提示证书不安全？**

正常，证书是设备本地自签的。可以核对指纹：

```powershell
openssl x509 -in secrets\tls\console.crt -noout -fingerprint -sha256
```

**改完密码后 `provision.py` 401？**

把新密码写回 `secrets.local.json` 的 `console.password`；浏览器如果还缓存旧 Basic 凭据，关掉标签页重开。

**编译报 `Frontend bundle not found`？**

先跑前端构建：

```powershell
cd application/edge_agent/components/http_server/frontend_source
corepack pnpm build
```

**编译报 `Console TLS certificate is unavailable`？**

确认已经 export ESP-IDF，且 IDF Python 里有 `cryptography`：

```powershell
& "$env:IDF_PYTHON_ENV_PATH\Scripts\python.exe" -c "import cryptography; print(cryptography.__version__)"
& "$env:IDF_PYTHON_ENV_PATH\Scripts\python.exe" tools\gen_console_cert.py --out secrets\tls
```

**`idf.py bmgr` 找不到板子？**

在 `application/edge_agent` 目录下执行，并确认板名：

```powershell
idf.py bmgr -c ./boards -b esp32_s31_korvo1
```

**Voice 没声音？**

先看串口日志里 ASR/TTS 的 HTTP 状态码；确认 `asr_enabled` / `tts_enabled` 打开、key 非空、TTS 返回格式是 MP3、采样率 24 kHz；再确认喇叭功放使能和音量。

**AP 热点是开放的？**

默认 `wifi.ap_password` 为空就是开放热点。可以在中控台 Basic 页设 AP 密码，或写进 `secrets.local.json` 后重新注入。

## 开发与验证

```powershell
# 固件
cd application/edge_agent
idf.py --preview build

# 前端
cd components/http_server/frontend_source
corepack pnpm typecheck
corepack pnpm build
cd ../../../../..

# 密钥扫描
python tools\check_secrets.py
python tools\check_secrets.py --build

# Python 工具语法
python -m py_compile tools\provision.py tools\gen_console_cert.py

# 设备资产（字体 / emoji / Skill / 插件 App / storage 种子）
pwsh -File tools\provision_assets.ps1 -Root <mounted-data-root>
pwsh -File tools\check_assets.ps1 -Root <mounted-data-root> -Strict

# 重新生成完整 CJK 字模（需要 Noto Sans SC + Nanum Gothic 两个 OFL 字体）
python tools\font_full\build_font.py --help
```

当前工作区有未编译的系统壳改动，首次验证请先跑完整的 `idf.py --preview build`，不要只看增量对象。插件 App 额外检查：`launcher.json` 的 `entry` 指向包内真实 `.lua`，App 之间没有相对路径互引，删除该 App 后系统壳仍能回首页。

本 fork 当前没有独立的自动化测试套件；改动后至少跑一遍 `idf.py --preview build`、前端 `typecheck/build` 和 `check_secrets.py --build`。

## 待办

- [x] 编译并烧录当前工作区：系统壳交互、对话页、音量/亮度 HUD、按键重映射、Wi‑Fi 插件
- [ ] 实机验收：首页下滑 Launcher、左右边缘 HUD、HUD 自动收起与拖动、SET/MODE/VOL± 路由
- [ ] 对话页验收：中文输入法、逐字上屏、思考占位、表情状态、长文本滚动
- [ ] 其他带 `lcd_brightness` / LEDC 背光通道的板子补硬件亮度控制；S31-Korvo-1 保持软件调光
- [ ] 语音架构 A 方案：内核提供通用 `audio_transcribe` / `audio_tts`，录音/播放/UI 交给 Lua App
- [ ] 继续把可迁移业务从系统壳拆成独立插件 App / Skill，保持内核可跟进上游
- [x] 烧录 ESP32-S31-KORVO-1，替换 `docs/images/` 下的占位图为实机截图（首页/Launcher/对话/Wi‑Fi/App Store/中控台/安全页已完成，板卡照片与 AP 配网页待实拍）
- [ ] 实机验收：captive portal 自动弹窗、mDNS、HTTPS 中控台、改密码
- [ ] 语音实测：VAD 阈值、4ch 下混、ASR/LLM/TTS 分段延迟、连续 3 轮不串音
- [ ] 多设备 mDNS：按 MAC 后缀生成 `esp-claw-xxxx.local`
- [ ] NVS 加密或外部密钥存储，补物理读 Flash 的防护
- [ ] 中控台登录失败限速/锁定
- [x] AP 配网页保持明文 HTTP，仅 LAN 中控台使用 HTTPS（captive portal 兼容性优先）
- [x] Wi‑Fi 能力接口 + 独立 Lua 插件 App，内核不新增 Wi‑Fi 业务页
- [x] 音量 HUD、亮度 HUD、系统壳边缘手势与按键重映射落到工作区（已编译烧录）

## 上游与致谢

- 上游项目：[espressif/esp-claw](https://github.com/espressif/esp-claw)
- 本 fork：[xkk6663/esp-claw](https://github.com/xkk6663/esp-claw)
- 理念来源：[OpenClaw](https://github.com/openclaw/openclaw)
- ESP32 上的 Agent Loop / IM 实现参考：[MimiClaw](https://github.com/memovai/mimiclaw)
- License：[Apache-2.0](./LICENSE)


[End of file.]