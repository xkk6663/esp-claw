#!/usr/bin/env python3
"""Smoke-test the ASR/TTS endpoints that the firmware calls.

Reads secrets/secrets.local.json (never prints keys) and verifies:
  1. SiliconFlow /audio/transcriptions accepts our multipart shape.
  2. DashScope SpeechSynthesizer returns base64 (or url) audio.

Usage: python tools/smoke_voice_api.py
"""

from __future__ import annotations

import base64
import io
import json
import math
import pathlib
import struct
import sys
import urllib.error
import urllib.request
import wave

ROOT = pathlib.Path(__file__).resolve().parents[1]
SECRETS = ROOT / "secrets" / "secrets.local.json"


def load() -> dict:
    if not SECRETS.exists():
        sys.exit(f"missing {SECRETS}")
    return json.loads(SECRETS.read_text(encoding="utf-8"))


def mask(value: str) -> str:
    if len(value) <= 8:
        return "*" * len(value)
    return f"{value[:3]}****{value[-4:]}"


def tone_wav(seconds: float = 1.0, rate: int = 16000, freq: int = 440) -> bytes:
    buf = io.BytesIO()
    with wave.open(buf, "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(rate)
        frames = bytearray()
        for i in range(int(seconds * rate)):
            v = int(0.25 * 32767 * math.sin(2 * math.pi * freq * i / rate))
            frames += struct.pack("<h", v)
        w.writeframes(bytes(frames))
    return buf.getvalue()


def post(url: str, body: bytes, headers: dict[str, str], timeout: int = 60):
    req = urllib.request.Request(url, data=body, headers=headers, method="POST")
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            return r.status, r.read()
    except urllib.error.HTTPError as e:
        return e.code, e.read()


def test_asr(cfg: dict) -> bool:
    base = (cfg.get("base_url") or "https://api.siliconflow.cn/v1").rstrip("/")
    key = cfg.get("api_key", "")
    model = cfg.get("model") or "FunAudioLLM/SenseVoiceSmall"
    lang = cfg.get("language") or "zh"
    print(f"ASR: {base}/audio/transcriptions model={model} key={mask(key)}")
    if not key:
        print("ASR: no key, skipped")
        return False

    boundary = "----espclawsmoke"
    wav = tone_wav()
    parts = [
        f'--{boundary}\r\nContent-Disposition: form-data; name="model"\r\n\r\n{model}\r\n'.encode(),
        f'--{boundary}\r\nContent-Disposition: form-data; name="language"\r\n\r\n{lang}\r\n'.encode(),
        (f'--{boundary}\r\nContent-Disposition: form-data; name="file"; filename="audio.wav"\r\n'
         "Content-Type: audio/wav\r\n\r\n").encode(),
        wav,
        f'\r\n--{boundary}--\r\n'.encode(),
    ]
    body = b"".join(parts)
    headers = {
        "Authorization": f"Bearer {key}",
        "Content-Type": f"multipart/form-data; boundary={boundary}",
    }
    status, data = post(f"{base}/audio/transcriptions", body, headers)
    print(f"ASR: HTTP {status}, {len(data)} bytes")
    if status != 200:
        print(f"ASR: body {data[:200]!r}")
        return False
    try:
        payload = json.loads(data)
        print(f"ASR: keys={sorted(payload)} text={payload.get('text', '')!r}")
        return "text" in payload
    except json.JSONDecodeError:
        print(f"ASR: non-JSON body {data[:200]!r}")
        return False


def test_tts(cfg: dict) -> bool:
    base = (cfg.get("base_url") or "https://dashscope.aliyuncs.com").rstrip("/")
    key = cfg.get("api_key", "")
    model = cfg.get("model") or "qwen-audio-3.1-tts-flash"
    voice = cfg.get("voice") or ""
    fmt = cfg.get("format") or "mp3"
    rate = int(cfg.get("sample_rate") or 24000)
    print(f"TTS: {base}/api/v1/services/audio/tts/SpeechSynthesizer model={model} key={mask(key)} voice={mask(voice)}")
    if not key:
        print("TTS: no key, skipped")
        return False

    payload = {
        "model": model,
        "input": {"text": "你好，这是端侧语音合成测试。", "format": fmt, "sample_rate": rate},
    }
    if voice:
        payload["input"]["voice"] = voice
    body = json.dumps(payload, ensure_ascii=False).encode()
    headers = {"Authorization": f"Bearer {key}", "Content-Type": "application/json"}
    status, data = post(
        f"{base}/api/v1/services/audio/tts/SpeechSynthesizer", body, headers
    )
    print(f"TTS: HTTP {status}, {len(data)} bytes")
    if status != 200:
        print(f"TTS: body {data[:300]!r}")
        return False
    try:
        payload = json.loads(data)
    except json.JSONDecodeError:
        print(f"TTS: non-JSON body {data[:200]!r}")
        return False
    audio = (payload.get("output") or {}).get("audio") or {}
    b64 = audio.get("data")
    url = audio.get("url")
    if b64:
        raw = base64.b64decode(b64)
        head = raw[:4]
        print(f"TTS: base64 audio {len(raw)} bytes head={head!r}")
        ok = head[:3] == b"ID3" or head[:2] == b"\xff\xfb" or head[:4] == b"RIFF"
        print(f"TTS: header looks like audio: {ok}")
        return ok
    if url:
        status, raw = 0, b""
        try:
            with urllib.request.urlopen(url, timeout=60) as r:
                status, raw = r.status, r.read()
        except urllib.error.HTTPError as e:
            status, raw = e.code, e.read()
        head = raw[:4]
        ok = status == 200 and (head[:3] == b"ID3" or head[:2] == b"\xff\xfb" or head[:4] == b"RIFF")
        print(f"TTS: url download HTTP {status}, {len(raw)} bytes head={head!r} audio={ok}")
        return ok
    print(f"TTS: output keys={sorted(audio)}")
    return False


def main() -> int:
    data = load()
    asr_ok = test_asr(data.get("asr") or {})
    tts_ok = test_tts(data.get("tts") or {})
    print()
    print(f"RESULT asr={'OK' if asr_ok else 'FAIL'} tts={'OK' if tts_ok else 'FAIL'}")
    return 0 if (asr_ok and tts_ok) else 1


if __name__ == "__main__":
    sys.exit(main())
