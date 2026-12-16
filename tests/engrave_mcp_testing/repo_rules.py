"""Static checks enforcing host C++, Python test-boundary, and doc-link invariants."""

from __future__ import annotations

import ast
import re
from collections.abc import Iterator
from pathlib import Path

CPP_SOURCE_EXTENSIONS = frozenset({".h", ".hh", ".hpp", ".hxx", ".c", ".cc", ".cpp", ".cxx", ".cppm", ".ixx", ".ccm"})
CPP_HEADER_EXTENSIONS = frozenset({".h", ".hh", ".hpp", ".hxx"})
CPP_MODULE_INTERFACE_EXTENSIONS = frozenset({".cppm", ".ixx", ".ccm"})

BANNED_STD_IDENTIFIERS = (
    "array",
    "atomic",
    "chrono",
    "condition_variable",
    "deque",
    "expected",
    "filesystem",
    "format",
    "forward_list",
    "fprintf",
    "from_chars",
    "function",
    "getenv",
    "jthread",
    "list",
    "lower_bound",
    "map",
    "multimap",
    "multiset",
    "mutex",
    "numeric_limits",
    "optional",
    "pair",
    "printf",
    "recursive_mutex",
    "set",
    "shared_mutex",
    "shared_ptr",
    "snprintf",
    "sort",
    "span",
    "sprintf",
    "stable_sort",
    "string",
    "string_view",
    "thread",
    "to_chars",
    "tuple",
    "u16string",
    "u32string",
    "unique_ptr",
    "unordered_map",
    "unordered_set",
    "upper_bound",
    "variant",
    "vector",
    "weak_ptr",
    "wstring",
)

_VIRTUAL_RE = re.compile(r"\bvirtual\b")
_RTTI_RE = re.compile(r"\b(dynamic_cast|typeid)\b")
_CONST_CAST_RE = re.compile(r"\bconst_cast\b")
_RAW_NEW_RE = re.compile(r"\bnew\b")
# Allow deleted member declarations (`= delete`), including across comments/newlines.
_RAW_DELETE_RE = re.compile(r"(=\s*)?\bdelete\b")
# Lambda specifiers can be followed by a body, trailing return type, or more specifiers.
_MUTABLE_MEMBER_RE = re.compile(r"\bmutable\b(?!\s*(?:\{|->|\[\[|(?:noexcept|constexpr|consteval|requires)\b))")
_ENUM_CLASS_RE = re.compile(r"\benum\s+class\b")
_CLASS_DECL_RE = re.compile(r"(?<!\benum\s)\bclass\s+[A-Za-z_]\w*\b")
_TYPEDEF_RE = re.compile(r"\btypedef\b")
_NULL_MACRO_RE = re.compile(r"\bNULL\b")
_QT_LEGACY_RE = re.compile(r"\b(?:Q[A-Z][a-z]\w*|qreal|qAbs|qFloor|qRound|qFuzzy\w*)\b")
_LEGACY_UINT_RE = re.compile(r"\b(?:uint|uchar|ulong|ushort)\b")
_VOID_CAST_RE = re.compile(r"\(\s*void\s*\)\s*(?:[A-Za-z_(&*!~+-]|::)")
_AUTO_SPACESHIP_RE = re.compile(r"\bauto\s+operator\s*<=>\s*\([^)]*\)(?:\s*(?:const|noexcept))*\s*=\s*default\b")
_BANNED_STD_RE = re.compile(r"\bstd::(" + "|".join(BANNED_STD_IDENTIFIERS) + r")\b")
_BANNED_MODULE_IMPORT_RE = re.compile(
    r'^\s*(?:export\s+)?import\s+(?:std(?:\.compat)?\s*;|<[^>]+>\s*;|"[^"]+"\s*;)',
    re.MULTILINE,
)
_DIRECTIVE_QUOTED_PREFIX_RE = re.compile(r"^\s*(?:#\s*include|(?:export\s+)?import)\s+$")
_PRAGMA_ONCE_RE = re.compile(r"^\s*#\s*pragma\s+once\b", re.MULTILINE)
_IFNDEF_RE = re.compile(r"^\s*#\s*ifndef\s+([A-Za-z_]\w*)\b")
_DEFINE_RE = re.compile(r"^\s*#\s*define\s+([A-Za-z_]\w*)\b")
_TEMPLATE_HEAD_RE = re.compile(r"\btemplate\s*<")
_MD_LINK_RE = re.compile(r"(?<!!)\[[^\]]+\]\(([^)\s]+)(?:\s+\"[^\"]*\")?\)")
_MD_INLINE_CODE_RE = re.compile(r"`[^`]*`")
_MD_CODE_SPAN_RE = re.compile(r"`([^`]*)`")
_ANON_NAMESPACE_RE = re.compile(r"\bnamespace\s*\{")
_DOC_PATH_RE = re.compile(r"^[A-Za-z0-9_.-]+(?:/[A-Za-z0-9_.-]+)+$")

# Backticked doc text with a slash is checked as a path only with these suffixes; other such text
# is usually a module name, a URL fragment, or a glob.
DOC_SOURCE_PATH_SUFFIXES = (".h", ".hpp", ".cpp", ".cppm", ".py", ".json", ".bzl", ".toml")


def strip_cpp_comments_and_strings(text: str, *, preserve_directive_quotes: bool = False) -> str:
    """Replace C++ comments and string/char literals with spaces while preserving line numbers.

    When preserve_directive_quotes is True, single-line header-name quotes immediately following
    ``#include`` or ``[export] import`` on a line are retained verbatim so directive scanners can
    still catch quoted includes and quoted header-unit imports while ignoring comments and raw
    or ordinary string literals.
    """
    out: list[str] = []
    line_start_idx = 0
    i = 0
    n = len(text)
    while i < n:
        ch = text[i]
        nxt = text[i + 1] if i + 1 < n else ""

        if ch == "/" and nxt == "/":
            i += 2
            while i < n and text[i] != "\n":
                i += 1
            continue

        if ch == "/" and nxt == "*":
            out.append("  ")
            i += 2
            while i < n:
                if text[i] == "*" and i + 1 < n and text[i + 1] == "/":
                    out.append("  ")
                    i += 2
                    break
                if text[i] == "\n":
                    out.append("\n")
                    line_start_idx = len(out)
                else:
                    out.append(" ")
                i += 1
            continue

        # Raw string literal: optional prefix (u8/u/U/L) followed by R"delim(...)delim"
        raw_start = None
        if ch == "R" and nxt == '"':
            raw_start = i + 2
        elif ch in ("u", "U", "L"):
            if text[i : i + 3] in ('uR"', 'UR"', 'LR"'):
                raw_start = i + 3
            elif text[i : i + 4] == 'u8R"':
                raw_start = i + 4
        if raw_start is not None:
            paren = text.find("(", raw_start)
            if paren != -1 and "\n" not in text[raw_start:paren] and paren - raw_start <= 16:
                delim = text[raw_start:paren]
                end_seq = f'){delim}"'
                end_idx = text.find(end_seq, paren + 1)
                if end_idx != -1:
                    end_pos = end_idx + len(end_seq)
                    for c in text[i:end_pos]:
                        if c == "\n":
                            out.append("\n")
                            line_start_idx = len(out)
                        else:
                            out.append(" ")
                    i = end_pos
                    continue

        if ch == '"':
            keep_quotes = preserve_directive_quotes and bool(
                _DIRECTIVE_QUOTED_PREFIX_RE.match("".join(out[line_start_idx:]))
            )
            out.append('"' if keep_quotes else " ")
            i += 1
            while i < n:
                c = text[i]
                if not keep_quotes and c == "\\" and i + 1 < n:
                    if text[i + 1] == "\n":
                        out.append("\n")
                        line_start_idx = len(out)
                    else:
                        out.append(" ")
                    i += 2
                    continue
                if c == "\n":
                    out.append("\n")
                    line_start_idx = len(out)
                    i += 1
                    if keep_quotes:
                        break
                    continue
                out.append(c if keep_quotes else " ")
                i += 1
                if c == '"':
                    break
            continue

        if ch == "'":
            # Digit separators in numeric literals (e.g. 1'000'000) are not char literals.
            prev = text[i - 1] if i > 0 else ""
            if prev.isalnum() or prev == "_":
                out.append(ch)
                i += 1
                continue
            out.append(" ")
            i += 1
            while i < n:
                c = text[i]
                if c == "\\" and i + 1 < n:
                    out.append(" ")
                    i += 2
                    continue
                if c == "\n":
                    out.append("\n")
                    line_start_idx = len(out)
                else:
                    out.append(" ")
                i += 1
                if c == "'":
                    break
            continue

        out.append(ch)
        if ch == "\n":
            line_start_idx = len(out)
        i += 1
    return "".join(out)


def strip_cpp_comments_for_directives(text: str) -> str:
    """Strip C++ comments and non-directive strings while preserving #include/import quoted header names."""
    return strip_cpp_comments_and_strings(text, preserve_directive_quotes=True)


def _blank_template_param_lists(stripped: str) -> str:
    """Replace template<...> parameter lists with spaces (preserving newlines) so `template <class T>` is ignored."""
    chars = list(stripped)
    pos = 0
    n = len(chars)
    while True:
        match = _TEMPLATE_HEAD_RE.search(stripped, pos)
        if not match:
            break
        i = match.end()
        depth = 1
        while i < n and depth > 0:
            c = stripped[i]
            if c == "<":
                depth += 1
            elif c == ">":
                depth -= 1
            if chars[i] != "\n":
                chars[i] = " "
            i += 1
        pos = i
    return "".join(chars)


def _line_number(text: str, offset: int) -> int:
    return text.count("\n", 0, offset) + 1


def audit_cpp_tree(native_root: Path, extra_header_dirs: tuple[Path, ...] = ()) -> list[str]:
    """Check host C++ sources and headers for enforceable style/architecture rules."""
    errors: list[str] = []
    sources: list[Path] = []
    if native_root.is_dir():
        sources.extend(sorted(p for p in native_root.rglob("*") if p.suffix in CPP_SOURCE_EXTENSIONS))
    for hdr_dir in extra_header_dirs:
        if hdr_dir.is_dir():
            sources.extend(sorted(p for p in hdr_dir.rglob("*") if p.suffix in CPP_HEADER_EXTENSIONS))

    for source in sources:
        text = source.read_text(encoding="utf-8")
        stripped = strip_cpp_comments_and_strings(text)
        is_header = source.suffix in CPP_HEADER_EXTENSIONS
        is_module_interface = source.suffix in CPP_MODULE_INTERFACE_EXTENSIONS

        if is_header:
            if not _PRAGMA_ONCE_RE.search(stripped):
                errors.append(f"{source}:1: header must use #pragma once")
            non_empty = [(idx, line) for idx, line in enumerate(stripped.splitlines(), 1) if line.strip()][:10]
            for pos_idx, (lineno, line) in enumerate(non_empty):
                m_ifndef = _IFNDEF_RE.match(line)
                if m_ifndef and pos_idx + 1 < len(non_empty):
                    m_define = _DEFINE_RE.match(non_empty[pos_idx + 1][1])
                    if m_define and m_define.group(1) == m_ifndef.group(1):
                        errors.append(
                            f"{source}:{lineno}: use #pragma once instead of #ifndef {m_ifndef.group(1)} include guard"
                        )
                        break
        elif is_module_interface:
            for match in _PRAGMA_ONCE_RE.finditer(stripped):
                lineno = _line_number(stripped, match.start())
                errors.append(f"{source}:{lineno}: module interface must not use #pragma once")
            for match in _ANON_NAMESPACE_RE.finditer(stripped):
                lineno = _line_number(stripped, match.start())
                errors.append(
                    f"{source}:{lineno}: anonymous namespace in a module interface is a TU-local exposure hazard "
                    "(move it to a .cpp or name the namespace)"
                )

        for match in _VIRTUAL_RE.finditer(stripped):
            lineno = _line_number(stripped, match.start())
            errors.append(f"{source}:{lineno}: forbidden 'virtual' keyword (use structs, typed pools, or loia::Dyn)")

        for match in _RTTI_RE.finditer(stripped):
            lineno = _line_number(stripped, match.start())
            errors.append(f"{source}:{lineno}: forbidden '{match.group(0)}' (RTTI is disabled via -fno-rtti)")

        for match in _CONST_CAST_RE.finditer(stripped):
            lineno = _line_number(stripped, match.start())
            errors.append(f"{source}:{lineno}: forbidden 'const_cast'")

        for match in _RAW_NEW_RE.finditer(stripped):
            lineno = _line_number(stripped, match.start())
            errors.append(f"{source}:{lineno}: forbidden raw 'new' (use loia::Box or value ownership)")

        for match in _RAW_DELETE_RE.finditer(stripped):
            if match.group(1):
                continue
            lineno = _line_number(stripped, match.start())
            errors.append(f"{source}:{lineno}: forbidden raw 'delete' (use RAII or loia::Box)")

        for match in _MUTABLE_MEMBER_RE.finditer(stripped):
            lineno = _line_number(stripped, match.start())
            errors.append(f"{source}:{lineno}: forbidden 'mutable' data member")

        no_templates = _blank_template_param_lists(stripped)
        for match in _ENUM_CLASS_RE.finditer(no_templates):
            lineno = _line_number(no_templates, match.start())
            errors.append(f"{source}:{lineno}: use 'enum struct' instead of 'enum class'")

        for match in _CLASS_DECL_RE.finditer(no_templates):
            lineno = _line_number(no_templates, match.start())
            errors.append(f"{source}:{lineno}: use 'struct' instead of '{match.group(0)}' for custom types")

        if source.suffix != ".c":
            for match in _TYPEDEF_RE.finditer(stripped):
                lineno = _line_number(stripped, match.start())
                errors.append(f"{source}:{lineno}: use 'using' alias instead of 'typedef'")

            for match in _LEGACY_UINT_RE.finditer(stripped):
                lineno = _line_number(stripped, match.start())
                errors.append(
                    f"{source}:{lineno}: forbidden legacy primitive alias '{match.group(0)}' (use loia::u8/u16/u32/u64)"
                )

        for match in _NULL_MACRO_RE.finditer(stripped):
            lineno = _line_number(stripped, match.start())
            errors.append(f"{source}:{lineno}: use 'nullptr' instead of 'NULL'")

        for match in _QT_LEGACY_RE.finditer(stripped):
            lineno = _line_number(stripped, match.start())
            errors.append(f"{source}:{lineno}: forbidden Qt legacy identifier '{match.group(0)}'")

        for match in _VOID_CAST_RE.finditer(stripped):
            lineno = _line_number(stripped, match.start())
            errors.append(f"{source}:{lineno}: use 'loia::ignore = expr;' instead of C-style '(void)' cast")

        for match in _AUTO_SPACESHIP_RE.finditer(stripped):
            lineno = _line_number(stripped, match.start())
            errors.append(
                f"{source}:{lineno}: spell explicit ordering category and noexcept instead of 'auto operator<=> = default'"
            )

        for match in _BANNED_STD_RE.finditer(stripped):
            lineno = _line_number(stripped, match.start())
            errors.append(f"{source}:{lineno}: forbidden '{match.group(0)}' (use @loia equivalent)")

        directive_stripped = strip_cpp_comments_for_directives(text) if "import" in text else stripped
        for match in _BANNED_MODULE_IMPORT_RE.finditer(directive_stripped):
            lineno = _line_number(directive_stripped, match.start())
            errors.append(f"{source}:{lineno}: forbidden '{match.group(0).strip()}' (no std/header-unit imports)")

    return errors


def audit_python_test_boundaries(integration_dir: Path) -> list[str]:
    """Ensure tests/integration has no __init__.py and never imports sibling test_* scripts."""
    errors: list[str] = []
    if not integration_dir.is_dir():
        return errors

    for init_file in sorted(integration_dir.rglob("__init__.py")):
        errors.append(f"{init_file}: integration test directories must not contain __init__.py")

    for script in sorted(integration_dir.glob("*.py")):
        tree = ast.parse(script.read_text(encoding="utf-8"), filename=str(script))
        for node in ast.walk(tree):
            if isinstance(node, ast.Import):
                for alias in node.names:
                    top = alias.name.split(".")[0]
                    if top.startswith("test_"):
                        errors.append(
                            f"{script}:{node.lineno}: integration test must not import '{alias.name}' "
                            "(move shared helpers to engrave_mcp_testing)"
                        )
            elif isinstance(node, ast.ImportFrom):
                mod = node.module or ""
                if mod.split(".")[0].startswith("test_"):
                    errors.append(
                        f"{script}:{node.lineno}: integration test must not import from '{mod}' "
                        "(move shared helpers to engrave_mcp_testing)"
                    )
                for alias in node.names:
                    if node.level > 0 and alias.name.startswith("test_"):
                        errors.append(
                            f"{script}:{node.lineno}: integration test must not import '{alias.name}' "
                            "(move shared helpers to engrave_mcp_testing)"
                        )

    return errors


def _markdown_prose_lines(md_path: Path) -> Iterator[tuple[int, str]]:
    """Yield (line number, line) for markdown lines outside fenced code blocks."""
    in_fence = False
    fence_char = ""
    for lineno, raw_line in enumerate(md_path.read_text(encoding="utf-8").splitlines(), 1):
        stripped = raw_line.lstrip()
        if stripped.startswith(("```", "~~~")):
            if not in_fence:
                in_fence = True
                fence_char = stripped[0]
            elif stripped[0] == fence_char:
                in_fence = False
            continue
        if not in_fence:
            yield lineno, raw_line


def audit_markdown_links(repo_root: Path, md_files: list[Path]) -> list[str]:
    """Verify relative links in tracked markdown documents resolve to existing files."""
    errors: list[str] = []
    root_resolved = repo_root.resolve()
    for md_path in sorted(md_files):
        if not md_path.is_file():
            continue
        for lineno, raw_line in _markdown_prose_lines(md_path):
            line = _MD_INLINE_CODE_RE.sub("", raw_line)
            for match in _MD_LINK_RE.finditer(line):
                target = match.group(1)
                if target.startswith(("http://", "https://", "mailto:", "#")):
                    continue
                target_path = target.split("#", 1)[0]
                if not target_path or "do_not_commit/" in target_path:
                    continue
                resolved = (md_path.parent / target_path).resolve()
                if not resolved.exists():
                    errors.append(f"{md_path}:{lineno}: broken markdown link '{target}'")
                elif not resolved.is_relative_to(root_resolved):
                    errors.append(f"{md_path}:{lineno}: markdown link escapes repository '{target}'")
    return errors


def audit_doc_source_paths(repo_root: Path, md_files: list[Path]) -> list[str]:
    """Verify backticked repo-relative source/build paths in markdown name existing files.

    A path resolves against the repository root first and the document's directory second, so
    both `scripts/bbuild.py` and a sibling `../scripts/lint.py` written from docs/ are accepted.
    """
    errors: list[str] = []
    root_resolved = repo_root.resolve()
    for md_path in sorted(md_files):
        if not md_path.is_file():
            continue
        for lineno, line in _markdown_prose_lines(md_path):
            for match in _MD_CODE_SPAN_RE.finditer(line):
                token = match.group(1).strip()
                if "/" not in token or not token.endswith(DOC_SOURCE_PATH_SUFFIXES):
                    continue
                candidate = token.removeprefix("./")
                if not _DOC_PATH_RE.match(candidate) and not candidate.startswith("../"):
                    continue
                if (root_resolved / candidate).exists() or (md_path.parent / candidate).resolve().exists():
                    continue
                errors.append(f"{md_path}:{lineno}: documented path '{token}' does not exist")
    return errors


def tracked_markdown(repo_root: Path) -> list[Path]:
    """Top-level and docs/ markdown, minus the gitignored local agent notes and do_not_commit/."""
    md_files = [p for p in sorted(repo_root.glob("*.md")) if p.name != "AGENTS.local.md"]
    docs_dir = repo_root / "docs"
    if docs_dir.is_dir():
        md_files.extend(p for p in sorted(docs_dir.rglob("*.md")) if "do_not_commit" not in p.parts)
    return md_files


def audit_repo(repo_root: Path, *, doc_paths: bool = False) -> list[str]:
    """Run all static host repository rule checks; doc_paths adds the backticked source-path audit."""
    errors: list[str] = []
    errors.extend(audit_cpp_tree(repo_root / "engrave_mcp"))
    errors.extend(audit_python_test_boundaries(repo_root / "tests/integration"))
    md_files = tracked_markdown(repo_root)
    errors.extend(audit_markdown_links(repo_root, md_files))
    if doc_paths:
        errors.extend(audit_doc_source_paths(repo_root, md_files))
    return errors
