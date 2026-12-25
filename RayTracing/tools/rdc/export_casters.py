"""Which of the draws reference's sections the game casts shadows with, and which it cuts out by a mask there
(docs/recon.md, "What casts the game's shadows"), from tools/rdc_draw_targets.py's list of the capture's draws or
rdc_draw_pipelines.py's draws.json (which does not say what a pixel shader reads: none is masked by it): a section casts when a shadow depth draw (its vertex shader binds ShadowDepthPass) draws the same index buffer range,
and is masked when such a draw's pixel shader reads Material_Texture2D_5: the add-on's own rules in game.

python tools/export_casters.py <draw_targets.json> <draws reference folder>
Writes casters.txt into the reference folder: per draw of its manifest, the event, 1 (casts) or 0, 1 (masked) or 0.
"""

import json
import os
import sys


def main():
    targets, reference = sys.argv[1], sys.argv[2]
    draws = json.load(open(targets))
    by_event = {r["eid"]: r for r in draws}

    def key(r):
        if "numIndices" in r:
            return r["ib"][0], r["ib"][1] + r["indexOffset"] * r["ib"][2], r["numIndices"]
        return r["ib"]["resource"], r["ib"]["offset"] + r["indexOffset"] * r["ib"]["stride"], r["indices"]

    casters, masked = set(), set()
    for r in draws:
        if "ShadowDepthPass" not in r.get("bindings", r.get("cbs", ())):
            continue
        casters.add(key(r))
        if "Material_Texture2D_5" in r.get("psBindings", []):
            masked.add(key(r))
    events = [int(line.split()[0]) for line in open(os.path.join(reference, "manifest.txt")) if line.strip()]
    lines = []
    for e in events:
        k = key(by_event[e])
        lines.append("%d %d %d" % (e, 1 if k in casters else 0, 1 if k in masked else 0))
    with open(os.path.join(reference, "casters.txt"), "w") as f:
        f.write("\n".join(lines) + "\n")
    cast = sum(line.split()[1] == "1" for line in lines)
    cut = sum(line.split()[2] == "1" for line in lines)
    print(
        "%d draws, %d cast shadows in the game (%d of them cut out by a mask), %d do not; %d shadow depth sections"
        % (len(lines), cast, cut, len(lines) - cast, len(casters))
    )


main()
