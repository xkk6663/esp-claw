#!/usr/bin/env python3
"""把 secrets/secrets.local.json 注入 ESP-Claw 设备（写入 NVS，不重编译）。

用法：
    python tools/provision.py --device http://192.168.4.1     # 首次（设备 AP 热点，明文 HTTP）
    python tools/provision.py --lan 192.168.1.23               # 已联网
    python tools/provision.py --dry-run                        # 只看要写什么（掩码）
    python tools/provision.py --lan 192.168.1.23 --verify      # 回读校验

只提交 JSON 中非空字段；输出永远掩码；零第三方依赖。
"""

from __future__ import annotations

import argparse
import base64
import json
import re
import ssl
import sys
import urllib.error
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_FILE = ROOT / "secrets" / "secrets.local.json"
DEFAULT_PERSONA = ROOT / "secrets" / "persona.local.md"
DEFAULT_CONSOLE_CA = ROOT / "secrets" / "tls" / "console.crt"

SSL_CONTEXT = ssl.create_default_context()
SSL_CONTEXT.check_hostname = False
SSL_CONTEXT.verify_mode = ssl.CERT_NONE

# JSON 嵌套路径 -> 设备 app_config 字段名
FIELD_MAP: dict[str, str] = {
    # wifi
    "wifi.ssid": "wifi_ssid",
    "wifi.password": "wifi_password",
    "wifi.ap_ssid": "ap_ssid",
    "wifi.ap_password": "ap_password",
    "console.password": "console_password",
    # llm
    "llm.api_key": "llm_api_key",
    "llm.base_url": "llm_base_url",
    "llm.model": "llm_model",
    "llm.backend_type": "llm_backend",
    "llm.endpoint_provider": "llm_endpoint",
    # asr（P1 起生效）
    "asr.api_key": "asr_api_key",
    "asr.base_url": "asr_base_url",
    "asr.model": "asr_model",
    "asr.language": "asr_language",
    # tts（P1 起生效）
    "tts.api_key": "tts_api_key",
    "tts.base_url": "tts_base_url",
    "tts.model": "tts_model",
    "tts.voice": "tts_voice",
    "tts.format": "tts_format",
    "tts.sample_rate": "tts_sample_rate",
    # im
    "im.telegram_bot_token": "tg_bot_token",
    "im.qq_app_id": "qq_app_id",
    "im.qq_app_secret": "qq_app_secret",
    "im.feishu_app_id": "feishu_app_id",
    "im.feishu_app_secret": "feishu_secret",
    "im.wechat_token": "wechat_token",
    # search
    "search.provider": "search_provider",
    "search.brave_key": "brave_key",
    "search.bocha_key": "bocha_key",
    "search.tavily_key": "tavily_key",
}

SECRET_HINTS = re.compile(r"key|token|secret|password|passwd|psk", re.I)


def mask(value: str) -> str:
    if not value:
        return "<empty>"
    if len(value) <= 6:
        return "*" * len(value)
    return f"{value[:3]}{'*' * max(4, len(value) - 5)}{value[-2:]}"


def load_pairs(path: Path) -> list[tuple[str, str, str]]:
    """返回 [(json路径, 设备字段, 值)]，跳过空值与 _ 注释键。"""
    with path.open("r", encoding="utf-8-sig") as fh:
        data = json.load(fh)
    pairs: list[tuple[str, str, str]] = []
    for group, values in data.items():
        if group.startswith("_"):
            continue
        if not isinstance(values, dict):
            print(f"[warn] 顶层 {group!r} 不是对象，已跳过", file=sys.stderr)
            continue
        for name, raw in values.items():
            if name.startswith("_"):
                continue
            if raw is None:
                continue
            value = str(raw).strip()
            if not value:
                continue
            key = f"{group}.{name}"
            field = FIELD_MAP.get(key)
            if not field:
                print(f"[warn] 未知字段 {key}，已跳过", file=sys.stderr)
                continue
            pairs.append((key, field, value))
    return pairs


def basic_auth_header(password: str) -> str:
    token = base64.b64encode(f"admin:{password}".encode("utf-8")).decode("ascii")
    return f"Basic {token}"


def request(url: str, method: str = "GET", payload: dict | None = None, timeout: float = 8.0,
            password: str = ""):
    body = None
    headers = {"Accept": "application/json"}
    if password:
        headers["Authorization"] = basic_auth_header(password)
    if payload is not None:
        body = json.dumps(payload, ensure_ascii=False).encode("utf-8")
        headers["Content-Type"] = "application/json"
    req = urllib.request.Request(url, data=body, headers=headers, method=method)
    with urllib.request.urlopen(req, timeout=timeout, context=SSL_CONTEXT) as resp:
        raw = resp.read()
    text = raw.decode("utf-8", "replace")
    try:
        return resp.status, json.loads(text)
    except json.JSONDecodeError:
        return resp.status, text


def extract_config(obj) -> dict:
    if isinstance(obj, dict):
        for key in ("config", "data", "settings"):
            inner = obj.get(key)
            if isinstance(inner, dict):
                return inner
        return obj
    return {}


def upload_persona(base: str, path: Path, timeout: float, dry_run: bool, password: str = "") -> bool:
    """把本地人设文本上传到 DATA 根目录的 persona.md。"""
    if not path.exists():
        print(f"[info] 未找到人设文件 {path}，跳过（设备会使用固件内置 /system/persona.md）")
        return True
    text = path.read_text(encoding="utf-8-sig")
    if not text.strip():
        print(f"[warn] 人设文件为空：{path}，跳过", file=sys.stderr)
        return True
    print(f"\n人设文件：{path}（{len(text.encode('utf-8'))} 字节）")
    if dry_run:
        print("--dry-run：未上传。")
        return True
    url = f"{base}/api/files/upload?path=persona.md"
    headers = {"Content-Type": "text/markdown; charset=utf-8"}
    if password:
        headers["Authorization"] = basic_auth_header(password)
    req = urllib.request.Request(
        url,
        data=text.encode("utf-8"),
        headers=headers,
        method="POST",
    )
    try:
        with urllib.request.urlopen(req, timeout=max(timeout, 15.0), context=SSL_CONTEXT) as resp:
            print(f"人设写入完成：HTTP {resp.status} -> DATA/persona.md")
        return True
    except (urllib.error.URLError, TimeoutError, OSError) as exc:
        print(f"[warn] 人设上传失败：{exc}", file=sys.stderr)
        return False


def error_detail(exc: urllib.error.HTTPError) -> str:
    try:
        return exc.read().decode("utf-8", "replace")[:200]
    except Exception:
        return ""


def main() -> int:
    ap = argparse.ArgumentParser(description="ESP-Claw 设备密钥注入")
    ap.add_argument("--file", default=str(DEFAULT_FILE), help="secrets.local.json 路径")
    ap.add_argument("--device", default="http://192.168.4.1", help="设备基地址（AP 配网用 HTTP）")
    ap.add_argument("--lan", default="", help="设备局域网 IP（等价于 --device https://<ip>）")
    ap.add_argument("--cacert", default="", help="用于校验中控台证书的 PEM（默认 secrets/tls/console.crt）")
    ap.add_argument("--insecure", action="store_true", help="跳过证书校验（仍加密，但不防中间人）")
    ap.add_argument("--only", default="", help="只处理这些分组，逗号分隔，如 wifi,llm")
    ap.add_argument("--dry-run", action="store_true", help="只打印，不写入")
    ap.add_argument("--verify", action="store_true", help="写后回读校验")
    ap.add_argument("--persona", default=str(DEFAULT_PERSONA), help="人设文件（默认 secrets/persona.local.md）")
    ap.add_argument("--no-persona", action="store_true", help="不写人设文件")
    ap.add_argument("--restart", action="store_true", help="写完 Wi-Fi 后自动重启设备（会断开当前连接）")
    ap.add_argument("--timeout", type=float, default=8.0)
    args = ap.parse_args()

    global SSL_CONTEXT
    if args.insecure:
        SSL_CONTEXT = ssl.create_default_context()
        SSL_CONTEXT.check_hostname = False
        SSL_CONTEXT.verify_mode = ssl.CERT_NONE
    else:
        cafile = args.cacert or (str(DEFAULT_CONSOLE_CA) if DEFAULT_CONSOLE_CA.exists() else "")
        if cafile:
            SSL_CONTEXT = ssl.create_default_context(cafile=cafile)
            # 设备局域网 IP 会变，证书指纹固定但主机名不参与校验。
            SSL_CONTEXT.check_hostname = False
            SSL_CONTEXT.verify_mode = ssl.CERT_REQUIRED
        else:
            print("[warn] 未找到 secrets/tls/console.crt，TLS 只加密、不校验证书；"
                  "可用 --cacert 指定。", file=sys.stderr)

    path = Path(args.file)
    if not path.exists():
        print(f"找不到 {path}\n先执行：Copy-Item secrets\\secrets.example.json secrets\\secrets.local.json", file=sys.stderr)
        return 2

    base = f"https://{args.lan}" if args.lan else args.device.rstrip("/")
    base = base.rstrip("/")

    pairs = load_pairs(path)
    console_password = next((v for (_, field, v) in pairs if field == "console_password"), "")
    if args.only:
        keep = {g.strip() for g in args.only.split(",") if g.strip()}
        pairs = [(k, f, v) for (k, f, v) in pairs if k.split(".")[0] in keep]
    persona_path = Path(args.persona)
    if not pairs:
        print("没有可写入的非空配置字段。检查 secrets.local.json 是否已填写。")
        return 0


    # 1) 判断设备处于 AP 配网模式还是局域网中控台模式
    ap_mode = False
    portal_locked = False
    try:
        status, portal = request(f"{base}/api/portal/status", timeout=args.timeout)
        ap_mode = status == 200 and isinstance(portal, dict) and portal.get("ok")
    except urllib.error.HTTPError as exc:
        if exc.code == 401:
            ap_mode = True
            portal_locked = True
        elif exc.code != 404:
            print(f"[warn] 探测配网门户返回 HTTP {exc.code}: {error_detail(exc)}", file=sys.stderr)
    except (urllib.error.URLError, TimeoutError, OSError) as exc:
        print(f"无法连接 {base}：{exc}", file=sys.stderr)
        print("首次使用请先连接设备热点，再运行 --device http://192.168.4.1", file=sys.stderr)
        return 1

    if ap_mode:
        # AP 热点只接受 Wi-Fi 配置，其他字段一律不写。
        wifi_pairs = [(k, f, v) for (k, f, v) in pairs if f in ("wifi_ssid", "wifi_password")]
        ssid = next((v for (_, f, v) in wifi_pairs if f == "wifi_ssid"), "")
        password = next((v for (_, f, v) in wifi_pairs if f == "wifi_password"), "")
        if not ssid:
            print("AP 模式只能配置 Wi-Fi，但 secrets 中没有 wifi.ssid。", file=sys.stderr)
            return 1
        if portal_locked and not console_password:
            print("AP 配网已加锁，但 secrets 中没有 console.password。", file=sys.stderr)
            print("在浏览器打开 http://192.168.4.1 输入中控台密码，或把密码写回 secrets.local.json。",
                  file=sys.stderr)
            return 1

        print(f"AP 配网模式：{base}" + ("（已加锁）" if portal_locked else ""))
        print(f"  将连接 Wi-Fi：{ssid}（密码 {mask(password)}）")
        skipped = sorted({k.split(".")[0] for (k, _, _) in pairs if k.split(".")[0] not in ("wifi", "console")})
        if skipped:
            print(f"  AP 模式不写入其他分组：{', '.join(skipped)}（连上局域网后再注入）")
        if args.dry_run:
            print("\n--dry-run：未写入。")
            return 0

        try:
            status, resp = request(
                f"{base}/api/portal/connect", "POST",
                {"ssid": ssid, "password": password},
                timeout=max(args.timeout, 15.0),
                password=console_password if portal_locked else "",
            )
        except urllib.error.HTTPError as exc:
            print(f"Wi-Fi 配置失败 HTTP {exc.code}: {error_detail(exc)}", file=sys.stderr)
            return 1
        except (urllib.error.URLError, TimeoutError, OSError) as exc:
            print(f"Wi-Fi 配置失败：{exc}", file=sys.stderr)
            return 1
        if not isinstance(resp, dict) or not resp.get("ok"):
            print(f"Wi-Fi 配置失败：{resp}", file=sys.stderr)
            return 1
        print(f"已提交 Wi-Fi 配置（HTTP {status}）。设备会立即尝试连接；成功后改用 --lan <设备IP> 注入密钥。")
        return 0

    # 2) 局域网模式：先确认中控台密码，再访问受保护接口
    if not console_password:
        print("设备已进入局域网模式，但 secrets 中没有 console.password。", file=sys.stderr)
        print(f"先在浏览器打开 {base}/setup 设置中控台密码，并把它写回 secrets.local.json。", file=sys.stderr)
        return 1
    if len(console_password) < 8:
        print("console.password 至少需要 8 位。", file=sys.stderr)
        return 1

    try:
        status, cfg = request(f"{base}/api/config", timeout=args.timeout, password=console_password)
    except urllib.error.HTTPError as exc:
        detail = error_detail(exc)
        if exc.code == 401:
            print("中控台密码错误：请核对 secrets.local.json 的 console.password。", file=sys.stderr)
            return 1
        if exc.code == 403 and "not set" in detail:
            try:
                status, resp = request(
                    f"{base}/api/setup", "POST",
                    {"password": console_password},
                    timeout=args.timeout,
                )
            except urllib.error.HTTPError as setup_exc:
                print(f"设置中控台密码失败 HTTP {setup_exc.code}: {error_detail(setup_exc)}",
                      file=sys.stderr)
                return 1
            except (urllib.error.URLError, TimeoutError, OSError) as setup_exc:
                print(f"设置中控台密码失败：{setup_exc}", file=sys.stderr)
                return 1
            print(f"已设置中控台密码（HTTP {status}）。")
            try:
                status, cfg = request(f"{base}/api/config", timeout=args.timeout,
                                      password=console_password)
            except urllib.error.HTTPError as retry_exc:
                print(f"设置密码后仍无法访问中控台：HTTP {retry_exc.code}", file=sys.stderr)
                return 1
        else:
            print(f"访问中控台失败 HTTP {exc.code}: {detail}", file=sys.stderr)
            return 1
    except (urllib.error.URLError, TimeoutError, OSError) as exc:
        print(f"无法连接 {base}：{exc}", file=sys.stderr)
        return 1

    available: set[str] = set()
    if status == 200:
        available = set(extract_config(cfg).keys())
        print(f"局域网中控台在线：{base}（已发现 {len(available)} 个配置字段）")
    else:
        print(f"[warn] GET /api/config 返回 {status}，将直接尝试写入", file=sys.stderr)

    known = [(k, f, v) for (k, f, v) in pairs if not available or f in available]
    unknown = [(k, f, v) for (k, f, v) in pairs if available and f not in available]

    print("\n将写入：")
    for key, field, value in known:
        shown = mask(value) if SECRET_HINTS.search(field) else value
        print(f"  {key:28s} -> {field:22s} = {shown}")
    if unknown:
        print("\n设备暂不支持（固件未实现对应字段，已跳过）：")
        for key, field, _ in unknown:
            print(f"  {key} -> {field}")

    if args.dry_run:
        if not args.no_persona:
            upload_persona(base, persona_path, args.timeout, True, console_password)
        print("\n--dry-run：未写入。")
        return 0
    if not known:
        print("\n没有可写入字段。")
        if not args.no_persona:
            upload_persona(base, persona_path, args.timeout, False, console_password)
        return 1

    payload = {field: value for _, field, value in known}
    try:
        status, resp = request(f"{base}/api/config", "POST", payload,
                               timeout=max(args.timeout, 15.0), password=console_password)
    except urllib.error.HTTPError as exc:
        print(f"写入失败 HTTP {exc.code}: {error_detail(exc)}", file=sys.stderr)
        return 1
    except (urllib.error.URLError, TimeoutError, OSError) as exc:
        print(f"写入失败：{exc}", file=sys.stderr)
        return 1

    print(f"写入完成：HTTP {status}")

    if args.verify:
        try:
            status, cfg = request(f"{base}/api/config", timeout=args.timeout, password=console_password)
        except (urllib.error.URLError, TimeoutError, OSError) as exc:
            print(f"[warn] 回读失败：{exc}", file=sys.stderr)
            return 1
        seen = extract_config(cfg)
        bad = []
        print("\n回读校验：")
        for key, field, value in known:
            got = str(seen.get(field, ""))
            ok = bool(got) and (got == value if not SECRET_HINTS.search(field) else got[0] == value[0])
            print(f"  {'OK ' if ok else 'BAD'} {field:22s} = {mask(got)}")
            if not ok:
                bad.append(field)
        if bad:
            print(f"\n校验失败：{', '.join(bad)}")
            return 1
        print("\n校验通过。")

    if not args.no_persona:
        upload_persona(base, persona_path, args.timeout, False, console_password)

    wifi_written = "wifi.ssid" in [k for k, _, _ in known]
    if wifi_written:
        if args.restart:
            try:
                request(f"{base}/api/restart", "POST", {}, timeout=args.timeout,
                        password=console_password)
                print("\n已请求设备重启；热点会断开，稍后到路由器后台或串口日志查新 IP。")
            except (urllib.error.URLError, TimeoutError, OSError) as exc:
                print(f"[warn] 重启请求失败（可直接断电重启）：{exc}", file=sys.stderr)
        else:
            print("\nWi-Fi 已写入但尚未重启：配置只落盘，需要重启才会连路由器。")
            print("重启方式：断电重上，或重跑本命令加 --restart。")
            print("连上路由器后，用 --lan <设备IP> 注入其余密钥。")
    return 0


if __name__ == "__main__":
    sys.exit(main())
