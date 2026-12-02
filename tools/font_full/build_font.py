#!/usr/bin/env python
# -*- coding: utf-8 -*-
"""Build a single TrueType font that covers ASCII, Latin-1, CJK punctuation,
Hiragana/Katakana, Hangul (compatibility jamo + syllables), CJK Unified
Ideographs and full/half-width forms.

The source fonts are:
  * Noto Sans SC Regular (LVGL test asset, glyphs for CJK + kana + latin)
  * Nanum Gothic Regular (Hangul syllables + jamo)

Noto Sans SC does not contain Hangul syllables, so the Hangul part is merged in
from Nanum Gothic. Output is a plain `glyf` TrueType font, which is what
LVGL's tiny_ttf loader understands (it cannot read CFF/OTF outlines).
"""

import argparse
import os
import sys

from fontTools import subset
from fontTools.merge import Merger
from fontTools.ttLib import TTFont


# Keep in sync with pet_companion's lv_font_cjk_28.bin cmap and with
# tools/font_full/README.md.
UNICODE_RANGES = (
    (0x0020, 0x007E),  # ASCII
    (0x00A0, 0x00FF),  # Latin-1 supplement
    (0x2000, 0x206F),  # general punctuation (sparse; subset keeps what exists)
    (0x3000, 0x30FF),  # CJK punctuation, Hiragana, Katakana
    (0x3130, 0x318F),  # Hangul compatibility jamo
    (0x4E00, 0x9FFF),  # CJK Unified Ideographs
    (0xAC00, 0xD7A3),  # Hangul syllables
    (0xFF00, 0xFFEF),  # full/half-width forms
)

HANGUL_RANGES = ((0xAC00, 0xD7A3),)  # syllables only; jamo already come from Noto Sans SC


def unicode_range_arg(ranges):
    return ",".join("U+%04X-%04X" % (a, b) for a, b in ranges)


def subset_font(src, dst, ranges, drop_hinting):
    args = [
        src,
        "--unicodes=%s" % unicode_range_arg(ranges),
        "--layout-features=",
        "--glyph-names",
        "--symbol-cmap",
        "--legacy-cmap",
        "--notdef-glyph",
        "--notdef-outline",
        "--recommended-glyphs",
        "--name-IDs=*",
        "--name-legacy",
        "--name-languages=*",
        "--output-file=%s" % dst,
    ]
    if drop_hinting:
        args.append("--no-hinting")
    subset.main(args)


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--sc", required=True, help="Noto Sans SC Regular .ttf")
    ap.add_argument("--kr", required=True, help="Hangul .ttf (e.g. NanumGothic-Regular.ttf)")
    ap.add_argument("--output", required=True, help="output .ttf")
    ap.add_argument("--keep-hinting", action="store_true", help="keep hinting (bigger file)")
    ap.add_argument("--work-dir", default=None, help="directory for intermediate subsets")
    args = ap.parse_args()

    work = args.work_dir or os.path.join(os.path.dirname(os.path.abspath(args.output)), ".build")
    os.makedirs(work, exist_ok=True)
    drop_hinting = not args.keep_hinting

    sc_sub = os.path.join(work, "sc-subset.ttf")
    kr_sub = os.path.join(work, "kr-subset.ttf")

    print("[1/3] subset Noto Sans SC ->", sc_sub)
    subset_font(args.sc, sc_sub, UNICODE_RANGES, drop_hinting)

    print("[2/3] subset Hangul font ->", kr_sub)
    subset_font(args.kr, kr_sub, HANGUL_RANGES, drop_hinting)

    print("[3/3] merge ->", args.output)
    from fontTools.merge import Options
    options = Options()
    # Vertical metrics, variable-font metadata and OpenType layout tables do not
    # survive a merge between fonts that were built with different tooling, and
    # LVGL does not use them. Drop them so the merge stays deterministic.
    options.drop_tables = ["STAT", "vhea", "vmtx", "GSUB", "GPOS", "GDEF",
                           "gasp", "post", "name", "DSIG"]
    merger = Merger(options=options)
    font = merger.merge([sc_sub, kr_sub])

    # `name` was dropped above; borrow the Noto Sans SC name table so the
    # merged font still reports a sensible family/style in tools and logs.
    sc_name = TTFont(sc_sub, lazy=True)["name"]
    font["name"] = sc_name

    # Prefer a neutral family name: the output is a merge of two OFL fonts, not
    # a verbatim copy of either, and a distinct name avoids implying that it
    # ships the original family untouched.
    for rec in font["name"].names:
        if rec.nameID == 1:
            rec.string = "EspClaw CJK"
        elif rec.nameID == 4:
            rec.string = "EspClaw CJK Regular"
        elif rec.nameID == 6:
            rec.string = "EspClawCJK-Regular"
        elif rec.nameID == 16:
            rec.string = "EspClaw CJK"
        elif rec.nameID == 17:
            rec.string = "Regular"

    font.save(args.output)

    size = os.path.getsize(args.output)
    out = TTFont(args.output, lazy=True)
    cps = set(out.getBestCmap().keys())
    print("output: %s (%.2f MB, %d glyphs, %d codepoints)"
          % (args.output, size / 1048576.0, out["maxp"].numGlyphs, len(cps)))
    for name, a, b in (
            ("ASCII", 0x0020, 0x007E),
            ("Latin-1", 0x00A0, 0x00FF),
            ("Kana", 0x3041, 0x30FF),
            ("CJK", 0x4E00, 0x9FFF),
            ("Hangul syllables", 0xAC00, 0xD7A3),
            ("Hangul jamo", 0x3130, 0x318F)):
        print("  %-18s %5d / %5d" % (name, sum(1 for c in cps if a <= c <= b), b - a + 1))
    return 0


if __name__ == "__main__":
    sys.exit(main())
