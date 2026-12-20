# `strings/` — external localization tables

All files are UTF-8 JSON using schema `wach.stringtable/1`. See [`docs/localization.md`](../docs/localization.md)
for field semantics, status workflow and validation rules.

| File | Contents |
|---|---|
| `pt-BR.json` | Brazilian Portuguese working table (starts empty — no game text is committed) |
| `ja-JP.json` | Faithful default locale hook (original text comes from the user's disc) |
| `en-US.json` | External en-US table hook (user-supplied; reference text is never committed) |
| `examples/demo.pt-BR.json` | Fictional demo entries used by docs and tests |
| `../schemas/string-table.schema.json` | JSON Schema for editors/IDEs |
| `../glossary.json` | Locked names, setting terms and intentional German usage |

Validate:

```bash
python tools/i18n/validate_strings.py strings/pt-BR.json --glossary glossary.json
python tools/i18n/validate_strings.py strings/examples/demo.pt-BR.json --glossary glossary.json
python tools/i18n/progress_report.py strings/pt-BR.json --glossary glossary.json --markdown
```

Splitting tables per scene/module is supported: keep the same top-level shape (`schema`, `locale`, `game`,
`entries`) and use `context` / id prefixes. `tools/wachlib/stringtable.py` exposes load/save helpers so a
merge/split script can be added when extraction starts.
