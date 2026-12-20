# Localization guide and string-table format

This project keeps every translatable string outside the C++ code, in external UTF-8 JSON files. The runtime
and the Python tooling share one schema (`wach.stringtable/1`), so anything that passes validation can be loaded
by the game.

## 1. Reference policy (read this first)

- **`original_jp`** is text extracted from **your own** original Japanese dump.
- **`ref_en`** is the English fan translation (workspace disc `t148`), recorded **only as a local read-only
  reference** while translating. The fan translation is machine-assisted, so it is an alignment/meaning aid,
  not an authority. **Never commit, redistribute, or ship `ref_en` or `original_jp` text** in release builds.
- **`target_pt_br`** is our original Brazilian Portuguese translation. It must be written from the Japanese
  original, using the English reference to cross-check meaning when the Japanese is unclear.
- There is no extracted script yet: the fan translation lives inside compressed PAC/PS archives
  (`docs/translation-format.md`). `strings/pt-BR.json` therefore starts with `entries: []`; populate it as
  the text extraction pipeline (M4) comes online. `strings/examples/demo.pt-BR.json` shows filled entries.

## 2. Files

| Path | Purpose |
|---|---|
| `strings/pt-BR.json` | Brazilian Portuguese game strings (the working table) |
| `strings/en-US.json` | External `en-US` table (for loading an English reference at runtime; local only) |
| `strings/ja-JP.json` | External `ja-JP` table (the faithful default; original text is supplied by the disc) |
| `strings/examples/demo.pt-BR.json` | Clearly fictional demo entries exercising every validator rule |
| `glossary.json` | Locked names, setting terms and intentional German usage |
| `schemas/*.json` | JSON Schema documents for editors/IDEs (the Python validator does not require `jsonschema`) |

Tables may be split per scene/module at any time by keeping the same top-level object shape; the `context`
field (and id prefix) identifies the module, and `progress_report.py` groups by the first path segment
(`evttk/EVTTK01` → `evttk`). A merged `pt-BR.json` can be produced later by a small script.

## 3. Entry schema

```json
{
  "id": "evttk01.0001",
  "context": "evttk/EVTTK01",
  "speaker": "Sledge",
  "original_jp": "……",
  "ref_en": "…",
  "target_pt_br": "…",
  "max_width": 28,
  "max_lines": 3,
  "control_codes": ["{PLAYER}", "\\n"],
  "preserve_linebreaks": false,
  "status": "draft",
  "notes": "",
  "source_ref": { "file": "EVTTK01.PAC;1", "lba": 0, "offset": 0 }
}
```

| Field | Required | Type | Meaning |
|---|---|---|---|
| `id` | yes | string | Unique stable identifier: `[A-Za-z0-9][A-Za-z0-9_.-]*`, e.g. `evttk01.0042` |
| `context` | yes | string | Scene/module, e.g. `evttk/EVTTK01`, `ui/title`, `menu/shop` |
| `speaker` | yes | string \| null | Speaker name (kept consistent with the glossary) or `null` for narration/UI |
| `original_jp` | yes | string \| null | Japanese source extracted from your dump; `null` if not yet extracted |
| `ref_en` | yes | string \| null | English fan-translation reference (never shipped); `null` if unavailable |
| `target_pt_br` | yes | string \| null | Brazilian Portuguese translation; may be `null` only when `status` is `todo` or `skip` |
| `max_width` | yes | integer > 0 \| null | Maximum line width in columns (see §5); `null` until the textbox geometry is reversed |
| `control_codes` | yes | array of strings | Control sequences used in this entry, e.g. `"{PLAYER}"`, `"\\n"` (line break), `"[WAIT]"` |
| `status` | yes | enum | `todo` → `draft` → `reviewed` → `approved`; `skip` = intentionally untranslated |
| `max_lines` | no | integer > 0 \| null | Maximum lines the textbox can show |
| `preserve_linebreaks` | no | boolean | If true, explicit line breaks in target must match the source line break count |
| `notes` | no | string | Translator/RE notes; never rendered in game |
| `source_ref` | no | object | Provenance: `{file, lba, offset}` inside the user's dump |
| `box` | no | string | Logical box name (`dialog`, `menu`, `shop`, ...) used by layout tooling |

`status` semantics:

- `todo` — placeholder; `target_pt_br` may be null.
- `draft` — first translation present; not yet checked by a human.
- `reviewed` — a second pass verified accuracy/layout; target required.
- `approved` — final; target required.
- `skip` — intentionally left untranslated (e.g. a pure symbol/control line, a name that is glossed in
  `notes`); target may be null.

## 4. Glossary format (`glossary.json`)

```json
{
  "schema": "wach.glossary/1",
  "game": "wachenroeder",
  "policies": { "intentional_german": "…", "proper_nouns": "…" },
  "terms": [
    {
      "id": "term_steam_refine_gear",
      "term_en": "Steam Refine Gear",
      "original_jp": null,
      "category": "setting_term",
      "rule": "translate",
      "preferred_pt_br": "Equipamento de Refino a Vapor",
      "forbidden_pt_br": ["Steam Refine Gear"],
      "case_sensitive": true,
      "diacritics_required": true,
      "notes": "TODO(re): confirm the Japanese term and in-game meaning.",
      "status": "seed",
      "source": "user-brief"
    }
  ]
}
```

- `category`: `title`, `proper_noun`, `character_name`, `setting_term`, `intentional_german`, `other`.
- `rule`: `keep` (the source form must appear verbatim in pt-BR, e.g. `Sledge`, `Wachenröder`) or `translate`
  (the English form must be rendered with `preferred_pt_br`; keeping the English form is an error).
- `case_sensitive` controls detection in `ref_en`; **compliance in pt-BR is always exact**, including
  diacritics (`Wachenröder`, not `Wachenroder`).
- `forbidden_pt_br` lists forms that must not appear when the source term is present (e.g. an untranslated
  English term under a `translate` rule).
- `diacritics_required`: preferred form must be Unicode NFC and, if it contains non-ASCII characters, they
  must be precomposed (not base letter + combining mark).
- **Intentional German terms/quotes:** per `policies.intentional_german`, German words or quotations that
  appear in the original or the reference are kept in German with original spelling and diacritics
  (ä, ö, ü, ß), optionally italicized; add a pt-BR note in `notes` if a gloss is needed. Do not "correct" them
  into Portuguese. Such entries are tracked here as `category: "intentional_german"` with `rule: "keep"`.
- `status`: `seed` (from brief/unverified), `verified` (confirmed against the original script/context).

## 5. Layout rules, pt-BR quality and validation

`tools/i18n/validate_strings.py` runs offline and is the gate for `strict_layout = true`. Checks:

1. **Schema** — required fields/types/enums, unique ids, valid table metadata (`schema == "wach.stringtable/1"`).
2. **UTF-8 / NFC / mojibake** — target must be valid UTF-8 in NFC; common mojibake signatures
   (`Ã©`, `Ã£`, `â€`, `ï»¿`, …) are errors.
3. **pt-BR diacritics** — required glyph set: `á à â ã é ê í ó ô õ ú ç` + uppercase, plus `ü`/`Ü` for German
   names. A conservative warning-only linter flags common unaccented words (`nao`, `voce`, `entao`, `tambem`,
   `configuracao`, `opcao`, `traducao`, `prologo`, `capitulo`, `area`, `unico`, `possivel`, `proximo`, …).
   Warnings do not fail validation but should be fixed.
4. **Placeholders** — `{NAME}` and printf-style `%s`, `%d`, `%1$s`, `%%` tokens in the source (original if
   present, else reference) must appear in `target_pt_br` with the same multiplicity; extra placeholders in the
   target are errors. Mismatches between `original_jp` and `ref_en` are warnings that flag extraction bugs.
5. **Control codes** — `control_codes` declares every markup token and escape used by the entry. Escape
   notation: `"\\n"` = line break, `"\\t"` = tab; other entries are literal tokens (e.g. `"{PLAYER}"`,
   `"[WAIT]"`). Each declared code that occurs in the source must survive into the target; declaring a code
   that appears nowhere is a warning. Unknown markup-looking tokens (`{...}`, `[...]`, `<...>`) in the target
   that are neither declared nor present in the source are errors. Trailing/leading whitespace on lines and
   empty lines in the target are errors.
6. **Line breaks and word-wrap** — `target_pt_br` is split at explicit newlines. If `preserve_linebreaks` is
   true, the explicit break count must equal the source's. Each paragraph is wrapped greedily to `max_width`
   (break at spaces/hyphens, or between CJK characters); a single word longer than `max_width` is an overflow
   error. The wrapped line count is compared with `max_lines` when present. Blank lines in the target are
   errors.
7. **Width metric** — default `--width-mode columns`: half-width characters count 1, East Asian wide/fullwidth
   count 2, combining marks 0. `--width-mode chars` counts code points. `--metrics FILE` accepts a JSON map
   `{"a": 5, "á": 5, ...}` in pixels (from a reversed game font or the chosen TTF) for real glyph-accurate
   overflow checks; missing glyphs are reported.
8. **Glossary enforcement** — for every term whose `term_en` occurs in `ref_en` (or `original_jp` for
   `original_jp_forms` when added later), the target must satisfy the rule (`keep` → contains `preferred_pt_br`;
   `translate` → contains `preferred_pt_br` and does not contain `forbidden_pt_br` or the English source form).
   Glossary files are validated themselves (unique ids, valid enums, NFC/precomposed `preferred_pt_br`).
9. **Font coverage hook** — `src/i18n/encoding.cpp::pt_br_required_glyphs()` matches the required set above;
   atlas/TTF loading (M4) refuses to activate a pt-BR font missing any required glyph.

### Commands

```bash
python tools/i18n/validate_strings.py strings/pt-BR.json --glossary glossary.json
python tools/i18n/validate_strings.py strings/examples/demo.pt-BR.json --glossary glossary.json
python tools/i18n/progress_report.py strings/pt-BR.json --glossary glossary.json --markdown
```

Exit codes: `0` = no errors (warnings allowed), `1` = validation errors, `2` = usage/IO error.

## 6. Translation workflow for pt-BR

1. Extract `original_jp` from your dump (M4 decoder; `tools/i18n/extract_reference.py` for plain text
   candidates today) and record `source_ref`.
2. Set `ref_en` from a plain-text extraction of the fan translation when available; run `crossref.py` to
   confirm the reference line is present and to list gaps.
3. Translate from Japanese into natural Brazilian Portuguese, using the glossary and keeping lines inside
   `max_width`/`max_lines`. Use `control_codes` for any code retained.
4. Run `validate_strings.py` and `progress_report.py`; fix errors and warnings.
5. Move statuses `todo` → `draft` → `reviewed` → `approved` as human review happens. `skip` requires a `notes`
   explanation (the validator warns otherwise).

## 7. Runtime loading (C++)

- `i18n::StringTable::load_file(path, error)` parses the table with the bundled JSON parser and exposes
  entries + `status`.
- `i18n::resolve_locale(requested, available)` implements fallback (`pt-BR` → `en-US` → `ja-JP`).
- `i18n::wrap_text()` / `layout_text()` (real implementation in `src/i18n/text_layout.cpp`) wrap by measured
  glyph width, honour explicit `\n`, break on spaces/hyphens and between CJK characters, and align lines.
- Text injection hooks into the game's text display once reversed (`TODO(re)`); the string table is keyed by
  entry `id`/`context`, so hooks can map a game text pointer to a table entry.

## 8. Machine translation & contribution hygiene

- AI/MT output is allowed only as `draft`, never `reviewed`/`approved` without human verification.
- Do not commit game text, extracted scripts, the fan translation, or disc images. Commit only our original
  pt-BR translations, the glossary and metadata.
- Report context issues (speaker, scene, box size) in `notes` rather than inventing fields.
