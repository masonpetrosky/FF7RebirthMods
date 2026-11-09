"""Which of the draws reference's sections the game casts shadows with (docs/recon.md, "What casts the game's
shadows"), from tools/rdc_draw_targets.py's list of the capture's draws: a section casts when a shadow depth draw (its
vertex shader binds ShadowDepthPass) draws the same index buffer range, the add-on's own rule in game.

python tools/export_casters.py <draw_targets.json> <draws reference folder>
Writes casters.txt into the reference folder: per draw of its manifest, the event and 1 (casts) or 0.
"""
import json
import os
import sys


def main():
    targets, reference = sys.argv[1], sys.argv[2]
    draws = json.load(open(targets))
    by_event = {r['eid']: r for r in draws}

    def key(r):
        return r['ib'][0], r['ib'][1] + r['indexOffset'] * r['ib'][2], r['numIndices']

    casters = {key(r) for r in draws if 'ShadowDepthPass' in r['bindings']}
    events = [int(line.split()[0]) for line in open(os.path.join(reference, 'manifest.txt')) if line.strip()]
    lines = []
    for e in events:
        lines.append('%d %d' % (e, 1 if key(by_event[e]) in casters else 0))
    with open(os.path.join(reference, 'casters.txt'), 'w') as f:
        f.write('\n'.join(lines) + '\n')
    cast = sum(line.endswith(' 1') for line in lines)
    print('%d draws, %d cast shadows in the game, %d do not; %d shadow depth sections' %
          (len(lines), cast, len(lines) - cast, len(casters)))


main()
