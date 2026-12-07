"""A game session's FF7RebirthRayTracing lines in ReShade.log, one line per log window.

python tools/session_summary.py [<ReShade.log>] [--since HH:MM:SS]
Per window: presents a second, and sun draws a present (0.5 with frame generation's presents); sun draws, our
passes, skipped (and the last reason); scenes built, and the character and prop instances in the last; character and
prop sections built, waiting for the build budget, dropped; character lists late; sections left out for a pending
build; the draws of the sun's shadow passes taken, of characters already taken in their frame, of non-casters left
out (build 3); the character and prop batches a frame (build 3 (5b): at the sun's draw, at a present, for a check),
lists processed in themselves a frame, kept draws dropped, draws left out unstaged and what the closes staged (MB a
frame); checks against the sun's scene, their own, dropped, their share within 1% and their character and prop
instances; our GPU time a present (the characters and props, the scene, the pass); our callbacks' CPU time a frame
(the character and prop draws, the list closes) and the capture's own work under its lock a present (at list closes,
at sun draws, and of it all the character and prop sections); which shadows, and scenes with more character and prop
instances than their slots when there were any. Then our warnings and notes about late lists. The default log is the
game's (Win64).
"""
import re
import sys
from typing import Any

path = r'C:\Program Files (x86)\Steam\steamapps\common\FINAL FANTASY VII REBIRTH\End\Binaries\Win64\ReShade.log'
since = None
args = sys.argv[1:]
if args and not args[0].startswith('--'):
    path = args.pop(0)
if '--since' in args:
    since = args[args.index('--since') + 1]

time_re = re.compile(r'^(\d\d:\d\d:\d\d):\d+')


def num(pattern, text, cast=float):
    m = re.search(pattern, text)
    return cast(m.group(1)) if m else None


rows: list[dict[str, Any]] = []
notes: list[str] = []
window: dict[str, Any] = {}
for line in open(path, encoding='utf-8', errors='replace').read().splitlines():
    m = time_re.match(line)
    t = m.group(1) if m else ''
    if (since and t and t < since) or 'FF7 Rebirth Ray Tracing' not in line:
        continue
    if ' frames in ' in line and 'Per frame' in line:
        if window:
            rows.append(window)
        window = {'t': t, 'frames': num(r'(\d+) frames in', line), 'seconds': num(r'frames in ([\d.]+) s', line),
                  'cb': num(r"callbacks: ([\d.]+) us", line), 'cb_draws': num(r'character and prop draws ([\d.]+)', line),
                  'cb_closes': num(r'list closes ([\d.]+)', line)}
    elif 'Sun shadows ' in line and 'sun draws' in line:
        window['sun'] = tuple(num(p, line, int) for p in (r'sun draws (\d+)', r'our passes (\d+)', r'skipped (\d+)'))
        why = re.search(r'\(last: (.*?)\); shadow', line)
        window['why'] = why.group(1) if why else ''
        st = re.search(r'Sun shadows ([^:]+):', line)
        window['state'] = st.group(1) if st else ''
    elif 'Characters and props kept:' in line:
        window['tlases'] = num(r'TLASes built (\d+)', line, int)
        window['scene_chars'] = num(r'the last: \d+ environment and (\d+) character and prop', line, int)
        window['built'] = num(r'sections built (\d+)', line, int)
        window['waiting'] = num(r'waiting for the build budget (\d+)', line, int)
        window['dropped'] = num(r'with the BLAS before \d+\), dropped (\d+)', line, int)
        window['late'] = num(r"after their view's scene (\d+)", line, int)
        window['pending'] = num(r'unsubmitted list that builds them (\d+)', line, int)
        window['shadow'] = num(r'draws of the shadow passes (\d+)', line, int)
        window['repeated'] = num(r'of a character already taken in its frame (\d+)', line, int)
        window['nc_out'] = num(r'of non-casters with no check wanted (\d+)', line, int)
        window['over'] = num(r'than their \d+ slots (\d+)', line, int)
        window['checks'] = tuple(num(p, line, int) for p in (
            r"Checks against the sun's scene (\d+)", r"Checks against the sun's scene \d+, against their own (\d+)",
            r"against their own \d+, dropped (\d+)"))
    elif 'Batches: ' in line:
        window['batches'] = tuple(num(p, line, int) for p in (
            r"batches at a sun's draw (\d+)", r'at a present (\d+)', r"for a check's own scene (\d+)"))
        window['in_place'] = num(r'lists processed in themselves (\d+)', line, int)
        window['kept_dropped'] = num(r'kept draws dropped (\d+)', line, int)
        window['unstaged'] = num(r'left out unstaged (\d+)', line, int)
        window['staged_mb'] = num(r'Staged at the closes: \d+ draws, ([\d.]+) MB', line)
    elif 'GPU time of our work' in line:
        window['gpu'] = num(r'work: ([\d.]+) ms a present', line)
        window['gpu_chars'] = num(r'characters and props ([\d.]+)', line)
        window['gpu_scene'] = num(r"scenes at the sun's draw ([\d.]+)", line)
        window['gpu_pass'] = num(r"the sun's pass ([\d.]+)", line)
        window['lock_closes'] = num(r'lock, us a present: list closes ([\d.]+)', line)
        window['lock_sun'] = num(r'sun draws ([\d.]+), submissions', line)
        window['lock_sections'] = num(r"characters' and props' sections ([\d.]+)", line)
    elif 'Check: ' in line:
        window.setdefault('within', []).append(num(r'within 1% \d+ \(([\d.]+)%\)', line))
        window.setdefault('check_chars', []).append(num(r'(\d+) character and prop instances; \d+ samples', line, int))
    elif 'Late list:' in line or 'left alone' in line or '| ERROR' in line or '| WARN' in line:
        notes.append(line[:300])
if window:
    rows.append(window)

print('time      fps  sun/pr  sun draws/passes/skip  TLASes chars  sections built/wait/drop  late pend  '
      'draws shadow/repeated/non-casters out  batches/frame sun/present/check in-place  kept-dropped unstaged MB/frame  '
      'checks sun/own/drop  within1% (chars)  GPU ms (chars, scene, pass)  '
      'CPU us a frame: all, draws, closes; in lock a present: closes, sun (sections)')
for w in rows:
    fps = w['frames'] / w['seconds'] if w.get('frames') and w.get('seconds') else 0
    sun = w.get('sun', (0, 0, 0))
    per_present = (sun[0] or 0) / w['frames'] if w.get('frames') else 0
    ch = w.get('checks', (0, 0, 0))
    within = ' '.join(f'{x:.1f}' for x in w.get('within', []) if x is not None)
    chars = ' '.join(str(x) for x in w.get('check_chars', []) if x is not None)
    within = f'{within} ({chars})' if within else ''
    # Batches and lists a game frame: per sun draw (one a game frame, with or without frame generation's presents).
    frames = (sun[0] or 0) or 1
    ba = w.get('batches', (0, 0, 0))
    batches = '/'.join(f'{(x or 0) / frames:.2f}' for x in ba) + f" {(w.get('in_place') or 0) / frames:6.2f}"
    print(f"{w['t']}  {fps:5.1f}  {per_present:4.2f}  {sun[0] or 0:6}/{sun[1] or 0:6}/{sun[2] or 0:4}  "
          f"{w.get('tlases') or 0:6} {w.get('scene_chars') or 0:5}  {w.get('built') or 0:7}/{w.get('waiting') or 0:5}/"
          f"{w.get('dropped') or 0:5}       {w.get('late') or 0:4} {w.get('pending') or 0:4}  "
          f"{w.get('shadow') or 0:12}/{w.get('repeated') or 0:8}/{w.get('nc_out') or 0:15}  "
          f"{batches:>34}  {w.get('kept_dropped') or 0:12} {w.get('unstaged') or 0:8} "
          f"{(w.get('staged_mb') or 0) / frames:8.3f}  "
          f"{ch[0] or 0:3}/{ch[1] or 0:3}/{ch[2] or 0:3}         "
          f"{within:16}  {w.get('gpu') or 0:.3f} ({w.get('gpu_chars') or 0:.3f}, {w.get('gpu_scene') or 0:.3f}, "
          f"{w.get('gpu_pass') or 0:.3f})  "
          f"{w.get('cb') or 0:.0f}, {w.get('cb_draws') or 0:.0f}, {w.get('cb_closes') or 0:.0f}; "
          f"{w.get('lock_closes') or 0:.0f}, {w.get('lock_sun') or 0:.0f} ({w.get('lock_sections') or 0:.0f})  "
          f"{w.get('state', '')}"
          f"{(' skip: ' + w['why']) if w.get('why') else ''}"
          f"{(' scenes over their slots: ' + str(w['over'])) if w.get('over') else ''}")
for n in notes:
    print('NOTE', n)
