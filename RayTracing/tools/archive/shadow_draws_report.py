"""The sun's shadow passes against the base pass (docs/recon.md, "The sun's shadow passes' draws"), from
tools/rdc_shadow_draws.py's draws.json: the Views each binds, the characters (Primitive buffers) and props
(primitive IDs) drawn in one and not the other, where the shadow-only ones are, the vertex inputs and bindings.

python tools/shadow_draws_report.py <draws.json>
A shadow draw binds ShadowDepthPass; a base pass draw has four or more colour targets (the G-buffer).
"""
import collections
import json
import math
import sys

draws = json.load(open(sys.argv[1]))
shadow = [d for d in draws if 'ShadowDepthPass' in d['cbs']]
base = [d for d in draws if 'ShadowDepthPass' not in d['cbs'] and d.get('targets', 0) >= 4]
print('draws: %d shadow, %d base pass (of %d)' % (len(shadow), len(base), len(draws)))


def section(d):
    return (d['ib']['resource'], d['ib']['offset'] + d['indexOffset'] * d['ib']['stride'], d['indices'])


def cb(d, name):
    c = d['cbs'].get(name)
    return (c['resource'], c['offset']) if c else None


def skinned(d):
    return 'BoneMatrices' in d['srvs']


# 1. The View each pass binds.
for name, group in (('shadow', shadow), ('base', base)):
    views = collections.Counter((cb(d, 'View'), d.get('stateFrameIndex'), tuple(round(x, 2) for x in d.get('preViewTranslation', [])))
                                for d in group)
    print('%s pass Views (buffer, StateFrameIndex, PreViewTranslation): %s' % (name, views.most_common(6)))
cascades = collections.Counter(tuple(d['viewport']) for d in shadow)
print('cascades (viewport):', cascades)

# 2. Skinned: the base pass draw of the same section and the same Primitive buffer.
base_by = collections.defaultdict(list)
for d in base:
    base_by[(section(d), cb(d, 'Primitive'))].append(d)
base_prims = {cb(d, 'Primitive') for d in base if skinned(d)}
sk = [d for d in shadow if skinned(d)]
matched = [d for d in sk if (section(d), cb(d, 'Primitive')) in base_by]
same_prim_other_section = [d for d in sk if (section(d), cb(d, 'Primitive')) not in base_by and cb(d, 'Primitive') in base_prims]
print('skinned shadow draws %d: same section and Primitive in the base pass %d; Primitive in the base pass but not '
      'this section %d; Primitive not in the base pass %d' % (
          len(sk), len(matched), len(same_prim_other_section),
          len(sk) - len(matched) - len(same_prim_other_section)))
bones_same = sum(1 for d in matched if all(d['srvs']['BoneMatrices'] == b['srvs']['BoneMatrices']
                                         for b in base_by[(section(d), cb(d, 'Primitive'))]))
print('  of the matched, BoneMatrices identical (resource, offset, size): %d' % bones_same)
l2w_same = sum(1 for d in matched if all(d.get('localToWorld') == b.get('localToWorld')
                                         for b in base_by[(section(d), cb(d, 'Primitive'))]))
print('  of the matched, LocalToWorld identical: %d' % l2w_same)
# Distinct characters (Primitive buffers) by pass.
shadow_prims = {cb(d, 'Primitive') for d in sk}
print('distinct Primitive buffers: shadow %d, base %d, both %d, shadow only %d, base only %d' % (
    len(shadow_prims), len(base_prims), len(shadow_prims & base_prims), len(shadow_prims - base_prims),
    len(base_prims - shadow_prims)))

# Where the shadow-only characters are, from the main view's camera (translated world = world + PreViewTranslation).
pre = next(d['preViewTranslation'] for d in base if 'preViewTranslation' in d)
cam = [-x for x in pre]
print('main view camera (world, cm): %s' % [round(x) for x in cam])
only = {}
for d in sk:
    p = cb(d, 'Primitive')
    if p not in base_prims and 'localToWorld' in d:
        only[p] = d['localToWorld'][12:15]
dist = sorted(math.dist(t, cam) / 100 for t in only.values())
print('shadow-only characters: %d, distance from the camera (m): %s' % (len(only), [round(x, 1) for x in dist]))

# 3. GPU scene props: primitive IDs by section.
def ids_by_section(group):
    out = collections.defaultdict(set)
    for d in group:
        for i in d.get('primitiveIds', []):
            out[section(d)].add(i)
    return out


sp, bp = ids_by_section([d for d in shadow if not skinned(d)]), ids_by_section([d for d in base if not skinned(d)])
shadow_only_ids = sum(len(ids - bp.get(s, set())) for s, ids in sp.items())
print('GPU scene: shadow draws %d (instances %d), sections %d; primitives drawn only in the shadow passes %d, '
      'base pass primitives %d' % (len([d for d in shadow if not skinned(d)]),
                                   sum(d['instances'] for d in shadow if not skinned(d)), len(sp), shadow_only_ids,
                                   sum(len(v) for v in bp.values())))

# 4. The vertex inputs of each kind.
for name, group in (('shadow', shadow), ('base', base)):
    kinds = collections.Counter(tuple((i['name'], i['slot'], i['format']) for i in d['inputs']) for d in group)
    for k, n in kinds.most_common(6):
        print('%s inputs x%d: %s' % (name, n, k))
# 5. ShadowDepthPass (first 16 floats) per cascade.
for v in cascades:
    d = next(d for d in shadow if tuple(d['viewport']) == v)
    print('cascade %s ShadowDepthPass[0:16] %s' % (v, [round(x, 4) for x in d['shadowDepthPass']]))
# 6. The constant buffers and read-only resources by name, per pass.
for name, group in (('shadow', shadow), ('base', base)):
    print('%s cbs %s; srvs %s' % (name, collections.Counter(tuple(sorted(d['cbs'])) for d in group).most_common(4),
                                  collections.Counter(tuple(sorted(d['srvs'])) for d in group).most_common(4)))

# 7. The base pass's skinned draws the shadow passes do not draw: sections of casting characters, whole characters.
shadow_sections = {(cb(d, 'Primitive'), section(d)) for d in sk}
non_casting = [d for d in base if skinned(d) and cb(d, 'Primitive') in shadow_prims
               and (cb(d, 'Primitive'), section(d)) not in shadow_sections]
print('base pass sections of casting characters that do not cast: %d (%d triangles)' % (
    len(non_casting), sum(d['indices'] // 3 for d in non_casting)))
base_only = collections.defaultdict(list)
for d in base:
    if skinned(d) and cb(d, 'Primitive') not in shadow_prims:
        base_only[cb(d, 'Primitive')].append(d)
print('base pass characters that never cast: %d, their triangles %s, %s m from the camera' % (
    len(base_only), sorted({sum(x['indices'] // 3 for x in ds) for ds in base_only.values()}),
    [round(math.dist(ds[0]['localToWorld'][12:15], cam) / 100, 1) for ds in base_only.values()]))
