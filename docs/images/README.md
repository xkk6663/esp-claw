# README 截图目录

这里的 PNG 目前都是占位图，烧录上板后按同名文件替换即可，README 不需要改路径。

| 文件 | 拍什么 | 建议 |
|---|---|---|
| `board-overview.png` | ESP32-S31-KORVO-1 正面，屏幕亮起，能看到摄像头/麦克风/接口 | 16:9，光线均匀，避免反光 |
| `provision-portal.png` | 手机连 `esp-claw-xxxx` 后自动弹出的配网页 | 手机截图即可，保留顶部 Wi-Fi 状态 |
| `web-console.png` | 局域网中控台首页（状态卡片） | 浏览器 1440px 宽，隐藏书签栏 |
| `web-console-status.png` | 中控台“系统状态”页，网络与存储信息 | 与首页同一版式，可替代 `web-console.png` |
| `web-console-llm.png` | 中控台“LLM 设置”页，密钥已打码、模型与 Token 配置 | 不要展开显示密钥 |
| `web-console-voice.png` | 中控台“语音对话”页，ASR/TTS 开关与模型配置 | 密钥保持打码 |
| `web-console-capabilities.png` | 中控台“Capabilities 管理”页，能力组启用与 LLM 可见性 | 保留左侧导航便于定位 |
| `web-console-skills.png` | 中控台“Lua 模块管理”页，模块启用列表 | 保留左侧导航便于定位 |
| `web-console-files.png` | 中控台“文件管理”页，根目录列表与开发者模式入口 | 不要展示含隐私的文件 |
| `web-console-webim.png` | 中控台“在线聊天”页，一次真实 Web 会话问答 | 用测试问题，不要暴露真实聊天 |
| `voice-app.png` | 屏幕处于 `LISTENING` 或 `SPEAKING` 的语音应用 | 等屏幕稳定后拍，避免摩尔纹 |
| `launcher.png` | 应用启动器，能看到 Voice / Dino / Flappy Bird | 屏幕正对拍摄 |
| `security-page.png` | 中控台“安全”页，HTTPS 状态条 + 改密码表单 | 不要输入真实密码 |

拍摄/截图后建议压到 1280px 宽以内，单张控制在 300 KB 以下，README 加载会更快。
