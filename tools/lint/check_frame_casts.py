"""ref4 t03 frame-cast lint: sim code turns data-driven seconds into frame counts only through alamo/core/frames.hpp.

    python tools/lint/check_frame_casts.py [--root DIR]
    python tools/lint/check_frame_casts.py --selftest

A plain static_cast of "seconds x frames per second" to an integer is undefined behaviour when the float is negative,
huge or NaN, and MSVC and clang really give different frame counts there (9632d392 / a2b08a39 split the aol_space mod
golden on clang). engine/core/include/alamo/core/frames.hpp has one function per rounding form the original uses
(frames_trunc, frames_round, frames_ceil) with the x86 range behaviour, the same result as the plain cast in range.

Rule: a conversion to an integer - static_cast<T>(...), a C-style (T)(...) or functional T(...) cast with T one of
int8..int64_t, uint*_t, int, unsigned, long, short, size_t, or a bare std::lround / std::llround(...) - is a finding when
its argument holds seconds x frames per second, unless that sits inside frames_trunc / frames_round / frames_ceil /
trunc_i32. "Seconds x FPS" is either
  a product with a frames-per-second factor (the literal 30.0 / 30.0f / 30.0F, or a name containing fps, FPS,
  FramesPerSecond or TicksPerSecond) that is floating point: a float literal, static_cast<float|double>,
  std::round / lround / ceil / floor / trunc, or a factor named like seconds (sec, time, delay, duration, interval,
  recharge, wait, cooldown); or
  a float / double / auto local initialised from such a product (float / double: FPS x anything) and named in a
  conversion within the next 40 lines (the two-step form: `const float d = secs * fps; ... static_cast<int32_t>(d)`).
A line ending in the comment `// frame-cast-ok: <reason>` is skipped (an integer product the rule misreads; give the
reason). Not seen: a product with the integer literal 30 (`secs * 30`), which reads the same as integer frame math.
Scanned: the frame_casts scope of tools/lint/sim_scope.py (tests/simulation_paths.txt and its `#lint frame_casts`
lines; engine/core, the helpers' home, is left out). Comments and string literals are ignored. A file may keep the
findings tools/lint/sim_scope_baseline.txt gives it (`frame_casts` lines, #801). Exit 1 on another finding, else 0.
"""
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import repo_cache  # noqa: E402
import sim_scope  # noqa: E402  (the one scope list: tests/simulation_paths.txt)

INT_T = r'(?:std::)?(?:u?int(?:8|16|32|64)_t|unsigned(?:\s+int)?|int|long(?:\s+long)?|short|size_t)'
CAST = re.compile(r'static_cast\s*<\s*' + INT_T + r'\s*>\s*\(|(?<![\w>)\]])\(\s*' + INT_T + r'\s*\)\s*\(|'
                  r'(?<![\w:<.>])(?:std::)?u?int(?:8|16|32|64)_t\s*\(|\bstd::l?lround\s*\(')
_CAST_SCAN = re.compile(
    r'static_cast\s*<\s*' + INT_T + r'\s*>\s*\('
    r'|\(\s*' + INT_T + r'\s*\)\s*\('
    r'|(?:std::)?u?int(?:8|16|32|64)_t\s*\('
    r'|std::l?lround\s*\('
)
_CSTYLE_BAD_PREV = frozenset('>)]')
_FUNC_BAD_PREV = frozenset(':<.>')
FPS_NAME = re.compile(r'\b\w*(?:fps|Fps|FPS|FramesPerSecond|TicksPerSecond)\w*\b')
FPS = re.compile(r'(?<![\w.])30\.0*[fF]?(?![\w.])|' + FPS_NAME.pattern)
FLOATY = re.compile(r'(?<![\w.])\d+\.\d*(?:[eE][-+]?\d+)?[fF]?(?![\w.])|static_cast\s*<\s*(?:float|double)\s*>|'
                    r'\bstd::(?:round|lround|llround|ceil|floor|trunc)\b|'
                    r'\b\w*(?:sec|Sec|SEC|time|Time|delay|Delay|duration|Duration|interval|Interval|recharge|Recharge|'
                    r'wait|Wait|cooldown|Cooldown)\w*\b')
DECL = re.compile(r'(?:const\s+)?(float|double|auto)\s+(\w+)\s*=\s*([^;{}]*);')
REACH = 40
HELPER = re.compile(r'\b(?:frames_trunc|frames_round|frames_ceil|trunc_i32)\s*\(')
OK_MARK = '// frame-cast-ok:'


_STRIP_RE = re.compile(
    r'//[^\n]*|/\*[\s\S]*?(?:\*/|\Z)|"(?:\\[\s\S]|[^"\\\n])*(?:"|(?=\n|\Z))|\'(?:\\[\s\S]|[^\'\\\n])*(?:\'|(?=\n|\Z))'
)
_NON_NL = re.compile(r'[^\n]+')


def _blank_spaces(m):
    return ' ' * len(m.group(0))


def _strip_repl(m):
    s = m.group(0)
    c = s[0]
    if c == '/':
        if len(s) >= 2 and s[1] == '/':
            return ' ' * len(s)
        return _NON_NL.sub(_blank_spaces, s)
    if len(s) >= 2 and s[-1] == c:
        return c + _NON_NL.sub(_blank_spaces, s[1:-1]) + c
    return c + _NON_NL.sub(_blank_spaces, s[1:])


def strip_code(text):
    """Comments and string / char literals blanked (newlines kept, so offsets and line numbers stay)."""
    if 'R"' not in text and "'" not in text:
        return _STRIP_RE.sub(_strip_repl, text)
    out = []
    pos, n = 0, len(text)
    while True:
        m = _STRIP_RE.search(text, pos)
        if m is None:
            out.append(text[pos:])
            return ''.join(out)
        ms = m.start()
        c = text[ms]
        if c == '"' and ms > 0 and text[ms - 1] == 'R' and (ms == 1 or not (text[ms - 2].isalnum() or text[ms - 2] == '_') or text[ms - 2] in 'uUL'):
            k = text.find('(', ms + 1)
            delim = text[ms + 1:k] if k >= 0 else ''
            end = text.find(')' + delim + '"', k + 1) if k >= 0 else -1
            j = n if end < 0 else end + len(delim) + 2
            out.append(text[pos:ms])
            out.append(_NON_NL.sub(_blank_spaces, text[ms:j]))
            pos = j
            continue
        if c == "'" and ms > 0 and text[ms - 1].isdigit():
            out.append(text[pos:ms + 1])
            pos = ms + 1
            continue
        out.append(text[pos:ms])
        out.append(_strip_repl(m))
        pos = m.end()


def balanced(text, open_at):
    """Index just past the ')' matching the '(' at open_at (len(text) when unbalanced)."""
    depth = 0
    for k in range(open_at, len(text)):
        if text[k] == '(':
            depth += 1
        elif text[k] == ')':
            depth -= 1
            if depth == 0:
                return k + 1
    return len(text)


def without_helpers(arg):
    """arg with every frames_* / trunc_i32 call (and its argument) removed."""
    while True:
        m = HELPER.search(arg)
        if not m:
            return arg
        end = balanced(arg, m.end() - 1)
        arg = arg[:m.start()] + arg[end:]


def is_seconds_product(expr, floating=False):
    expr = without_helpers(expr)
    # FPS names (kFramesPerSecond) do not count as "named like seconds" themselves.
    return '*' in expr and bool(FPS.search(expr)) and (floating or bool(FLOATY.search(FPS_NAME.sub(' ', expr))))


def findings_in(text):
    """[(line, cast text)] of the conversions the rule flags in one source text."""
    if ('30.' not in text and 'fps' not in text and 'Fps' not in text and 'FPS' not in text
            and 'FramesPerSecond' not in text and 'TicksPerSecond' not in text):
        return []
    code = strip_code(text)
    lines = text.split('\n')
    # The two-step form: float / double / auto locals that hold seconds x FPS, by name and declaration line.
    held = []
    for d in DECL.finditer(code):
        ds = d.start()
        if ds > 0 and (code[ds - 1].isalnum() or code[ds - 1] == '_'):
            continue
        init = d.group(3).strip()
        at = code.count('\n', 0, d.start()) + 1
        if CAST.match(init) or HELPER.match(init) or OK_MARK in lines[at - 1]:
            continue  # already an integer (or explained): its uses are not seconds
        if is_seconds_product(init, floating=d.group(1) != 'auto'):
            held.append((re.compile(r'\b' + d.group(2) + r'\b'), at))
    out = []
    flagged_to = -1
    for m in _CAST_SCAN.finditer(code):
        ms = m.start()
        if ms < flagged_to:
            continue  # inside a conversion already reported
        if ms > 0:
            prev = code[ms - 1]
            c0 = code[ms]
            if c0 == '(':
                if prev == '_' or prev.isalnum() or prev in _CSTYLE_BAD_PREV:
                    continue
            elif code.startswith('static_cast', ms):
                pass
            elif code.startswith('std::l', ms):
                if prev == '_' or prev.isalnum():
                    continue
            else:
                if prev == '_' or prev.isalnum() or prev in _FUNC_BAD_PREV:
                    continue
        end = balanced(code, m.end() - 1)
        arg = without_helpers(code[m.end():end - 1])
        line = code.count('\n', 0, m.start()) + 1
        if not is_seconds_product(arg) and not any(0 <= line - at <= REACH and rx.search(arg) for rx, at in held):
            continue
        last = code.count('\n', 0, end) + 1
        if any(OK_MARK in lines[k - 1] for k in range(line, last + 1)):
            continue
        out.append((line, ' '.join(code[m.start():end].split())))
        flagged_to = end
    return out


def scanned(root):
    yield from sim_scope.files('frame_casts', Path(root))


def check(root):
    """The findings in files above their baseline, and notes for the files below it."""
    found, counts = [], {}
    for p in scanned(root):
        rel = p.relative_to(root).as_posix()
        for line, cast in findings_in(repo_cache.read_text(p, encoding='utf-8', errors='replace')):
            found.append((rel, f'{rel}:{line}: {cast}'))
            counts[rel] = counts.get(rel, 0) + 1
    over, lower = sim_scope.over_baseline('frame_casts', counts)
    return [text for rel, text in found if rel in over], lower


def selftest():
    flagged = [
        'uint32_t a = static_cast<uint32_t>(30.0f * secs);',
        'int b = static_cast<int32_t>(static_cast<float>(kAiFps) * sleep);',
        'auto c = static_cast<int64_t>(static_cast<double>(kFramesPerSecond) *\n    max_wait);',
        'int d = static_cast<int32_t>(std::round(30.0f * cooldown));',
        'uint64_t e = static_cast<uint64_t>(s * 30.0f);',
        'unsigned f = static_cast<unsigned>(delay * static_cast<float>(cfg_.fps) + 0.5f);',
        'int g = static_cast<int>(std::lround(30.0 * static_cast<double>(t)));',
        'const float d = descs_[c.desc].delay_seconds * static_cast<float>(cfg_.fps);\nx = static_cast<int32_t>(d);',
        'const float f = 30.0f * seconds;\nreturn static_cast<int32_t>(std::round(f));',
        'const float fps_t = 30.0f * cfg_.look_ahead;\nint32_t frames = static_cast<int32_t>(fps_t);',
        'int h = static_cast<int32_t>(secs * kAiFps);',
        'uint32_t q = static_cast<uint32_t>(delay * fps_);',
        'int r = static_cast<int>(30.0F * secs);',
        'int s = (int)(30.0f * secs);',
        'auto t = int32_t(30.0f * secs);',
        'long u = std::lround(30.0f * secs);',
        'const double w = kFps * seconds;\nreturn std::lround(w);',
    ]
    clean = [
        'uint32_t a = static_cast<uint32_t>(frames_trunc(30.0f * secs));',
        'int b = frames_trunc(static_cast<float>(kAiFps) * sleep);',
        'uint64_t e = uint64_t{static_cast<uint32_t>(frames_trunc(s * 30.0f))};',
        'uint32_t h = static_cast<uint32_t>(trunc_i32(static_cast<float>(cfg_.fps) * x + 0.5f));',
        'int i = static_cast<int32_t>(n) / (kAiFps * 10);',          # integer arithmetic
        'int64_t j = static_cast<int64_t>(kAiFps) * 30;',              # the cast's argument has no product
        'uint32_t k = static_cast<uint32_t>(frame_count * 30u);',     # integer product
        'float l = static_cast<float>(fps) * 30.0f;',                  # not an integer cast
        'int m = static_cast<int>(x * 30.0f);  // frame-cast-ok: selftest marker',
        '// int n = static_cast<int>(30.0f * secs);',
        'const char* o = "static_cast<int>(30.0f * secs)";',
        'int p = static_cast<int>(130.0f * w);',                       # 130, not 30
        'const float d = secs * 30.0f;\nx = static_cast<int32_t>(frames_trunc(d));',
        'const float d = secs * 30.0f;' + '\n' * 45 + 'x = static_cast<int32_t>(d);',   # out of reach
        'int v = static_cast<int32_t>(count * kAiFps);',               # integer frame math
        'int z = static_cast<int>(n) * 30;',
    ]
    fails = []
    for s in flagged:
        if len(findings_in(s)) != 1:
            fails.append('not flagged: ' + s)
    for s in clean:
        if findings_in(s):
            fails.append('flagged: ' + s)
    two = findings_in('x\ny = static_cast<int>(30.0f * a) + static_cast<int>(b * 30.0f);\n')
    if [ln for ln, _ in two] != [2, 2]:
        fails.append('line numbers / two casts on one line: %r' % two)
    for f in fails:
        print('check_frame_casts selftest: ' + f)
    print('check_frame_casts selftest: ' + ('ok' if not fails else 'FAILED'))
    return 0 if not fails else 1


def main(argv):
    if '--selftest' in argv:
        return selftest()
    root = Path(argv[argv.index('--root') + 1]) if '--root' in argv else Path(__file__).resolve().parents[2]
    bad, lower = check(root)
    for b in bad:
        print(b)
    for note in lower:
        print(f'frame casts: below the baseline, lower it in tools/lint/sim_scope_baseline.txt: {note}')
    print(f'frame casts: {len(bad)} finding(s); use alamo/core/frames.hpp (tools/lint/check_frame_casts.py)' if bad
          else 'frame casts: ok')
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
