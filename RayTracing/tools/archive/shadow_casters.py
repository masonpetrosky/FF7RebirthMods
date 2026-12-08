"""Which of a capture's base pass character and prop draws the game also draws into a shadow map, from
tools/rdc_shadow_draws.py's draws.json (session 73, 2026-12-04: the man at The Hold's bar whose floor shadow Tier 1
loses). The add-on keys a section by its index buffer, the byte of its first index and its index count
(src/addon_passes.cpp, SectionKey; NoteCaster marks the keys a ShadowDepthPass draw uses): a base pass draw casts in
our scene when a shadow pass draw has the same key. Shadow pass draws are those that bind ShadowDepthPass (no colour
target alone also takes in the depth prepass); they are grouped into passes by runs of one viewport (a gap of more than
kGap events or another viewport starts the next: rdc_shadow_draws.py's ShadowDepthPass bytes are not the projection).

  python tools/shadow_casters.py captures/shadowdraws_f8760/draws.json [eid ...]

Prints per pass its first and last event, its draws and viewport; per base pass draw (seven colour targets) whether
its key is in any pass and which; with event IDs (e.g. from tools/rdc_pixel_history.py), those draws in detail, and
for their Primitive constant buffer (the character) every draw of it in either pass.
"""
import json
import sys
from collections import defaultdict


def key(d):
    ib = d["ib"]
    return (ib["resource"], ib["offset"] + d["indexOffset"] * max(ib["stride"], 1), d["indices"])


kGap = 400


def passes_of(shadow):
    """Each shadow draw's pass number: runs of one viewport, in event order."""
    number, last, out = -1, None, {}
    for d in sorted(shadow, key=lambda d: d["eid"]):
        if last is None or d["viewport"] != last["viewport"] or d["eid"] - last["eid"] > kGap:
            number += 1
        out[d["eid"]] = number
        last = d
    return out


def main():
    draws = json.load(open(sys.argv[1]))
    wanted = {int(x) for x in sys.argv[2:]}
    shadow = [d for d in draws if d["targets"] == 0 and "ShadowDepthPass" in d["cbs"]]
    base = [d for d in draws if d["targets"] >= 4]
    number = passes_of(shadow)
    passes = defaultdict(list)
    for d in sorted(shadow, key=lambda d: d["eid"]):
        passes[number[d["eid"]]].append(d)
    keys = defaultdict(set)
    for d in shadow:
        keys[key(d)].add(number[d["eid"]])
    print("%d shadow pass draws in %d passes, %d base pass draws" % (len(shadow), len(passes), len(base)))
    for i in sorted(passes):
        ds = passes[i]
        print("  pass %d: events %d-%d, %d draws, viewport %s" % (i, ds[0]["eid"], ds[-1]["eid"], len(ds),
                                                                 ds[0]["viewport"]))
    casting = [d for d in base if key(d) in keys]
    print("base pass draws whose section a shadow pass draws: %d of %d" % (len(casting), len(base)))
    by_prim = defaultdict(list)
    for d in draws:
        prim = d["cbs"].get("Primitive")
        if prim:
            by_prim[(prim["resource"], prim["offset"])].append(d)
    for d in base:
        if wanted and d["eid"] not in wanted:
            continue
        if not wanted and key(d) in keys:
            continue
        prim = d["cbs"].get("Primitive")
        where = sorted(keys.get(key(d), ()))
        l2w = d.get("localToWorld")
        pos = [round(l2w[12]), round(l2w[13]), round(l2w[14])] if l2w else None
        print("  base %d: %d indices from %d, ib %s, at %s, in passes %s" % (d["eid"], d["indices"], d["indexOffset"],
                                                                         d["ib"]["resource"], pos, where or "none"))
        if wanted and prim:
            same = by_prim[(prim["resource"], prim["offset"])]
            print("    its Primitive buffer's draws: %s" % ", ".join(
                "%d%s(%d idx)" % (x["eid"], "S" if x["eid"] in number else "", x["indices"]) for x in same))


main()
