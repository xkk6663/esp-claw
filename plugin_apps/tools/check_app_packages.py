#!/usr/bin/env python3
"""Static checks for standalone Lua App packages.

Validates launcher.json, the site ``catalog`` extension, package layout,
relative paths and cross-App references without requiring a firmware build or
an attached device. The rules mirror the ESP-Claw Skills Lab App contract so a
package that passes here is ready to publish there.

Exit code is non-zero when any package has an error; warnings do not fail the
run.
"""

from __future__ import annotations

import argparse
import json
import re
import struct
import sys
from pathlib import Path, PurePosixPath

MAX_MANIFEST_BYTES = 4096
ID_RE = re.compile(r"^[A-Za-z0-9_-]{1,63}$")
LUA_OUTSIDE_RE = re.compile(r"['\"](\.\./[^'\"]*|[^'\"]*/\.\./[^'\"]*)['\"]")
SYSTEM_APPS_RE = re.compile(r"/system/apps/")
PRIVILEGED_APP_IDS = {"app_store"}
ICON_SIZE = (48, 48)
# One package talks to the screen through exactly one of these; the runtime
# display sessions are mutually exclusive.
UI_STACKS = ("display", "lvgl")
REQUIRE_RE = re.compile(r"require\s*(?:\(\s*)?['\"]([A-Za-z0-9_]+)['\"]")

# Keep these in sync with the Skills Lab allowlists.
ALLOWED_CATEGORIES = (
    "game",
    "utility",
    "hardware",
    "media",
    "network",
    "sensor",
    "ai",
    "ui",
)
ALLOWED_PERIPHERALS = (
    "camera",
    "led",
    "motor",
    "speaker",
    "microphone",
    "display",
    "button",
    "gpio",
    "battery",
    "ir",
    "servo",
    "ws2812",
    "matrix_lidar",
    "stcc4",
)


class PackageReport:
    def __init__(self, path: Path) -> None:
        self.path = path
        self.errors: list[str] = []
        self.warnings: list[str] = []


def add_error(report: PackageReport, message: str) -> None:
    report.errors.append(message)


def add_warning(report: PackageReport, message: str) -> None:
    report.warnings.append(message)


def check_relative(report: PackageReport, field: str, value: object, suffixes: tuple[str, ...]) -> Path | None:
    if not isinstance(value, str) or not value:
        add_error(report, f"{field} must be a non-empty string")
        return None
    if "\\" in value:
        add_error(report, f"{field} must use forward slashes: {value}")
        return None
    rel = PurePosixPath(value)
    if rel.is_absolute() or ".." in rel.parts:
        add_error(report, f"{field} must stay inside the package: {value}")
        return None
    if rel.suffix.lower() not in suffixes:
        add_error(report, f"{field} must end with {' or '.join(suffixes)}: {value}")
        return None
    return report.path.joinpath(*rel.parts)


def jpeg_size(path: Path) -> tuple[int, int] | None:
    """Return (width, height) from a JPEG SOF marker without extra dependencies."""
    with path.open("rb") as handle:
        if handle.read(2) != b"\xff\xd8":
            return None
        while True:
            marker = handle.read(2)
            if len(marker) < 2 or marker[0] != 0xFF:
                return None
            code = marker[1]
            if code in (0xD8, 0xD9) or 0xD0 <= code <= 0xD7:
                continue
            length_bytes = handle.read(2)
            if len(length_bytes) < 2:
                return None
            length = struct.unpack(">H", length_bytes)[0]
            if code in (0xC0, 0xC1, 0xC2, 0xC3, 0xC5, 0xC6, 0xC7, 0xC9, 0xCA, 0xCB, 0xCD, 0xCE, 0xCF):
                payload = handle.read(5)
                if len(payload) < 5:
                    return None
                # Byte 0 is sample precision; bytes 1-2 and 3-4 are the dimensions.
                height, width = struct.unpack(">HH", payload[1:5])
                return width, height
            handle.seek(length - 2, 1)


def check_catalog(report: PackageReport, catalog: object) -> None:
    if not isinstance(catalog, dict):
        add_error(report, "catalog must be an object")
        return

    description = catalog.get("description")
    if not isinstance(description, str) or not description.strip():
        add_error(report, "catalog.description must be a non-empty string")

    i18n = catalog.get("description_i18n")
    if i18n is not None:
        if not isinstance(i18n, dict):
            add_error(report, "catalog.description_i18n must be an object")
        else:
            for language, text in i18n.items():
                if language != "zh-cn":
                    add_error(report, f"catalog.description_i18n only supports zh-cn, got {language}")
                elif not isinstance(text, str) or not text.strip():
                    add_error(report, "catalog.description_i18n['zh-cn'] must be a non-empty string")

    author = catalog.get("author")
    if author is not None and not isinstance(author, str):
        add_error(report, "catalog.author must be a string")

    simulator = catalog.get("simulator")
    if simulator is not None and not isinstance(simulator, bool):
        add_error(report, "catalog.simulator must be a boolean")

    category = catalog.get("category")
    if not isinstance(category, list) or not category:
        add_error(report, "catalog.category must be a non-empty array")
        category = []
    else:
        for value in category:
            if not isinstance(value, str) or value not in ALLOWED_CATEGORIES:
                add_error(report, f"catalog.category has an unknown value: {value}")

    peripherals = catalog.get("peripherals")
    if peripherals is not None:
        if not isinstance(peripherals, list):
            add_error(report, "catalog.peripherals must be an array")
            peripherals = []
        else:
            for value in peripherals:
                if not isinstance(value, str) or value not in ALLOWED_PERIPHERALS:
                    add_error(report, f"catalog.peripherals has an unknown value: {value}")

    tags = catalog.get("tags")
    if tags is not None:
        if not isinstance(tags, list):
            add_error(report, "catalog.tags must be an array")
            tags = []
        else:
            for value in tags:
                if not isinstance(value, str):
                    add_error(report, "catalog.tags must contain strings")
        reserved = set(category) | set(peripherals or [])
        for value in tags:
            if isinstance(value, str) and value in reserved:
                add_error(report, f"catalog.tags must not repeat category/peripheral: {value}")


def check_manifest(report: PackageReport) -> None:
    manifest_path = report.path / "launcher.json"
    if not manifest_path.is_file():
        add_error(report, "launcher.json is missing")
        return

    manifest_bytes = manifest_path.read_bytes()
    if len(manifest_bytes) > MAX_MANIFEST_BYTES:
        add_error(report, f"launcher.json is {len(manifest_bytes)} bytes, limit is {MAX_MANIFEST_BYTES}")

    try:
        manifest = json.loads(manifest_bytes.decode("utf-8"))
    except (UnicodeDecodeError, json.JSONDecodeError) as exc:
        add_error(report, f"launcher.json is not valid UTF-8 JSON: {exc}")
        return

    if not isinstance(manifest, dict):
        add_error(report, "launcher.json root must be an object")
        return

    if manifest.get("schema_version") != 1 or isinstance(manifest.get("schema_version"), bool):
        add_error(report, "schema_version must be 1")

    app_id = manifest.get("id")
    if not isinstance(app_id, str):
        add_error(report, "id must be a string")
    else:
        if not ID_RE.fullmatch(app_id):
            add_error(report, f"id has invalid characters or length: {app_id}")
        if app_id != report.path.name:
            add_error(report, f"id '{app_id}' does not match directory '{report.path.name}'")

    display_name = manifest.get("display_name")
    if display_name is not None and not isinstance(display_name, str):
        add_error(report, "display_name must be a string")

    entry = check_relative(report, "entry", manifest.get("entry"), (".lua",))
    if entry is not None and not entry.is_file():
        add_error(report, f"entry file does not exist: {manifest.get('entry')}")

    icon = manifest.get("icon")
    if icon is not None:
        icon_path = check_relative(report, "icon", icon, (".jpg", ".jpeg"))
        if icon_path is not None and not icon_path.is_file():
            add_error(report, f"icon is declared but missing: {icon}")
        elif icon_path is not None:
            size = jpeg_size(icon_path)
            if size is None:
                add_warning(report, f"icon is not a readable JPEG: {icon}")
            elif size != ICON_SIZE:
                add_warning(report, f"icon is {size[0]}x{size[1]}, Launcher expects {ICON_SIZE[0]}x{ICON_SIZE[1]}")
    else:
        add_warning(report, "no icon declared; the Launcher falls back to its default icon")

    args = manifest.get("args")
    if args is not None and not isinstance(args, dict):
        add_error(report, "args must be an object")

    order = manifest.get("order")
    if order is not None and (not isinstance(order, int) or isinstance(order, bool)):
        add_error(report, "order must be an integer")

    visible = manifest.get("visible")
    if visible is not None and not isinstance(visible, bool):
        add_error(report, "visible must be a boolean")

    for site_field in ("simulator", "peripherals", "category", "tags"):
        if site_field in manifest:
            add_error(report, f"site field '{site_field}' must live under launcher.catalog")

    check_catalog(report, manifest.get("catalog"))


def check_package_files(report: PackageReport) -> None:
    app_id = report.path.name
    if not (report.path / "README.md").is_file():
        add_error(report, "README.md is missing; the store listing needs usage instructions")
    if (report.path / "SKILL.md").is_file():
        add_error(report, "an App must not also be published as a Skill (SKILL.md present)")

    stacks: dict[str, Path] = {}
    for lua_file in report.path.rglob("*.lua"):
        try:
            text = lua_file.read_text(encoding="utf-8")
        except UnicodeDecodeError as exc:
            add_error(report, f"{lua_file.relative_to(report.path)} is not UTF-8: {exc}")
            continue
        rel = lua_file.relative_to(report.path)
        for match in REQUIRE_RE.finditer(text):
            if match.group(1) in UI_STACKS:
                stacks.setdefault(match.group(1), rel)
        for match in LUA_OUTSIDE_RE.finditer(text):
            line = text.count("\n", 0, match.start()) + 1
            add_warning(report, f"{rel}:{line} mentions a parent-relative path: {match.group(1)}")
        if app_id not in PRIVILEGED_APP_IDS:
            for match in SYSTEM_APPS_RE.finditer(text):
                line = text.count("\n", 0, match.start()) + 1
                add_error(
                    report,
                    f"{rel}:{line} reads /system/apps directly; privileged installer only "
                    f"(add '{app_id}' to PRIVILEGED_APP_IDS if this is intentional)",
                )
        elif SYSTEM_APPS_RE.search(text):
            add_warning(report, f"{rel} reads /system/apps; privileged installer only, keep it read-only")

    if len(stacks) > 1:
        owners = ", ".join(f"{name} ({path})" for name, path in sorted(stacks.items()))
        add_error(
            report,
            f"package requires both display and lvgl: {owners}; pick one UI stack "
            "(display for immediate-mode scenes, lvgl for widgets)",
        )


def check_package(package_dir: Path) -> PackageReport:
    report = PackageReport(package_dir)
    check_manifest(report)
    check_package_files(report)
    return report


def discover(root: Path) -> list[Path]:
    if not root.is_dir():
        return []
    return sorted(
        child for child in root.iterdir() if child.is_dir() and (child / "launcher.json").is_file()
    )


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "roots",
        nargs="*",
        type=Path,
        help="App roots to scan (default: plugin_apps and SYSTEM apps)",
    )
    args = parser.parse_args()

    repo_root = Path(__file__).resolve().parents[2]
    roots = args.roots or [
        repo_root / "plugin_apps",
        repo_root / "application" / "edge_agent" / "fatfs_image" / "system" / "apps",
    ]

    reports: list[PackageReport] = []
    seen_ids: dict[str, Path] = {}
    for root in roots:
        if not root.is_dir():
            print(f"warning: app root does not exist: {root}", file=sys.stderr)
            continue
        for package_dir in discover(root):
            report = check_package(package_dir)
            reports.append(report)
            app_id = package_dir.name
            if app_id in seen_ids:
                report.errors.append(f"duplicate app id '{app_id}' also used by {seen_ids[app_id]}")
            else:
                seen_ids[app_id] = package_dir

    if not reports:
        print("no App packages found", file=sys.stderr)
        return 1

    error_count = 0
    warning_count = 0
    for report in reports:
        status = "FAIL" if report.errors else "OK"
        print(f"[{status}] {report.path}")
        for message in report.errors:
            print(f"  error: {message}")
            error_count += 1
        for message in report.warnings:
            print(f"  warning: {message}")
            warning_count += 1

    print(f"\n{len(reports)} package(s), {error_count} error(s), {warning_count} warning(s)")
    return 1 if error_count else 0


if __name__ == "__main__":
    sys.exit(main())
