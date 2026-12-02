#!/usr/bin/env python3
"""敏感信息泄漏扫描器（入库 / 暂存区 / 构建产物）。

用法：
    python tools/check_secrets.py            # 扫已入库文件 + 暂存区
    python tools/check_secrets.py --staged   # 只看暂存区
    python tools/check_secrets.py --build    # 额外扫 sdkconfig 与 edge_agent.bin

返回码：0 干净，1 发现疑似泄漏，2 运行环境问题。
"""

from __future__ import annotations

import argparse
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

# 精确到“像真凭据”的形态，避免误报普通单词
PATTERNS: list[tuple[str, re.Pattern[str]]] = [
    ("OpenAI/兼容 key", re.compile(r"sk-[A-Za-z0-9]{20,}")),
    ("阿里云 AccessKeyId", re.compile(r"LTAI[A-Za-z0-9]{12,}")),
    ("腾讯云 SecretId", re.compile(r"AKID[A-Za-z0-9]{12,}")),
    ("AWS AccessKey", re.compile(r"AKIA[0-9A-Z]{16}")),
    ("私钥文件内容", re.compile(r"-----BEGIN (?:RSA |EC |OPENSSH )?PRIVATE KEY-----")),
    ("Bearer 长令牌", re.compile(r"Bearer\s+[A-Za-z0-9._\-]{24,}")),
    ("Kconfig Wi-Fi 明文", re.compile(r'CONFIG_APP_WIFI_(?:SSID|PASSWORD)="[^"]{3,}"')),
    (
        "JSON 非空密钥",
        re.compile(
            r'"(?:api_key|api_secret|app_secret|access_key|secret_key|password|passwd|token|bot_token)"'
            r'\s*:\s*"([^"\\]{8,})"',
            re.I,
        ),
    ),
]

PLACEHOLDER = re.compile(
    r"(your|example|placeholder|changeme|redacted|xxx|todo|<|>|\.\.\.|dummy|sample)",
    re.I,
)
REPEATED = re.compile(r"^[xX0*._-]{4,}$")

SKIP_DIRS = {"build", "managed_components", "node_modules", ".git", "docs/node_modules"}
MAX_BYTES = 2 * 1024 * 1024


def mask(value: str) -> str:
    value = value.strip()
    if len(value) <= 6:
        return "*" * len(value)
    return f"{value[:3]}{'*' * max(4, len(value) - 5)}{value[-2:]}"


def is_placeholder(value: str) -> bool:
    return bool(PLACEHOLDER.search(value)) or bool(REPEATED.match(value))


def scan_text(label: str, text: str) -> list[str]:
    hits: list[str] = []
    for lineno, line in enumerate(text.splitlines(), 1):
        if len(line) > 4096:
            continue
        for name, pattern in PATTERNS:
            for m in pattern.finditer(line):
                value = m.group(1) if m.groups() else m.group(0)
                if is_placeholder(value):
                    continue
                hits.append(f"{label}:{lineno}  [{name}] {mask(value)}")
    return hits


def git(*args: str) -> str:
    return subprocess.run(
        ["git", *args], cwd=ROOT, capture_output=True, text=True, encoding="utf-8", errors="replace"
    ).stdout


def tracked_files() -> list[Path]:
    out = git("ls-files", "-z")
    if not out:
        return []
    result = []
    for raw in out.split("\0"):
        if not raw:
            continue
        p = ROOT / raw
        parts = set(Path(raw).parts)
        if parts & SKIP_DIRS:
            continue
        if any(seg.startswith("secrets.local") for seg in Path(raw).parts):
            continue
        if p.is_file():
            result.append(p)
    return result


def scan_tracked() -> list[str]:
    hits: list[str] = []
    for p in tracked_files():
        try:
            if p.stat().st_size > MAX_BYTES:
                continue
            data = p.read_bytes()
            if b"\0" in data[:8192]:
                continue
            text = data.decode("utf-8", "replace")
        except OSError:
            continue
        hits.extend(scan_text(str(p.relative_to(ROOT)), text))
    return hits


def scan_staged() -> list[str]:
    diff = git("diff", "--cached", "--unified=0")
    hits: list[str] = []
    current = "<staged>"
    lineno = 0
    for line in diff.splitlines():
        if line.startswith("+++ b/"):
            current = line[6:]
            continue
        if line.startswith("@@"):
            m = re.search(r"\+(\d+)", line)
            lineno = int(m.group(1)) if m else 0
            continue
        if line.startswith("+") and not line.startswith("+++"):
            hits.extend(scan_text(current, line[1:]))
            lineno += 1
    return hits


def scan_build() -> list[str]:
    hits: list[str] = []
    sdkconfig = ROOT / "application" / "edge_agent" / "sdkconfig"
    values: list[tuple[str, str]] = []
    if sdkconfig.exists():
        text = sdkconfig.read_text(encoding="utf-8", errors="replace")
        for m in re.finditer(r'CONFIG_APP_WIFI_(SSID|PASSWORD)="([^"]*)"', text):
            name, value = m.group(1), m.group(2)
            if value and not is_placeholder(value):
                hits.append(f"sdkconfig  [{name}] 明文 {mask(value)}")
                values.append((name, value))

    # 本机 secrets 文件里的真实值也拿来比对固件，防止“配置清空但旧 bin 仍带密钥”
    local = ROOT / "secrets" / "secrets.local.json"
    secret_field = re.compile(r"ssid|password|passwd|key|token|secret", re.I)
    if local.exists():
        try:
            import json

            data = json.loads(local.read_text(encoding="utf-8-sig"))
            for group, fields in data.items():
                if not isinstance(fields, dict):
                    continue
                for name, raw in fields.items():
                    if not secret_field.search(name):
                        continue  # base_url / model 等公开配置不算泄漏
                    value = str(raw or "").strip()
                    if len(value) >= 4 and not is_placeholder(value):
                        values.append((f"{group}.{name}", value))
        except (ValueError, OSError):
            pass

    binary = ROOT / "application" / "edge_agent" / "build" / "edge_agent.bin"
    if binary.exists():
        data = binary.read_bytes()
        for name, value in values:
            # 短于 8 字符的值（例如 5 字符 SSID "Power"）在固件里可能命中普通单词，
            # 二进制子串扫描会误报；短值只保留上面的 sdkconfig 精确检查。
            if len(value) < 8:
                continue
            if value.encode("utf-8") in data:
                hits.append(f"edge_agent.bin  含 {name} 明文：{mask(value)}")
        for name, pattern in PATTERNS:
            if name == "私钥文件内容":
                continue  # 固件里常带 mbedTLS 测试密钥，扫描 bin 时跳过
            for m in pattern.finditer(data.decode("latin-1", "ignore")):
                val = m.group(1) if m.groups() else m.group(0)
                if not is_placeholder(val):
                    hits.append(f"edge_agent.bin  [{name}] {mask(val)}")
    return hits


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--staged", action="store_true", help="只扫暂存区")
    ap.add_argument("--build", action="store_true", help="额外扫 sdkconfig 与固件")
    ap.add_argument("--install-hook", action="store_true", help="安装 pre-commit 钩子")
    args = ap.parse_args()

    if args.install_hook:
        hook = ROOT / ".git" / "hooks" / "pre-commit"
        hook.write_text(
            "#!/bin/sh\npython \"$(git rev-parse --show-toplevel)/tools/check_secrets.py\" --staged || exit 1\n",
            encoding="utf-8",
            newline="\n",
        )
        print(f"已安装钩子：{hook}")
        return 0

    hits: list[str] = []
    scanned = 0
    if args.staged:
        hits = scan_staged()
        print("扫描范围：暂存区")
    else:
        hits.extend(scan_tracked())
        staged = scan_staged()
        hits.extend(staged)
        scanned = len(tracked_files())
        print(f"扫描范围：{scanned} 个已入库文件 + 暂存区")
    if args.build:
        hits.extend(scan_build())
        print("附加：sdkconfig / edge_agent.bin")

    if hits:
        print(f"\n发现 {len(hits)} 处疑似泄漏：")
        for h in hits:
            print("  " + h)
        print("\n处理建议：删除/改为占位符，或移入 secrets/secrets.local.json。")
        return 1
    print("\n未发现疑似敏感信息。")
    return 0


if __name__ == "__main__":
    sys.exit(main())
