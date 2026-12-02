# Full CJK font builder

Builds the single TrueType font used by the native system UI:
`assets/fonts/esp-claw-cjk-regular.ttf`.

Coverage matches the `lv_font_cjk_28.bin` used by pet_companion — 32,943
codepoints:

| Block | Codepoints |
| --- | --- |
| ASCII `U+0020-007E` | 95 |
| Latin-1 `U+00A0-00FF` | 96 |
| General punctuation `U+2000-206F` | 34 (sparse, existing glyphs only) |
| CJK punctuation `U+3000-303F` | 64 |
| Hiragana / Katakana `U+3041-30FF` | 189 |
| CJK Unified Ideographs `U+4E00-9FFF` | 20,976 |
| Hangul syllables `U+AC00-D7A3` | 11,172 |
| Hangul compatibility jamo `U+3130-318F` | 93 |
| Full/half-width forms `U+FF00-FFEF` | 224 |

## Why two source fonts

- **Noto Sans SC Regular** carries the CJK ideographs, kana, Latin and CJK
  punctuation, but has **no Hangul syllables**.
- **Nanum Gothic Regular** supplies the 11,172 Hangul syllables (1.25 MB of
  outlines).

The script subsets both fonts to the ranges above, then merges them into one
`glyf`-based TTF. LVGL's `tiny_ttf` uses stb_truetype, which cannot read
CFF/OTF outlines, so an OTF pan-CJK font (Source Han Sans) would need a CFF to
TrueType conversion first. Merging two TrueType fonts avoids that step.

The merged font is named `EspClaw CJK` because it is a derivative, not a copy of
either family. Both sources are SIL OFL 1.1; see
[`../../assets/fonts/LICENSE-OFL.txt`](../../assets/fonts/LICENSE-OFL.txt).

## Requirements

```powershell
python -m pip install fonttools
```

Source fonts (either local copies or downloads):

- Noto Sans SC Regular TTF, for example the file shipped in the LVGL repository
  at `tests/src/test_files/fonts/noto/NotoSansSC-Regular.ttf`, or Google Noto.
- Nanum Gothic Regular TTF (Google Fonts / Naver Nanum).

## Build

```powershell
python tools\font_full\build_font.py `
  --sc "C:\path\to\NotoSansSC-Regular.ttf" `
  --kr "C:\path\to\NanumGothic-Regular.ttf" `
  --output assets\fonts\esp-claw-cjk-regular.ttf
```

Useful flags:

- `--keep-hinting`: keep TrueType hinting instructions. The default drops them
  for a smaller file; 24 px UI text remains legible.
- `--work-dir <dir>`: where the intermediate subsets are written (default
  `.build/` next to the output).

The script prints glyph and codepoint counts per block. Sanity check the result
by rendering samples before installing it:

```powershell
python -c "from PIL import ImageFont; f=ImageFont.truetype(r'assets\fonts\esp-claw-cjk-regular.ttf',28); print(f.getbbox('中文 日本語 한국어 English'))"
```

## Deploy

`tools/provision_assets.ps1 -Root <DATA root>` copies the generated font to
`<DATA root>/fonts/esp-claw-cjk-regular.ttf`. The system UI resolves this path
on the DATA root (SD card or flash FATFS) first, then the SYSTEM image, then the
legacy `NotoSansSC-CJK.ttf`, and finally the baked 1.18 MB fallback subset.

See [`../../assets/fonts/README.md`](../../assets/fonts/README.md) for the
storage-layout options.

## Keeping coverage in sync

The subset ranges live in `UNICODE_RANGES` at the top of `build_font.py`. If you
change them, regenerate the font, update the table above, and update the
coverage comment in `components/common/system_ui/src/font_assets.c` so the
device-side docs stay accurate.
