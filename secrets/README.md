# secrets —— 本机私密配置（不入库）

这个目录只有一个职责：**把你的 Wi-Fi、API key 放在一个文件里，且永远不进入 git / 固件。**

## 三步上手

```powershell
# 1. 复制模板（secrets.local.json 已被 .gitignore 忽略）
Copy-Item secrets\secrets.example.json secrets\secrets.local.json

# 2. 用编辑器填写（只填需要的；留空的字段不会被写入设备）
notepad secrets\secrets.local.json

# 3. 注入设备
python tools\provision.py --device http://192.168.4.1     # 首次：设备还在配网热点（只写 Wi-Fi，明文 HTTP）
python tools\provision.py --lan 192.168.1.23              # 日常：设备已联网（写密钥，首次自动设中控台密码）
```

`console.password` 是局域网中控台的登录密码（至少 8 位）。首次用 `--lan` 注入时，如果设备还没设过密码，`provision.py` 会通过 `/api/setup` 自动设置；之后所有中控台请求都带 HTTP Basic 认证，并跑在 HTTPS 443 上。

中控台证书由 `tools/gen_console_cert.py` 在 CMake 配置阶段自动生成到 `secrets/tls/`（已 gitignore）。`provision.py` 默认用 `secrets/tls/console.crt` 做证书固定；换机器或删了证书后重新生成即可，浏览器首次访问需要手动信任一次自签证书。

注入前可先空跑，确认要写哪些字段（全部掩码显示）：

```powershell
python tools\provision.py --dry-run
```

## 文件说明

| 文件 | 是否入库 | 用途 |
|---|---|---|
| `secrets.example.json` | ✅ 入库 | 全空模板，字段说明在注释文档里 |
| `secrets.local.json` | ❌ 忽略 | 你唯一需要填的配置文件 |
| `persona.local.md` | ❌ 忽略 | 可选：设备人设正文，`provision.py` 会把它写到 `DATA/persona.md` |
| `tls/console.crt` / `tls/console.key` | ❌ 忽略 | 中控台自签 TLS 证书与私钥，编译时嵌入固件 |

## 人设（可选）

设备优先读取 `DATA/persona.md`，没有才用固件内置的 `/system/persona.md`。想换人设：

```powershell
Copy-Item application\edge_agent\fatfs_image\system\persona.md secrets\persona.local.md
notepad secrets\persona.local.md
python tools\provision.py --lan 192.168.1.23
```

`persona.local.md` 存在时，每次 `provision.py` 都会顺带上传（`--no-persona` 可跳过）。

## 安全约定

- `provision.py` 只打印掩码（前 3 + 后 2），不会回显完整 key。
- 仓库里任何地方都不应出现真实值；提交前跑 `python tools\check_secrets.py`。
- 构建前跑 `python tools\check_secrets.py --build`，确认 `sdkconfig` 与固件里没有明文凭据。
- 换 key / 换 Wi-Fi：改这个文件后重新执行注入即可，不需要重新编译。
- **局域网中控台只跑 HTTPS**：STA 连上且 AP 关闭后，固件才在 443 提供 TLS；此后 LAN 访问 80 会 302 到 HTTPS。AP 阶段 80 只出配网页，不监听 443。
- 证书是本地自签，浏览器首次访问需手动信任；`https://esp-claw.local` 也写在证书 SAN 里。
- 如果 TLS 启动失败，中控台保持不可用，不会回退到 80 明文；80 仍只保留 AP 配网页。此时不要在不信任的局域网里改 key，先查串口日志。

## 修改中控台密码

登录中控台后，左侧“安全”页可以改密码：输入当前密码 + 新密码（8–63 位，且不能与当前相同）。保存成功后设备会重设 `espclaw_auth` Cookie，当前浏览器不用重新登录；其他设备上的旧会话会立即失效。

也可以直接调接口：

```powershell
$body = '{"current_password":"旧密码","new_password":"新密码"}'
Invoke-RestMethod -Method Post -Uri https://192.168.1.23/api/console/password `
  -Headers @{ Authorization = "Basic " + [Convert]::ToBase64String([Text.Encoding]::UTF8.GetBytes("admin:旧密码")) } `
  -ContentType 'application/json' -Body $body
```

改完记得同步更新 `secrets\secrets.local.json` 的 `console.password`，否则 `provision.py --lan` 会认证失败。

## 字段与设备字段对照

见仓库根目录 `PLAN_LOCAL_VOICE.md` 附录 A。简单说：JSON 的嵌套路径会映射成设备 `app_config` 的同名字段（`wifi.ssid` → `wifi_ssid`，`llm.api_key` → `llm_api_key`）。

## 首次配网说明

设备没有保存 Wi-Fi 时会开热点（默认前缀 `esp-claw`，无密码；填了 `wifi.ap_password` 则是 WPA2）。手机/电脑连上该热点后：

1. 手机/电脑连上热点后，系统会自动弹出配网页（captive portal）；没弹出就打开 `http://192.168.4.1` 或 `http://esp-claw.local/portal`。这个页面**只做 Wi-Fi 配网**：显示状态、扫描附近网络、填 SSID/密码并连接；
2. 也可以直接运行 `provision.py --device http://192.168.4.1`，它只写 Wi-Fi，不碰密钥、不传人设；
3. 设备连上路由器后，改用 `--lan <设备IP>` 注入其余 key。首次会自动设置中控台密码（来自 `console.password`）；
4. 之后在浏览器打开 `https://<设备IP>/` 或 `https://esp-claw.local/`，用用户名 `admin` + `console.password` 登录中控台；未设密码时只会跳转到 `/setup`。

AP 热点只提供配网门户和 `/api/portal/*`，其他配置/文件/密钥接口在 AP 下统一返回 403。中控台只接受局域网访问，AP 客户端无法打开。设置过中控台密码后，AP 配网页本身也会要求 `admin` + 同一密码，避免同网段的人随意改 Wi-Fi。
