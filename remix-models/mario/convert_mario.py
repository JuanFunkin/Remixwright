#!/usr/bin/env python3
"""Turns the Mario recreation model (OBJ, no skeleton) into the files the "Mario" player model draws.

Usage (from the repository root): python3 remix-models/mario/convert_mario.py
Needs numpy, Pillow and pymeshlab. Writes soh/assets/custom/remix/mario/{adult,child}.rlnk (packed into soh.o2r).

The model is cut at the joints and every piece follows one of Link's limbs, in the format of the Link models (see
../link/convert.py). Mario's limbs are much shorter than Link's, so the game shortens the skeleton while he is used:
the factors below have to match kMarioShape in soh/soh/Enhancements/Remix/RemixLinkModel.cpp.
"""
import copy
import json
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw

HERE = Path(__file__).resolve().parent
sys.path.append(str(HERE.parent / "link"))
import convert as link  # noqa: E402

OUT = HERE.parent.parent / "soh/assets/custom/remix/mario"

# scale: game units per model unit. leg, arm, hip_width: factors on the game's bone lengths
AGES = {
    "child": dict(scale=66.0, leg=0.43, arm=0.50, hip_width=1.39),
    "adult": dict(scale=95.0, leg=0.35, arm=0.48, hip_width=1.49),
}

# Rig entries (PLAYER_LIMB_* - 1) whose offset from the parent is a piece of a leg or an arm
LEG_OFFSETS = (2, 4, 5, 7, 8)
THIGH_OFFSETS = (3, 6)
ARM_OFFSETS = (14, 15, 17, 18)

# Joints of the T pose in the model's own units: (to Mario's left, up, to the front)
LEFT_JOINTS = {
    "leg": (4.0, 13.2, 0.0), "knee": (4.0, 8.6, 0.0), "ankle": (4.0, 3.8, 0.0),
    "arm": (7.0, 26.3, -1.3), "elbow": (11.2, 26.3, -1.3), "wrist": (15.4, 26.3, -1.3),
}
SPINE = (0.0, 17.0, 1.0)


def joints():
    """Names and positions the way reference_pose wants them (z up, facing -y)."""
    found = {"Spine": SPINE, "Ph_Cap_3": (0, 40, -5), "Ph_Cap_6": (0, 35, -5)}
    for name, (x, up, front) in LEFT_JOINTS.items():
        for side, sign in (("Left", 1), ("Right", -1)):
            found[f"{side} {name}"] = (x * sign, up, front)
    for side, sign in (("L", 1), ("R", -1)):
        x, up, front = LEFT_JOINTS["wrist"]
        found["Finger_C_1_" + side] = ((x + 5) * sign, up, front)
        found["Finger_A_2_" + side] = ((x + 2) * sign, up, front + 3)
    names = list(found)
    return names, np.array([(x, -front, up) for x, up, front in found.values()], float)


def load_obj():
    """Triangles as (material, [(x, y, z, u, v)] * 3), positions in model space."""
    V, T, faces, material = [], [], [], None
    for line in (HERE / "mario.obj").read_text().split("\n"):
        p = line.split()
        if not p:
            continue
        if p[0] == "v":
            x, up, front = map(float, p[1:4])
            V.append((x, -front, up))
        elif p[0] == "vt":
            # OBJ counts v from the bottom of the texture
            T.append((float(p[1]), 1.0 - float(p[2])))
        elif p[0] == "usemtl":
            material = p[1]
        elif p[0] == "f":
            faces.append((material, np.array([V[int(c.split("/")[0]) - 1] + T[int(c.split("/")[1]) - 1]
                                              for c in p[1:4]])))
    return faces


def components(faces):
    """For every triangle, the connected piece of the model it belongs to."""
    parent = {}

    def find(a):
        while parent.setdefault(a, a) != a:
            parent[a] = parent[parent[a]]
            a = parent[a]
        return a

    keys = [[tuple(np.round(c[:3], 3)) for c in tri] for _, tri in faces]
    for k in keys:
        for other in k[1:]:
            parent[find(other)] = find(k[0])
    return [find(k[0]) for k in keys]


def cut(triangles, axis, value):
    """Splits the triangles that cross a plane, so that a joint has vertices to bend at."""
    out = []
    for tri in triangles:
        side = np.where(np.abs(tri[:, axis] - value) < 0.15, 0, np.sign(tri[:, axis] - value))
        if not (side > 0).any() or not (side < 0).any():
            out.append(tri)
            continue
        halves = {1: [], -1: []}
        for i in range(3):
            a, b = tri[i], tri[(i + 1) % 3]
            sa, sb = side[i], side[(i + 1) % 3]
            for s in (1, -1):
                if sa * s >= 0:
                    halves[s].append(a)
            if sa * sb < 0:
                middle = a + (b - a) * (value - a[axis]) / (b[axis] - a[axis])
                halves[1].append(middle)
                halves[-1].append(middle)
        for polygon in halves.values():
            for i in range(1, len(polygon) - 1):
                out.append(np.array([polygon[0], polygon[i], polygon[i + 1]]))
    return out


def ramp(value, start, end):
    return float(np.clip((value - start) / (end - start), 0.0, 1.0))


def body_weights(p):
    """How much each of Link's limbs moves a point of the body piece."""
    w = np.zeros(link.FIRST_BLEND)
    x, up = p[0], p[2]
    left = x > 0
    reach = abs(x)

    if up > 20.0 and reach > 6.4:
        upper, fore = (link.L_UPPER, link.L_FORE) if left else (link.R_UPPER, link.R_FORE)
        if reach < 9.0:
            share = ramp(reach, 6.4, 8.4)
            w[link.TORSO], w[upper] = 1 - share, share
        else:
            share = ramp(reach, 10.2, 12.2)
            w[upper], w[fore] = 1 - share, share
        return w

    thigh, shin, foot = ((link.L_THIGH, link.L_SHIN, link.L_FOOT) if left else
                         (link.R_THIGH, link.R_SHIN, link.R_FOOT))
    if up > 14.5 or (reach < 1.2 and up > 9.0):
        share = ramp(up, 16.0, 19.0)
        w[link.WAIST], w[link.TORSO] = 1 - share, share
    elif up > 10.8:
        share = ramp(up, 11.6, 14.8)
        w[thigh], w[link.WAIST] = 1 - share, share
    elif up > 6.0:
        share = ramp(up, 7.6, 9.6)
        w[shin], w[thigh] = 1 - share, share
    else:
        share = ramp(up, 3.6, 5.2)
        w[foot], w[shin] = 1 - share, share
    return w


def eye_textures(image):
    """The one face texture, and copies of it with the eyelids lowered: open, half, closed."""
    open_eyes = image.convert("RGBA").resize((256, 512), Image.BICUBIC)
    pixels = np.array(open_eyes)
    skin = tuple(int(c) for c in np.median(pixels[288:312, 100:156, :3], axis=(0, 1)))
    brows = pixels[..., :3].astype(int).sum(2) < 150
    brows[115:] = False  # the pupils are dark too

    def lowered(amount):
        out = open_eyes.copy()
        draw = ImageDraw.Draw(out)
        for left, right in ((19, 100), (156, 237)):
            eye = Image.new("L", out.size)
            ImageDraw.Draw(eye).ellipse((left, 80, right, 250), fill=255)
            mask = np.array(eye)
            edge = int(80 + 170 * amount)
            mask[edge:] = 0
            mask[brows] = 0
            out.paste(skin + (255,), (0, 0), Image.fromarray(mask))
            # the lashes: a dark curve along the lid's edge
            half = (right - left) / 2 * np.sqrt(max(1 - ((min(edge, 225) - 165) / 85) ** 2, 0.2))
            middle = (left + right) / 2
            draw.arc((middle - half, edge - 26, middle + half, edge + 4), 15, 165, fill=(70, 35, 20, 255), width=8)
        return out

    return [open_eyes, lowered(0.5), lowered(0.98)]


def scaled_rig(rig, age, settings):
    out = copy.deepcopy(rig)
    limbs = out[age]["limbs"]
    for i in LEG_OFFSETS:
        limbs[i]["position"] = [v * settings["leg"] for v in limbs[i]["position"]]
    for i in THIGH_OFFSETS:
        x, y, z = limbs[i]["position"]
        limbs[i]["position"] = [x * settings["leg"], y * settings["leg"], z * settings["hip_width"]]
    for i in ARM_OFFSETS:
        limbs[i]["position"] = [v * settings["arm"] for v in limbs[i]["position"]]
    return out


def convert(age, settings, rig):
    names, positions = joints()
    scale = settings["scale"]
    ref = link.reference_pose(scaled_rig(rig, age, settings), age, names, positions, scale)

    faces = load_obj()
    piece = components(faces)
    groups = {}
    for (material, tri), c in zip(faces, piece):
        groups.setdefault(c, []).append((material, tri))

    atlas = Image.open(HERE / "mario_all.png").resize((256, 256), Image.BICUBIC)
    eyes = eye_textures(Image.open(HERE / "mario_eye.png"))
    textures = [(256, False, True, link.encode_texture(atlas, 256, False, True))]
    textures += [(256, False, False, link.encode_texture(e, 256, False, False)) for e in eyes]
    eye_texture = {e: 1 + {"half": 1, "closed": 2, "wincing": 2}.get(e, 0) for e in link.EYES}

    chunks, blends = {c: [] for c in link.CHUNKS}, {}

    def add(chunk_names, texture, triangles, weigh):
        """Indexes a list of triangles and writes it to every named chunk."""
        corners = np.array(triangles).reshape(-1, 5)
        unique, index = np.unique(corners.round(5), axis=0, return_inverse=True)
        P, U, I = unique[:, :3], unique[:, 3:], index.reshape(-1, 3)
        base, moved = link.bind_limbs(np.array([weigh(p) for p in P]), blends)
        for name in chunk_names:
            link.emit(chunks[name], ref, scale, blends, texture, 256, P, I, U[I], base, moved)

    def rigid(limb):
        return lambda p: np.eye(link.FIRST_BLEND)[limb]

    for group in groups.values():
        atlas_part = [t for m, t in group if m == "mat0"]
        eye_part = [t for m, t in group if m != "mat0"]
        points = np.array([t for _, t in group]).reshape(-1, 5)
        middle = (points[:, :3].min(0) + points[:, :3].max(0)) / 2

        if abs(middle[0]) > 14:
            side = "left" if middle[0] > 0 else "right"
            hand = link.L_HAND if middle[0] > 0 else link.R_HAND
            # His gloves are the only hands he has
            add((side + "_open", side + "_fist"), 0, atlas_part, rigid(hand))
        elif points[:, 2].min() > 26:
            if atlas_part:
                add(("body",), 0, atlas_part, rigid(link.HEAD))
            if eye_part:
                for e in link.EYES:
                    add(("eyes_" + e,), eye_texture[e], eye_part, rigid(link.HEAD))
        else:
            for value in (6.4, 8.4, 10.2, 12.2):
                for sign in (1, -1):
                    atlas_part = cut(atlas_part, 0, sign * value) if value > 6.4 else atlas_part
            for value in (4.4, 8.6, 13.2, 17.5):
                atlas_part = cut(atlas_part, 2, value)
            add(("body",), 0, atlas_part, body_weights)

    size = link.write_model(OUT / f"{age}.rlnk", ref, scale, textures, blends, chunks)
    print(age, "blends", len(blends), "bytes", size,
          {c: sum(len(b[1][1]) for b in chunks[c]) for c in ("body", "left_open", "right_open", "eyes_open")})

    # How far the root has to come down for the soles to stay on the floor
    limbs, idle = rig[age]["limbs"], rig[age]["idle"]
    R, position = link.rot_zyx(idle[1]), np.zeros(3)
    for i in (1, 2, 3, 4, 5):
        position = position + R @ np.array(limbs[i]["position"], float)
        if i < 5:
            R = R @ link.rot_zyx(idle[i + 1])
    drop = -position[1]
    ankle = LEFT_JOINTS["ankle"][1] * scale
    print(age, "root factor", round((drop * settings["leg"] + ankle) / limbs[0]["position"][1], 3))


if __name__ == "__main__":
    rig = json.loads((HERE.parent / "link" / "link_rig.json").read_text())
    for age, settings in AGES.items():
        convert(age, settings, rig)
