# README 截图目录

屏幕画面优先用设备的 `GET /api/screen.jpg` 抓帧，不用拍照：翻到目标页面后抓一次，`q=80~90`、800×480，单张 17–100 KB。中控台顶栏 IP 与 Wi‑Fi 截图中的 SSID/IP 均已替换为示例。

| 文件 | 内容 | 来源 |
|---|---|---|
| `home-screen.jpg` | 系统壳首页：时钟、联网状态、对话/Wi‑Fi/应用管理三卡 | 实机抓帧（800×480） |
| `launcher.jpg` | Launcher 1/1：App Store、接方块、打地鼠、Wi‑Fi、Voice、Flappy Bird、Dino，实际应用图标 | 实机抓帧（需手动下滑进入） |
| `voice-app.jpg` | Voice App 首页：READY、TALK 按钮 | 实机抓帧（`q=90`） |
| `wifi-app.jpg` | Wi‑Fi 插件：扫描结果、信号强度、加密方式 | 实机抓帧；SSID/IP 已替换为示例 |
| `vision-thinking.jpg` | 识图会话：摄像头缩略图 + “我在想…” | 实机抓帧（摄像头识图会话） |
| `vision-answer.jpg` | 识图会话：端侧返回场景描述 | 实机抓帧（摄像头识图会话） |
| `ime-zh.png` | 中文拼音输入法：`你hao` 候选字与屏幕键盘 | 实机抓帧（800×480） |
| `app-store.jpg` | App Store：缓存优先的在线目录，Balance Ball、Clock、Codex Usage 显示已安装/内置状态，底部“就绪” | 实机抓帧（`q=90`） |
| `screen-capture.jpg` | 「屏幕抓取（实机）」章节配图：Voice App 首页 | 实机抓帧（`q=90`） |
| `web-console.png` | 局域网中控台首页（系统状态页） | 浏览器截图（1280 宽） |
| `web-console-status.png` | 中控台“系统状态”页，网络与存储信息 | 浏览器截图（1280 宽） |
| `web-console-llm.png` | 中控台“LLM 设置”页：供应商预设、密钥掩码、模型与 Token | 浏览器截图（1280 宽） |
| `web-console-voice.png` | 中控台“语音对话”页：ASR/TTS 开关与模型配置，密钥打码 | 浏览器截图（1280 宽） |
| `web-console-capabilities.png` | 中控台“Capabilities 管理”页 | 浏览器截图（1280 宽） |
| `web-console-skills.png` | 中控台“Lua 模块管理”页 | 浏览器截图（1280 宽） |
| `web-console-files.png` | 中控台“文件管理”页 | 浏览器截图（1280 宽） |
| `web-console-memory.png` | 中控台“记忆管理”页：长期记忆/灵魂/身份/用户信息编辑区（内容已隐去） | 浏览器截图（1280 宽） |
| `web-console-webim.png` | 中控台“在线聊天”页：一次 Web 会话问答 | 浏览器截图（1280 宽） |
| `web-console-apps.png` | 中控台“应用商店”页：27 个在线应用、分类/搜索/可试玩筛选与安装入口 | 浏览器截图（1280 CSS 宽） |
| `security-page.png` | 中控台“安全”页，HTTPS 状态条 + 改密码表单 | 浏览器截图（1280 宽） |
| `board-overview.png` | ESP32-S31-KORVO-1 正面实拍，屏幕亮起 | **仍为占位图**，需实拍替换 |
| `provision-portal.png` | 手机连 `esp-claw-xxxx` 后自动弹出的配网页 | **仍为占位图**，需手机截图替换 |

已废弃、可删的旧占位图：`voice-app.png`、`launcher.png`（README 已改用同名 `.jpg` 实机帧）。

## 抓帧命令

```bash
curl -k -u admin:<console 密码> "https://esp-claw.local/api/screen.jpg?q=80" -o screen.jpg
```

- `q` 范围 30–90，默认 60；`swap=1` 用于画面偏蓝/偏红（RGB565 字节序相反）。
- 覆盖系统壳（首页 / Launcher / 对话页）与 lvgl App；走 `display` 独占绘制的 Dino、Flappy Bird、接方块、打地鼠抓不到（返回 500），这几款仍需拍照。
