#!/usr/bin/env python3
"""Turn the notes into Quartz input, in place. It rewrites and deletes files, so it only runs on a CI checkout.

- Each note's first "# Title" line becomes its frontmatter title, so the page does not show the title twice.
- Each text file a note links to (code, scripts, example data) becomes a page at its own address
  (foo.cpp -> foo.cpp/index.md, served at foo.cpp/): highlighted, with line numbers, and the lines a link
  points at (#L42, #L42-L50) highlighted. Folders, binary files and files of a submodule link to GitHub,
  at the built commit.
- Each folder of notes lists what it holds as cards labelled with paths (lsm/lsm.md, tool.md, linux/):
  at the end of its own note (storage/storage.md), or on a new unlisted index.md when it has none.
- index.md (the home page) is built from site/index.md: a hero with counts taken from the notes,
  one card per topic folder, and the notes changed most recently in git.
- Drawings are inlined from site/art/: scene.svg and theta.svg on the home page, and <topic>.svg
  (default.svg when a topic has none) on the topic's card and at the top of its folder's page.

Usage: CI=1 python3 site/prepare.py <repo root>   (needs pygments)
"""
import html
import json
import os
import re
import subprocess
import sys
from urllib.parse import quote, unquote

from pygments import highlight
from pygments.formatters import HtmlFormatter
from pygments.lexers import TextLexer, get_lexer_for_filename
from pygments.util import ClassNotFound

if not os.environ.get('CI'):
    sys.exit('prepare.py rewrites and deletes files in place: run it on a CI checkout (CI=1 for a throwaway copy)')

ROOT = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else '.')
SKIP_DIRS = {'.git', '.github', '.drafts', 'site', 'node_modules', 'code'}
PAGE_EXT = {'.md', '.svg', '.png', '.jpg', '.jpeg', '.gif', '.webp'}
HUES = [222, 262, 160, 28, 340, 192, 46, 292, 130, 6, 238, 80]  # one accent per topic card
LINK = re.compile(r'(\]\()([^)\s]+)(\))')
LINE_FRAG = re.compile(r'^L(\d+)(?:-L?(\d+))?$', re.I)
CODE_PAGES = {}  # repo path of a linked text file -> the fragments links use


def git(*args):
    return subprocess.run(['git', '-C', ROOT, *args], capture_output=True, text=True, check=True).stdout.strip()


def read(path):
    with open(path, encoding='utf-8') as f:
        return f.read()


SHA = os.environ.get('GITHUB_SHA') or git('rev-parse', 'HEAD')
REPO = os.environ.get('GITHUB_REPOSITORY') or re.sub(r'^.*github\.com[:/]|\.git$', '', git('remote', 'get-url', 'origin'))

SUBMODULES = {}
if os.path.exists(os.path.join(ROOT, '.gitmodules')):
    entries = git('config', '-f', '.gitmodules', '--get-regexp', r'\.(path|url)$').splitlines()
    cfg = dict(e.split(' ', 1) for e in entries)
    for key, path in cfg.items():
        if key.endswith('.path'):
            url = re.sub(r'\.git$', '', cfg[key[:-len('.path')] + '.url'])
            commit = git('ls-tree', 'HEAD', path).split()[2]
            SUBMODULES[path] = f'{url}/blob/{commit}/'


def is_text(path):
    with open(path, 'rb') as f:
        data = f.read(2_000_001)
    return len(data) <= 2_000_000 and b'\x00' not in data


def rewrite_link(m, note_dir):
    target = m.group(2)
    if re.match(r'[a-z][a-z0-9+.-]*:', target, re.I) or target.startswith(('#', '/')):
        return m.group(0)
    path, _, frag = target.partition('#')
    if not path or os.path.splitext(path)[1].lower() in PAGE_EXT:
        return m.group(0)
    rel = os.path.normpath(os.path.join(note_dir, unquote(path)))
    if rel.startswith('..'):
        return m.group(0)
    sub = next((s for s in SUBMODULES if rel.startswith(s + '/')), None)
    if sub:
        url = SUBMODULES[sub] + rel[len(sub) + 1:]
    else:
        full = os.path.join(ROOT, rel)
        if not os.path.exists(full):
            return m.group(0)
        if os.path.isdir(full):
            if any(f.endswith('.md') for f in os.listdir(full)):
                return m.group(0)  # a folder of notes: Quartz shows it as a folder page
            url = f'https://github.com/{REPO}/tree/{SHA}/{quote(rel)}'
        elif is_text(full):
            frag = frag.lower()  # ids on the code page are lower case: l42, l42-l50
            CODE_PAGES.setdefault(rel, set()).add(frag)
            url = path + '/index.md'
        else:
            url = f'https://github.com/{REPO}/blob/{SHA}/{quote(rel)}'
    return m.group(1) + url + ('#' + frag if frag else '') + m.group(3)


def prepare_note(path):
    note_dir = os.path.relpath(os.path.dirname(path), ROOT)
    lines = read(path).split('\n')
    has_frontmatter = lines[0].strip() == '---'
    title, out, in_code = None, [], False
    for line in lines:
        if line.lstrip().startswith('```'):
            in_code = not in_code
        elif not in_code:
            if title is None and not has_frontmatter and line.startswith('# '):
                title = line[2:].strip().replace('`', '')
                continue
            line = LINK.sub(lambda m: rewrite_link(m, note_dir), line)
        out.append(line)
    body = '\n'.join(out)
    if title:
        body = f'---\ntitle: {json.dumps(title, ensure_ascii=False)}\n---\n\n' + body.lstrip('\n')
    with open(path, 'w', encoding='utf-8') as f:
        f.write(body)


def write_code_page(rel, frags):
    """foo.cpp -> foo.cpp/index.md: line spans l1..lN and one anchor per linked range.

    The page takes the file's place, so the address stays the file's path. A folder with an
    index.html is the one form GitHub Pages serves without an extension in the link.
    """
    full = os.path.join(ROOT, rel)
    try:
        lexer = get_lexer_for_filename(full, stripnl=False, ensurenl=True)
    except ClassNotFound:
        lexer = TextLexer(stripnl=False, ensurenl=True)
    lines = highlight(read(full), lexer, HtmlFormatter(nowrap=True)).split('\n')
    if lines and lines[-1] == '':
        lines.pop()
    anchors, rules = [], []
    for frag in sorted(f for f in frags if f):
        m = LINE_FRAG.match(frag)
        if not m or not m.group(2):
            continue  # a single line is targeted directly
        first, last = sorted((int(m.group(1)), min(int(m.group(2)), len(lines))))
        anchors.append(f'<span class="cv-range" id="{frag}" style="--n: {first - 1}"></span>')
        ids = ','.join(f'#l{i}' for i in range(first, last + 1))
        rules.append(f'#{frag}:target~:is({ids}){{background:var(--cv-hl)}}')
    code = ''.join(f'<span class="cv-line" id="l{i}">{line}</span>' for i, line in enumerate(lines, 1))
    github = f'https://github.com/{REPO}/blob/{SHA}/{quote(rel)}'
    page = (
        f'---\ntitle: {json.dumps(os.path.basename(rel))}\nunlisted: true\n---\n\n'
        f'<div class="codeview-head"><span class="codeview-path">{html.escape(rel)}</span>'
        f'<span class="codeview-meta">{len(lines)} dòng</span>'
        f'<a class="codeview-github" href="{github}">Xem trên GitHub</a></div>\n\n'
        + (f'<style>{"".join(rules)}</style>\n\n' if rules else '')
        + f'<div class="codeview"><div class="cv-lines">{"".join(anchors)}{code}</div></div>\n'
    )
    os.remove(full)
    os.makedirs(full)
    with open(os.path.join(full, 'index.md'), 'w', encoding='utf-8') as f:
        f.write(page)


notes = []
for dirpath, dirnames, filenames in os.walk(ROOT):
    dirnames[:] = [d for d in dirnames if d not in SKIP_DIRS and not d.startswith('.')]
    notes += [os.path.join(dirpath, f) for f in filenames if f.endswith('.md')]
texts = {}
for note in notes:
    texts[os.path.relpath(note, ROOT)] = read(note)  # before prepare_note, for the counts below
    prepare_note(note)
for rel, frags in CODE_PAGES.items():
    write_code_page(rel, frags)


def title_of(path):
    m = re.search(r'^title: (".*")$', read(path)[:800], re.M)
    return json.loads(m.group(1)) if m else os.path.splitext(os.path.basename(path))[0]


def href_of(path):
    """Site address of a note: a/b/b.md is the page of folder a/b/, a/b/c.md is a/b/c."""
    folder, name = os.path.split(os.path.relpath(path, ROOT))
    stem = os.path.splitext(name)[0]
    return f'{folder}/' if os.path.basename(folder) == stem else f'{folder}/{stem}'


def folder_cards(entries, head, index=False):
    cards = ''.join(
        f'<a class="folder-card{" is-folder" if is_dir else ""}" href="{html.escape(href)}" data-no-popover="true">'
        f'<span class="folder-card-path">{html.escape(label)}</span>'
        f'<span class="folder-card-title">{html.escape(sub)}</span></a>'
        for is_dir, label, sub, href in entries
    )
    return f'<div class="folder-cards{" is-index" if index else ""}"><p class="folder-cards-head">{head}</p><div class="folder-cards-grid">{cards}</div></div>'


note_set = set(notes)
note_dirs = set()
for note in notes:
    d = os.path.dirname(note)
    while d != ROOT:
        note_dirs.add(d)
        d = os.path.dirname(d)
for d in sorted(note_dirs):
    name = os.path.basename(d)
    own = os.path.join(d, name + '.md')
    entries = []
    for child in sorted(os.listdir(d)):
        p = os.path.join(d, child)
        if p in note_dirs:
            child_note = os.path.join(p, child + '.md')
            if child_note in note_set:
                entries.append((True, f'{child}/{child}.md', title_of(child_note), f'{child}/'))
            else:
                count = sum(1 for n in notes if n.startswith(p + os.sep))
                entries.append((True, f'{child}/', f'{count} note', f'{child}/'))
        elif p in note_set and p != own:
            entries.append((False, child, title_of(p), child[:-len('.md')]))
    if not entries:
        continue
    if own in note_set:
        with open(own, 'a', encoding='utf-8') as f:
            f.write('\n\n' + folder_cards(entries, f'Trong thư mục <code>{html.escape(name)}/</code>') + '\n')
    else:
        with open(os.path.join(d, 'index.md'), 'w', encoding='utf-8') as f:
            f.write(f'---\ntitle: {json.dumps(name)}\ndescription: {json.dumps(f"Các note trong thư mục {name}/")}\nunlisted: true\n---\n\n'
                    + folder_cards(entries, f'{len(entries)} mục', index=True) + '\n')

rel_notes = {os.path.relpath(n, ROOT): n for n in notes}
topics = sorted({r.split('/')[0] for r in rel_notes if '/' in r})
stats = [
    (len(notes), 'note'),
    (len(topics), 'chủ đề'),
    (sum(t.count('<summary>Code') for t in texts.values()), 'chương trình đo'),
    (sum(len(re.findall(r'<img [^>]*src="[^"]+\.svg"', t)) for t in texts.values()), 'hình vẽ'),
]


def art(name):
    """A drawing from site/art/ as one line of HTML: a blank line would end the raw HTML block."""
    path = os.path.join(ROOT, 'site', 'art', name + '.svg')
    if not os.path.exists(path):
        path = os.path.join(ROOT, 'site', 'art', 'default.svg')
    return re.sub(r'\s*\n\s*', '', re.sub(r'<!--.*?-->', '', read(path), flags=re.S))


lead = re.sub(r'^---\n.*?\n---\n', '', read(os.path.join(ROOT, 'site', 'index.md')), flags=re.S).strip()
hero = (
    '<div class="home-hero"><div class="hero-text"><p class="home-kicker">Ghi chú kỹ thuật</p>'
    + f'<h1 class="home-title" aria-label="Theory">The{art("theta")}ry</h1>'
    + ''.join(f'<p class="home-lead">{html.escape(p.strip())}</p>' for p in lead.split('\n\n') if p.strip())
    + '<div class="home-actions"><a class="home-button" href="#chu-de" data-no-popover="true">Khám phá chủ đề</a>'
    + f'<a class="home-button ghost" href="https://github.com/{REPO}">GitHub</a></div></div>'
    + art('scene')
    + '<div class="home-stats">'
    + ''.join(f'<div class="home-stat"><span class="num">{n}</span><span class="label">{label}</span></div>'
              for n, label in stats)
    + '</div></div>'
)

cards = []
for i, topic in enumerate(topics):
    look = f'style="--hue: {HUES[i % len(HUES)]}; --i: {i}"'
    members = sorted((r for r in rel_notes if r.startswith(topic + '/')),
                     key=lambda r: (r.count('/'), title_of(rel_notes[r]).lower()))
    samples = ''.join(f'<li>{html.escape(title_of(rel_notes[r]))}</li>' for r in members[:3])
    cards.append(
        f'<a class="topic-card" href="{topic}/" {look} data-no-popover="true">'
        f'<span class="topic-stage">{art(topic)}</span>'
        f'<span class="topic-head"><span class="topic-name">{html.escape(topic)}</span>'
        f'<span class="topic-count">{len(members)} note</span></span>'
        f'<ul class="topic-notes">{samples}</ul></a>'
    )
    page = os.path.join(ROOT, topic, topic + '.md')
    if page not in note_set:
        page = os.path.join(ROOT, topic, 'index.md')
    front, body = re.match(r'(---\n.*?\n---\n)(.*)', read(page), re.S).groups()
    with open(page, 'w', encoding='utf-8') as f:
        f.write(f'{front}\n<div class="topic-stage topic-banner" {look}>{art(topic)}</div>\n{body}')

recent, seen, date = [], set(), ''
for line in git('log', '--format=%x00%cs', '--name-only', '--', '*.md').splitlines():
    if line.startswith('\x00'):
        date = line[1:]
    elif line in rel_notes and line not in seen:
        seen.add(line)
        recent.append((line, date))
        if len(recent) == 8:
            break
recent_items = ''.join(
    f'<li><a href="{href_of(rel_notes[r])}"><span class="recent-title">{html.escape(title_of(rel_notes[r]))}</span>'
    f'<span class="recent-path">{html.escape(os.path.dirname(r))}</span>'
    f'<time datetime="{d}">{d[8:10]}/{d[5:7]}/{d[:4]}</time></a></li>'
    for r, d in recent
)

home = (
    f'---\ntitle: Theory\ndescription: {json.dumps(" ".join(lead.split()))}\n---\n\n' + hero + '\n\n'
    + '<h2 class="home-section" id="chu-de">Chủ đề</h2>\n\n'
    + f'<div class="topic-grid">{"".join(cards)}</div>\n\n'
    + '<h2 class="home-section" id="moi-cap-nhat">Mới cập nhật</h2>\n\n'
    + f'<ul class="recent-list">{recent_items}</ul>\n'
)
with open(os.path.join(ROOT, 'index.md'), 'w', encoding='utf-8') as f:
    f.write(home)
print(f'prepared {len(notes)} notes, {len(topics)} topics and {len(CODE_PAGES)} code pages')
