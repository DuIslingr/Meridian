# SPDX-License-Identifier: GPL-3.0-or-later
"""The runtime must not know any game: python tools/check_neutral.py

Looks for names of games, their file formats and title ids in the code of runtime/ and recomp/nxrecomp, outside comments. A comment may say in which
game something was seen; code may not depend on it. What is left over is listed in ALLOWED with the reason, and the list should only get shorter."""
import ast
import io
import os
import re
import sys
import tokenize

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PLACES = ['runtime/src', 'runtime/include', 'runtime/apps', 'recomp/nxrecomp', 'recomp/include', 'cmake', 'runtime/cmake']
NAMES = re.compile(r'xeno(?!n)|(?<![a-z0-9])xc[123x](?![a-z]*[0-9a-f]{4})|xc[123x]ns|metroid|(?<![a-z])mpr(?![a-z])|mprrecomp|pokopia|(?<![a-z])pkp(?![a-z])|fefw|'
                   r'fire.?emblem|fortune.?s?.?weave|kirby|zelda|totk|(?<![a-z])botw|monolith|wismt|wimdo|(?<![a-z0-9])bf[23](?![a-z0-9])|avatar|glute|(?<![a-z])bust(?![a-z])|'
                   r'0100(?!000000000)[0-9a-f]{12}', re.I)            # 0100000000000xxx: the console's own programs and data
# Asking which game runs is the same fault without a name of our list: a fact about a game is a field of nxrt::game::Info or a setting.
ASKS_ID = re.compile(r'str(?:n|case)?cmp\s*\(.*info\(\)\.id|info\(\)\.(?:id|program_id)\s*[!=]=\s*[^=]')
ALLOWED = {
    # file: (pattern of the line, reason)
}
SUFFIXES = ('.cpp', '.h', '.c', '.py', '.cmake', '.inc', '.frag', '.vert', '.comp', '.glsl', '.txt')


def without_python_comments(text):
    """Comments and strings that are a statement of their own (docstrings) go; a string with a value stays, whatever its quotes and '#'."""
    lines = text.split('\n')
    docs = {(n.lineno, len(lines[n.lineno - 1].encode()[:n.col_offset].decode())) for n in ast.walk(ast.parse(text))
            if isinstance(n, ast.Expr) and isinstance(n.value, ast.Constant) and isinstance(n.value.value, str)}
    for t in reversed(list(tokenize.generate_tokens(io.StringIO(text).readline))):
        if t.type == tokenize.COMMENT or (t.type == tokenize.STRING and t.start in docs):
            (first, a), (last, b) = t.start, t.end
            rest = lines[last - 1][b:]
            lines[first - 1:last] = [lines[first - 1][:a]] + [''] * (last - first)
            lines[last - 1] += rest
    return '\n'.join(lines)


def without_comments(text, path):
    if path.endswith('.py'):
        return without_python_comments(text)
    if path.endswith(('.cmake', '.txt')):
        text = re.sub(r'("""|\'\'\')(?:.|\n)*?\1', lambda m: '\n' * m.group(0).count('\n'), text)
        return re.sub(r'#.*', '', text)
    token = re.compile(r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])+\'', re.S)
    return token.sub(lambda m: '\n' * m.group(0).count('\n') if m.group(0).startswith('/') else m.group(0), text)


def main():
    found = []
    for place in PLACES:
        for folder, dirs, files in os.walk(os.path.join(ROOT, place)):
            dirs[:] = [d for d in dirs if d not in ('third_party', '__pycache__')]
            for name in sorted(files):
                if not name.endswith(SUFFIXES):
                    continue
                path = os.path.join(folder, name)
                rel = os.path.relpath(path, ROOT).replace(os.sep, '/')
                with open(path, encoding='utf-8', errors='replace') as f:
                    text = without_comments(f.read(), path)
                for n, line in enumerate(text.split('\n'), 1):
                    m = NAMES.search(line) or ASKS_ID.search(line)
                    if m and not any(re.search(p, line) for p, _ in ALLOWED.get(rel, ())):
                        found.append('%s:%d: %s: %s' % (rel, n, m.group(0), line.strip()[:150]))
    print('\n'.join(found) if found else 'no game names in the runtime')
    return 1 if found else 0


if __name__ == '__main__':
    sys.exit(main())
