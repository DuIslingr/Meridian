# SPDX-License-Identifier: GPL-3.0-or-later
"""Settings the code reads and runtime/docs/CONFIG.md does not describe: python tools/settings_list.py [--write]

Checks that runtime/docs/CONFIG_MORE.md lists exactly those, with their default and the file that reads them; --write brings it up to date. To
describe one, give it a row in CONFIG.md. Also fails when CONFIG.md describes a setting nothing reads any more."""
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PLACES = ['runtime/src', 'runtime/include', 'runtime/apps', 'addons', 'examples']
DOC, MORE = 'runtime/docs/CONFIG.md', 'runtime/docs/CONFIG_MORE.md'
READ = re.compile(r'config_get_(\w+)\(\s*"([\w.]+)",\s*"([\w.]+)"')
HEAD = '''# More settings

Made by `tools/settings_list.py`: settings the code reads that [CONFIG.md](CONFIG.md) does not describe yet. Most are switches for finding a fault
or for measuring; the comment beside the code that reads one says what it does. They work like all others: `[section] key = value`, or the
environment variable `NXRT_<SECTION>_<KEY>`.

| Setting | Default | Read by |
|---|---|---|
'''


def default_of(text, i):
    """The third argument of the call, text[i:] being what follows the key; None when there is none or it is not a plain value."""
    depth, start = 0, None
    k, end = i - 1, min(len(text), i + 200)
    while (k := k + 1) < end:
        ch = text[k]
        if ch == '"':   # brackets and commas inside a string do not count
            k += 1
            while k < end and text[k] != '"':
                k += 2 if text[k] == '\\' else 1
        elif ch in '([{':
            depth += 1
        elif ch in ')]}' and depth:
            depth -= 1
        elif ch == ')' or (ch == ',' and not depth and start is not None):
            value = '' if start is None else ' '.join(text[start:k].split())
            return {'""': 'empty', '': None}.get(value, value.strip('"') if re.fullmatch(r'"[^"|]*"|-?[\w.]+', value) else 'depends')
        elif ch == ',' and not depth:
            start = k + 1
    return None


def main():
    read, everything = {}, []
    for place in PLACES:
        for folder, dirs, files in os.walk(os.path.join(ROOT, place)):
            dirs.sort()
            for name in sorted(files):
                if not name.endswith(('.cpp', '.h', '.inc')):
                    continue
                path = os.path.join(folder, name)
                with open(path, encoding='utf-8', errors='replace') as f:
                    text = f.read()
                everything.append(text)
                for m in READ.finditer(text):
                    rel = os.path.relpath(path, ROOT).replace(os.sep, '/')
                    read.setdefault((m[2].lower(), m[3].lower()), (default_of(text, m.end()), rel))
    with open(os.path.join(ROOT, DOC), encoding='utf-8') as f:
        doc = f.read()
    rows = {(s.lower(), k.lower()) for s, keys in re.findall(r'^\| `(\w+)` \| (`[^|]+`) \|', doc, re.M) for k in re.findall(r'`(\w+)`', keys)}
    # a table of one section names its keys alone, and prose writes `[section] key`
    for part in re.split(r'^(?=## )', doc, flags=re.M):
        for s in re.findall(r'\(`\[(\w+)\]`', part.split('\n')[0]):
            rows |= {(s, k) for k in re.findall(r'^\| `(\w+)`', part, re.M)}
    rows |= {(s.lower(), k.lower()) for s, k in re.findall(r'^`\[(\w+)\] (\w+)`', doc, re.M)}
    text = '\n'.join(everything)
    gone = sorted(r for r in rows if r not in read and '"%s"' % r[1] not in text)
    want = HEAD + ''.join('| `[%s] %s` | %s | `%s` |\n' % (*k, '`%s`' % d if d and d not in ('empty', 'depends') else d or 'none', p)
                          for k, (d, p) in sorted(read.items()) if k not in rows)
    path = os.path.join(ROOT, MORE)
    if '--write' in sys.argv:
        with open(path, 'w', encoding='utf-8', newline='\n') as f:
            f.write(want)
    with open(path, encoding='utf-8') as f:
        current = f.read() == want
    if not current:
        print(MORE + ' is out of date: python tools/settings_list.py --write')
    for s, k in gone:
        print('%s describes [%s] %s, which nothing reads' % (DOC, s, k))
    return 1 if gone or not current else 0


sys.exit(main())
