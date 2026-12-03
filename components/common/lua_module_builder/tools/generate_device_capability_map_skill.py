#!/usr/bin/env python3
#
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
#
# SPDX-License-Identifier: Apache-2.0

"""Generate the device_capability_map skill from the current firmware build.

The generated document is intentionally a build artifact: it describes what is
actually compiled into this firmware, not the full repository documentation.
"""

from __future__ import annotations

import argparse
import importlib.util
import json
import re
import sys
from pathlib import Path
from typing import Any

from lua_sync_common import LuaSyncConsole, LuaSyncError, load_json_file


console = LuaSyncConsole()
SKILL_ID = 'device_capability_map'
TAB_ENTRY_RE = re.compile(r'\{\s*"([^"]+)"\s*,\s*"([^"]+)"')
CAP_GROUP_ENTRY_RE = re.compile(
    r'\{\s*"([^"]+)"\s*,\s*"([^"]+)"\s*,\s*"[^"]*"\s*,\s*(true|false)'
)
GROUP_ID_RE = re.compile(r'\.group_id\s*=\s*"([^"]+)"')
DOC_TABLE_ROW_RE = re.compile(r'^\| `([^`]+)` \| (.*?) \| (.*?) \|')
MODULE_SOURCE_OVERRIDES = {
    'capability': 'lua_module_call_capability',
}


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description='Generate the device capability map skill.')
    parser.add_argument('--build-dir', required=True)
    parser.add_argument('--sdkconfig', required=True, help='Generated sdkconfig.h')
    parser.add_argument('--board-metadata-yaml', required=True)
    parser.add_argument('--board-generator', required=True, help='cap_boards generate_board_skill.py')
    parser.add_argument('--lua-modules-dir', required=True)
    parser.add_argument('--system-apps-dir', required=True)
    parser.add_argument('--plugin-apps-dir', required=True)
    parser.add_argument('--output-dir', help='Defaults to this component skills/ directory')
    return parser.parse_args()


def load_config(path: Path) -> dict[str, str]:
    config: dict[str, str] = {}
    try:
        text = path.read_text(encoding='utf-8')
    except FileNotFoundError as exc:
        raise LuaSyncError(f'Missing generated sdkconfig header: {path}') from exc

    for line in text.splitlines():
        match = re.match(r'\s*#define\s+(\S+)(?:\s+(.*))?$', line)
        if match:
            config[match.group(1)] = (match.group(2) or '1').strip()
    return config


class PreprocessorEvaluator:
    TOKEN_RE = re.compile(r'\s*(defined|&&|\|\||!|\(|\)|[A-Za-z_][A-Za-z0-9_]*|\d+)')

    def __init__(self, config: dict[str, str]) -> None:
        self.config = config
        self.tokens: list[str] = []
        self.index = 0

    def evaluate(self, expression: str) -> bool:
        self.tokens = self.tokenize(expression)
        self.index = 0
        if not self.tokens:
            return False
        value = self.parse_or()
        if self.index != len(self.tokens):
            raise LuaSyncError(f'Unsupported preprocessor expression: {expression}')
        return bool(value)

    def tokenize(self, expression: str) -> list[str]:
        tokens: list[str] = []
        pos = 0
        while pos < len(expression):
            match = self.TOKEN_RE.match(expression, pos)
            if not match:
                raise LuaSyncError(f'Unsupported preprocessor token near: {expression[pos:]}')
            tokens.append(match.group(1))
            pos = match.end()
        return tokens

    def peek(self) -> str | None:
        return self.tokens[self.index] if self.index < len(self.tokens) else None

    def take(self, expected: str | None = None) -> str:
        token = self.peek()
        if token is None or (expected is not None and token != expected):
            raise LuaSyncError(f'Preprocessor expression expected {expected!r}, got {token!r}')
        self.index += 1
        return token

    def parse_or(self) -> bool:
        value = self.parse_and()
        while self.peek() == '||':
            self.take('||')
            right = self.parse_and()
            value = value or right
        return value

    def parse_and(self) -> bool:
        value = self.parse_unary()
        while self.peek() == '&&':
            self.take('&&')
            right = self.parse_unary()
            value = value and right
        return value

    def parse_unary(self) -> bool:
        if self.peek() == '!':
            self.take('!')
            return not self.parse_unary()
        return self.parse_primary()

    def parse_primary(self) -> bool:
        token = self.peek()
        if token == '(':
            self.take('(')
            value = self.parse_or()
            self.take(')')
            return value
        if token == 'defined':
            self.take('defined')
            self.take('(')
            name = self.take()
            self.take(')')
            return name in self.config
        if token is None:
            raise LuaSyncError('Unexpected end of preprocessor expression')
        self.take()
        if token.isdigit():
            return int(token) != 0
        value = self.config.get(token, '0').strip()
        return value not in {'', '0', 'n', 'false'}


def iter_active_lines(lines: list[str], evaluator: PreprocessorEvaluator):
    stack: list[list[bool]] = []  # [parent_active, any_branch_taken]
    active = True
    for line in lines:
        stripped = line.strip()
        if stripped.startswith('#if '):
            parent = active
            condition = evaluator.evaluate(stripped[3:].strip()) if parent else False
            stack.append([parent, condition])
            active = parent and condition
        elif stripped.startswith('#ifdef '):
            name = stripped[6:].strip()
            parent = active
            condition = name in evaluator.config if parent else False
            stack.append([parent, condition])
            active = parent and condition
        elif stripped.startswith('#ifndef '):
            name = stripped[7:].strip()
            parent = active
            condition = name not in evaluator.config if parent else False
            stack.append([parent, condition])
            active = parent and condition
        elif stripped.startswith('#elif '):
            if not stack:
                raise LuaSyncError('#elif without matching #if')
            parent, taken = stack[-1]
            condition = evaluator.evaluate(stripped[5:].strip()) if parent and not taken else False
            stack[-1][1] = taken or condition
            active = parent and condition
        elif stripped.startswith('#else'):
            if not stack:
                raise LuaSyncError('#else without matching #if')
            parent, taken = stack[-1]
            condition = parent and not taken
            stack[-1][1] = True
            active = condition
        elif stripped.startswith('#endif'):
            if not stack:
                raise LuaSyncError('#endif without matching #if')
            parent, _ = stack.pop()
            active = parent
        else:
            if active:
                yield line


def extract_table_entries(path: Path, marker: str, evaluator: PreprocessorEvaluator) -> list[re.Match[str]]:
    try:
        lines = path.read_text(encoding='utf-8').splitlines()
    except FileNotFoundError as exc:
        raise LuaSyncError(f'Missing registry source: {path}') from exc

    entries: list[re.Match[str]] = []
    started = False
    for line in iter_active_lines(lines, evaluator):
        stripped = line.strip()
        if not started:
            if marker in line:
                started = True
            continue
        if stripped == '};':
            break
        match = TAB_ENTRY_RE.match(stripped)
        if match:
            entries.append(match)
    if not started:
        raise LuaSyncError(f'Could not find table marker {marker!r} in {path}')
    return entries


def parse_lua_modules(path: Path, evaluator: PreprocessorEvaluator) -> list[tuple[str, str]]:
    entries = extract_table_entries(path, 's_lua_module_entries[]', evaluator)
    modules = [(match.group(1), match.group(2)) for match in entries]
    return sorted(modules)


def parse_capability_groups(path: Path, evaluator: PreprocessorEvaluator) -> list[tuple[str, str, bool]]:
    lines = path.read_text(encoding='utf-8').splitlines()
    entries: list[tuple[str, str, bool]] = []
    started = False
    for line in iter_active_lines(lines, evaluator):
        stripped = line.strip()
        if not started:
            if 's_capability_group_entries[]' in line:
                started = True
            continue
        if stripped == '};':
            break
        match = CAP_GROUP_ENTRY_RE.match(stripped)
        if match:
            entries.append((match.group(1), match.group(2), match.group(3) == 'true'))
    if not started:
        raise LuaSyncError(f'Could not find capability group table in {path}')
    return entries


def collect_component_groups(build_dir: Path) -> dict[str, set[str]]:
    data = load_json_file(build_dir / 'project_description.json')
    if not isinstance(data, dict):
        raise LuaSyncError('project_description.json must be a JSON object')
    info = data.get('build_component_info')
    if not isinstance(info, dict):
        raise LuaSyncError("project_description.json is missing 'build_component_info'")

    groups: dict[str, set[str]] = {}
    for component_name, component in sorted(info.items()):
        if not isinstance(component, dict):
            continue
        for raw_source in component.get('sources', []) or []:
            source = Path(raw_source)
            if source.suffix != '.c' or not source.is_file():
                continue
            for group_id in GROUP_ID_RE.findall(source.read_text(encoding='utf-8', errors='ignore')):
                groups.setdefault(group_id, set()).add(component_name)
    return groups


def collect_module_components(build_dir: Path) -> list[str]:
    data = load_json_file(build_dir / 'project_description.json')
    if not isinstance(data, dict):
        raise LuaSyncError('project_description.json must be a JSON object')
    info = data.get('build_component_info')
    return sorted(info.keys()) if isinstance(info, dict) else []


def module_source_name(module_id: str, components: list[str]) -> str | None:
    override = MODULE_SOURCE_OVERRIDES.get(module_id)
    if override and override in components:
        return override
    for prefix in ('lua_driver_', 'lua_module_'):
        candidate = f'{prefix}{module_id}'
        if candidate in components:
            return candidate
    return None


def parse_builtin_module_docs(path: Path) -> dict[str, str]:
    if not path.is_file():
        return {}
    docs: dict[str, str] = {}
    for line in path.read_text(encoding='utf-8').splitlines():
        match = DOC_TABLE_ROW_RE.match(line.strip())
        if not match:
            continue
        source, doc_cell = match.group(1), match.group(2)
        first_doc = doc_cell.split('<br>')[0].strip().strip('`')
        if first_doc != '-':
            docs[source] = first_doc
    return docs


def module_id_from_component(component_name: str) -> str | None:
    if component_name.startswith('lua_driver_'):
        return component_name[len('lua_driver_'):]
    if component_name.startswith('lua_module_'):
        module_id = component_name[len('lua_module_'):]
        if module_id == 'call_capability':
            return 'capability'
        return module_id
    return None


def collect_known_modules(lua_modules_dir: Path) -> dict[str, str]:
    known: dict[str, str] = {}
    if not lua_modules_dir.is_dir():
        return known
    for entry in sorted(lua_modules_dir.iterdir()):
        if not entry.is_dir():
            continue
        module_id = module_id_from_component(entry.name)
        if module_id:
            known[module_id] = entry.name
    return known


def load_board_generator(path: Path):
    spec = importlib.util.spec_from_file_location('esp_claw_board_generator', path)
    if spec is None or spec.loader is None:
        raise LuaSyncError(f'Could not load board generator: {path}')
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def collect_builtin_apps(system_apps_dir: Path, plugin_apps_dir: Path) -> list[str]:
    apps: set[str] = set()
    for root in (system_apps_dir, plugin_apps_dir):
        if not root.is_dir():
            continue
        for entry in sorted(root.iterdir()):
            manifest_path = entry / 'launcher.json'
            if not entry.is_dir() or not manifest_path.is_file():
                continue
            try:
                manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
            except (OSError, json.JSONDecodeError):
                manifest = {}
            app_id = manifest.get('id') if isinstance(manifest, dict) else None
            apps.add(str(app_id or entry.name))
    return sorted(apps)


def render_markdown(
    board_name: str,
    board_chip: str,
    board_version: str,
    devices: list[dict[str, Any]],
    modules: list[tuple[str, str]],
    known_modules: dict[str, str],
    component_names: list[str],
    docs: dict[str, str],
    cap_groups: list[tuple[str, str, bool]],
    component_groups: dict[str, set[str]],
    builtin_apps: list[str],
) -> str:
    compiled_ids = {module_id for module_id, _ in modules}
    unavailable = sorted(set(known_modules) - compiled_ids)
    extra_groups = sorted(set(component_groups) - {group_id for group_id, _, _ in cap_groups})

    lines = [
        '---',
        '{',
        f'  "name": "{SKILL_ID}",',
        '  "description": "Use this skill before creating or changing a runtime Lua App or Skill: it lists this firmware build\'s board, compiled Lua modules, registered capability groups, unavailable modules, and the required creation checklist.",',
        '  "metadata": {',
        '    "cap_groups": ["cap_lua"]',
        '  }',
        '}',
        '---',
        '',
        f'# Device Capability Map: {board_name}',
        '',
        'This document is generated from the current firmware build. It is the build-time boundary, not a copy of the repository documentation.',
        '',
        '## Read This First',
        '',
        '- Read this map before choosing Lua modules or promising a feature.',
        '- Only modules in **Compiled Lua Modules** can be imported with `require(...)`.',
        '- Only groups in **Registered Capability Groups** can be opened through `metadata.cap_groups`.',
        '- Read `board_hardware_info` before assigning GPIOs or operating board hardware.',
        '- For each module you will import, activate `builtin_lua_modules` and read that module\'s document and, when useful, a bundled test.',
        '- If a required module, capability group, driver, or board device is absent, use `plan_mode`. Do not fabricate an API or claim that a firmware-only feature already works.',
        '',
        '## Board',
        '',
        f'- Board: `{board_name}`',
        f'- Chip: `{board_chip}`',
        f'- Board version: `{board_version}`',
        '',
        '### Device Inventory And Occupied IO',
        '',
        '| Device | Declared occupied IO |',
        '| --- | --- |',
    ]

    for device in devices:
        io_lines = list(device.get('io_lines', []))
        for peripheral in device.get('peripherals', []) or []:
            io_lines.extend(peripheral.get('io_lines', []))
        io_lines = list(dict.fromkeys(io_lines))
        cell = '<br>'.join(io_lines) if io_lines else '-'
        lines.append(f"| `{device['name']}` | {cell} |")

    if not devices:
        lines.append('| - | No board devices were generated for this build. |')

    lines.extend([
        '',
        '- Pins not listed above are not proven free. Verify the board schematic or ask the user before assigning them.',
        '',
        '## Compiled Lua Modules',
        '',
        'These are the only Lua modules registered by this firmware build:',
        '',
        '| Module id | Display name | Builtin doc |',
        '| --- | --- | --- |',
    ])

    for module_id, display_name in modules:
        source = module_source_name(module_id, component_names)
        doc = docs.get(source) if source else None
        doc_cell = f'`{doc}`' if doc else '-'
        lines.append(f'| `{module_id}` | {display_name} | {doc_cell} |')

    if not modules:
        lines.append('| - | No Lua modules are registered. |')

    lines.extend([
        '',
        'Anything not listed in this table is unavailable in Lua, even if it appears in the full `builtin_lua_modules` documentation index.',
        '',
        '### Not Compiled In This Firmware',
        '',
    ])

    if unavailable:
        lines.append('Do not import these modules in this build:')
        lines.append('')
        for module_id in unavailable:
            lines.append(f'- `{module_id}` (`{known_modules[module_id]}`)')
    else:
        lines.append('All known Lua module packages are compiled in this firmware.')

    lines.extend([
        '',
        '## Registered Capability Groups',
        '',
        'These groups are registered by compiled sources. Activating a Skill opens only the groups listed in its `metadata.cap_groups`; all other tools stay hidden.',
        '',
        '| Group | Display name | Default LLM visibility | Registered by |',
        '| --- | --- | --- | --- |',
    ])

    for group_id, display_name, default_visible in cap_groups:
        sources = component_groups.get(group_id)
        source_cell = ', '.join(f'`{name}`' for name in sorted(sources)) if sources else '-'
        lines.append(f'| `{group_id}` | {display_name} | {"yes" if default_visible else "no"} | {source_cell} |')

    for group_id in extra_groups:
        sources = component_groups.get(group_id, set())
        source_cell = ', '.join(f'`{name}`' for name in sorted(sources)) if sources else '-'
        lines.append(f'| `{group_id}` | Component-registered | - | {source_cell} |')

    if not cap_groups and not extra_groups:
        lines.append('| - | No capability groups registered. |')

    lines.extend([
        '',
        'A group not listed here cannot be opened by a Skill. Do not invent group ids.',
        '',
        '## Runtime App And Skill Rules',
        '',
        '- Firmware-baked Apps under `/system/apps` are read-only. Runtime Apps live below the writable DATA root and can be published or removed.',
        '- A DATA App with the same id as a SYSTEM App shadows the built-in version. Use a new unique id for user-created Apps so they remain removable.',
        '- Firmware-baked Skills under `/system/skills` are read-only. Runtime Skills live below the writable DATA Skill root.',
        '- In Lua, obtain writable paths with `storage.get_root_dir()` and `storage.join_path(...)`. Never hard-code `/system`, `/fatfs`, or an SD mount path.',
        '- Use `display` for immediate-mode games, canvases, and dashboards; use `lvgl` for retained widgets and forms. Do not initialize both display sessions in one package.',
        '- If the app should be operable by the device agent, require `app_control`, register named actions, and call `app_control.process()` from its own loop. Activate `ui_control` for the tool contract and the current built-in App action names.',
        '',
        '### Built-in App Ids In This Build',
        '',
    ])

    if builtin_apps:
        for app_id in builtin_apps:
            lines.append(f'- `{app_id}`')
    else:
        lines.append('- None detected in the build tree.')

    lines.extend([
        '',
        '## One-Sentence App Flow',
        '',
        'When the user asks for a launcher-visible App in one sentence, run this flow instead of guessing:',
        '',
        '1. Restate the App behavior, the controls it needs, and any hardware it touches.',
        '2. Read this map and `board_hardware_info`; decide which compiled Lua modules and display mode are sufficient.',
        '3. Activate `app_creator` and resolve the writable Apps root with its resolver.',
        '4. Activate `lua_package_authoring`; read `builtin_lua_modules` docs for every module that will be imported.',
        '5. Write scripts and accessible assets first; write `launcher.json` last.',
        '6. Read the completed text files back and check the manifest, entry path, imports, asset references, and cleanup.',
        '7. Call `publish_app` with the final id. Report only what the tool actually returned.',
        '',
        'For a conversational behavior instead of a launcher icon, use `skill_creator` and publish a runtime Skill. Do not turn every request into an App.',
        '',
        '## Creation Checklist',
        '',
        '- Confirm the requested behavior is an App (launcher-visible) or a Skill (conversational), not a native firmware feature.',
        '- Check every imported module against the compiled list above.',
        '- Check every pin against the board inventory and occupied IO.',
        '- Use a unique App id; do not reuse a built-in id unless the user explicitly wants to shadow it.',
        '- Keep all package paths relative to the package root; no absolute paths, `..`, or backslashes.',
        '- Do not fabricate binary icon data with a text file tool. Omit the icon when no valid asset exists.',
        '- Keep async display/audio jobs singleton with a stable `name` or `exclusive` group; release acquired resources.',
        '- Do not busy-wait; use the documented delay module for timed loops.',
        '- If publication fails, report the actual error and do not claim success.',
        '',
        '## Hard Stop',
        '',
        'If the requested feature needs a module or capability that is not in this build:',
        '',
        '1. State exactly what is missing.',
        '2. Use `plan_mode` to propose firmware/Kconfig changes or a reduced runtime-only version.',
        '3. Do not silently substitute a different module, invent an API, or pretend the feature is already available.',
        '',
    ])
    return '\n'.join(lines)


def main() -> int:
    args = parse_args()
    build_dir = Path(args.build_dir).resolve()
    output_dir = (
        Path(args.output_dir).resolve()
        if args.output_dir
        else Path(__file__).resolve().parents[1] / 'skills' / SKILL_ID
    )
    sdkconfig = Path(args.sdkconfig).resolve()
    board_metadata = Path(args.board_metadata_yaml).resolve()
    board_generator_path = Path(args.board_generator).resolve()
    lua_modules_dir = Path(args.lua_modules_dir).resolve()
    system_apps_dir = Path(args.system_apps_dir).resolve()
    plugin_apps_dir = Path(args.plugin_apps_dir).resolve()

    config = load_config(sdkconfig)
    evaluator = PreprocessorEvaluator(config)

    # build_dir is application/<app>/build; the repository root is two levels up.
    app_claw_dir = build_dir.parents[2] / 'components' / 'common' / 'app_claw'
    lua_registry = app_claw_dir / 'app_lua_modules.c'
    cap_registry = app_claw_dir / 'app_capabilities.c'
    modules = parse_lua_modules(lua_registry, evaluator)
    cap_groups = parse_capability_groups(cap_registry, evaluator)

    component_names = collect_module_components(build_dir)
    component_groups = collect_component_groups(build_dir)
    known_modules = collect_known_modules(lua_modules_dir)

    builtin_skill = Path(__file__).resolve().parents[1] / 'skills' / 'builtin_lua_modules' / 'SKILL.md'
    docs = parse_builtin_module_docs(builtin_skill)

    board_module = load_board_generator(board_generator_path)
    metadata = board_module.load_metadata(board_metadata)
    devices = board_module.load_devices(metadata)
    builtin_apps = collect_builtin_apps(system_apps_dir, plugin_apps_dir)

    markdown = render_markdown(
        board_name=str(metadata.get('board', 'unknown')),
        board_chip=str(metadata.get('chip', 'unknown')),
        board_version=str(metadata.get('version', 'unknown')),
        devices=devices,
        modules=modules,
        known_modules=known_modules,
        component_names=component_names,
        docs=docs,
        cap_groups=cap_groups,
        component_groups=component_groups,
        builtin_apps=builtin_apps,
    )

    output_dir.mkdir(parents=True, exist_ok=True)
    output_file = output_dir / 'SKILL.md'
    output_file.write_text(markdown, encoding='utf-8')
    console.success(
        f'CLAW device capability map generated: {len(modules)} Lua modules, '
        f'{len(cap_groups) + len(set(component_groups) - {group for group, _, _ in cap_groups})} capability groups, '
        f'{len(devices)} board devices -> {output_file}'
    )
    return 0


if __name__ == '__main__':
    try:
        sys.exit(main())
    except LuaSyncError as exc:
        console.error(f'generate_device_capability_map_skill.py: {exc}')
        sys.exit(1)
    except Exception as exc:  # noqa: BLE001
        console.error(f'generate_device_capability_map_skill.py: unexpected error: {exc}')
        sys.exit(1)
