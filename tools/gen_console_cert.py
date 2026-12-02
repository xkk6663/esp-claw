#!/usr/bin/env python3
"""生成 ESP-Claw 中控台自签名 TLS 证书（不进仓库）。

默认输出到 secrets/tls/console.crt 与 console.key。已存在且未临近过期时直接复用，
所以同一台开发机重复编译不会让浏览器每次重新确认证书。
"""

from __future__ import annotations

import argparse
import datetime as dt
import ipaddress
import sys
from pathlib import Path

from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec
from cryptography.x509.oid import ExtendedKeyUsageOID, NameOID

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_OUT = ROOT / "secrets" / "tls"
CERT_NAME = "console.crt"
KEY_NAME = "console.key"
VALID_DAYS = 3650
RENEW_BEFORE = dt.timedelta(days=30)


def valid_existing(cert_path: Path, key_path: Path) -> bool:
    if not cert_path.exists() or not key_path.exists():
        return False
    try:
        cert = x509.load_pem_x509_certificate(cert_path.read_bytes())
    except ValueError:
        return False
    now = dt.datetime.now(dt.timezone.utc)
    return cert.not_valid_after_utc - now > RENEW_BEFORE


def generate(out_dir: Path) -> tuple[Path, Path]:
    out_dir.mkdir(parents=True, exist_ok=True)
    cert_path = out_dir / CERT_NAME
    key_path = out_dir / KEY_NAME

    key = ec.generate_private_key(ec.SECP256R1())
    subject = x509.Name([
        x509.NameAttribute(NameOID.ORGANIZATION_NAME, "ESP-Claw"),
        x509.NameAttribute(NameOID.COMMON_NAME, "esp-claw-console"),
    ])
    now = dt.datetime.now(dt.timezone.utc)
    san = x509.SubjectAlternativeName([
        x509.DNSName("esp-claw.local"),
        x509.IPAddress(ipaddress.IPv4Address("192.168.4.1")),
        x509.IPAddress(ipaddress.IPv4Address("127.0.0.1")),
    ])
    cert = (
        x509.CertificateBuilder()
        .subject_name(subject)
        .issuer_name(subject)
        .public_key(key.public_key())
        .serial_number(x509.random_serial_number())
        .not_valid_before(now - dt.timedelta(minutes=5))
        .not_valid_after(now + dt.timedelta(days=VALID_DAYS))
        .add_extension(x509.BasicConstraints(ca=False, path_length=None), critical=True)
        .add_extension(
            x509.KeyUsage(
                digital_signature=True,
                content_commitment=False,
                key_encipherment=False,
                data_encipherment=False,
                key_agreement=True,
                key_cert_sign=False,
                crl_sign=False,
                encipher_only=False,
                decipher_only=False,
            ),
            critical=True,
        )
        .add_extension(x509.ExtendedKeyUsage([ExtendedKeyUsageOID.SERVER_AUTH]), critical=False)
        .add_extension(san, critical=False)
        .sign(key, hashes.SHA256())
    )

    key_path.write_bytes(
        key.private_bytes(
            encoding=serialization.Encoding.PEM,
            format=serialization.PrivateFormat.TraditionalOpenSSL,
            encryption_algorithm=serialization.NoEncryption(),
        )
    )
    cert_path.write_bytes(cert.public_bytes(serialization.Encoding.PEM))
    try:
        key_path.chmod(0o600)
    except OSError:
        pass
    return cert_path, key_path


def main() -> int:
    parser = argparse.ArgumentParser(description="Generate console TLS certificate")
    parser.add_argument("--out", default=str(DEFAULT_OUT))
    parser.add_argument("--force", action="store_true")
    args = parser.parse_args()

    out_dir = Path(args.out)
    cert_path = out_dir / CERT_NAME
    key_path = out_dir / KEY_NAME

    if not args.force and valid_existing(cert_path, key_path):
        print(f"TLS certificate reused: {cert_path}")
        return 0

    cert_path, key_path = generate(out_dir)
    print(f"TLS certificate generated: {cert_path}")
    print(f"TLS private key generated: {key_path} (not committed)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
