"""Turn routes from the phone's stock Android mixer_paths XML into amixer batch commands.

usage: mixer_path.py [--off] [--c NAME] MIXER_PATHS.xml PATH [PATH...]   > commands.txt
       phone:  amixer -D hw:0 -s -q < commands.txt
--off     writes the XML's default value for every control the paths touch (route off).
--c NAME  writes a C table `static const struct LarryCtl NAME[]` instead of amixer commands.
"""
import sys
import xml.etree.ElementTree as ET

def controls(paths, name, out):
    p = paths.get(name)
    if p is None:
        raise SystemExit('no such path: ' + name)
    for c in p:
        if c.tag == 'path':
            controls(paths, c.get('name'), out)
        elif c.tag == 'ctl':
            out.append((c.get('name'), c.get('id'), c.get('value')))

def main():
    args = sys.argv[1:]
    off = '--off' in args
    args = [a for a in args if a != '--off']
    ctable = None
    if '--c' in args:
        i = args.index('--c'); ctable = args[i + 1]; del args[i:i + 2]
    if len(args) < 2:
        raise SystemExit(__doc__)
    root = ET.parse(args[0]).getroot()
    paths = {p.get('name'): p for p in root.findall('path')}
    defaults = {}
    for c in root.findall('ctl'):
        defaults.setdefault(c.get('name'), []).append((c.get('id'), c.get('value')))
    todo = []
    for name in args[1:]:
        controls(paths, name, todo)
    if off:
        seen = set(); todo2 = []
        for name, _, _ in reversed(todo):
            if name in seen:
                continue
            seen.add(name)
            for i, v in defaults.get(name, []):
                todo2.append((name, i, v))
        todo = todo2
    # controls with an id="N" attribute set one channel; amixer wants the full value list,
    # so group per control and fill by index
    grouped = {}
    order = []
    for name, i, v in todo:
        key = (name, len([o for o in order if o[0] == name and i is None]))
        if i is None:
            order.append((name, None, v))
        else:
            if name not in grouped:
                grouped[name] = {}
                order.append((name, 'indexed', None))
            grouped[name][int(i)] = v
    if ctable:
        print('/* %s */' % ' + '.join(args[1:]))
        print('static const struct LarryCtl %s[] = {' % ctable)
    for name, kind, v in order:
        if kind == 'indexed':
            vals = grouped[name]
            v = ','.join(vals.get(i, '0') for i in range(max(vals) + 1))
        if "'" in name or '"' in name or '"' in v:
            raise SystemExit('quote in control name: ' + name)
        if ctable:
            print('    { "%s", "%s" },' % (name, v))
        else:
            print("cset name='%s' '%s'" % (name, v))
    if ctable:
        print('};')

if __name__ == '__main__':
    main()
