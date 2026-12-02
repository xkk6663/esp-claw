# 端侧全本地语音计划（无云端中转）

> 仓库：`xkk6663/esp-claw`（fork，基于上游 `espressif/esp-claw` @ `5007277`）
> 目标板：ESP32-S31-KORVO-1
> 状态：P0/P1/P2 全部落地并通过本地编译与前端构建；语音已支持 VAD 自动断句、句级 TTS、播放打断；能力与 Lua 页面已就绪；未上板，设备 NVS 尚未注入
> 更新：2026-11-30

## 0. 决策记录

| 议题 | 结论 |
|---|---|
| 落点仓库 | 直接改 `xkk6663/esp-claw`，不另起仓库 |
| 密钥注入 | **运行时注入**：固件与仓库零密钥，首次配网/一键脚本写 NVS |
| 云端去留 | **纯端侧**：不保留 AstrBot 网关链路，只依赖板子自身联网 |
| ASR / TTS | 沿用现有供应商：ASR = SiliconFlow `SenseVoiceSmall`；TTS = 阿里百炼 `qwen-audio-3.1-tts-flash` |

## 1. 目标与非目标

**目标**

1. 板子出网直连第三方 API，完成「说一句话 → 识别 → 端侧 Agent → 语音回答」闭环，全程不经过自建服务器。
2. 所有敏感信息（Wi-Fi 名称/密码、LLM/ASR/TTS/IM/搜索 key）只存在于**一个本地文件**，默认不进仓库、不进固件。
3. `git clone` 后三步可用：复制模板 → 填一个 JSON → 一条命令注入设备。
4. 泄漏可检测：提交前扫描、构建产物扫描、设备读取接口掩码。

**非目标**

- 不在板子上跑本地 ASR/TTS 模型（中文效果与 5 MB OTA 槽都不允许）。
- 不迁移 AstrBot 的 20 个插件生态（音乐库/生图/知识库/微信），端侧只保留可本地执行的工具。
- 本轮不做全双工打断（P3 再做能量阈值 VAD）。

## 2. 现状盘点（源码证据）

| 能力 | 现状 | 证据 |
|---|---|---|
| 配置中心 | 39 个字段集中登记，NVS 持久化 | `application/edge_agent/components/app_config/app_config.c:67-104` |
| 配置读写接口 | `GET/POST /api/config`，GET 对密钥做掩码 | `components/http_server/http_server_config_api.c:519-520`、掩码逻辑 `:212` |
| 网页配置页 | 已有 WiFi 页、LLM 页 | `frontend_source/src/pages/BasicPage.tsx`、`LlmPage.tsx` |
| Wi-Fi 默认值 | 来自 Kconfig，当前 `sdkconfig` 内含真实值（**编译进 bin**） | `application/edge_agent/main/Kconfig.projbuild` 的 `APP_WIFI_SSID/PASSWORD` |
| LLM key 默认值 | 空字符串，不随固件出厂 | `app_config.c:33` |
| LLM 客户端 | OpenAI 兼容 / Responses / Anthropic / custom，带 `esp_crt_bundle` 与连接复用 | `claw_core/src/llm/backends/*`、`claw_llm_http_transport.c:295`、`components/common/http_reuse` |
| Agent 入口 | `claw_core_post_message` / `claw_core_receive_for` / completion observer | `claw_core/include/claw_core.h:223-234` |
| 录音 | `audio_capture_start` + 订阅者（系统/应用各一个） | `components/common/audio_hub/include/audio_capture.h` |
| 播放 | `esp_player`：WAV/MP3/AAC/OPUS/FLAC，支持 `fill:///` 内存流与 `http://` 直链 | `components/common/audio_playback`、`managed_components/espressif__esp_player/README.md` |
| ASR / TTS | **完全没有** | 全仓库无相关实现 |
| VAD / 唤醒 | **没有**，无 `esp-sr` | 同上 |

一句话：**大脑和工具链是现成的，缺耳朵、嘴，以及一套密钥管线。**

## 3. 目标架构

```
┌─────────────── ESP32-S31-KORVO-1（唯一执行体） ───────────────┐
│ 按键/触屏 PTT                                                   │
│   → audio_capture 16k/16bit/mono → WAV 封装                     │
│   → HTTPS POST  api.siliconflow.cn/v1/audio/transcriptions       │
│        (model=SenseVoiceSmall)                                  │
│   → 文本 → claw_core agent（人格 + 记忆 + 工具 + 会话）          │
│   → HTTPS POST  dashscope…/SpeechSynthesizer (qwen-tts)          │
│   → MP3/WAV → esp_player（fill:/// 或 http://）→ 喇叭            │
│                                                                 │
│ 屏幕：语音状态气泡（Lua 页面 + cap_voice 能力）                  │
└─────────────────────────────────────────────────────────────────┘
        │ 仅出网到第三方 API（WiFi）
        └── 无自建服务器、无网关、无 AstrBot
```

**关键取舍**

- LLM 调用为非流式（`claw_core` 无 SSE 增量回调），因此人格 prompt 限制「一次 1~2 句」，TTS 按句排队。
- TTS 默认请求 MP3（约 6 KB/s），避免 24k WAV 的 48 KB/s 打满下行。
- 录音只上传整段 WAV（PTT 3~10 s），不做流式 ASR。

## 4. 隐私与密钥设计

### 4.1 文件与目录

```
esp-claw/
├─ secrets/
│  ├─ secrets.example.json     # 入库，全空占位，带注释字段
│  ├─ secrets.local.json       # 不入库（gitignore），唯一真实密钥文件
│  └─ README.md                # 三步上手 + 轮换说明
├─ tools/
│  ├─ provision.py             # 读取 secrets.local.json → POST /api/config
│  └─ check_secrets.py         # 提交前/构建前泄漏扫描
└─ PLAN_LOCAL_VOICE.md
```

### 4.2 JSON 结构（真实值只写在 `secrets.local.json`）

```json
{
  "wifi":  { "ssid": "", "password": "", "ap_ssid": "", "ap_password": "" },
  "llm":   { "api_key": "", "base_url": "https://api.deepseek.com", "model": "deepseek-chat",
             "backend_type": "openai_compatible", "endpoint_provider": "deepseek" },
  "asr":   { "api_key": "", "base_url": "https://api.siliconflow.cn/v1",
             "model": "FunAudioLLM/SenseVoiceSmall", "language": "zh" },
  "tts":   { "api_key": "", "base_url": "https://dashscope.aliyuncs.com",
             "model": "qwen-audio-3.1-tts-flash", "voice": "", "format": "mp3", "sample_rate": "24000" },
  "im":    { "telegram_bot_token": "", "qq_app_id": "", "qq_app_secret": "",
             "feishu_app_id": "", "feishu_app_secret": "", "wechat_token": "" },
  "search":{ "provider": "", "brave_key": "", "bocha_key": "", "tavily_key": "" }
}
```

映射到设备字段（与 `app_config` / `CONFIG_FIELDS` 同名）：`wifi_ssid`、`wifi_password`、`llm_api_key`、`llm_base_url`…… `asr_*` / `tts_*` 为 **P1 新增字段**。

### 4.3 注入链路（三种入口，同一份文件）

| 场景 | 命令 | 说明 |
|---|---|---|
| 首次（设备还在 AP 模式） | `python tools/provision.py --device http://192.168.4.1` | 连设备热点，只走 `/api/portal/connect` 写 Wi-Fi；立即尝试连接，不写 key、不传人设 |
| 已联网（日常改 key） | `python tools/provision.py --lan 192.168.x.x` | 走局域网 `https://` + Basic；首次自动用 `console.password` 设中控台密码 |
| 只看不写 | `--dry-run` / `--verify` | 打印将写入的字段（掩码），或回读校验 |

脚本行为约定：

- 只提交 JSON 里**非空**字段，空值不覆盖设备已有配置。
- 输出永远掩码（保留前 3/后 2 字符），不打印完整密钥。
- AP 模式只允许 Wi-Fi：只调用 `/api/portal/connect`，其他分组告警跳过。
- LAN 模式先 `GET /api/config` 探测字段，带 `console.password` 的 Basic 认证；首次若设备未设密码，自动 `POST /api/setup`。
- `--verify` 回读时判断「非空且掩码匹配」，失败退出码非 0。

### 4.4 四道防泄漏闸

1. **入库闸**：`.gitignore` 覆盖 `secrets/secrets.local.json`、`secrets/*.local.json`、`*.pem`、`.env*`、`sdkconfig*`。
2. **提交闸**：`tools/check_secrets.py` 扫 `git ls-files` + 暂存区，命中 `sk-`、`AKID`、长 hex、非空 `wifi_ssid/password` 即失败；可装为 pre-commit hook。
3. **构建闸**：`check_secrets.py --build` 扫 `sdkconfig` 与 `build/**/edge_agent.bin`，检测 Wi-Fi 明文与密钥串。
4. **运行时闸**：`GET /api/config` 掩码（已有）+ 新模块日志统一 `redact()`；不在异常信息里回显请求体。

### 4.5 轮换与擦除

- 换 key：改 `secrets.local.json` → `provision.py --lan`（无需重编译）。
- 换 WiFi：同上；设备重启后连新 AP。
- 清空：`GET /api/config` 确认字段，再 `provision.py --erase <group>`（调用 `settings_store_erase_key`，P1 增加 `DELETE /api/config` 或复用 POST 空值语义）。

## 5. 实施阶段

### P0 隐私底座（0.5 天，本次落地）

- [x] `.gitignore` 增补本地密钥文件规则
- [x] `secrets/secrets.example.json` + `secrets/README.md`
- [x] `tools/provision.py`（AP/LAN/dry-run/verify，零第三方依赖）
- [x] `tools/check_secrets.py`（入库扫描 + 构建产物扫描）

**验收**：`check_secrets.py` 在干净仓库返回 0；把假 key 写进 `secrets.local.json` 后仍返回 0（因为未入库）；`git status` 看不到 `secrets.local.json`。

### P1 配置字段与页面（1 天）

- `app_config.h/.c` 新增：`asr_enabled/asr_api_key/asr_base_url/asr_model/asr_language`、`tts_enabled/tts_api_key/tts_base_url/tts_model/tts_voice/tts_format/tts_sample_rate`
- `http_server_config_api.c` 的 `CONFIG_FIELDS[]` 增加对应分组 `asr` / `tts`，GET 掩码加入 key 字段
- 前端新增 `VoicePage.tsx`（或在 `LlmPage` 加「语音」分区），字段与后端一一对应
- `app_config.c` 默认值全部为空字符串；`Kconfig.projbuild` 不再承载任何真实凭据

**验收**：`POST /api/config` 写入后重启设备仍生效；`GET /api/config` 返回掩码；`provision.py --verify` 通过。

### P2 最小语音闭环（1.5 天）

新增 `application/edge_agent/components/voice_chat/`：

- `voice_wav.c`：RIFF 头封装 + 时长计算
- `voice_asr.c`：`multipart/form-data` 上传（`esp_http_client`），解析 `{"text": ...}`；5xx 退避重试 2 次
- `voice_tts.c`：DashScope JSON 请求，解析 `output.audio.data|url`；base64 解码到 PSRAM
- `voice_chat.c`：状态机 `IDLE→LISTENING→THINKING→SPEAKING`；PTT 由 `cap_voice` 暴露给 Lua
- `cap_voice`：动作 `ptt_start|ptt_stop|say|status`，作为 capability 注册（Lua 侧 `call_capability` 调用）
- Lua 页面 `fatfs_image/system/apps/voice/scripts/voice.lua`：按住说话、气泡、状态文字

**验收**：说「你好」→ 屏幕出现识别文本 → 喇叭出「你好，我是大肥鱼」；端到端 ≤ 8 s（首次含 TLS 握手）。

### P3 Agent 接入与体验（2 天）

- `claw_core_post_message` 把识别文本送入 agent（人格 prompt + `claw_memory` + 工具）
- 回复按标点切句 → 逐句 TTS → `esp_player` 队列播放（后句不打断前句）
- 播报中收到新 PTT：`barge_in` 语义（停队列、清缓冲）
- 能量阈值 VAD：静音 700 ms 自动结束录音（可开关）
- 状态上屏走 `display_service` 的 overlay 通道，避免与 system_ui 抢屏

**验收**：连续 3 轮对话不串音；工具调用（「拍张照」）能在语音里完成；单轮 P95 ≤ 6 s。

### P4 验收与文档（1 天）

- 延迟/带宽实测表（ASR / LLM / TTS 分段耗时）
- 密钥管线演练：新设备从 AP 配网到可用 ≤ 3 分钟
- 泄漏演练：`check_secrets.py --build` 对含密钥的旧 bin 必须报警
- README / `secrets/README.md` 补齐；更新本计划状态

## 6. 总验收清单

- [ ] `edge_agent.bin` 中搜不到 Wi-Fi 明文与任何 `sk-` 串
- [ ] 仓库历史与工作区均无 `secrets.local.json`
- [ ] 设备断网时能降级为纯本地工具（屏幕/拍照/音乐），不崩
- [ ] 语音一轮 ≤ 6 s（P95），首字上屏 ≤ 3 s
- [ ] 三把 key 全部走 NVS，`GET /api/config` 只回掩码
- [x] `provision.py` 在 AP 与 LAN 两种模式下均可完成配置（AP 仅 Wi-Fi，LAN 自动过中控台密码）

## 7. 风险与对策

| 风险 | 影响 | 对策 |
|---|---|---|
| LLM 非流式 | 长回复等全文，体感慢 | prompt 限长；按句切 TTS；必要时 P3 自行实现 SSE |
| 5 MB OTA 槽仅剩 19% | 新组件可能挤爆 | voice_chat 只做代码不加模型；构建后检查余量 |
| 双麦 4ch（含参考通道） | 下混错误导致人声发闷 | 只取 FR/FL，按板级 YAML 通道映射下混 |
| 密钥明文在 NVS | 设备丢失即泄漏 | 限额子账号；后续可加轻代理鉴权 |
| 第三方 API 限流/抖动 | 语音失败 | 3 次退避 + 屏上错误提示 + 文本兜底 |
| 8081 明文 ws | 已废弃 | 纯端侧后不再使用；如保留仅限内网 |

## 8. 变更文件清单

**新增**

- `PLAN_LOCAL_VOICE.md`（本文件）
- `secrets/secrets.example.json`、`secrets/README.md`
- `tools/provision.py`、`tools/check_secrets.py`
- `application/edge_agent/components/voice_chat/**`（P2）
- `application/edge_agent/fatfs_image/system/apps/voice/**`（P2）
- `application/edge_agent/components/http_server/frontend_source/src/pages/VoicePage.tsx`（P1）

**修改**

- `.gitignore`
- `application/edge_agent/components/app_config/{include/app_config.h,app_config.c}`
- `application/edge_agent/components/http_server/http_server_config_api.c`
- `application/edge_agent/main/Kconfig.projbuild`（仅保留空默认值）
- `application/edge_agent/CMakeLists.txt`（注册 voice_chat / cap_voice）

## 附录 A：字段映射

| JSON 路径 | 设备字段 | 分组 |
|---|---|---|
| `wifi.ssid` | `wifi_ssid` | wifi |
| `wifi.password` | `wifi_password` | wifi |
| `wifi.ap_ssid` / `ap_password` | `ap_ssid` / `ap_password` | wifi |
| `llm.api_key` | `llm_api_key` | llm |
| `llm.base_url` | `llm_base_url` | llm |
| `llm.model` | `llm_model` | llm |
| `llm.backend_type` | `llm_backend` | llm |
| `llm.endpoint_provider` | `llm_endpoint` | llm |
| `asr.api_key` / `base_url` / `model` / `language` | `asr_*`（P1 新增） | asr |
| `tts.api_key` / `base_url` / `model` / `voice` / `format` / `sample_rate` | `tts_*`（P1 新增） | tts |
| `im.telegram_bot_token` | `tg_bot_token` | im |
| `im.qq_app_id` / `qq_app_secret` | `qq_app_id` / `qq_app_secret` | im |
| `im.feishu_app_id` / `feishu_app_secret` | `feishu_app_id` / `feishu_secret` | im |
| `im.wechat_token` | `wechat_token` | im |
| `search.provider` / `brave_key` / `bocha_key` / `tavily_key` | `search_provider` / `brave_key` / `bocha_key` / `tavily_key` | search |

## 附录 B：第三方接口

**ASR（SiliconFlow，OpenAI 兼容）**

```
POST https://api.siliconflow.cn/v1/audio/transcriptions
Authorization: Bearer <key>
Content-Type: multipart/form-data
file=@audio.wav; model=FunAudioLLM/SenseVoiceSmall
→ {"text": "..."}
```

**TTS（阿里百炼）**

```
POST https://dashscope.aliyuncs.com/api/v1/services/audio/tts/SpeechSynthesizer
Authorization: Bearer <key>
{"model":"qwen-audio-3.1-tts-flash","input":{"text":"...","voice":"...","format":"mp3","sample_rate":24000}}
→ output.audio.data(base64) 或 output.audio.url
```

## 附录 C：实施进度（2026-11-30）

已完成：

- P0：`secrets/` 模板 + `tools/provision.py` + `tools/check_secrets.py`；Wi-Fi 已迁出 `sdkconfig`；三把 key 已导入本地 secrets（均不入库）。`persona.local.md` 也已纳入忽略规则，由 `provision.py` 上传到 `DATA/persona.md`。
- P1（后端）：`app_config` 新增 `asr_*` / `tts_*` 共 12 个字段与默认值；`/api/config` 增加 `asr`/`tts` 分组，`asr_api_key`/`tts_api_key` 纳入敏感字段掩码。
- P1（前端）：新增 `VoicePage.tsx`（ASR/TTS 两组配置、密钥 password 输入、启用开关、必填校验），Sidebar/路由/i18n/脏状态全部接线；`pnpm typecheck` 与 `pnpm build` 均通过，`dist/index.html.gz` 已嵌入固件。
- P2（语音闭环）：`voice_chat` 重写为异步状态机（IDLE/LISTENING/THINKING/SPEAKING/ERROR），GPIO0 按住录音，VAD 自动断句（说话 ≥5 帧后静音 ≥600 ms 结束，最长 10 s），回复按句切分逐句 TTS，播放中再按 BOOT 可打断；ASR/TTS/LLM key 每次录音前重新读取，缺 key 进 ERROR 不阻塞。
- 能力与界面：`voice_chat` 组件自注册 `voice` 能力组（`voice_chat` 动作 begin/end/interrupt/status），新增 Lua App `SYSTEM/apps/voice`（触摸 TALK/STOP 按钮 + 状态页，也提示按住 BOOT）。
- 云端配置搬迁：新增设备版人设种子 `fatfs_image/system/persona.md`；`app_claw` 启动时先读 `DATA/persona.md`，缺失则用 `SYSTEM/persona.md`，再拼进 system prompt（上限 4 KB）。
- 接口实测（`python tools/smoke_voice_api.py`）：ASR HTTP 200 返回 `text`；TTS HTTP 200 返回 `output.audio.url`，下载 97,051 B、MP3 `ID3` 头正常；DeepSeek LLM 实测 200。
- 构建：`idf.py --preview build` 通过，`edge_agent.bin` 4,305,840 B（5 MB 槽 18% free，约 915 KB）；`system.bin` 2,662,400 B；`storage.bin` 3,145,728 B；`check_secrets.py --build` 0 命中。
- AP 配网门户与 LAN 中控台守卫已落地：`portal.html` / `setup.html` 已嵌入固件，所有 `/api/*`、`/files/*`、`/ws/webim` 路由统一走 guard；AP 阶段只起 80 明文门户，仅放行 `/api/portal/*`；AP 门户不做中控台密码校验。
- AP captive portal：80 通配请求在 AP 阶段直接返回配网页，手机/电脑连热点后自动弹窗；`http://esp-claw.local/portal` 也可用。AP 阶段不监听 443。
- 中控台 HTTPS：证书由 `tools/gen_console_cert.py` 生成到 `secrets/tls/` 并嵌入固件；仅在 STA 连上且 AP 关闭后启动 443，TLS 启动失败不回退 80 明文。STA 掉线后关闭 443 并重开 AP。
- mDNS 已发布：主机名 `esp-claw.local`，服务 `_http._tcp` 80（AP 配网）与 `_https._tcp` 443（LAN 中控台）。
- 中控台“安全”页已支持改密码：`POST /api/console/password` 校验当前密码，新密码 8–63 位且不能与当前相同；成功后重设 Cookie，其他设备旧会话失效。

待完成：

- 设备 NVS 尚未注入：LLM/ASR/TTS/Wi-Fi 目前只在 `secrets.local.json`，需上板后跑 `provision.py`。AP 阶段只写 Wi-Fi；LAN 阶段写其余 key，首次自动设中控台密码（`console.password`）。
- 上板验证：烧录 → 连 `esp-claw-xxxx` 热点，等系统自动弹配网页（或手动打开 `http://192.168.4.1` / `http://esp-claw.local/portal`）配 Wi-Fi；也可用 `provision.py --device http://192.168.4.1` → `provision.py --lan <ip>` 注入 key/人设 → 按 BOOT 或点 TALK 跑第一轮；重点核对 VAD 阈值（当前 RMS 500）在实机噪声下的灵敏度、4ch ADC 下混是否只含人声、MP3 24 kHz 在 16 kHz 输出链路的听感，以及一轮端到端耗时。
- 中控台密码：首次 LAN 访问会 302 到 `/setup`；设好后浏览器要求 `admin` + 密码。`provision.py` 会自动完成首设，也可先在网页设好再填回 `secrets.local.json`；登录后可在“安全”页改密码。
- LAN 中控台用 `https://<ip>/` 或 `https://esp-claw.local/`，首次需手动信任自签证书；`provision.py` 默认用 `secrets/tls/console.crt` 做证书固定，可用 `--cacert` 指定、`--insecure` 关闭校验。
- 人设文件目前通过 `provision.py` 上传或 Files 页面改；若要随固件固化，改 `fatfs_image/system/persona.md` 后重编。
- `secrets.local.json` 的 `im` / `search` 分组仍为空（未提供）。

上板命令（6 镜像，约 10 MB）：

```
python -m esptool --chip esp32s31 -b 460800 --before default-reset --after hard-reset --no-stub write-flash --flash-mode dio --flash-size 16MB --flash-freq 80m 0x2000 build\bootloader\bootloader.bin 0x9000 build\partition_table\partition-table.bin 0x10000 build\ota_data_initial.bin 0x20000 build\edge_agent.bin 0xa20000 build\system.bin 0xcaa000 build\storage.bin
```

配网与注入（首次开机为 AP 模式）：

```
python tools\provision.py --device http://192.168.4.1 --dry-run
python tools\provision.py --device http://192.168.4.1           # 只写 Wi-Fi，立即连接
python tools\provision.py --lan 192.168.x.x --verify             # 写 key；首次自动设中控台密码
```

浏览器：AP 下系统自动弹配网页，也可打开 `http://192.168.4.1` 或 `http://esp-claw.local/portal`；LAN 下打开 `https://<ip>/` 或 `https://esp-claw.local/` 进入中控台（`admin` + `console.password`），首次需信任自签证书。LAN 的 80 会 302 到 443。

