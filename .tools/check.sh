#!/usr/bin/env bash
# check.sh <note.md>   -- run before considering a note finished
F="$1"
KATEX="${KATEX:-$(dirname "$0")/katex.min.js}"
MATH=$(mktemp)
trap 'rm -f "$MATH"' EXIT

python3 - "$F" > "$MATH" <<'EOF'
import re, json, sys, collections, os
f = sys.argv[1]; src = open(f, encoding='utf-8').read(); lines = src.split('\n')
blocks = []; cur = None
for i, l in enumerate(lines, 1):
    if l.startswith('```'):
        if cur is None: cur = [i, l[3:].strip() or 'text', []]
        else: blocks.append(cur); cur = None
    elif cur is not None: cur[2].append(l)

RISK = lambda t: {c for c in t if 0x1E00 <= ord(c) <= 0x1EFF
                  or ord(c) in (0x102,0x103,0x110,0x111,0x1A0,0x1A1,0x1AF,0x1B0)
                  or 0x2500 <= ord(c) <= 0x257F or ord(c) == 0x2016}
GLYPH = lambda c: '①' <= c <= '⑳'
SUP = set('⁰¹²³⁴⁵⁶⁷⁸⁹⁻')
E = sys.stderr

txt  = [st for st, lang, _ in blocks if lang not in ('bash','cpp','c','sh','python','mermaid')]
font = [st for st, lang, b in blocks if lang != 'mermaid' and RISK('\n'.join(b))]
glyph = [i for i, l in enumerate(lines, 1)
         if any(GLYPH(c) or c in SUP for c in l) and not l.startswith('|')]
sep = re.compile(r'^\|[\s:|-]+\|$')
low = re.compile(r'^\|\s*[a-zà-ÿăđơư]')
hdr = [i for i, l in enumerate(lines) if sep.match(l.strip())]

print(f"  khoi 'text' con sot        : {txt or 'OK'}", file=E)
print(f"  ky tu loi font trong code  : {font or 'OK'}", file=E)
print(f"  so khoanh/superscript      : {glyph or 'OK'}", file=E)
print(f"  tieu de bang viet thuong   : {[i for i in hdr if low.match(lines[i-1])] or 'OK'}", file=E)
HRULE = re.compile(r'^ {0,3}([-*_])(?:[ \t]*\1){2,}[ \t]*$')   # ---, ***, ___ (.rules section 7)
hrule, inc = [], False
for i, l in enumerate(lines, 1):
    if l.lstrip().startswith('```'):
        inc = not inc
    elif not inc and (HRULE.match(l) or re.search(r'<hr\b', l, re.I)):
        hrule.append(i)
print(f"  duong ke ngang (---, <hr>) : {hrule or 'OK'}", file=E)
DASH = ('—', '–')   # em-dash, en-dash: use plain '-' instead
print(f"  em/en-dash                 : {[i for i,l in enumerate(lines,1) if any(d in l for d in DASH)] or 'OK'}", file=E)
print(f"  khoi code                  : {dict(collections.Counter(l or 'text' for _,l,_ in blocks))}", file=E)

# prose quality (.rules section 1.3): words per sentence, sentences over 40 words, odd wording; prose words are reported only
prose = []; inc = inm = False
for i, l in enumerate(lines, 1):
    if l.startswith('```'): inc = not inc; continue
    if l.strip() == '$$': inm = not inm; continue
    if inc or inm or not l.strip() or l.startswith(('#', '|')) or l.lstrip().startswith('<'): continue
    prose.append((i, re.sub(r'^\s*(?:[-*>]\s*)+(?:\d+\.\s*)?|^\s*\d+\.\s*', '', l)))
nw = sum(len(t.split()) for _, t in prose)
sents = [(i, s) for i, t in prose for s in re.split(r'(?<=[.!?])\s+', t) if s.strip()]
avg = round(sum(len(s.split()) for _, s in sents) / max(1, len(sents)), 1)
longs = sorted({i for i, s in sents if len(s.split()) > 40})
ODD = ['nhả', 'trao tay', 'chen ngang', 'đóng mãi', 'mở thật', 'đứng hình']
odd = {w: v for w in ODD if (v := [i for i, t in prose if re.search(r'(?<!\w)' + w + r'(?!\w)', t.lower())])}
print(f"  van xuoi, so tu            : {nw} (chi de tham khao)", file=E)
print(f"  tu moi cau (<= 18)         : {avg if avg > 18 else f'OK ({avg})'}", file=E)
print(f"  cau qua 40 tu (<= 5)       : {longs if len(longs) > 5 else f'OK ({len(longs)})'}", file=E)
print(f"  tu ngu la                  : {odd or 'OK'}", file=E)
gl = [i for i, l in enumerate(lines, 1) if re.match(r'^\s*Thuật ngữ dùng trong', l) or re.match(r'^\|\s*Tiếng Việt\s*\|\s*Tiếng Anh', l)]
print(f"  bang thuat ngu rieng       : {gl or 'OK'}", file=E)

# personal machine info (.rules section 1.4): user name, home path, "this machine"
user = os.environ.get('USER', '')
PERS = ['trên máy này', 'máy bạn', 'máy của mình', 'máy của tôi'] + ([user] if user else [])
pers = [i for i, l in enumerate(lines, 1) if any(re.search(r'(?<!\w)' + re.escape(p) + r'(?!\w)', l, re.I) for p in PERS)]
print(f"  thong tin may ca nhan      : {pers or 'OK'}", file=E)

# figures (.rules section 5): no mermaid; every SVG is well-formed and self-contained
import xml.etree.ElementTree as ET
merm = [st for st, lang, _ in blocks if lang == 'mermaid']
print(f"  khoi mermaid (doi sang SVG): {merm or 'OK'}", file=E)
bad_svg = []
for m in re.finditer(r'(?:\]\(|src=")([^)"\s]+\.svg)', src):
    p = os.path.join(os.path.dirname(f), m.group(1))
    if not os.path.exists(p):
        continue
    svg = open(p, encoding='utf-8').read()
    try:
        ET.fromstring(svg.encode('utf-8'))
    except ET.ParseError as e:
        bad_svg.append(f"{m.group(1)}: {e}")
        continue
    if re.search(r'<script|<foreignObject|href="(?:https?:)?//|url\((?:https?:)?//|@import', svg):
        bad_svg.append(f"{m.group(1)}: script or external resource")
print(f"  hinh svg                   : {bad_svg or 'OK'}", file=E)
left = [i for i, l in enumerate(lines, 1) if re.match(r'\s*!\[[^\]]*\]\(', l)]
print(f"  hinh chua can giua         : {left or 'OK'}", file=E)
# tables (.rules section 6): centered in <div align="center">, every column states its alignment
tab_mid, tab_col, inc, indiv, intab = [], [], False, False, False
for i, l in enumerate(lines, 1):
    s = l.strip()
    if l.startswith('```'):
        inc = not inc
        continue
    if inc:
        continue
    if s == '<div align="center">':
        indiv = True
    elif s == '</div>':
        indiv = False
    if s.startswith('|'):
        if not intab and not indiv:
            tab_mid.append(i)
        intab = True
        if sep.match(s) and any(not (c.strip().startswith(':') or c.strip().endswith(':')) for c in s.strip('|').split('|')):
            tab_col.append(i)
    else:
        intab = False
print(f"  bang chua can giua         : {tab_mid or 'OK'}", file=E)
print(f"  cot chua ghi can le        : {tab_col or 'OK'}", file=E)
# the note ends with "Nguồn tham khảo" (.rules section 7): no "Đọc tiếp" or other trailing section
heads, inc = [], False
for i, l in enumerate(lines, 1):
    if l.startswith('```'):
        inc = not inc
        continue
    if not inc and re.match(r'##\s', l):
        heads.append((i, l))
ref = [k for k, (_, l) in enumerate(heads) if 'Nguồn tham khảo' in l]
tail = [i for i, _ in heads[ref[-1] + 1:]] if ref else []
tail += [i for i, l in heads if 'Đọc tiếp' in l and i not in tail]
print(f"  muc sau Nguon tham khao    : {sorted(tail) or 'OK'}", file=E)
# note and section titles (.rules section 1.5): no questions, no colon or dash taglines
QWORDS = ['là gì', 'thế nào', 'vì sao', 'tại sao', 'khi nào', 'làm sao', 'ra sao', 'bao nhiêu', 'có nên']
bad_titles, inc = [], False
for i, l in enumerate(lines, 1):
    if l.startswith('```'):
        inc = not inc
        continue
    m = None if inc else re.match(r'(#{1,3}) (.*)', l)
    if not m:
        continue
    t = re.sub(r'^[0-9.]+\s', '', re.sub(r'`[^`]*`', '', m.group(2)))
    if re.search(r'[?:]|—|–| - ', t) or any(q in t.lower() for q in QWORDS):
        bad_titles.append(i)
print(f"  ten note, ten muc          : {bad_titles or 'OK'}", file=E)

nb = re.sub(r'(?ms)^```.*?^```', '', src)
o = [{"k":"d","t":m.group(1)} for m in re.finditer(r'(?ms)^\$\$$\n(.*?)^\$\$$', nb)]
r = re.sub(r'(?ms)^\$\$$\n.*?^\$\$$', '', nb)
o += [{"k":"i","t":m.group(1)} for m in re.finditer(r'(?<!\$)\$([^\$\n]+)\$(?!\$)', r)]
print(json.dumps(o, ensure_ascii=False))
EOF

[ -n "$KATEX" ] && node -e "
const fs=require('fs'), vm=require('vm');
const c={module:{exports:{}},exports:{},console}; c.window=c; c.self=c; c.globalThis=c;
vm.createContext(c); vm.runInContext(fs.readFileSync('$KATEX','utf8'), c);
const kx = c.katex || c.module.exports.default || c.module.exports;
const it = JSON.parse(fs.readFileSync('$MATH','utf8'));
let bad = 0;
for (const x of it) {
  try { kx.renderToString(x.t, {displayMode: x.k==='d', throwOnError: true}); }
  catch (e) {
    if (/\\\\underbrace|\\\\overbrace|\\\\ldots|\\\\blacksquare/.test(x.t)) continue;  // needs KaTeX >= 0.10
    bad++; console.log('  KATEX FAIL: ' + x.t.replace(/\n/g,' ').slice(0,60));
  }
}
console.log('  cong thuc KaTeX            : ' + it.length + ', loi: ' + (bad || 'OK'));
"

# links: relative paths exist, and every #anchor matches a heading (GitHub slug)
python3 - "$F" <<'EOF'
import os, re, sys, unicodedata
from urllib.parse import unquote
f = sys.argv[1]; base = os.path.dirname(os.path.abspath(f))

def strip_code(src):
    out, inc = [], False
    for l in src.split('\n'):
        if l.startswith('```'):
            inc = not inc
            continue
        if not inc:
            out.append(re.sub(r'`[^`]*`', '', l))
    return out

def slugs(path):
    seen, out, inc = {}, set(), False
    for l in open(path, encoding='utf-8'):
        if l.startswith('```'):
            inc = not inc
            continue
        m = None if inc else re.match(r'#{1,6} (.*)', l.rstrip('\n'))
        if not m:
            continue
        t = re.sub(r'\[([^\]]*)\]\([^)]*\)', r'\1', m.group(1))
        t = re.sub(r'[^\w\- ]', '', unicodedata.normalize('NFC', t).strip().lower()).replace(' ', '-')
        n = seen.get(t, 0); seen[t] = n + 1
        out.add(t if n == 0 else f'{t}-{n}')
    return out

targets = set()
for l in strip_code(open(f, encoding='utf-8').read()):
    targets.update(re.findall(r'\]\(([^)\s]+)\)', l))
    targets.update(re.findall(r'src="([^"]+)"', l))
for t in sorted(targets):
    if re.match(r'[a-z]+:', t):
        continue
    path, _, anchor = t.partition('#')
    p = os.path.normpath(os.path.join(base, unquote(path))) if path else os.path.abspath(f)
    if not os.path.exists(p):
        print(f'  DANGLING LINK: {t}')
    elif anchor and p.endswith('.md') and unicodedata.normalize('NFC', unquote(anchor)).lower() not in slugs(p):
        print(f'  DANGLING ANCHOR: {t}')
EOF
