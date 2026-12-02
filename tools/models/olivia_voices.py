"""Playable Olivia's voice lines for Gene's voice ids, from K's Sounds mapping (the Motion Viewer's sounds.json, Dec 2).

    python -I tools/models/olivia_voices.py <voice folder with sounds.json> <repo>/resources/olivia/voice

Writes voices.txt (olivia_voice.h: "<id> <file> [<file> ...]", the ids that have files) and copies those files into
lines/ (by name; the taunts are not this: voice/taunts, by file name). Files already there are replaced.
"""
import json, os, shutil, sys


def main(src, dst):
    m = json.load(open(os.path.join(src, 'sounds.json'), encoding='utf-8'))
    lines = os.path.join(dst, 'lines')
    os.makedirs(lines, exist_ok=True)
    rows, names = [], {}
    for key in sorted(m.get('voices', {}), key=lambda k: int(k) if k.isdigit() else 1 << 30):
        files = m['voices'][key]
        if not key.isdigit() or not files:
            continue
        out = []
        for f in files:
            name = os.path.basename(f)
            if names.setdefault(name, f) != f:
                raise SystemExit('two files named %s: %s, %s' % (name, names[name], f))
            shutil.copyfile(os.path.join(src, f), os.path.join(lines, name))
            out.append(name)
        rows.append('%s %s' % (key, ' '.join(out)))
    with open(os.path.join(dst, 'voices.txt'), 'w', newline='\n') as w:
        w.write('# Gene\'s voice id (bank 3, a random group\'s first id) -> her files in lines/, one at random each time\n')
        w.write('\n'.join(rows) + '\n')
    print('%d ids, %d files' % (len(rows), len(names)))


if __name__ == '__main__':
    main(sys.argv[1], sys.argv[2])
