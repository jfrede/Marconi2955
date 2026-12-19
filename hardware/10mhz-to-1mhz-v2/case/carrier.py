#!/usr/bin/env python3
"""Carrier for the 10 MHz to 1 MHz converter v2, written as an STL file (needs manifold3d).

The board is screwed onto the carrier with M3 screws into heat-set inserts, and the carrier is
glued into the instrument.

Dimensions in mm, seen from above on the component side with J1 on the left: x from the left
edge of the board to the right, y from the lower edge up, z = 0 is the underside of the carrier.
"""
import os
import struct

import manifold3d as m3

BOARD_L, BOARD_W = 55.0, 30.0
MARGIN = 1.0                          # plate beyond the board edge, so the bosses fit
CORNER_R = 2.0
PLATE = 2.0                           # plate thickness
BOSS_H = 5.0                          # total height at the inserts, board rests on top
BOSS_D = 9.0
INSERT_D, INSERT_DEPTH = 5.0, 4.0     # M3 heat-set insert, 1 mm left below it
HOLES = [(4.0, 4.0), (51.0, 4.0), (4.0, 26.0), (51.0, 26.0)]

SEG = 96


def rounded_rect(x0, y0, x1, y1, r):
    sq = m3.CrossSection.square((x1 - x0 - 2 * r, y1 - y0 - 2 * r)).translate((x0 + r, y0 + r))
    return sq.offset(r, m3.JoinType.Round, quality=SEG)


def cylinder(x, y, d, z0, z1):
    return m3.Manifold.cylinder(z1 - z0, d / 2, d / 2, SEG).translate((x, y, z0))


def build():
    outline = rounded_rect(-MARGIN, -MARGIN, BOARD_L + MARGIN, BOARD_W + MARGIN, CORNER_R)
    body = outline.extrude(PLATE)
    for x, y in HOLES:
        body += cylinder(x, y, BOSS_D, 0, BOSS_H)
    for x, y in HOLES:
        body -= cylinder(x, y, INSERT_D, BOSS_H - INSERT_DEPTH, BOSS_H + 1)
    return body


def write_stl(manifold, path):
    mesh = manifold.to_mesh()
    verts, tris = mesh.vert_properties[:, :3], mesh.tri_verts
    with open(path, "wb") as f:
        f.write(b"10MHz_to_1MHz_v2 carrier".ljust(80, b" "))
        f.write(struct.pack("<I", len(tris)))
        for a, b, c in tris:
            pa, pb, pc = verts[a], verts[b], verts[c]
            u, v = pb - pa, pc - pa
            n = (u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0])
            ln = sum(k * k for k in n) ** 0.5 or 1.0
            f.write(struct.pack("<12fH", *(k / ln for k in n), *pa, *pb, *pc, 0))


if __name__ == "__main__":
    body = build()
    out = os.path.join(os.path.dirname(os.path.abspath(__file__)), "carrier.stl")
    write_stl(body, out)
    print(out, "volume %.0f mm3" % body.volume(), "genus", body.genus())
