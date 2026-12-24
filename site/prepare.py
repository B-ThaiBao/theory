#!/usr/bin/env python3
"""Turn the notes into Quartz input, in place: run it on a fresh checkout (CI does), never on a working copy.

- Each note's first "# Title" line becomes its frontmatter title, so the page does not show the title twice.
- Links to files that are not pages (code, scripts, example data) point to GitHub at the built commit,
  so line anchors such as #L42 keep working. Files of a submodule link to its own repository.
- site/index.md becomes the home page, followed by a list of the topic folders.

Usage: python3 site/prepare.py <repo root>
"""
import json
import os
import re
import subprocess
import sys
from urllib.parse import quote, unquote

ROOT = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else '.')
SKIP_DIRS = {'.git', '.github', '.drafts', 'site', 'node_modules', 'code'}
PAGE_EXT = {'.md', '.svg', '.png', '.jpg', '.jpeg', '.gif', '.webp'}
LABELS = {
    'database': 'Cơ sở dữ liệu', 'devops': 'DevOps', 'ds': 'Cấu trúc dữ liệu', 'feature': 'Tính năng',
    'filesystem': 'Hệ thống file', 'fsm': 'Máy trạng thái (FSM)', 'languages': 'Ngôn ngữ lập trình',
    'memory': 'Bộ nhớ', 'multithread': 'Đa luồng', 'network': 'Mạng', 'os': 'Hệ điều hành',
    'security': 'Bảo mật',
}
LINK = re.compile(r'(\]\()([^)\s]+)(\))')


def git(*args):
    return subprocess.run(['git', '-C', ROOT, *args], capture_output=True, text=True, check=True).stdout.strip()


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
    url = next((base + rel[len(sub) + 1:] for sub, base in SUBMODULES.items() if rel.startswith(sub + '/')), None)
    if url is None:
        full = os.path.join(ROOT, rel)
        if not os.path.exists(full):
            return m.group(0)
        if os.path.isdir(full) and any(f.endswith('.md') for f in os.listdir(full)):
            return m.group(0)  # a folder of notes: Quartz shows it as a folder page
        kind = 'tree' if os.path.isdir(full) else 'blob'
        url = f'https://github.com/{REPO}/{kind}/{SHA}/{quote(rel)}'
    return m.group(1) + url + ('#' + frag if frag else '') + m.group(3)


def prepare_note(path):
    note_dir = os.path.relpath(os.path.dirname(path), ROOT)
    with open(path, encoding='utf-8') as f:
        lines = f.read().split('\n')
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


notes = []
for dirpath, dirnames, filenames in os.walk(ROOT):
    dirnames[:] = [d for d in dirnames if d not in SKIP_DIRS and not d.startswith('.')]
    notes += [os.path.join(dirpath, f) for f in filenames if f.endswith('.md')]
for note in notes:
    prepare_note(note)

topics = sorted(
    d for d in os.listdir(ROOT)
    if os.path.isdir(os.path.join(ROOT, d)) and not d.startswith('.') and d not in SKIP_DIRS
    and any(f.endswith('.md') for _, _, files in os.walk(os.path.join(ROOT, d)) for f in files)
)
with open(os.path.join(ROOT, 'site', 'index.md'), encoding='utf-8') as f:
    home = f.read().rstrip('\n')
home += '\n\n## Chủ đề\n\n' + '\n'.join(f'- [{LABELS.get(t, t)}]({t}/)' for t in topics) + '\n'
with open(os.path.join(ROOT, 'index.md'), 'w', encoding='utf-8') as f:
    f.write(home)
print(f'prepared {len(notes)} notes and {len(topics)} topics')
