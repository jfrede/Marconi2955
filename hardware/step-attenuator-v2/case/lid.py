#!/usr/bin/env python3
"""Shielding lid of the step attenuator V2.0, written as STEP files (needs cadquery).

Dimensions in mm, seen from above on the component side with J1 OUT on the left: x from the
left edge of the board to the right, y from the lower edge up, z = 0 is the board surface.
"""
import os
import cadquery as cq

LENGTH, WIDTH = 110.0, 20.0          # the board is 125 x 20, J2 stays outside
DEPTH = 5.0                          # chambers
RIM = 1.0                            # walls along the board edge
WALL = 3.0                           # walls between the stages
WALLS = [30.8, 46.93, 63.06, 79.19]  # centers, between U1 to U5
END_WALL = 3.0                       # towards J2
TOOL_R = 1.5                         # inside corners
SLOT_W, SLOT_H = 2.0, 1.5            # slot for the 50 ohm line
M2_BOARD = ([(2.7, 2.7), (2.7, 17.3)] + [(x, y) for x in WALLS for y in (4.0, 16.0)]
            + [(108.5, 4.0), (108.5, 14.0)])
M3_SIDE = [9.0, 99.0]                # chassis, z = 10, on the side of FB1 to FB5 and R1


def box(x0, x1, y0, y1, z0, z1):
    return cq.Workplane("XY", origin=((x0 + x1) / 2, (y0 + y1) / 2, z0)).box(
        x1 - x0, y1 - y0, z1 - z0, centered=(True, True, False))


def bosses(points, d):
    return cq.Workplane("XY").pushPoints(points).circle(d / 2).extrude(DEPTH)


def lid(height, side_threads):
    body = box(0, LENGTH, 0, WIDTH, 0, height).edges("|Z").fillet(1.0)
    solid = bosses(M2_BOARD, 4.2)
    for y0, y1 in ((0, 2.7), (WIDTH - 2.7, WIDTH)):  # close the gap behind the two corner bosses
        solid = solid.union(box(0, 2.7, y0, y1, 0, DEPTH))
    edges = [RIM] + [e for x in WALLS for e in (x - WALL / 2, x + WALL / 2)] + [LENGTH - END_WALL]
    for x0, x1 in zip(edges[::2], edges[1::2]):
        pocket = box(x0, x1, RIM, WIDTH - RIM, 0, DEPTH).cut(solid)
        outline = pocket.faces("<Z").wires()
        # inwards and outwards again by the tool radius rounds all inside corners
        outline = cq.Workplane("XY").add(outline.vals()).toPending()
        tool = outline.offset2D(-TOOL_R, "arc").offset2D(TOOL_R, "arc").extrude(DEPTH)
        body = body.cut(tool)
    for x in WALLS:
        body = body.cut(box(x - 4, x + 4, WIDTH / 2 - SLOT_W / 2, WIDTH / 2 + SLOT_W / 2, 0, SLOT_H))
    body = body.cut(cq.Workplane("XY").pushPoints(M2_BOARD).circle(0.8).extrude(min(8.0, height - 2.0)))
    if side_threads:
        for x in M3_SIDE:
            body = body.cut(cq.Workplane("XZ", origin=(x, WIDTH, 10)).circle(1.25).extrude(8.0))
    return body


if __name__ == "__main__":
    here = os.path.dirname(os.path.abspath(__file__))
    for name, height, side in (("lid-14mm", 14.0, True), ("lid-7mm", 7.0, False)):
        part = lid(height, side)
        assert part.solids().size() == 1 and part.val().isValid()
        bb, v = part.val().BoundingBox(), part.val().Volume()
        print(f"{name}: {bb.xlen:.1f} x {bb.ylen:.1f} x {bb.zlen:.1f} mm, {v * 2.7e-3:.0f} g")
        cq.exporters.export(part, os.path.join(here, name + ".step"))
