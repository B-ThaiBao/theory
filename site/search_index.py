#!/usr/bin/env python3
"""Make the site's search match names and titles only. Runs on the built site, before it is published.

Quartz puts the full text of every page in static/contentIndex.json. That was 23 MB here, and the
search box indexed it on every page load and rescanned it on every keystroke, so the page froze.
Now each page keeps its title, and its text becomes its path, followed by the same path without its
first folder, without its first two, and so on: the search matches from the start of a word, so
these let it find lsm, lsm.md and leveldb/lsm. custom.scss shows only the first one, the full path.

Usage: python3 site/search_index.py <built site>
"""
import json
import os
import sys

index_file = os.path.join(sys.argv[1], 'static', 'contentIndex.json')
with open(index_file, encoding='utf-8') as f:
    index = json.load(f)
before = os.path.getsize(index_file)
for page in index.values():
    parts = page['filePath'].split('/')
    page['content'] = ' '.join('/'.join(parts[i:]) for i in range(len(parts)))
with open(index_file, 'w', encoding='utf-8') as f:
    json.dump(index, f, ensure_ascii=False, separators=(',', ':'))
print(f'search index: {len(index)} pages, {before / 1e6:.1f} MB -> {os.path.getsize(index_file) / 1e6:.2f} MB')
