#!/usr/bin/env python3
"""Finish the built site before it is published.

- Search matches names and titles only. Quartz puts the full text of every page in
  static/contentIndex.json. That was 23 MB here, and the search box indexed it on every page load and
  rescanned it on every keystroke, so the page froze. Now each page keeps its title, and its text
  becomes its path, followed by the same path without its first folder, without its first two, and so
  on: the search matches from the start of a word, so these let it find lsm, lsm.md and leveldb/lsm.
  custom.scss shows only the first one, the full path.
- Every page loads static/live.js. The address ends in a hash of the file, so that a browser never runs
  an old copy from its cache with new pages.

Usage: python3 site/finish.py <built site>
"""
import hashlib
import json
import os
import re
import sys

SITE = sys.argv[1]


def read(path):
    with open(path, encoding='utf-8') as f:
        return f.read()


def write(path, text):
    with open(path, 'w', encoding='utf-8') as f:
        f.write(text)


index_file = os.path.join(SITE, 'static', 'contentIndex.json')
before = os.path.getsize(index_file)
index = json.loads(read(index_file))
for page in index.values():
    parts = page['filePath'].split('/')
    page['content'] = ' '.join('/'.join(parts[i:]) for i in range(len(parts)))
write(index_file, json.dumps(index, ensure_ascii=False, separators=(',', ':')))
print(f'search index: {len(index)} pages, {before / 1e6:.1f} MB -> {os.path.getsize(index_file) / 1e6:.2f} MB')

base = re.search(r'data-basepath="([^"]*)"', read(os.path.join(SITE, 'index.html'))).group(1)
version = hashlib.sha256(read(os.path.join(SITE, 'static', 'live.js')).encode()).hexdigest()[:8]
# data-persist: moving to another page replaces the rest of the head, but this script is already running
tag = f'<script src="{base}/static/live.js?v={version}" defer data-persist></script></head>'
count = 0
for folder, _, names in os.walk(SITE):
    for name in names:
        if name.endswith('.html'):
            path = os.path.join(folder, name)
            page = read(path)
            if '</head>' in page:
                write(path, page.replace('</head>', tag, 1))
                count += 1
print(f'live.js: added to {count} pages')
