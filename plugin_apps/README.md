# Plugin Apps

Project-owned Lua App packages that can be installed under the device DATA root's `apps/` directory without changing the kernel.

Design rule: everything that can be a plugin should be a plugin. Each package is an independent unit with its own `launcher.json`, `scripts/`, and optional `assets/`. A package may call generic capabilities exposed by the kernel, but it must not read another App's files or depend on another App's private implementation.

Current packages:

- `wifi`: Wi-Fi status, power switch, AP scan, password entry, and STA connection via the `wifi_control` capability.

Adding a package:

1. Keep it self-contained under `plugin_apps/<id>/`.
2. Write `scripts/` and `assets/` first, then `launcher.json`; `entry` must be a real `.lua` path inside the package.
3. Call only kernel capabilities or Lua modules, never another App or Skill.
4. Pick exactly one UI stack: `display` for immediate-mode scenes (games, dashboards), `lvgl` for widgets (forms, lists, settings). The two display sessions are mutually exclusive at runtime, so never require both in one package.
5. Ship the store metadata the Skills Lab expects:
   - `launcher.json.catalog` with a non-empty `description`, `category` from the allowed list, optional `peripherals` / `tags`, and `description_i18n["zh-cn"]` for the Chinese blurb. Keep the whole manifest under 4096 bytes.
   - `README.md` describing requirements, controls, and how to install and launch.
   - A 48×48 JPEG icon referenced by `icon`.
   - No `SKILL.md` in the same package: Apps and Skills stay separate.
6. Run the package checker before installing:

```powershell
python plugin_apps/tools/check_app_packages.py
```

7. Verify that deleting the package leaves the system shell and other Apps working.

Install with:

```powershell
pwsh -File tools/provision_assets.ps1 -Root <mounted-data-root>
pwsh -File tools/check_assets.ps1 -Root <mounted-data-root> -Strict
```
