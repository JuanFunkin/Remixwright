#!/usr/bin/env python3
"""Builds the Kasane Teto mod: replaces adult and young Link's body with Teto, for any Ship of Harkinian.

Usage (from the repository root): python3 mods/teto/build_mod.py ADULT.glb CHILD.glb [OUT.o2r]
ADULT.glb is "Kasane Teto" by Tigerar1, CHILD.glb is the "utau teto doll" model; see README.md.
Needs numpy, Pillow and pymeshlab.

The mod only holds ordinary resources (XML display lists and vertices, raw textures) under the paths of Link's own
limbs, so no code is needed to load it. The models have no skeleton: every vertex follows one of Link's limbs, and a
triangle that spans a joint loads its other vertices with the matrix of their limb, as the game's own Link does.
"""
import json
import struct
import sys
import zipfile
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFilter

HERE = Path(__file__).resolve().parent
sys.path.append(str(HERE.parent.parent / "remix-models" / "link"))
import convert as link  # noqa: E402
import glb  # noqa: E402

# Order in which the skeleton hands out matrices (segment 0x0D): every limb that has a display list
MATRIX_ORDER = (link.WAIST, link.R_THIGH, link.R_SHIN, link.R_FOOT, link.L_THIGH, link.L_SHIN, link.L_FOOT,
                link.HEAD, link.HAT, 12, link.L_UPPER, link.L_FORE, link.L_HAND, link.R_UPPER, link.R_FORE,
                link.R_HAND, 19, link.TORSO)
COLLAR = 12

PARTS = {
    "adult": {link.WAIST: "Waist", link.R_THIGH: "RightThigh", link.R_SHIN: "RightLeg", link.R_FOOT: "RightFoot",
              link.L_THIGH: "LeftThigh", link.L_SHIN: "LeftLeg", link.L_FOOT: "LeftFoot", link.HEAD: "Head",
              link.HAT: "Hat", COLLAR: "Collar", link.L_UPPER: "LeftShoulder", link.L_FORE: "LeftArm",
              link.R_UPPER: "RightShoulder", link.R_FORE: "RightArm", link.TORSO: "Torso"},
    "child": {link.WAIST: "Waist", link.R_THIGH: "RightThigh", link.R_SHIN: "RightShin", link.R_FOOT: "RightFoot",
              link.L_THIGH: "LeftThigh", link.L_SHIN: "LeftShin", link.L_FOOT: "LeftFoot", link.HEAD: "Head",
              link.HAT: "Hat", COLLAR: "Collar", link.L_UPPER: "LeftShoulder", link.L_FORE: "LeftForearm",
              link.R_UPPER: "RightShoulder", link.R_FORE: "RightForearm", link.TORSO: "Torso"},
}
# The hands without anything in them. Hands that hold an item come with the item in one display list, which a mod
# can only replace as a whole, so those keep the game's own
HANDS = {
    "adult": {link.L_HAND: ("LeftHand", "LeftHandClosed"), link.R_HAND: ("RightHand", "RightHandClosed")},
    "child": {link.L_HAND: ("LeftHand", "LeftFist", "LeftHandUp"), link.R_HAND: ("RightHand", "RightHandClosed")},
}
FOLDER = {"adult": ("object_link_boy", "gLinkAdult"), "child": ("object_link_child", "gLinkChild")}

# scale: game units per model unit. Joints of the model's left side: (to its left, up, to the front)
SETTINGS = {
    "adult": dict(scale=69.0, spine=62.0, joints={
        "leg": (4.3, 53.0, 0.0), "knee": (4.3, 28.0, 0.0), "ankle": (4.3, 7.4, 0.0),
        "arm": (6.7, 76.8, -0.3), "elbow": (17.5, 70.0, -0.3), "wrist": (28.2, 63.3, -0.3)},
                  head_drop=0.45, hand_size=None, mouth=(82.85, 2.0, 1.5)),
    "child": dict(scale=3400.0, spine=0.62, head=(0.83, 0.8), joints={
        "leg": (0.085, 0.47, 0.0), "knee": (0.085, 0.31, 0.0), "ankle": (0.085, 0.14, 0.0),
        "arm": (0.10, 0.80, 0.0), "elbow": (0.185, 0.675, 0.0), "wrist": (0.267, 0.468, 0.01)},
                  head_drop=0.0, hand_size=1.15, mouth=(0.843, 0.095, 0.06)),
}


def legs(p, joints, foot_top):
    """Limb of a point of a leg."""
    side = (link.L_THIGH, link.L_SHIN, link.L_FOOT) if p[0] > 0 else (link.R_THIGH, link.R_SHIN, link.R_FOOT)
    if p[1] > joints["knee"][1]:
        return side[0]
    return side[1] if p[1] > foot_top else side[2]


def arm(p, joints):
    """Limb of a point of an arm (or of the shoulder next to it)."""
    shoulder, elbow, wrist = (np.array(joints[n][:2]) for n in ("arm", "elbow", "wrist"))
    if abs(p[0]) < shoulder[0] * 1.1:
        return link.TORSO
    axis = (wrist - shoulder) / np.linalg.norm(wrist - shoulder)
    along = np.dot(np.array([abs(p[0]), p[1]]) - shoulder, axis)
    if along < np.linalg.norm(elbow - shoulder):
        return link.L_UPPER if p[0] > 0 else link.R_UPPER
    return link.L_FORE if p[0] > 0 else link.R_FORE


def adult_limbs(mesh, number, P):
    """One limb for every vertex of the adult model. P is centered: x to its left, y up."""
    joints = SETTINGS["adult"]["joints"]
    limbs = np.zeros(len(P), int)
    pieces = glb_components(mesh)
    for piece in np.unique(pieces):
        pick = np.nonzero(pieces == piece)[0]
        low, high = P[pick].min(0), P[pick].max(0)
        middle = (low + high) / 2
        for v in pick:
            p = P[v]
            torso = link.TORSO if p[1] > 62 else link.WAIST
            if number in (2, 6):  # hair and face
                limb = link.HEAD
            elif number == 0:
                if abs(middle[0]) > 27:
                    limb = link.L_HAND if p[0] > 0 else link.R_HAND
                elif p[1] > 79.8 and abs(p[0]) < 2.3:  # top of the neck
                    limb = link.HEAD
                else:
                    limb = link.WAIST if high[1] < 59 else torso
            elif number == 1:  # boots, and the ribbon on one thigh
                if low[1] > 40:
                    limb = link.L_THIGH if p[0] > 0 else link.R_THIGH
                else:
                    limb = legs(p, joints, 8.0)
            elif number == 5:  # thighs
                limb = link.WAIST if p[1] > 51 else legs(p, joints, 8.0)
            elif number == 3 and abs(middle[0]) < 3:  # tie knot
                limb = link.TORSO
            else:  # sleeves, cuffs, shoulders
                limb = arm(p, joints)
            limbs[v] = limb
    return limbs


def child_limbs(mesh, number, P):
    """One limb for every vertex of the doll. Its mesh numbers are the order of the parts in the file."""
    joints = SETTINGS["child"]["joints"]
    limbs = np.zeros(len(P), int)
    pieces = glb_components(mesh)
    for piece in np.unique(pieces):
        pick = np.nonzero(pieces == piece)[0]
        low, high = P[pick].min(0), P[pick].max(0)
        middle = (low + high) / 2
        for v in pick:
            p = P[v]
            torso = link.TORSO if p[1] > 0.62 else link.WAIST
            if number in (12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 24):  # head, face and hair
                limb = link.HEAD
            elif number == 23:  # headset microphone
                limb = link.HEAD
            elif number in (10, 11):  # boots
                limb = legs(p, joints, 0.15)
            elif number in (8, 9):  # ribbon on one thigh
                limb = link.L_THIGH if p[0] > 0 else link.R_THIGH
            elif number in (6, 7):  # hem of the dress
                limb = link.WAIST
            elif number in (3, 4, 5):  # dress and its trim
                limb = torso
            elif number == 0:  # skin: hands, thighs, shoulders, neck
                if abs(middle[0]) < 0.03 and high[1] > 0.8:  # neck
                    limb = link.HEAD if p[1] > 0.8 else link.TORSO
                elif abs(middle[0]) > 0.24:
                    limb = link.L_HAND if p[0] > 0 else link.R_HAND
                elif high[1] < 0.5:
                    limb = link.WAIST if p[1] > 0.45 else legs(p, joints, 0.15)
                else:
                    limb = arm(p, joints)
            else:  # sleeves, cuffs, the number on the arm
                limb = arm(p, joints)
            limbs[v] = limb
    return limbs


def glb_components(mesh):
    """For every vertex, the connected piece of the mesh it belongs to."""
    _, welded = np.unique(mesh["P"].round(4), axis=0, return_inverse=True)
    welded = welded.ravel()
    parent = list(range(welded.max() + 1))

    def find(a):
        while parent[a] != a:
            parent[a] = parent[parent[a]]
            a = parent[a]
        return a

    for t in mesh["I"]:
        for other in t[1:]:
            parent[find(welded[other])] = find(welded[t[0]])
    return np.array([find(a) for a in welded])


# The eight eye states and four mouth states of the game, by the name of the texture it shows for each
EYE_TEXTURES = ("Open", "Half", "Closedf", "RollLeft", "RollRight", "Shock", "Unk1", "Unk2")
MOUTH_TEXTURES = ("Mouth1", "Mouth2", "Mouth3", "Mouth4")


LIPS = ((-1.5, 81.9), (1.5, 83.6))  # where the adult face has its lips drawn
# Folds of the adult face that the light would draw behind an expression: the lips, and the rim of each eye
FOLDS = (((-1.7, 81.5), (1.7, 83.7)), ((-4.4, 84.0), (-0.9, 87.9)), ((0.9, 84.0), (4.4, 87.9)))


def face_parts(age, meshes, center):
    """Splits the face into eyes, mouth and the skin behind them. The eyes are (mesh number, triangle, (positions
    3x3, uvs 3x2, material), layer), layer being the eyeball, the iris or the lashes around them."""
    eyes, mouth, skin = [], [], []
    for number, mesh in enumerate(meshes):
        P = mesh["P"] - center
        pieces = glb_components(mesh)
        for t in mesh["I"]:
            tri = (P[t], mesh["U"][t], mesh["mat"])
            if age == "adult" and number == 6:
                part = P[pieces == pieces[t[0]]]
                high, middle = part[:, 1].max(), (part.min(0) + part.max(0)) / 2
                x, y = P[t][:, 0].mean(), P[t][:, 1].mean()
                if len(part) < 100 and high < 83.5:
                    mouth.append((number, t))
                elif len(part) < 100 and high < 87.8 and abs(middle[0]) > 1:
                    eyes.append((number, t, tri, "ball"))
                elif 1 < abs(x) < 4.8 and 83.8 < y < 88 and sample(tri).sum() < 150:  # the black around an eye
                    eyes.append((number, t, tri, "lashes"))
                else:
                    skin.append(tri)
            elif age == "child" and number in (13, 14, 15):
                eyes.append((number, t, tri, {13: "ball", 14: "lashes", 15: "iris"}[number]))
            elif age == "child" and number == 18:
                mouth.append((number, t))
            elif age == "child" and number == 12:
                skin.append(tri)
    return eyes, mouth, skin


def sample(triangle):
    """The color in the middle of a triangle."""
    _, U, material = triangle
    if material["image"] is None:
        return np.array(material["color"][:3], int)
    texels = np.array(material["image"])
    u, v = U.mean(0)
    return texels[int(np.floor(v * texels.shape[0])) % texels.shape[0],
                  int(np.floor(u * texels.shape[1])) % texels.shape[1], :3].astype(int)


def raster(triangles, low, high, size):
    """Front view of some triangles inside the box low..high, as an RGBA array, and the depth of every pixel."""
    w, h = size
    image = np.zeros((h, w, 4))
    depth = np.full((h, w), -1e30)
    gx, gy = np.meshgrid(low[0] + (np.arange(w) + 0.5) / w * (high[0] - low[0]),
                         high[1] - (np.arange(h) + 0.5) / h * (high[1] - low[1]))
    for P, U, material in triangles:
        x, y = P[:, 0], P[:, 1]
        den = (y[1] - y[2]) * (x[0] - x[2]) + (x[2] - x[1]) * (y[0] - y[2])
        if abs(den) < 1e-12:
            continue
        a = ((y[1] - y[2]) * (gx - x[2]) + (x[2] - x[1]) * (gy - y[2])) / den
        b = ((y[2] - y[0]) * (gx - x[2]) + (x[0] - x[2]) * (gy - y[2])) / den
        weights = np.stack([a, b, 1 - a - b], -1)
        inside = (weights >= -1e-4).all(-1)
        z = weights @ P[:, 2]
        if material["image"] is None:
            color = np.broadcast_to(np.append(material["color"], 255), (h, w, 4))
        else:
            texels = np.array(material["image"])
            th, tw = texels.shape[:2]
            uv = weights @ U
            color = texels[(np.floor(uv[..., 1] * th).astype(int)) % th, (np.floor(uv[..., 0] * tw).astype(int)) % tw]
        ok = inside & (z > depth) & (color[..., 3] >= 100)
        image[ok], depth[ok] = color[ok], z[ok]
    return image, depth


def eye_textures(eyes, skin, skin_triangles, cutout):
    """The open eyes seen from the front, and the other seven states painted from them. With cutout, what is not
    eye stays see-through, to be laid on a face that is whole behind it; without, it is painted like skin."""
    size, big = (128, 64), (512, 256)
    points = np.concatenate([e[2][0] for e in eyes])
    low, high = points.min(0), points.max(0)
    layers, depths = {}, {}
    for layer in ("ball", "iris", "lashes"):
        triangles = [e[2] for e in eyes if e[3] == layer]
        image = np.zeros((big[1], big[0], 4))
        depth = np.full((big[1], big[0]), -1e30)
        if triangles:
            image, depth = raster(triangles, low, high, big)
        if cutout:  # what the whole face covered in the model stays covered
            _, face = raster(skin_triangles, low, high, big)
            image[depth < face] = 0
        layers[layer], depths[layer] = image, depth
    covered = np.any([v[..., 3] > 0 for v in layers.values()], axis=0)
    lash = (90, 25, 35, 255)
    halves = []
    for half in (slice(0, 256), slice(256, 512)):
        ys, xs = np.nonzero(covered[:, half])
        halves.append((half, int(xs.min()) + half.start, int(ys.min()), int(xs.max()) + half.start, int(ys.max())))

    def state(name):
        out = np.zeros((big[1], big[0], 4))
        if not cutout:
            out[:] = np.append(skin, 255)
        dx = {"RollLeft": 24, "RollRight": -24}.get(name, 0)
        dy = 24 if name == "Unk1" else 0
        ball, iris, lashes = layers["ball"], layers["iris"], layers["lashes"]
        inside = ball[..., 3] > 0
        if iris[..., 3].any():  # the iris moves over the white
            iris = np.roll(iris, (dy, dx), (0, 1))
        elif dx or dy:  # the iris is painted on the eyeball
            ball = np.where(inside[..., None], np.roll(ball, (dy, dx), (0, 1)), ball)
        out = np.where(inside[..., None], np.where(ball[..., 3:] > 0, ball, out), out)
        out = np.where((inside & (iris[..., 3] > 0))[..., None], iris, out)
        front = (lashes[..., 3] > 0) & (~inside | (depths["lashes"] >= depths["ball"]))
        out = np.where(front[..., None], lashes, out)

        lines = Image.new("RGBA", big)
        draw = ImageDraw.Draw(lines)
        for index, (half, left, top, right, bottom) in enumerate(halves):
            h = bottom - top
            if name in ("Half", "Closedf", "Unk2"):
                edge = top + int(h * (0.5 if name == "Half" else 1.0)) + 1
                lid = np.zeros_like(covered)
                lid[:edge, half] = covered[:edge, half]
                out[lid] = 0 if cutout else np.append(skin, 255)
            if name == "Half":
                draw.line((left + 8, top + h // 2, right - 8, top + h // 2), fill=lash, width=16)
            elif name == "Closedf":
                draw.arc((left + 8, top + h * 0.15, right - 8, top + h * 0.75), 15, 165, fill=lash, width=16)
            elif name == "Unk2":  # screwed shut: > <
                a, b = (left + 20, right - 20) if index == 0 else (right - 20, left + 20)
                draw.line((a, top + h * 0.3, b, top + h * 0.55, a, top + h * 0.8), fill=lash, width=16,
                          joint="curve")
        marks = np.array(lines)
        out[marks[..., 3] > 0] = marks[marks[..., 3] > 0]

        # Shrink, averaging only what is there
        blocks = out.reshape(size[1], 4, size[0], 4, 4)
        solid = blocks[..., 3:] > 0
        count = solid.sum(axis=(1, 3))
        small = np.zeros((size[1], size[0], 4))
        small[..., :3] = (blocks[..., :3] * solid).sum(axis=(1, 3)) / np.maximum(count, 1)
        small[..., 3] = np.where(count[..., 0] >= 8, 255, 0)
        return Image.fromarray(small.round().astype(np.uint8), "RGBA")

    return (low, high), [state(name) for name in EYE_TEXTURES]


def smooth_folds(P, normals):
    """Lips and eye sockets are also folds in the adult face, which the light would still draw around a shut eye
    or an open mouth: shade over them as if the skin were smooth, going by the face around each. P is (x left,
    y up, z front), normals (x, -front, y)."""
    front = P[:, 2] > 0
    terms = np.stack([np.ones(len(P)), P[:, 0], P[:, 1], P[:, 0] ** 2, P[:, 1] ** 2], axis=1)
    result = normals.copy()
    for low, high in FOLDS:
        def box(margin):
            return (front & (P[:, 0] > low[0] - margin) & (P[:, 0] < high[0] + margin)
                    & (P[:, 1] > low[1] - margin) & (P[:, 1] < high[1] + margin))
        inside = box(0)
        around = box(1.2) & ~inside
        smooth = terms[inside] @ np.linalg.lstsq(terms[around], normals[around], rcond=None)[0]
        result[inside] = smooth / np.linalg.norm(smooth, axis=1, keepdims=True)
    return result


def face_patch(skin_triangles, low, high, columns, rows, lift):
    """A grid lying on the face over the box low..high, lift in front of it: positions, uvs and triangles."""
    n = 129
    _, depth = raster(skin_triangles, low, high, (n, n))
    reach = max(1, int(n / max(columns, rows) / 2))
    P, U = [], []
    for r in range(rows + 1):
        for c in range(columns + 1):
            u, v = c / columns, r / rows
            # The furthest front the face comes near this point, so the patch never sinks into it
            px, py = int(round(u * (n - 1))), int(round(v * (n - 1)))
            near = depth[max(py - reach, 0):py + reach + 1, max(px - reach, 0):px + reach + 1]
            z = near.max() if near.max() > -1e29 else depth.max()
            P.append((low[0] + u * (high[0] - low[0]), high[1] - v * (high[1] - low[1]), z + lift))
            U.append((u, v))
    triangles = []
    for r in range(rows):
        for c in range(columns):
            a = r * (columns + 1) + c
            b = a + columns + 1
            triangles += [(a, b, a + 1), (a + 1, b, b + 1)]
    return np.array(P), np.array(U), np.array(triangles)


def erase_mouth(meshes, center, box_low, box_high):
    """Paints out the lips drawn on the adult face, which would show behind the mouths of the game."""
    mesh = meshes[6]
    P = mesh["P"] - center
    image = mesh["mat"]["image"]
    near, colors = [], []
    for t in mesh["I"]:
        x, y, z = P[t].mean(0)
        if box_low[0] < x < box_high[0] and box_low[1] < y < box_high[1] and z > 0:
            near.append(t)
            colors.append(sample((P[t], mesh["U"][t], mesh["mat"])))
    plain = np.median(colors, axis=0)  # the skin around the lips
    mask = Image.new("L", image.size)
    draw = ImageDraw.Draw(mask)
    for t, color in zip(near, colors):
        if np.abs(color - plain).sum() < 90:  # not the teeth or another part that shares the box
            uv = mesh["U"][t]
            uv = uv - np.floor(uv.min(0))
            draw.polygon([tuple(c) for c in uv * image.size], fill=255, outline=255)
    texels = np.array(image)
    pick = np.array(mask.filter(ImageFilter.MaxFilter(3))) > 0
    texels[pick & (np.abs(texels[..., :3].astype(int) - plain).sum(-1) > 6), :3] = plain.round()
    edited = Image.fromarray(texels, image.mode)
    for other in meshes:  # every mesh that draws with this texture
        if other["mat"]["index"] == mesh["mat"]["index"]:
            other["mat"]["image"] = edited


def mouth_textures():
    """Closed, half open, open and smiling, drawn over nothing: the face shows around them."""
    line, inside, tongue = (120, 45, 50, 255), (110, 25, 40, 255), (235, 120, 130, 255)
    images = []
    for name in MOUTH_TEXTURES:
        image = Image.new("RGBA", (256, 128))
        draw = ImageDraw.Draw(image)
        if name == "Mouth1":
            draw.arc((68, 0, 188, 72), 55, 125, fill=line, width=12)
        elif name == "Mouth4":
            draw.chord((68, 8, 188, 100), 0, 180, fill=inside, outline=line, width=8)
            draw.chord((98, 72, 158, 100), 180, 360, fill=tongue)
        else:
            box = (92, 36, 164, 90) if name == "Mouth2" else (76, 16, 180, 116)
            draw.ellipse(box, fill=inside, outline=line, width=8)
            middle, bottom = (box[0] + box[2]) / 2, box[3]
            draw.chord((middle - 30, bottom - 34, middle + 30, bottom - 8), 0, 180, fill=tongue)
        images.append(image.resize((64, 32), Image.LANCZOS))
    return images


def joints_for(settings):
    """Names and positions the way link.reference_pose wants them (z up, facing -y)."""
    s = settings["scale"]
    unit = 100.0 / s
    found = {"Spine": (0, settings["spine"], 0), "Ph_Cap_3": (0, 40 * unit, -5 * unit),
             "Ph_Cap_6": (0, 35 * unit, -5 * unit)}
    for name, (x, up, front) in settings["joints"].items():
        for side, sign in (("Left", 1), ("Right", -1)):
            found[f"{side} {name}"] = (x * sign, up, front)
    elbow, wrist = (np.array(settings["joints"][n], float) for n in ("elbow", "wrist"))
    along = (wrist - elbow) / np.linalg.norm(wrist - elbow) * 3 * unit
    for side, sign in (("L", 1), ("R", -1)):
        mirror = np.array([sign, 1, 1])
        found["Finger_C_1_" + side] = tuple((wrist + along) * mirror)
        found["Finger_A_2_" + side] = tuple((wrist + along / 2 + [0, 0, 2 * unit]) * mirror)
    return list(found), np.array([(x, -front, up) for x, up, front in found.values()], float)


def binary_texture(image):
    """An RGBA16 texture resource: the 64 byte header, then type, width, height, size and the texels."""
    header = struct.pack("<bbxxIIQ", 0, 0, 0x4F544558, 0, 0xDEADBEEFDEADBEEF).ljust(64, b"\0")
    w, h = image.size
    rgba = np.array(image).astype(float)
    c = (rgba[..., :3] / 255 * 31 + 0.5).astype(np.uint16)
    packed = (c[..., 0] << 11) | (c[..., 1] << 6) | (c[..., 2] << 1) | (rgba[..., 3] >= 100).astype(np.uint16)
    pixels = packed.astype(">u2").tobytes()
    return header + struct.pack("<IIII", 2, w, h, len(pixels)) + pixels


def material_image(material):
    """The texture to draw a material with. Materials that are a flat color get a small texture of that color."""
    image = material["image"]
    if image is None:
        return Image.new("RGBA", (8, 8), tuple(int(c) for c in material["color"]) + (255,)), False
    width, height = (min(256, 1 << int(np.log2(side))) for side in image.size)
    image = image.resize((width, height), Image.LANCZOS)
    cutout = image.getextrema()[3][0] < 100
    if cutout:
        # Color the see-through texels like the rest, so no dark fringe bleeds into the edges
        rgba = np.array(image)
        solid = rgba[..., 3] >= 100
        rgba[~solid, :3] = rgba[solid, :3].mean(0)
        image = Image.fromarray(rgba)
    return image, cutout


def element(name, **attributes):
    return "<%s %s/>" % (name, " ".join(f'{k}="{v}"' for k, v in attributes.items())) if attributes else f"<{name}/>"


def texture_commands(path, width, height):
    line = (width * 2 + 7) // 8
    wrap = dict(Cms0="G_TX_WRAP", Cms1="G_TX_NOMIRROR", Cmt0="G_TX_WRAP", Cmt1="G_TX_NOMIRROR")
    mask_s, mask_t = int(np.log2(width)), int(np.log2(height))
    rgba = dict(Format="G_IM_FMT_RGBA", Size="G_IM_SIZ_16b")
    extent = dict(Uls=0, Ult=0, Lrs=(width - 1) << 2, Lrt=(height - 1) << 2)
    return [
        element("SetTextureImage", Path=path, Width=width, **rgba),
        element("SetTile", Line=line, TMem=0, Tile=7, Palette=0, MaskS=mask_s, ShiftS=0, MaskT=mask_t, ShiftT=0,
                **rgba, **wrap),
        element("LoadSync"),
        element("LoadTile", T=7, **extent),
        element("PipeSync"),
        element("SetTile", Line=line, TMem=0, Tile=0, Palette=0, MaskS=mask_s, ShiftS=0, MaskT=mask_t, ShiftT=0,
                **rgba, **wrap),
        element("SetTileSize", T=0, **extent),
    ]


class Model:
    def __init__(self, age, path, rig):
        settings = SETTINGS[age]
        meshes = glb.load(path)
        everything = np.concatenate([m["P"] for m in meshes])
        center = (everything.min(0) + everything.max(0)) / 2
        center[1] = everything[:, 1].min()
        center[2] = 0 if age == "adult" else center[2]
        names, joints = joints_for(settings)
        self.ref = link.reference_pose(rig, age, names, joints, settings["scale"])
        self.scale = settings["scale"]
        self.textures = []  # (path, width, height, cutout)
        self.files = {}
        # limb -> list of (texture, [(vertex limb, x, y, z, s, t, nx, ny, nz)] * 3)
        self.triangles = {}
        keys = {}
        limbs_of = adult_limbs if age == "adult" else child_limbs
        folder, prefix = FOLDER[age]

        eyes, mouth, skin_triangles = face_parts(age, meshes, center)
        replaced = {(e[0], tuple(e[1])) for e in eyes + mouth}
        if age == "adult":
            erase_mouth(meshes, center, *LIPS)

        # Skin color: what the face shows beside the mouth
        mouth_y, mouth_w, mouth_h = settings["mouth"]
        side, _ = raster(skin_triangles, (-mouth_w, mouth_y - mouth_h / 4), (mouth_w, mouth_y + mouth_h / 4), (64, 16))
        cheek = side[..., :3][side[..., 3] > 0]
        skin = np.median(cheek[cheek.sum(1) > 400], axis=0).astype(int)

        for number, mesh in enumerate(meshes):
            material = mesh["mat"]["index"]
            keep = [t for t in mesh["I"] if (number, tuple(t)) not in replaced]
            P = mesh["P"] - center
            limbs = limbs_of(mesh, number, P)
            normals = link.vertex_normals(np.stack([P[:, 0], -P[:, 2], P[:, 1]], axis=1), mesh["I"])
            if age == "adult" and number == 6:
                normals = smooth_folds(P, normals)
            P = self.fit(settings, P, limbs)
            if not keep:
                continue
            if material not in keys:
                image, cutout = material_image(mesh["mat"])
                keys[material] = self.add_texture(f"objects/{folder}/teto/texture{len(self.textures)}", image, cutout)
            self.add(keys[material], P, mesh["U"], limbs, link.to_game(normals), keep)

        # Eyes and mouth use whatever texture the game puts in segments 8 and 9, which the mod replaces with these
        # The doll's face is a whole ball behind its eyes: they are laid on it, and leave no rim when shut.
        # The adult's eyes are holes in the face, so their own triangles stay and get the texture.
        flat = age == "child"
        (low, high), states = eye_textures(eyes, skin, skin_triangles, flat)
        for name, image in zip(EYE_TEXTURES, states):
            self.files[f"objects/{folder}/{prefix}Eyes{name}Tex"] = binary_texture(image)
        key = self.add_texture(">0x08000000", states[0], flat, keep_file=False)
        if flat:
            P, U, grid = face_patch(skin_triangles, low[:2], high[:2], 24, 10, (high[0] - low[0]) * 0.012)
            limbs = np.full(len(P), link.HEAD)
            normals = link.vertex_normals(np.stack([P[:, 0], -P[:, 2], P[:, 1]], axis=1), grid)
            normals = link.to_game(normals if normals[:, 1].mean() < 0 else -normals)
            self.add(key, self.fit(settings, P, limbs), U, limbs, normals, grid, wrap=False)
        else:
            for number, mesh in enumerate(meshes):
                triangles = [e[1] for e in eyes if e[0] == number]
                if not triangles:
                    continue
                P = mesh["P"] - center
                normals = link.vertex_normals(np.stack([P[:, 0], -P[:, 2], P[:, 1]], axis=1), mesh["I"])
                normals = smooth_folds(P, normals)
                uv = (P[:, :2] - (low[0], high[1])) / (high[0] - low[0], -(high[1] - low[1]))
                limbs = np.full(len(P), link.HEAD)
                self.add(key, self.fit(settings, P, limbs), uv, limbs, link.to_game(normals), triangles, wrap=False)

        # The mouth: a small patch lying on the face
        mouths = mouth_textures()
        for name, image in zip(MOUTH_TEXTURES, mouths):
            self.files[f"objects/{folder}/{prefix}{name}Tex"] = binary_texture(image)
        key = self.add_texture(">0x09000000", mouths[0], True, keep_file=False)
        box_low = (-mouth_w / 2, mouth_y - mouth_h / 2)
        box_high = (mouth_w / 2, mouth_y + mouth_h / 2)
        P, U, grid = face_patch(skin_triangles, box_low, box_high, 4, 3, mouth_w * 0.03)
        limbs = np.full(len(P), link.HEAD)
        normals = np.tile((0.0, 0.0, 1.0), (len(P), 1))
        self.add(key, self.fit(settings, P, limbs), U, limbs, normals, grid, wrap=False)

    def add_texture(self, path, image, cutout, keep_file=True):
        if keep_file:
            self.files[path] = binary_texture(image)
        self.textures.append((path, *image.size, cutout))
        return len(self.textures) - 1

    def fit(self, settings, P, limbs):
        """Changes of proportion, done on the model before it is split among the limbs."""
        head = (limbs == link.HEAD)[:, None]
        P = P.copy()
        if "head" in settings:
            # The doll's head is far bigger than young Link's: shrink it around the neck
            neck, factor = settings["head"]
            pivot = np.array([0, neck, 0])
            P = np.where(head, pivot + (P - pivot) * factor, P)
        P[:, 1] -= head[:, 0] * settings["head_drop"]
        if settings["hand_size"]:
            # Small hands in wide cuffs: grow them and set each one just past its wrist, the point it turns
            # around, so that turning it does not push it through the sleeve
            elbow, wrist = (np.array(settings["joints"][n]) for n in ("elbow", "wrist"))
            out = (wrist - elbow) / np.linalg.norm(wrist - elbow)
            for limb, sign in ((link.L_HAND, 1), (link.R_HAND, -1)):
                pick = limbs == limb
                if pick.any():
                    middle = (P[pick].min(0) + P[pick].max(0)) / 2
                    target = (wrist + out * 0.022) * (sign, 1, 1)
                    P[pick] = target + (P[pick] - middle) * settings["hand_size"]
        return P

    def add(self, texture, P, U, limbs, normals, triangles, wrap=True):
        width, height = self.textures[texture][1:3]
        game = link.to_game(np.stack([P[:, 0], -P[:, 2], P[:, 1]], axis=1))
        local, local_n = np.zeros_like(game), np.zeros_like(game)
        for limb in np.unique(limbs):
            origin, R, stretch = self.ref[limb]
            pick = limbs == limb
            v = (game[pick] - origin) @ R * self.scale
            v[:, 0] *= stretch
            local[pick] = v
            local_n[pick] = normals[pick] @ R
        assert np.abs(local).max() < 32000

        for t in triangles:
            uv = U[t] - np.floor(U[t].min(0)) if wrap else U[t]
            st = np.clip(np.round(uv * [width * 32, height * 32]), -32768, 32767).astype(int)
            corners = []
            for i, v in enumerate(t):
                n = np.clip(np.round(local_n[v] * 127), -127, 127).astype(int)
                p = np.round(local[v]).astype(int)
                corners.append((int(limbs[v]), *map(int, p), *map(int, st[i]), *map(int, n)))
            used = [c[0] for c in corners]
            # A hand is swapped for the game's own when it holds something: nothing that has to stay may be in it
            if any(u in (link.L_HAND, link.R_HAND) for u in used) and len(set(used)) > 1:
                owner = next(u for u in used if u not in (link.L_HAND, link.R_HAND))
            else:
                owner = max(used, key=lambda u: (used.count(u), u))
            self.triangles.setdefault(owner, []).append((texture, corners))


def display_list(model, limb, folder, name, files):
    """Writes the XML display list of one limb, and its vertices."""
    commands = [
        element("PipeSync"),
        element("SetCycleType", G_CYC_2CYCLE=1),
        element("SetRenderMode", Mode1="G_RM_FOG_SHADE_A", Mode2="G_RM_AA_ZB_OPA_SURF2"),
        element("Texture", S=65535, T=65535, Level=0, Tile=0, On=1),
        element("SetTextureLUT", Mode="G_TT_NONE"),
        element("SetCombineLERP", A0="G_CCMUX_TEXEL0", B0="G_CCMUX_0", C0="G_CCMUX_SHADE", D0="G_CCMUX_0",
                Aa0="G_ACMUX_0", Ab0="G_ACMUX_0", Ac0="G_ACMUX_0", Ad0="G_ACMUX_TEXEL0",
                A1="G_CCMUX_0", B1="G_CCMUX_0", C1="G_CCMUX_0", D1="G_CCMUX_COMBINED",
                Aa1="G_ACMUX_0", Ab1="G_ACMUX_0", Ac1="G_ACMUX_0", Ad1="G_ACMUX_COMBINED"),
        element("ClearGeometryMode", G_CULL_BACK=1, G_TEXTURE_GEN=1, G_TEXTURE_GEN_LINEAR=1),
        element("SetGeometryMode", G_ZBUFFER=1, G_SHADE=1, G_LIGHTING=1, G_SHADING_SMOOTH=1),
    ]
    vertices = []
    vertex_path = f"objects/{folder}/teto/{name}Vtx"

    def matrix(of):
        return element("Matrix", Path="&gt;0x%08X" % (0x0D000000 + MATRIX_ORDER.index(of) * 0x40),
                       Param="G_MTX_LOAD")

    triangles = model.triangles.get(limb, [])
    current = limb
    for texture in sorted({t for t, _ in triangles}):
        texture_path, width, height, cutout = model.textures[texture]
        commands.append(element("PipeSync"))
        commands.append(element("SetRenderMode", Mode1="G_RM_FOG_SHADE_A",
                                Mode2="G_RM_AA_ZB_TEX_EDGE2" if cutout else "G_RM_AA_ZB_OPA_SURF2"))
        commands += texture_commands(texture_path.replace(">", "&gt;"), width, height)
        for batch_vertices, batch_triangles in link.make_batches([c for t, c in triangles if t == texture]):
            start = 0
            while start < len(batch_vertices):
                of = batch_vertices[start][0]
                end = start
                while end < len(batch_vertices) and batch_vertices[end][0] == of:
                    end += 1
                if of != current:
                    commands.append(matrix(of))
                    current = of
                commands.append(element("LoadVertices", Path=vertex_path, Count=end - start,
                                        VertexBufferIndex=start, VertexOffset=len(vertices)))
                vertices += [element("Vtx", X=v[1], Y=v[2], Z=v[3], S=v[4], T=v[5], R=v[6] & 255, G=v[7] & 255,
                                     B=v[8] & 255, A=255) for v in batch_vertices[start:end]]
                start = end
            for a, b, c in batch_triangles:
                commands.append(element("Triangle1", V00=a, V01=b, V02=c, Flag0=0))
    # What is drawn after this list expects the limb's own matrix, and the usual render mode
    if current != limb:
        commands.append(matrix(limb))
    if triangles:
        commands.append(element("PipeSync"))
        commands.append(element("SetRenderMode", Mode1="G_RM_FOG_SHADE_A", Mode2="G_RM_AA_ZB_OPA_SURF2"))
        files[vertex_path] = xml("Vertex", vertices)
    commands.append(element("EndDisplayList"))
    return xml("DisplayList", commands)


def xml(kind, lines):
    return (f'<{kind} Version="0">\n' + "\n".join("\t" + x for x in lines) + f"\n</{kind}>\n").encode()


def build(adult, child, out):
    rig = json.loads((HERE.parent.parent / "remix-models/link/link_rig.json").read_text())
    files = {}
    for age, path in (("adult", adult), ("child", child)):
        model = Model(age, path, rig)
        files.update(model.files)
        folder, prefix = FOLDER[age]
        lists = [(limb, name) for limb, name in PARTS[age].items()]
        lists += [(limb, name) for limb, names in HANDS[age].items() for name in names]
        for limb, name in lists:
            for lod in ("Near", "Far"):
                full = f"{prefix}{name}{lod}DL"
                files[f"objects/{folder}/{full}"] = display_list(model, limb, folder, full, files)
        print(age, {link_name: len(model.triangles.get(limb, [])) for limb, link_name in lists})
    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as z:
        for name in sorted(files):
            z.writestr(name, files[name])
    print(out, len(files), "files")


if __name__ == "__main__":
    out = Path(sys.argv[3]) if len(sys.argv) > 3 else Path("Teto.o2r")
    build(sys.argv[1], sys.argv[2], out)
