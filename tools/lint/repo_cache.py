"""Optional per-process read-only walk and file-text cache for source lints.

Standalone lint runs leave this cache disabled so ad-hoc CLI usage and self-tests
always read fresh disk state. Multi-lint runners such as tools/source_lints.py
call enable(root) inside worker processes so repeated engine/ walks and reads
across lints hit memory instead of disk.

Files outside the configured repository root, and files in its build/ folder, are
never cached: --selftest fixtures change while a lint runs, and dev.cmd points TEMP
at build/tmp/<run>. Standard library only.
"""
from __future__ import annotations

from collections.abc import Iterable
import os
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]

_enabled = False
_root: Path = REPO_ROOT
_root_str: str = str(REPO_ROOT)
_root_str_sep: str = _root_str + os.sep
_root_norm: str = os.path.normcase(_root_str)
_root_norm_sep: str = _root_norm + os.sep
_build_norm_sep: str = _root_norm_sep + "build" + os.sep
_raw_root_norm: str = _root_norm
_raw_root_norm_sep: str = _root_norm_sep
_raw_build_norm_sep: str = _build_norm_sep
_engine_dir: Path = REPO_ROOT / "engine"
_engine_norm: str = os.path.normcase(str(_engine_dir))
_engine_norm_sep: str = _engine_norm + os.sep

# Cached full walk of <root>/engine: tuple of (Path, rel_dir_parts, rel_dir_parts_nc, ext, ext_lower)
_engine_tree: tuple[tuple[Path, tuple[str, ...], tuple[str, ...], str, str], ...] | None = None
_walk_cache: dict[tuple[str, frozenset[str], frozenset[str] | None, bool], tuple[Path, ...]] = {}
_text_cache: dict[tuple[str, str, str], str] = {}

_ENCODING_ALIASES = {
    "utf8": "utf-8",
    "utf_8": "utf-8",
    "utf-8": "utf-8",
    "utf8-sig": "utf-8-sig",
    "utf_8_sig": "utf-8-sig",
    "utf-8-sig": "utf-8-sig",
}


def enable(root: Path | str | None = None) -> None:
    """Enable read-only caching for paths inside `root` (defaults to the repo root)."""
    global _enabled, _root, _root_str, _root_str_sep, _root_norm, _root_norm_sep
    global _build_norm_sep, _raw_root_norm, _raw_root_norm_sep, _raw_build_norm_sep
    global _engine_dir, _engine_norm, _engine_norm_sep
    raw_root = os.path.abspath(os.fspath(root)) if root is not None else str(REPO_ROOT)
    new_root = Path(root).resolve() if root is not None else REPO_ROOT
    raw_norm = os.path.normcase(raw_root)
    if not _enabled or new_root != _root or raw_norm != _raw_root_norm:
        clear()
        _root = new_root
        _root_str = str(_root)
        _root_str_sep = _root_str if _root_str.endswith(os.sep) else _root_str + os.sep
        _root_norm = os.path.normcase(_root_str)
        _root_norm_sep = _root_norm if _root_norm.endswith(os.sep) else _root_norm + os.sep
        _build_norm_sep = _root_norm_sep + "build" + os.sep
        _raw_root_norm = raw_norm
        _raw_root_norm_sep = _raw_root_norm if _raw_root_norm.endswith(os.sep) else _raw_root_norm + os.sep
        _raw_build_norm_sep = _raw_root_norm_sep + "build" + os.sep
        _engine_dir = _root / "engine"
        _engine_norm = os.path.normcase(str(_engine_dir))
        _engine_norm_sep = _engine_norm + os.sep
    _enabled = True


def disable() -> None:
    """Disable caching and release cached entries."""
    global _enabled
    _enabled = False
    clear()


def clear() -> None:
    """Drop all cached directory walks and file texts."""
    global _engine_tree
    _engine_tree = None
    _walk_cache.clear()
    _text_cache.clear()


def is_enabled() -> bool:
    return _enabled


def _norm_encoding(encoding: str) -> str:
    low = encoding.lower()
    return _ENCODING_ALIASES.get(low, low)


def _in_repo(path: Path | str) -> str | None:
    """Return a normalized cache key if caching is enabled and `path` is a source path inside `_root`, else None."""
    if not _enabled:
        return None
    ap = os.path.abspath(os.fspath(path))
    nc = os.path.normcase(ap)
    if nc.startswith(_build_norm_sep) or nc.startswith(_raw_build_norm_sep):
        return None
    if nc == _root_norm or nc.startswith(_root_norm_sep):
        return nc
    if _raw_root_norm != _root_norm and (nc == _raw_root_norm or nc.startswith(_raw_root_norm_sep)):
        # Normalize junctioned worktree paths onto the canonical resolved root key.
        suffix = nc[len(_raw_root_norm):]
        return _root_norm + suffix
    return None


def _ensure_engine_tree() -> tuple[tuple[Path, tuple[str, ...], tuple[str, ...], str, str], ...]:
    global _engine_tree
    if _engine_tree is not None:
        return _engine_tree
    items: list[tuple[Path, tuple[str, ...], tuple[str, ...], str, str]] = []
    engine_str = str(_engine_dir)
    if os.path.isdir(engine_str):
        for dirpath, dirnames, filenames in os.walk(engine_str):
            dirnames.sort()
            rel_dir = os.path.relpath(dirpath, engine_str)
            dir_parts = () if rel_dir == "." else tuple(rel_dir.split(os.sep))
            dir_parts_nc = tuple(os.path.normcase(p) for p in dir_parts)
            base_dir = Path(dirpath)
            for name in sorted(filenames):
                _, ext = os.path.splitext(name)
                items.append((base_dir / name, dir_parts, dir_parts_nc, ext, ext.lower()))
    _engine_tree = tuple(items)
    return _engine_tree


def _walk_pruned(
    base: Path,
    skip: frozenset[str],
    ext_set: frozenset[str] | None,
    case_insensitive_ext: bool,
) -> list[Path]:
    out: list[Path] = []
    for dirpath, dirnames, filenames in os.walk(base):
        if skip:
            dirnames[:] = sorted(d for d in dirnames if d not in skip)
        else:
            dirnames.sort()
        base_dir = Path(dirpath)
        for name in sorted(filenames):
            if ext_set is not None:
                _, ext = os.path.splitext(name)
                if (ext.lower() if case_insensitive_ext else ext) not in ext_set:
                    continue
            out.append(base_dir / name)
    return out


def walk_files(
    root: Path | str,
    sub: str = "",
    skip_dirs: Iterable[str] = (),
    exts: Iterable[str] | None = None,
    *,
    case_insensitive_ext: bool = False,
) -> list[Path]:
    """Return files under `Path(root) / sub` matching `exts`, pruning `skip_dirs` in sorted os.walk order."""
    root_path = Path(root)
    base = root_path / sub if sub else root_path
    skip = frozenset(skip_dirs)
    ext_set: frozenset[str] | None
    if exts is None:
        ext_set = None
    elif case_insensitive_ext:
        ext_set = frozenset(e.lower() for e in exts)
    else:
        ext_set = frozenset(exts)

    base_norm = _in_repo(base)
    if base_norm is None:
        if not base.is_dir():
            return []
        return _walk_pruned(base, skip, ext_set, case_insensitive_ext)

    qkey = (base_norm, skip, ext_set, case_insensitive_ext)
    cached = _walk_cache.get(qkey)
    if cached is not None:
        return list(cached)

    if not base.is_dir():
        _walk_cache[qkey] = ()
        return []

    same_root = str(root_path) == _root_str
    if same_root and (base_norm == _engine_norm or base_norm.startswith(_engine_norm_sep)):
        tree = _ensure_engine_tree()
        if base_norm == _engine_norm:
            res = [
                p
                for p, dir_parts, _, ext, ext_low in tree
                if (not skip or not any(d in skip for d in dir_parts))
                and (ext_set is None or (ext_low if case_insensitive_ext else ext) in ext_set)
            ]
        else:
            sub_rel = os.path.relpath(os.path.abspath(str(base)), str(_engine_dir))
            sub_parts_nc = tuple(os.path.normcase(p) for p in sub_rel.split(os.sep))
            n_sub = len(sub_parts_nc)
            res = [
                p
                for p, dir_parts, dir_parts_nc, ext, ext_low in tree
                if len(dir_parts_nc) >= n_sub
                and dir_parts_nc[:n_sub] == sub_parts_nc
                and (not skip or not any(d in skip for d in dir_parts[n_sub:]))
                and (ext_set is None or (ext_low if case_insensitive_ext else ext) in ext_set)
            ]
    else:
        res = _walk_pruned(base, skip, ext_set, case_insensitive_ext)

    _walk_cache[qkey] = tuple(res)
    return res


def read_text(path: Path | str, encoding: str = "utf-8", errors: str = "replace") -> str:
    """Read a text file, serving source files of the repo from the per-process cache when it is enabled."""
    norm_enc = _norm_encoding(encoding)
    key_path = _in_repo(path)
    if key_path is None:
        with open(path, encoding=norm_enc, errors=errors) as f:
            return f.read()

    tkey = (key_path, norm_enc, errors)
    cached = _text_cache.get(tkey)
    if cached is not None:
        return cached

    if norm_enc == "utf-8-sig":
        utf8_text = _text_cache.get((key_path, "utf-8", "strict"))
        if utf8_text is None and errors != "strict":
            utf8_text = _text_cache.get((key_path, "utf-8", errors))
        if utf8_text is not None:
            text = utf8_text.removeprefix("\ufeff")
            _text_cache[tkey] = text
            return text
        if errors == "replace":
            try:
                with open(path, encoding="utf-8", errors="strict") as f:
                    raw = f.read()
                _text_cache[(key_path, "utf-8", "strict")] = raw
                text = raw.removeprefix("\ufeff")
                _text_cache[tkey] = text
                return text
            except UnicodeDecodeError:
                pass
    elif norm_enc == "utf-8" and errors == "replace":
        strict_text = _text_cache.get((key_path, "utf-8", "strict"))
        if strict_text is not None:
            return strict_text
        try:
            with open(path, encoding="utf-8", errors="strict") as f:
                text = f.read()
            _text_cache[(key_path, "utf-8", "strict")] = text
            return text
        except UnicodeDecodeError:
            pass

    with open(path, encoding=norm_enc, errors=errors) as f:
        text = f.read()
    _text_cache[tkey] = text
    return text
