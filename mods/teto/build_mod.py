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
from PIL import Image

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
        "arm": (6.7, 76.8, -0.3), "elbow": (17.5, 70.0, -0.3), "wrist": (28.2, 63.3, -0.3)}),
    "child": dict(scale=3400.0, spine=0.62, head=(0.89, 0.8), joints={
        "leg": (0.085, 0.47, 0.0), "knee": (0.085, 0.31, 0.0), "ankle": (0.085, 0.14, 0.0),
        "arm": (0.10, 0.80, 0.0), "elbow": (0.185, 0.675, 0.0), "wrist": (0.265, 0.555, 0.0)}),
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
            elif number == 23:  # neck
                limb = link.TORSO
            elif number in (10, 11):  # boots
                limb = legs(p, joints, 0.15)
            elif number in (8, 9):  # ribbon on one thigh
                limb = link.L_THIGH if p[0] > 0 else link.R_THIGH
            elif number in (6, 7):  # hem of the dress
                limb = link.WAIST
            elif number in (3, 4, 5):  # dress and its trim
                limb = torso
            elif number == 0:  # skin: hands, thighs, shoulders, neck
                if abs(middle[0]) > 0.24:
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
        self.textures = []  # (image, cutout)
        keys = {}
        limbs_of = adult_limbs if age == "adult" else child_limbs
        # limb -> list of (texture, [(vertex limb, x, y, z, s, t, nx, ny, nz)] * 3)
        self.triangles = {}

        for number, mesh in enumerate(meshes):
            material = mesh["mat"]["index"]
            if material not in keys:
                keys[material] = len(self.textures)
                self.textures.append(material_image(mesh["mat"]))
            texture = keys[material]
            width, height = self.textures[texture][0].size
            P = mesh["P"] - center
            limbs = limbs_of(mesh, number, P)
            if "head" in settings:
                # The doll's head is far bigger than young Link's: shrink it around the neck
                neck, factor = settings["head"]
                pivot = np.array([0, neck, 0])
                P = np.where((limbs == link.HEAD)[:, None], pivot + (P - pivot) * factor, P)
            model = np.stack([P[:, 0], -P[:, 2], P[:, 1]], axis=1)
            normals = link.to_game(link.vertex_normals(model, mesh["I"]))
            game = link.to_game(model)
            local, local_n = np.zeros_like(game), np.zeros_like(game)
            for limb in np.unique(limbs):
                origin, R, stretch = self.ref[limb]
                pick = limbs == limb
                v = (game[pick] - origin) @ R * self.scale
                v[:, 0] *= stretch
                local[pick] = v
                local_n[pick] = normals[pick] @ R
            assert np.abs(local).max() < 32000

            for t in mesh["I"]:
                uv = mesh["U"][t] - np.floor(mesh["U"][t].min(0))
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
        image, cutout = model.textures[texture]
        texture_path = f"objects/{folder}/teto/texture{texture}"
        files[texture_path] = binary_texture(image)
        commands.append(element("PipeSync"))
        commands.append(element("SetRenderMode", Mode1="G_RM_FOG_SHADE_A",
                                Mode2="G_RM_AA_ZB_TEX_EDGE2" if cutout else "G_RM_AA_ZB_OPA_SURF2"))
        commands += texture_commands(texture_path, *image.size)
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
