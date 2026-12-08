"""A capture session's ReShade.log as a table, one row per log window: frames, callbacks, capture state, streaming,
the check and its GPU time, the masks' and albedo's capture rounds (since session 31: those whose list drew their group,
those that claimed), and the groups waiting in one stage longer than StuckFrames.

session_table.py RESHADE_LOG
"""
import re
import sys
from typing import Any

lines = open(sys.argv[1], encoding='utf-8', errors='replace').read().splitlines()


def num(pattern, text, cast=float):
    m = re.search(pattern, text)
    return cast(m.group(1)) if m else None


rows: list[dict[str, Any]] = []
cur: dict[str, Any] | None = None
for line in lines:
    if 'frames in' in line and 'Per frame:' in line:
        cur = {'time': line[:8]}
        rows.append(cur)
        cur['frames'] = num(r'(\d+) frames in', line, int)
        cur['secs'] = num(r'frames in ([\d.]+) s', line)
        cur['cb'] = num(r"callbacks: ([\d.]+) us", line)
        cur['vram'] = num(r'in use (\d+) MB', line, int)
        cur['culling'] = num(r'culling ([\d.]+) \(', line)
        cur['base'] = num(r' base ([\d.]+) \(', line)
    elif cur is None:
        continue
    elif 'Capture:' in line and 'groups' in line:
        cur['groups'] = num(r'Capture: (\d+) groups', line, int)
        cur['new'] = num(r'groups \((\d+) new', line, int)
        cur['dropped'] = num(r'new, (\d+) dropped', line, int)
        cur['in_use'] = num(r'(\d+) in use, \d+ building', line, int)
        cur['building'] = num(r'(\d+) building', line, int)
        cur['rebuilding'] = num(r'\((\d+) of them rebuilds\)', line, int)
        cur['mtris'] = num(r'([\d.]+) M triangles in use', line)
        cur['blas_mb'] = num(r'BLASes (\d+) MB', line, int)
        cur['s_cull'] = num(r'surveys culling (\d+)', line, int)
        cur['s_base'] = num(r'meshlet \d+, base (\d+)', line, int)
        cur['builds'] = num(r'BLAS builds (\d+) \(', line, int)
        cur['btris'] = num(r'BLAS builds \d+ \(([\d.]+) M triangles', line)
        cur['most'] = num(r'most in a frame (\d+)', line, int)
        cur['stale'] = num(r'stale (\d+)', line, int)
        cur['noslot'] = num(r'no free slot (\d+)', line, int)
        cur['noroom'] = num(r'no room (\d+)', line, int)
        cur['words'] = num(r'status words (\d+)', line, int)
        cur['soup'] = num(r'soup (\d+) of', line, int)
        cur['blasmem'] = num(r'BLAS memory (\d+) of', line, int)
        cur['copies'] = num(r'copies ([\d.]+) of', line)
        cur['work'] = num(r'work ([\d.]+) of', line)
    elif 'Streaming this window' in line:
        cur['first'] = num(r'first builds (\d+)', line, int)
        cur['rb_start'] = num(r'rebuilds started (\d+)', line, int)
        cur['rb_done'] = num(r'rebuilds started \d+, done (\d+)', line, int)
        cur['rb_none'] = num(r'nothing to rebuild (\d+)', line, int)
        cur['finer'] = num(r'finer (\d+)', line, int)
        cur['coarser'] = num(r'coarser (\d+)', line, int)
        cur['unexp'] = num(r'same cut: (\d+)', line, int)
        cur['pf_rebuilt'] = num(r'prefabs rebuilt (\d+)', line, int)
        cur['pf_kept'] = num(r'kept (\d+)', line, int)
        cur['waiting'] = num(r'Now (\d+) groups', line, int)
    elif 'GPU time of our work' in line:
        cur['gpu'] = num(r'work: ([\d.]+) ms a frame', line)
        cur['tlas'] = num(r'instances and TLAS ([\d.]+) ms', line)
        cur['rays'] = num(r'depth sample and rays ([\d.]+)', line)
        cur['draws_ms'] = num(r'characters and props ([\d.]+);', line)
    elif 'Masks this window' in line:
        cur['m_surv'] = num(r'masked prepass surveys (\d+)', line, int)
        cur['m_grp'] = num(r'groups it found lately (\d+)', line, int)
        cur['m_rnd'] = num(r'rounds (\d+)', line, int)
        cur['m_fnd'] = num(r'in a list that drew their group (\d+)', line, int)
        cur['m_clm'] = num(r'claimed materials (\d+)', line, int)
        cur['m_room'] = num(r'not planned for want of room (\d+)', line, int)
        cur['masked'] = num(r'masked (\d+), opaque', line, int)
        cur['m_opq'] = num(r'opaque (\d+)', line, int)
        cur['m_slots'] = num(r'pool slots in use (\d+)', line, int)
    elif 'Albedo this window' in line:
        cur['a_rnd'] = num(r'rounds (\d+)', line, int)
        cur['a_fnd'] = num(r'in a list that drew their group (\d+)', line, int)
        cur['a_clm'] = num(r'claimed materials (\d+)', line, int)
        cur['a_tiles'] = num(r'with a tile (\d+)', line, int)
        cur['a_room'] = num(r'not planned for want of room (\d+)', line, int)
    elif 'Groups in one stage longer' in line:
        cur['stuck'] = num(r'longer than \d+ frames: (\d+)', line, int)
    elif 'Character and prop draws recorded' in line:
        cur['drawn'] = num(r'for the check: (\d+)', line, int)
        cur['skipped'] = num(r'; skipped (\d+)', line, int)
    elif 'Check:' in line:
        cur['c_groups'] = num(r'Check: (\d+) groups', line, int)
        cur['within'] = num(r'within 1% \d+ \(([\d.]+)%\)', line)
        cur['farther'] = num(r'farther \d+ \(([\d.]+)%\)', line)
        cur['nearer'] = num(r'nearer \d+ \(([\d.]+)%\)', line)
        cur['nohit'] = num(r'no hit \d+ \(([\d.]+)%\)', line)
        cur['sky'] = num(r'shows sky: (\d+)', line, int)
        cur['median'] = (re.search(r'median \|difference\| (.*)\.', line) or [None, ''])[1]

cols = [('time', 8), ('frames', 6), ('cb', 7), ('vram', 5), ('groups', 6), ('in_use', 6), ('building', 5),
        ('rebuilding', 5), ('mtris', 5), ('blas_mb', 5), ('s_cull', 6), ('s_base', 6), ('builds', 6), ('most', 4),
        ('rb_start', 5), ('rb_done', 5), ('rb_none', 5), ('finer', 5), ('coarser', 6), ('pf_rebuilt', 6),
        ('pf_kept', 7), ('waiting', 5), ('c_groups', 4), ('within', 6), ('farther', 6), ('nearer', 6),
        ('nohit', 6), ('gpu', 5), ('tlas', 5), ('rays', 5), ('drawn', 5), ('skipped', 4), ('draws_ms', 6),
        ('m_surv', 6), ('m_grp', 5), ('m_rnd', 5), ('m_fnd', 5), ('m_clm', 5), ('masked', 6), ('m_opq', 5),
        ('m_room', 6), ('m_slots', 7), ('a_rnd', 5), ('a_fnd', 5), ('a_clm', 5), ('a_tiles', 7), ('a_room', 6),
        ('stuck', 5)]
print(' '.join(f'{c[:c_w] if len(c) > c_w else c:>{c_w}}' for c, c_w in cols))
for r in rows:
    print(' '.join(f'{"" if r.get(c) is None else r.get(c):>{w}}' for c, w in cols))
print()
for r in rows:
    extra = {k: r.get(k) for k in ('new', 'dropped', 'stale', 'noslot', 'noroom', 'words', 'unexp', 'first', 'soup',
                                   'blasmem', 'copies', 'work', 'btris', 'sky', 'median')}
    print(r['time'], extra)
