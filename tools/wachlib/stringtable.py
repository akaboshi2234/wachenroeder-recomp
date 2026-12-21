"""String-table & glossary validation, text wrapping, layout checks and progress stats.

Schema: ``wach.stringtable/1`` and ``wach.glossary/1`` (see docs/localization.md).
Standard library only (``unicodedata``, ``re``, ``collections``).
"""
from __future__ import annotations

import re
import unicodedata
from collections import Counter
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, Callable, Iterable

from .util import load_json

STRING_SCHEMA = "wach.stringtable/1"
GLOSSARY_SCHEMA = "wach.glossary/1"

STATUSES = ("todo", "draft", "reviewed", "approved", "skip")
CATEGORIES = ("title", "proper_noun", "character_name", "setting_term", "intentional_german", "other")
RULES = ("keep", "translate")
GLOSSARY_STATUSES = ("seed", "verified")
REQUIRED_FIELDS = (
    "id",
    "context",
    "speaker",
    "original_jp",
    "ref_en",
    "target_pt_br",
    "max_width",
    "control_codes",
    "status",
)
ID_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9_.-]*$")
TERM_ID_RE = re.compile(r"^[a-z0-9][a-z0-9_]*$")

# Tokens that must survive translation: {NAME} placeholders and printf-style conversions.
PLACEHOLDER_RE = re.compile(r"\{[A-Za-z_][A-Za-z0-9_]*\}|%(?:\d+\$)?[-+0 #]*\d*(?:\.\d+)?[sdifuxX]")
# Broader markup-like token detector used to catch undeclared control codes.
MARKUP_RE = re.compile(
    r"\{[A-Za-z_][A-Za-z0-9_]*\}|\[[A-Za-z_][A-Za-z0-9_./-]*\]|<[A-Za-z_/][A-Za-z0-9_./-]*>"
)
MOJIBAKE_RE = re.compile(r"Ã[\x80-\xbf]|Â[\x80-\xbf]|â€|ðŸ|ï»¿|\ufffd")

# Required glyph inventory for pt-BR (plus ü/Ü for German names kept in the text).
PT_BR_REQUIRED_GLYPHS = "áàâãéêíóôõúç" + "ÁÀÂÃÉÊÍÓÔÕÚÇ" + "üÜ"

# Conservative warning-only hints for common unaccented Portuguese words (lower-case keys).
UNACCENTED_HINTS: dict[str, str] = {
    "nao": "não", "voce": "você", "voces": "vocês", "entao": "então", "tambem": "também",
    "ingles": "inglês", "proximo": "próximo", "proxima": "próxima", "possivel": "possível",
    "unico": "único", "unica": "única", "publico": "público", "musica": "música",
    "magico": "mágico", "magica": "mágica", "historia": "história", "area": "área",
    "areas": "áreas", "logica": "lógica", "tecnica": "técnica", "tecnico": "técnico",
    "pratica": "prática", "pratico": "prático", "basico": "básico", "basica": "básica",
    "rapido": "rápido", "rapida": "rápida", "saida": "saída", "saidas": "saídas",
    "traducao": "tradução", "traducoes": "traduções", "configuracao": "configuração",
    "configuracoes": "configurações", "opcao": "opção", "opcoes": "opções",
    "botao": "botão", "botoes": "botões", "missao": "missão", "missoes": "missões",
    "informacao": "informação", "informacoes": "informações", "util": "útil", "uteis": "úteis",
    "alem": "além", "apos": "após", "tres": "três", "familia": "família",
    "experiencia": "experiência", "ciencia": "ciência", "conteudo": "conteúdo",
    "prologo": "prólogo", "epilogo": "epílogo", "capitulo": "capítulo", "sessao": "sessão",
    "decisao": "decisão", "direcao": "direção", "equilibrio": "equilíbrio", "serie": "série",
    "terao": "terão", "irao": "irão", "dao": "dão", "mao": "mão", "irmao": "irmão",
    "coracao": "coração", "ninguem": "ninguém", "alguem": "alguém", "porem": "porém",
    "comercio": "comércio", "negocio": "negócio", "servico": "serviço", "exercito": "exército",
    "reliquia": "relíquia", "ruina": "ruína", "ruinas": "ruínas", "misterio": "mistério",
    "materia": "matéria", "memoria": "memória", "gloria": "glória", "victoria": "vitória",
    "proprio": "próprio", "propria": "própria", "sera": "será", "estara": "estará",
    "saira": "sairá", "fara": "fará", "tera": "terá", "vira": "virá",
}


# ---------------------------------------------------------------------------
# Issues & width metric
# ---------------------------------------------------------------------------
@dataclass
class Issue:
    severity: str            # "error" | "warning" | "info"
    code: str
    message: str
    entry_id: str | None = None

    def to_dict(self) -> dict:
        return {"severity": self.severity, "code": self.code, "entry_id": self.entry_id, "message": self.message}

    def __str__(self) -> str:
        scope = f"[{self.entry_id}] " if self.entry_id else ""
        return f"{self.severity.upper():7s} {self.code:24s} {scope}{self.message}"


def is_cjk(ch: str) -> bool:
    if not ch:
        return False
    o = ord(ch)
    return (
        0x2E80 <= o <= 0x9FFF
        or 0xAC00 <= o <= 0xD7AF
        or 0xF900 <= o <= 0xFAFF
        or 0xFF00 <= o <= 0xFFEF
        or 0x20000 <= o <= 0x2FA1F
    )


class WidthMetric:
    """Character width in columns, characters, or pixels (external glyph metrics)."""

    def __init__(self, mode: str = "columns", metrics: dict[str, int] | None = None):
        if mode not in ("columns", "chars", "pixels"):
            raise ValueError(f"unknown width mode: {mode}")
        self.mode = mode
        self.metrics = metrics or {}
        self.missing: set[str] = set()
        if mode == "pixels" and not self.metrics:
            raise ValueError("pixel width mode requires a metrics mapping")

    def char_width(self, ch: str) -> float:
        if unicodedata.combining(ch):
            return 0
        if self.mode == "chars":
            return 1
        if self.mode == "pixels":
            if ch in self.metrics:
                return self.metrics[ch]
            self.missing.add(ch)
            # Fallback to column width so wrapping still terminates; reported as an error.
            return 2 if unicodedata.east_asian_width(ch) in ("W", "F") else 1
        # columns
        return 2 if unicodedata.east_asian_width(ch) in ("W", "F") else 1

    def text_width(self, text: str) -> float:
        return sum(self.char_width(ch) for ch in text)

    def measure(self) -> Callable[[str], float]:
        return self.char_width

    @classmethod
    def from_metrics_file(cls, path: str | Path) -> "WidthMetric":
        raw = load_json(path)
        if not isinstance(raw, dict):
            raise ValueError("metrics file must be a JSON object mapping characters to numbers")
        metrics: dict[str, int] = {}
        for key, value in raw.items():
            if not isinstance(key, str) or len(key) != 1:
                raise ValueError(f"metrics key must be a single character, got {key!r}")
            if isinstance(value, bool) or not isinstance(value, (int, float)) or value < 0:
                raise ValueError(f"metrics value for {key!r} must be a non-negative number")
            metrics[key] = int(round(value))
        return cls(mode="pixels", metrics=metrics)


# ---------------------------------------------------------------------------
# Control codes, wrapping and text helpers
# ---------------------------------------------------------------------------
def expand_control_codes(codes: Iterable[str]) -> list[str]:
    """Convert schema escape notation ('\\\\n', '\\\\t') to the actual characters."""
    expanded: list[str] = []
    for code in codes:
        if code == "\\n":
            expanded.append("\n")
        elif code == "\\t":
            expanded.append("\t")
        elif code == "\\\\":
            expanded.append("\\")
        else:
            expanded.append(code)
    return expanded


def wrap_line_metric(line: str, max_width: int, char_width: Callable[[str], float]) -> list[tuple[str, bool]]:
    """Greedy word-wrap of one explicit line.

    Returns ``(wrapped_line, overflow)`` tuples. ``overflow`` is True when a single unbreakable
    word (or an over-wide character) had to be split because it exceeds *max_width*.
    Breaks are allowed at spaces, after hyphens, and around CJK characters.
    """
    if max_width <= 0:
        raise ValueError("max_width must be positive")
    results: list[tuple[str, bool]] = []
    remaining = line
    if remaining == "":
        return [("", False)]
    guard = 0
    while remaining:
        guard += 1
        if guard > 100000:
            raise ValueError("word-wrap did not converge")
        width = 0.0
        fit = 0
        last_break: int | None = None
        n = len(remaining)
        broke = False
        for i in range(n):
            ch = remaining[i]
            w = char_width(ch)
            if width + w > max_width:
                broke = True
                break
            width += w
            fit = i + 1
            nxt = remaining[i + 1] if i + 1 < n else ""
            if ch == " ":
                if i > 0:
                    last_break = i + 1        # next line starts after the space
            elif ch in "-\u2010" and nxt and not nxt.isspace():
                last_break = i + 1            # keep hyphen on the current line
            elif is_cjk(ch) and nxt:
                last_break = i + 1
            elif nxt and is_cjk(nxt):
                last_break = i + 1
        if not broke:
            results.append((remaining.rstrip(), False))
            break
        if fit == 0:
            # A single character is wider than max_width (or max_width is exhausted at the start).
            results.append((remaining[:1], True))
            remaining = remaining[1:].lstrip(" ")
            continue
        if fit < n and remaining[fit] == " ":
            # The overflow happens exactly at a space: the whole fitting prefix is a full line.
            chunk = remaining[:fit].rstrip()
            rest = remaining[fit:].lstrip(" ")
            results.append((chunk, False))
            remaining = rest
            continue
        if last_break is not None and 0 < last_break <= fit:
            # Overflow cuts through a word: fall back to the last legal break (space/hyphen/CJK).
            chunk = remaining[:last_break].rstrip()
            rest = remaining[last_break:].lstrip(" ")
            if chunk:
                results.append((chunk, False))
                remaining = rest
                continue
        # No legal break inside the fitting prefix: an unbreakable word is too wide.
        results.append((remaining[:fit], True))
        remaining = remaining[fit:].lstrip(" ")
    return results


def wrap_text_metric(text: str, max_width: int, char_width: Callable[[str], float]) -> tuple[list[tuple[str, bool]], int]:
    """Wrap all paragraphs of *text*. Returns (lines, overflow_count)."""
    lines: list[tuple[str, bool]] = []
    for paragraph in text.split("\n"):
        lines.extend(wrap_line_metric(paragraph, max_width, char_width))
    return lines, sum(1 for _, overflow in lines if overflow)


def strip_markup(text: str) -> str:
    """Remove placeholders/markup tokens for prose lints (diacritics)."""
    return MARKUP_RE.sub(" ", PLACEHOLDER_RE.sub(" ", text))


def diacritic_hints(text: str) -> list[tuple[str, str]]:
    """Return (found_word, suggested_word) for common unaccented pt-BR words."""
    prose = strip_markup(text)
    found: dict[str, str] = {}
    for match in re.finditer(r"[A-Za-zÀ-ÿ]+", prose):
        word = match.group(0)
        key = word.lower()
        if key in UNACCENTED_HINTS and key not in found:
            suggestion = UNACCENTED_HINTS[key]
            if word.isupper() and len(word) > 1:
                suggestion = suggestion.upper()
            elif word[:1].isupper():
                suggestion = suggestion[:1].upper() + suggestion[1:]
            found[key] = suggestion
    return [(k, v) for k, v in found.items()]


def _contains(text: str, needle: str, case_sensitive: bool) -> bool:
    if not needle:
        return False
    if case_sensitive:
        return needle in text
    return needle.casefold() in text.casefold()


def _is_int(value: Any) -> bool:
    return isinstance(value, int) and not isinstance(value, bool)


# ---------------------------------------------------------------------------
# Glossary validation
# ---------------------------------------------------------------------------
def validate_glossary(glossary: Any) -> tuple[list[Issue], list[dict]]:
    """Validate glossary structure/terms. Returns (issues, normalized_terms)."""
    issues: list[Issue] = []
    terms_out: list[dict] = []
    if not isinstance(glossary, dict):
        issues.append(Issue("error", "glossary.type", "glossary must be a JSON object"))
        return issues, terms_out
    if glossary.get("schema") != GLOSSARY_SCHEMA:
        issues.append(Issue("error", "glossary.schema", f"schema must be {GLOSSARY_SCHEMA!r}"))
    terms = glossary.get("terms")
    if not isinstance(terms, list):
        issues.append(Issue("error", "glossary.terms", "'terms' must be an array"))
        return issues, terms_out
    seen: set[str] = set()
    for index, term in enumerate(terms):
        label = f"glossary[{index}]"
        if not isinstance(term, dict):
            issues.append(Issue("error", "glossary.term.type", f"{label}: term must be an object", label))
            continue
        tid = term.get("id")
        if not isinstance(tid, str) or not TERM_ID_RE.match(tid):
            issues.append(Issue("error", "glossary.id", f"{label}: id must match {TERM_ID_RE.pattern}", label))
            tid = str(tid or label)
        elif tid in seen:
            issues.append(Issue("error", "glossary.id.duplicate", f"duplicate term id {tid!r}", tid))
        else:
            seen.add(tid)
        category = term.get("category")
        if category not in CATEGORIES:
            issues.append(Issue("error", "glossary.category", f"category must be one of {CATEGORIES}", tid))
        rule = term.get("rule")
        if rule not in RULES:
            issues.append(Issue("error", "glossary.rule", f"rule must be one of {RULES}", tid))
        status = term.get("status")
        if status not in GLOSSARY_STATUSES:
            issues.append(Issue("error", "glossary.status", f"status must be one of {GLOSSARY_STATUSES}", tid))
        term_en = term.get("term_en")
        if term_en is not None and (not isinstance(term_en, str) or not term_en.strip()):
            issues.append(Issue("error", "glossary.term_en", "term_en must be a non-empty string or null", tid))
            term_en = None
        original_jp = term.get("original_jp")
        if original_jp is not None and not isinstance(original_jp, str):
            issues.append(Issue("error", "glossary.original_jp", "original_jp must be a string or null", tid))
        preferred = term.get("preferred_pt_br")
        if not isinstance(preferred, str) or not preferred.strip():
            issues.append(Issue("error", "glossary.preferred_pt_br", "preferred_pt_br must be a non-empty string", tid))
            preferred = ""
        else:
            if preferred != preferred.strip():
                issues.append(Issue("error", "glossary.preferred_pt_br.whitespace", "preferred_pt_br has leading/trailing whitespace", tid))
            if unicodedata.normalize("NFC", preferred) != preferred:
                issues.append(Issue("error", "glossary.preferred_pt_br.nfc", "preferred_pt_br must be Unicode NFC (precomposed diacritics)", tid))
            if any(unicodedata.combining(ch) for ch in preferred):
                issues.append(Issue("error", "glossary.preferred_pt_br.combining", "preferred_pt_br contains combining marks; use precomposed characters", tid))
        forbidden_raw = term.get("forbidden_pt_br", [])
        forbidden: list[str] = []
        if not isinstance(forbidden_raw, list) or any(not isinstance(f, str) or not f.strip() for f in forbidden_raw):
            issues.append(Issue("error", "glossary.forbidden_pt_br", "forbidden_pt_br must be an array of non-empty strings", tid))
        else:
            forbidden = list(forbidden_raw)
            if preferred and preferred in forbidden:
                issues.append(Issue("error", "glossary.forbidden_pt_br.preferred", "preferred_pt_br must not also be listed as forbidden", tid))
        case_sensitive = term.get("case_sensitive", True)
        if not isinstance(case_sensitive, bool):
            issues.append(Issue("error", "glossary.case_sensitive", "case_sensitive must be a boolean", tid))
            case_sensitive = True
        diacritics_required = term.get("diacritics_required", True)
        if not isinstance(diacritics_required, bool):
            issues.append(Issue("error", "glossary.diacritics_required", "diacritics_required must be a boolean", tid))
            diacritics_required = True
        if rule in RULES and preferred:
            terms_out.append(
                {
                    "id": tid,
                    "term_en": term_en,
                    "category": category,
                    "rule": rule,
                    "preferred_pt_br": preferred,
                    "forbidden_pt_br": forbidden,
                    "case_sensitive": case_sensitive,
                    "diacritics_required": diacritics_required,
                }
            )
    return issues, terms_out


# ---------------------------------------------------------------------------
# String table validation
# ---------------------------------------------------------------------------
def validate_string_table(
    table: Any,
    terms: list[dict] | None = None,
    *,
    width_metric: WidthMetric | None = None,
    check_diacritics: bool = True,
) -> tuple[list[Issue], dict]:
    """Validate a parsed string-table object.

    *terms* is the normalized list from :func:`validate_glossary`.
    Returns (issues, stats). Errors/warnings are Issue objects in stable order.
    """
    metric = width_metric or WidthMetric("columns")
    issues: list[Issue] = []
    entries_raw: list[Any] = []

    if not isinstance(table, dict):
        issues.append(Issue("error", "table.type", "string table must be a JSON object"))
        return issues, compute_stats([])
    if table.get("schema") != STRING_SCHEMA:
        issues.append(Issue("error", "table.schema", f"schema must be {STRING_SCHEMA!r}"))
    locale = table.get("locale")
    if locale is not None and (not isinstance(locale, str) or not locale.strip()):
        issues.append(Issue("error", "table.locale", "locale must be a non-empty string"))
    entries = table.get("entries")
    if not isinstance(entries, list):
        issues.append(Issue("error", "table.entries", "'entries' must be an array"))
        entries = []
    entries_raw = entries
    glossary_terms = terms or []
    seen_ids: set[str] = set()

    for index, entry in enumerate(entries_raw):
        label = f"entries[{index}]"
        if not isinstance(entry, dict):
            issues.append(Issue("error", "entry.type", f"{label}: entry must be an object", label))
            continue
        raw_id = entry.get("id")
        eid = raw_id if isinstance(raw_id, str) and raw_id else label

        def err(code: str, message: str) -> None:
            issues.append(Issue("error", code, message, eid))

        def warn(code: str, message: str) -> None:
            issues.append(Issue("warning", code, message, eid))

        # Required fields
        for field_name in REQUIRED_FIELDS:
            if field_name not in entry:
                err("schema.required", f"missing required field {field_name!r}")
        if "id" not in entry:
            pass
        elif not isinstance(raw_id, str) or not ID_RE.match(raw_id):
            err("id.format", f"id must match {ID_RE.pattern}")
        elif raw_id in seen_ids:
            err("id.duplicate", f"duplicate id {raw_id!r}")
        else:
            seen_ids.add(raw_id)

        context = entry.get("context")
        if not isinstance(context, str) or not context.strip():
            err("context.invalid", "context must be a non-empty string")
        speaker = entry.get("speaker")
        if speaker is not None and not isinstance(speaker, str):
            err("speaker.invalid", "speaker must be a string or null")
        texts: dict[str, str | None] = {}
        for key in ("original_jp", "ref_en", "target_pt_br"):
            value = entry.get(key)
            if value is not None and not isinstance(value, str):
                err(f"{key}.invalid", f"{key} must be a string or null")
                value = None
            texts[key] = value
        original_jp = texts["original_jp"]
        ref_en = texts["ref_en"]
        target = texts["target_pt_br"]

        max_width = entry.get("max_width")
        if max_width is not None and (not _is_int(max_width) or max_width <= 0):
            err("max_width.invalid", "max_width must be a positive integer or null")
            max_width = None
        max_lines = entry.get("max_lines")
        if max_lines is not None and (not _is_int(max_lines) or max_lines <= 0):
            err("max_lines.invalid", "max_lines must be a positive integer or null")
            max_lines = None
        control_codes = entry.get("control_codes")
        if not isinstance(control_codes, list) or any(not isinstance(c, str) or not c.strip() for c in control_codes):
            err("control_codes.invalid", "control_codes must be an array of non-empty strings")
            control_codes = []
        status = entry.get("status")
        if status not in STATUSES:
            err("status.invalid", f"status must be one of {STATUSES}")
        preserve_linebreaks = entry.get("preserve_linebreaks", False)
        if not isinstance(preserve_linebreaks, bool):
            err("preserve_linebreaks.invalid", "preserve_linebreaks must be a boolean")
            preserve_linebreaks = False
        notes = entry.get("notes", "")
        if notes is not None and not isinstance(notes, str):
            err("notes.invalid", "notes must be a string")
            notes = ""

        has_target = isinstance(target, str) and target.strip() != ""
        if status in ("draft", "reviewed", "approved") and not has_target:
            err("status.target_required", f"status {status!r} requires a non-empty target_pt_br")
        if status == "todo" and has_target:
            warn("status.todo_has_target", "status is 'todo' but target_pt_br is filled (move to 'draft'?)")
        if status == "skip" and not has_target and not (notes or "").strip():
            warn("status.skip_no_notes", "status is 'skip' without target or notes explaining why")

        if has_target and target is not None:
            # 1. Encoding: NFC and mojibake heuristics
            if unicodedata.normalize("NFC", target) != target:
                err("encoding.nfc", "target_pt_br is not Unicode NFC (use precomposed diacritics)")
            mojibake = MOJIBAKE_RE.search(target)
            if mojibake:
                err("encoding.mojibake", f"suspected mojibake sequence {mojibake.group(0)!r} in target_pt_br")

            source = original_jp if original_jp is not None else ref_en
            declared = [c for c in expand_control_codes(control_codes)]
            declared_set = set(declared)

            # 2. Placeholders
            src_ph = Counter(PLACEHOLDER_RE.findall(source)) if source is not None else Counter()
            tgt_ph = Counter(PLACEHOLDER_RE.findall(target))
            if source is None:
                if tgt_ph:
                    warn("placeholder.no_source", f"target contains placeholders {sorted(tgt_ph)} but no source text is available")
            else:
                for token in sorted(set(src_ph) | set(tgt_ph)):
                    if src_ph[token] != tgt_ph[token]:
                        err(
                            "placeholder.mismatch",
                            f"placeholder {token!r}: source has {src_ph[token]}, target has {tgt_ph[token]}",
                        )
            if original_jp is not None and ref_en is not None:
                jp_ph = Counter(PLACEHOLDER_RE.findall(original_jp))
                en_ph = Counter(PLACEHOLDER_RE.findall(ref_en))
                if jp_ph != en_ph:
                    warn(
                        "placeholder.ref_mismatch",
                        f"original_jp placeholders {dict(jp_ph)} differ from ref_en placeholders {dict(en_ph)}",
                    )

            # 3. Declared control codes
            for token in dict.fromkeys(declared):
                if token in ("\n", "\t"):
                    if source is not None and token in source and token not in target:
                        # Keep the escape label outside the f-string so this
                        # module also parses on Python 3.10 (Ubuntu 22.04 CI).
                        label = "\\\\n" if token == chr(10) else "\\\\t"
                        err("control.missing", f"control code {label!r} present in source is missing from target")
                    continue
                src_count = source.count(token) if source is not None else 0
                tgt_count = target.count(token)
                if src_count > 0 and tgt_count != src_count:
                    err("control.count", f"control code {token!r}: source has {src_count}, target has {tgt_count}")
                elif src_count == 0 and tgt_count > 0:
                    err("control.extra", f"control code {token!r} appears in target but not in source")
                elif src_count == 0 and tgt_count == 0:
                    warn("control.unused", f"control code {token!r} is declared but used in neither source nor target")

            # 4. Markup-like tokens that are not declared
            src_markup = set(MARKUP_RE.findall(source)) if source is not None else set()
            tgt_markup = set(MARKUP_RE.findall(target))
            for token in sorted(src_markup | tgt_markup):
                if token in declared_set:
                    continue
                if token in tgt_markup and token not in src_markup:
                    err("control.unknown", f"markup/control token {token!r} in target is not declared in control_codes and not present in source")
                else:
                    warn("control.undeclared", f"markup token {token!r} is not listed in control_codes")

            # 5. Line-break declaration & preservation
            if ("\n" in target or (source is not None and "\n" in source)) and "\n" not in declared_set:
                warn("control.newline_undeclared", "line breaks are used; add \"\\\\n\" to control_codes")
            if ("\t" in target or (source is not None and "\t" in source)) and "\t" not in declared_set:
                warn("control.tab_undeclared", "tabs are used; add \"\\\\t\" to control_codes")
            if preserve_linebreaks and source is not None:
                if source.count("\n") != target.count("\n"):
                    err("linebreak.preserve", f"preserve_linebreaks is true but line breaks differ (source {source.count(chr(10))}, target {target.count(chr(10))})")

            # 6. Whitespace and blank lines
            explicit_lines = target.split("\n")
            for line_no, line in enumerate(explicit_lines, start=1):
                if line.strip() == "":
                    err("whitespace.blank_line", f"target_pt_br line {line_no} is empty")
                elif line != line.strip():
                    err("whitespace.edge", f"target_pt_br line {line_no} has leading or trailing whitespace")

            # 7. Word-wrap, width and line count
            if max_width is not None:
                total_lines = 0
                overflow_found = False
                for line in explicit_lines:
                    if line.strip() == "":
                        continue
                    wrapped, overflow_count = wrap_text_metric(line, max_width, metric.char_width)
                    total_lines += len(wrapped)
                    if overflow_count > 0:
                        overflow_found = True
                        for wline, overflow in wrapped:
                            if overflow:
                                err(
                                    "layout.word_too_wide",
                                    f"unbreakable text exceeds max_width={max_width}: {wline[:40]!r}",
                                )
                if max_lines is not None and total_lines > max_lines:
                    err(
                        "layout.overflow_lines",
                        f"text wraps to {total_lines} line(s), exceeding max_lines={max_lines} (max_width={max_width})",
                    )

            # 8. Diacritics lint (warnings only)
            if check_diacritics:
                for found, suggestion in diacritic_hints(target):
                    warn("diacritics.hint", f"'{found}' looks unaccented (suggested: '{suggestion}')")

            # 9. Glossary compliance
            for term in glossary_terms:
                term_en = term.get("term_en")
                preferred = term.get("preferred_pt_br", "")
                if not term_en or not preferred:
                    continue
                cs = bool(term.get("case_sensitive", True))
                if ref_en is None or not _contains(ref_en, term_en, cs):
                    continue
                rule = term.get("rule")
                if rule == "keep":
                    if not _contains(target, preferred, True):
                        err("glossary.keep", f"term {term.get('id')!r}: target must keep {preferred!r} (source term {term_en!r})")
                elif rule == "translate":
                    if not _contains(target, preferred, True):
                        err("glossary.translate", f"term {term.get('id')!r}: target must use preferred pt-BR {preferred!r} for {term_en!r}")
                forbidden = list(term.get("forbidden_pt_br", []))
                if rule == "translate" and term_en and term_en != preferred and term_en not in forbidden:
                    forbidden.append(term_en)
                for bad in forbidden:
                    if _contains(target, bad, cs):
                        err("glossary.forbidden", f"term {term.get('id')!r}: target contains forbidden form {bad!r}")

    if metric.mode == "pixels" and metric.missing:
        chars = "".join(sorted(metric.missing))
        issues.append(Issue("error", "metrics.missing", f"no glyph metric for character(s): {chars!r}"))

    stats = compute_stats(entries_raw)
    stats["issues"] = {
        "error": sum(1 for i in issues if i.severity == "error"),
        "warning": sum(1 for i in issues if i.severity == "warning"),
    }
    return issues, stats


# ---------------------------------------------------------------------------
# Progress statistics
# ---------------------------------------------------------------------------
def compute_stats(entries: Iterable[Any]) -> dict:
    entries = list(entries)
    by_status = {s: 0 for s in STATUSES}
    by_context: dict[str, dict] = {}
    with_target = 0
    with_original = 0
    with_ref = 0
    for entry in entries:
        if not isinstance(entry, dict):
            continue
        status = entry.get("status")
        if status in by_status:
            by_status[status] += 1
        context = entry.get("context")
        group = context.split("/", 1)[0].strip() if isinstance(context, str) and context.strip() else "(none)"
        bucket = by_context.setdefault(
            group,
            {"total": 0, **{s: 0 for s in STATUSES}},
        )
        bucket["total"] += 1
        if status in by_status:
            bucket[status] += 1
        if isinstance(entry.get("target_pt_br"), str) and entry["target_pt_br"].strip():
            with_target += 1
        if isinstance(entry.get("original_jp"), str) and entry["original_jp"].strip():
            with_original += 1
        if isinstance(entry.get("ref_en"), str) and entry["ref_en"].strip():
            with_ref += 1
    total = len(entries)
    translated = by_status["draft"] + by_status["reviewed"] + by_status["approved"] + by_status["skip"]
    complete = by_status["reviewed"] + by_status["approved"] + by_status["skip"]

    def pct(n: int) -> float:
        return round(100.0 * n / total, 1) if total else 0.0

    return {
        "total_entries": total,
        "by_status": by_status,
        "by_context": dict(sorted(by_context.items())),
        "translated": translated,
        "complete": complete,
        "translation_pct": pct(translated),
        "completion_pct": pct(complete),
        "with_target": with_target,
        "with_original_jp": with_original,
        "with_ref_en": with_ref,
    }


def load_table(path: str | Path) -> Any:
    return load_json(path)


def load_glossary(path: str | Path) -> Any:
    return load_json(path)
