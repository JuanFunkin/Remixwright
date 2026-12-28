#!/usr/bin/env python3
"""Turns the Link recreation models (GLB) into the files the "remake-style Link" option draws.

Usage (from the repository root): python3 remix-models/link/convert.py
Needs numpy, Pillow and pymeshlab. Writes soh/assets/custom/remix/link/{adult,child}.rlnk (packed into soh.o2r).

Every vertex follows one of Link's limbs, or a fixed mix of two neighbouring ones at the joints, so the game's own
animations move the model. The game's skeleton comes from link_rig.json ("Export Link Rig" in the Remix menu). The
model's face bones are posed here to make one set of eyes per game eye state and one mouth per game mouth state.
"""
import io
import json
import struct
from pathlib import Path

import numpy as np
import pymeshlab
from PIL import Image

HERE = Path(__file__).resolve().parent
OUT = HERE.parent.parent / "soh/assets/custom/remix/link"

# scale: game units per model unit, fitted to the shoulders and legs of each skeleton
# keep: share of the triangles kept, by material. Clothes and skin are not simplified at all: they are layers on top of
# each other, and any change opens holes or lets one show through the other
AGES = {
    "adult": dict(file="adult_link.glb", scale=310.0, keep={"Hairs": 0.3, "Boots": 0.65, "Glove": 0.65, "Leather": 0.65}),
    "child": dict(file="young_link.glb", scale=270.0, keep={"Hairs": 0.55, "ShoulderBelt": 0.65}),
}
# The game draws its own sword, shield and items
SKIP = ("Weapon",)
# Kept whole and posed for expressions
FACE = ("Face", "Eyebrow", "Eyelashes", "Eye_Inner", "Teeth")
TUNIC = ("Vest", "Angin", "Cloth", "PantsParts")
CUTOUT = ("AlphaMask", "Eyelashes", "Eyebrow", "Hairs", "Feather")
BIG_TEXTURE = ("Vest", "ShoulderBelt", "Face", "Leather", "Boots", "Glove")

# PLAYER_LIMB_* - 1, the order of the skeleton
WAIST, R_THIGH, R_SHIN, R_FOOT, L_THIGH, L_SHIN, L_FOOT = 1, 3, 4, 5, 6, 7, 8
HEAD, HAT = 10, 11
L_UPPER, L_FORE, L_HAND, R_UPPER, R_FORE, R_HAND, TORSO = 13, 14, 15, 16, 17, 18, 20

BONES = {
    "Hips": WAIST, "Spine": TORSO, "Chest": TORSO, "Neck": TORSO, "Head": HEAD,
    "Left shoulder": TORSO, "Left arm": L_UPPER, "Left elbow": L_FORE, "Left wrist": L_HAND,
    "Right shoulder": TORSO, "Right arm": R_UPPER, "Right elbow": R_FORE, "Right wrist": R_HAND,
    "Left leg": L_THIGH, "Left knee": L_SHIN, "Left ankle": L_FOOT,
    "Right leg": R_THIGH, "Right knee": R_SHIN, "Right ankle": R_FOOT,
}

# In the order of PlayerEyes and PlayerMouth
EYES = ("open", "half", "closed", "right", "left", "wide", "down", "wincing")
MOUTHS = ("closed", "half", "open", "smile")
CHUNKS = (("body", "left_open", "left_fist", "right_open", "right_fist") + tuple("eyes_" + e for e in EYES) +
          tuple("mouth_" + m for m in MOUTHS))

# Neighbouring limbs that share the vertices of their joint, parent first
PAIRS = ((WAIST, TORSO), (TORSO, HEAD), (HEAD, HAT), (TORSO, L_UPPER), (L_UPPER, L_FORE), (L_FORE, L_HAND),
         (TORSO, R_UPPER), (R_UPPER, R_FORE), (R_FORE, R_HAND), (WAIST, L_THIGH), (L_THIGH, L_SHIN),
         (L_SHIN, L_FOOT), (WAIST, R_THIGH), (R_THIGH, R_SHIN), (R_SHIN, R_FOOT))
# Vertex "limbs" from here on are blends: FIRST_BLEND + index into the file's blend table
FIRST_BLEND = 21


def load_glb(path):
    data = path.read_bytes()
    length = struct.unpack("<I", data[12:16])[0]
    doc = json.loads(data[20:20 + length])
    blob = data[20 + length + 8:]

    def view(i):
        v = doc["bufferViews"][i]
        start = v.get("byteOffset", 0)
        return blob[start:start + v["byteLength"]]

    def accessor(i):
        a = doc["accessors"][i]
        v = doc["bufferViews"][a["bufferView"]]
        kind = {5126: np.float32, 5123: np.uint16, 5125: np.uint32, 5121: np.uint8}[a["componentType"]]
        width = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4, "MAT4": 16}[a["type"]]
        offset = v.get("byteOffset", 0) + a.get("byteOffset", 0)
        return np.frombuffer(blob, kind, a["count"] * width, offset).reshape(a["count"], width)

    meshes = []
    for mesh in doc["meshes"]:
        prim = mesh["primitives"][0]
        attr = prim["attributes"]
        material = doc["materials"][prim["material"]]
        texture = material["pbrMetallicRoughness"]["baseColorTexture"]["index"]
        image = Image.open(io.BytesIO(view(doc["images"][doc["textures"][texture]["source"]]["bufferView"])))
        weights = accessor(attr["WEIGHTS_0"]).astype(float)
        weights /= np.maximum(weights.sum(1, keepdims=True), 1e-9)
        meshes.append(dict(name=material["name"], P=accessor(attr["POSITION"]).astype(float),
                           U=accessor(attr["TEXCOORD_0"]).astype(float), J=accessor(attr["JOINTS_0"]).astype(int),
                           W=weights, I=accessor(prim["indices"]).reshape(-1, 3).astype(int),
                           image=image.convert("RGBA")))
    skin = doc["skins"][0]
    nodes = skin["joints"]
    inverse = accessor(skin["inverseBindMatrices"]).reshape(-1, 4, 4).transpose(0, 2, 1)
    parents = {c: i for i, n in enumerate(doc["nodes"]) for c in n.get("children", [])}
    names = [doc["nodes"][n]["name"] for n in nodes]
    joint_parent = [nodes.index(parents[n]) if parents.get(n) in nodes else -1 for n in nodes]
    return meshes, names, joint_parent, np.linalg.inv(inverse)[:, :3, 3].copy()


def axis_rotation(axis, degrees):
    a = np.radians(degrees)
    c, s = np.cos(a), np.sin(a)
    if axis == "x":
        return np.array([[1, 0, 0], [0, c, -s], [0, s, c]])
    if axis == "z":
        return np.array([[c, -s, 0], [s, c, 0], [0, 0, 1]])
    return np.array([[c, 0, s], [0, 1, 0], [-s, 0, c]])


def chain_transforms(parents, joints, bends):
    """Per joint (rotation, translation) after bending some joints, each one carrying its children."""
    done = {}

    def solve(k):
        if k not in done:
            R, t = solve(parents[k]) if parents[k] >= 0 else (np.eye(3), np.zeros(3))
            if k in bends:
                pivot = R @ joints[k] + t
                R, t = bends[k] @ R, bends[k] @ t + pivot - bends[k] @ pivot
            done[k] = (R, t)
        return done[k]

    return [solve(k) for k in range(len(parents))]


def pose_vertices(mesh, transforms):
    out = np.zeros_like(mesh["P"])
    R = np.stack([t[0] for t in transforms])
    T = np.stack([t[1] for t in transforms])
    for i in range(4):
        j = mesh["J"][:, i]
        out += mesh["W"][:, i, None] * (np.einsum("nij,nj->ni", R[j], mesh["P"]) + T[j])
    return out


def joint_limbs(names, parents):
    limbs = []
    for k in range(len(names)):
        i, limb = k, None
        while i >= 0 and limb is None:
            name = names[i]
            if name.startswith("Ph_Cap_") and int(name.rsplit("_", 1)[1]) >= 3:
                limb = HAT
            elif name in BONES:
                limb = BONES[name]
            i = parents[i]
        limbs.append(WAIST if limb is None else limb)
    return np.array(limbs)


def rot_zyx(angles):
    x, y, z = np.array(angles) * np.pi / 32768
    X = np.array([[1, 0, 0], [0, np.cos(x), -np.sin(x)], [0, np.sin(x), np.cos(x)]])
    Y = np.array([[np.cos(y), 0, np.sin(y)], [0, 1, 0], [-np.sin(y), 0, np.cos(y)]])
    Z = np.array([[np.cos(z), -np.sin(z), 0], [np.sin(z), np.cos(z), 0], [0, 0, 1]])
    return Z @ Y @ X


def to_game(v):
    """Model space (z up, facing -y, left +x) to Link's (y up, facing +z, left +x)."""
    v = np.asarray(v, float)
    return np.stack([v[..., 0], v[..., 2], -v[..., 1]], axis=-1)


def frame(direction, side):
    x = direction / np.linalg.norm(direction)
    y = side - x * np.dot(side, x)
    y /= np.linalg.norm(y)
    return np.column_stack([x, y, np.cross(x, y)])


def reference_pose(rig, age, names, joints, scale):
    """For every limb: the model point that sits on the limb's origin, the limb's axes in the model's bind pose, and
    how much the mesh is stretched along the bone to match the game's bone length."""
    J = {n: to_game(joints[i]) for i, n in enumerate(names)}
    limbs = rig[age]["limbs"]
    up, down = np.array([0, 1.0, 0]), np.array([0, -1.0, 0])
    forward, back = np.array([0, 0, 1.0]), np.array([0, 0, -1.0])

    ref = {}
    hip = (J["Left leg"] + J["Right leg"]) / 2
    # The waist origin is above the hip joints by this much in the standing frame
    waist = np.array([0, hip[1], J["Spine"][2]])
    hip_drop = limbs[2]["position"][0] + limbs[3]["position"][0]
    waist[1] += hip_drop / scale
    head_offset = limbs[10]["position"]
    head = waist + np.array([0, head_offset[0], head_offset[1]]) / scale
    hat_offset = limbs[11]["position"]
    hat = head + np.array([0, -hat_offset[1], hat_offset[0]]) / scale

    ref[WAIST] = (waist, frame(down, back), 1.0)
    ref[TORSO] = (waist, frame(up, forward), 1.0)
    ref[HEAD] = (head, frame(forward, down), 1.0)
    ref[HAT] = (hat, frame(J["Ph_Cap_6"] - J["Ph_Cap_3"], back), 1.0)

    def bone(limb, start, end, child_limb, side):
        length = np.linalg.norm(J[end] - J[start]) * scale
        game = np.linalg.norm(limbs[child_limb]["position"])
        ref[limb] = (J[start], frame(J[end] - J[start], side), game / length)

    bone(R_THIGH, "Right leg", "Right knee", R_SHIN, back)
    bone(R_SHIN, "Right knee", "Right ankle", R_FOOT, back)
    bone(L_THIGH, "Left leg", "Left knee", L_SHIN, back)
    bone(L_SHIN, "Left knee", "Left ankle", L_FOOT, back)
    ref[R_FOOT] = (J["Right ankle"], frame(forward, down), 1.0)
    ref[L_FOOT] = (J["Left ankle"], frame(forward, down), 1.0)
    bone(L_UPPER, "Left arm", "Left elbow", L_FORE, back)
    bone(L_FORE, "Left elbow", "Left wrist", L_HAND, back)
    bone(R_UPPER, "Right arm", "Right elbow", R_FORE, back)
    bone(R_FORE, "Right elbow", "Right wrist", R_HAND, back)
    for limb, s in ((L_HAND, "L"), (R_HAND, "R")):
        # A hand limb is not laid out like the arm: the game turns the wrist a quarter turn, so here the fingers run
        # along +y and the thumb (where a held sword comes out) along +x
        wrist = J["Left wrist" if s == "L" else "Right wrist"]
        fingers = frame(J["Finger_C_1_" + s] - wrist, J["Finger_A_2_" + s] - wrist)
        ref[limb] = (wrist, np.column_stack([fingers[:, 1], fingers[:, 0], -fingers[:, 2]]), 1.0)
    return ref


def face_pose(names, parents, joints, eyes="open", mouth="closed"):
    """Per joint (rotation, translation) for one expression."""
    index = {n: i for i, n in enumerate(names)}
    move = {}

    def add(bone, R=None, pivot=None, shift=None):
        if bone not in index:
            return
        R = np.eye(3) if R is None else R
        pivot = np.zeros(3) if pivot is None else pivot
        move[index[bone]] = (R, pivot - R @ pivot + (np.zeros(3) if shift is None else np.array(shift)))

    # Upper and lower lid angles in degrees (positive moves the front of the lid down), eyeball yaw and pitch
    upper, lower, yaw, pitch, brow_in, brow_all = {
        "open": (0, 0, 0, 0, 0, 0), "half": (20, -4, 0, 0, 0, -0.02), "closed": (42, -9, 0, 0, 0, -0.04),
        "right": (0, 0, -22, 0, 0, 0), "left": (0, 0, 22, 0, 0, 0), "wide": (-10, 5, 0, 0, 0, 0.09),
        "down": (12, -3, 0, 18, 0, 0), "wincing": (44, -16, 0, 0, -0.14, -0.04),
    }[eyes]
    for side, sign in (("L", 1), ("R", -1)):
        center = joints[index["Eyeball_" + side]]
        add("Ph_Eyelid_Up_" + side, axis_rotation("x", upper), center)
        add("Ph_Eyelid_Down_" + side, axis_rotation("x", lower), center)
        add("Eyeball_" + side, axis_rotation("z", yaw) @ axis_rotation("x", pitch), center)
        add("Ph_Eyebrow_In_" + side, shift=(0, 0, brow_in + brow_all))
        add("Ph_Eyebrow_Mid_" + side, shift=(0, 0, brow_in * 0.4 + brow_all))
        add("Eyebrow_Out_" + side, shift=(0, 0, brow_all))
    add("Eyebrow", shift=(0, 0, brow_in + brow_all))

    jaw, smile = {"closed": (0, 0), "half": (7, 0), "open": (15, 0), "smile": (2, 1)}[mouth]
    hinge = (joints[index["Ear_L"]] + joints[index["Ear_R"]]) / 2
    for bone in names:
        if bone == "Chin" or bone.startswith(("Lip_Down", "Lip_Sticky_Down", "Teeth_Down", "Tongue")):
            if names[parents[index[bone]]] != "Chin":
                add(bone, axis_rotation("x", jaw), hinge)
    for side, sign in (("L", 1), ("R", -1)):
        for bone, part in (("Lip_Up_3_", 1.0), ("Lip_Up_2_", 0.9), ("Lip_Down_2_", 0.9), ("Lip_Sticky_Up_", 0.8),
                           ("Lip_Sticky_Down_", 0.8), ("Lip_Up_1_", 0.3), ("Lip_Down_1_", 0.3)):
            if smile:
                shift = np.array([sign * 0.07, 0.03, 0.1]) * part
                R, t = move.get(index[bone + side], (np.eye(3), np.zeros(3)))
                move[index[bone + side]] = (R, t + shift)

    # A bone without its own movement follows the closest parent that has one
    def find(k):
        while k >= 0:
            if k in move:
                return move[k]
            k = parents[k]
        return (np.eye(3), np.zeros(3))

    return [find(k) for k in range(len(parents))]


def axis_to_local(ref, scale, limb):
    """The affine map from game space (bind pose) to a limb's own space, as (matrix, offset)."""
    origin, R, stretch = ref[limb]
    A = np.diag([stretch, 1.0, 1.0]) @ R.T * scale
    return A, -A @ origin


def blend_transform(ref, scale, a, b):
    """Maps coordinates local to limb a into coordinates local to limb b (3x4)."""
    A, ta = axis_to_local(ref, scale, a)
    B, tb = axis_to_local(ref, scale, b)
    M = B @ np.linalg.inv(A)
    return np.column_stack([M, tb - M @ ta])


def bind_limbs(weights, blends):
    """For every vertex: the limb whose space it is stored in, and the limb or blend that moves it."""
    base = weights.argmax(1)
    moved = base.copy()
    order = np.argsort(-weights, axis=1)[:, :2]
    for v, (first, second) in enumerate(order):
        if weights[v, second] <= 0:
            continue
        for a, b in ((first, second), (second, first)):
            if (a, b) in PAIRS:
                share = int(round(8 * weights[v, b] / (weights[v, a] + weights[v, b])))
                if share == 0:
                    base[v] = moved[v] = a
                elif share == 8:
                    base[v] = moved[v] = b
                else:
                    base[v] = a
                    key = (int(a), int(b), share)
                    if key not in blends:
                        blends[key] = len(blends)
                    moved[v] = FIRST_BLEND + blends[key]
    return base, moved


def decimate(P, U, I, target):
    """Quadric decimation keeping texture coordinates. Returns positions and, per triangle, corner uvs."""
    used, I = np.unique(I, return_inverse=True)
    I = I.reshape(-1, 3)
    P, U = P[used], U[used]
    ms = pymeshlab.MeshSet()
    ms.add_mesh(pymeshlab.Mesh(vertex_matrix=P, face_matrix=I, v_tex_coords_matrix=U))
    ms.compute_texcoord_transfer_vertex_to_wedge()
    ms.meshing_merge_close_vertices(threshold=pymeshlab.PercentageValue(0.001))
    if ms.current_mesh().face_number() > target:
        # No boundary preservation: with it, meshes full of seams do not simplify at all
        ms.meshing_decimation_quadric_edge_collapse_with_texture(
            targetfacenum=int(target), qualitythr=0.3, preservenormal=True, optimalplacement=True)
    ms.meshing_remove_unreferenced_vertices()
    mesh = ms.current_mesh()
    faces = mesh.face_matrix()
    return mesh.vertex_matrix(), faces, mesh.wedge_tex_coord_matrix().reshape(len(faces), 3, 2)


def nearest(points, cloud):
    out = np.empty(len(points), int)
    for i in range(0, len(points), 256):
        d = ((points[i:i + 256, None, :] - cloud[None, :, :]) ** 2).sum(2)
        out[i:i + 256] = d.argmin(1)
    return out


def vertex_normals(P, I):
    n = np.cross(P[I[:, 1]] - P[I[:, 0]], P[I[:, 2]] - P[I[:, 0]])
    # Share normals between the copies of a vertex left on texture seams
    _, same = np.unique(P.round(4), axis=0, return_inverse=True)
    total = np.zeros((same.max() + 1, 3))
    for i in range(3):
        np.add.at(total, same[I[:, i]], n)
    total /= np.maximum(np.linalg.norm(total, axis=1, keepdims=True), 1e-12)
    return total[same]


def encode_texture(image, size, tunic, cutout):
    rgba = np.array(image.resize((size, size), Image.LANCZOS)).astype(float)
    rgb, alpha = rgba[..., :3], rgba[..., 3]
    solid = alpha >= 100
    mean = rgb[solid].mean(0) if solid.any() else rgb.reshape(-1, 3).mean(0)
    rgb[~solid] = mean
    if tunic:
        # Gray, so the game's tunic color (Kokiri, Goron, Zora) can tint it
        gray = rgb @ [0.299, 0.587, 0.114]
        rgb = np.repeat(np.clip(gray * (190.0 / max(gray[solid].mean(), 1.0)), 0, 255)[..., None], 3, axis=2)
    a = solid if cutout else np.ones_like(solid)
    c = (rgb / 255 * 31 + 0.5).astype(np.uint16)
    packed = (c[..., 0] << 11) | (c[..., 1] << 6) | (c[..., 2] << 1) | a.astype(np.uint16)
    return packed.astype(">u2").tobytes()


def make_batches(triangles):
    """Groups triangles (lists of 3 vertex tuples) into loads of at most 32 vertices, sorted by limb."""
    triangles = sorted(triangles, key=lambda t: (sorted(v[0] for v in t), tuple(np.mean([v[1:4] for v in t], 0) // 300)))
    batches, verts, tris = [], {}, []

    def flush():
        if not tris:
            return
        order = sorted(verts, key=lambda v: v[0])
        where = {v: i for i, v in enumerate(order)}
        batches.append((order, [tuple(where[v] for v in t) for t in tris]))
        verts.clear()
        tris.clear()

    for t in triangles:
        if len(set(verts) | set(t)) > 32 or len(tris) >= 200:
            flush()
        for v in t:
            verts[v] = True
        tris.append(t)
    flush()
    return batches

def emit(out, ref, scale, blends, texture, size, P, I, wedge, base, moved):
    """Appends triangles of model-space positions P to a chunk (out), in the limbs' own spaces."""
    normals = to_game(vertex_normals(P, I))
    game = to_game(P)
    local = np.zeros_like(game)
    local_n = np.zeros_like(game)
    for k in np.unique(base):
        origin, R, stretch = ref[k]
        pick = base == k
        v = (game[pick] - origin) @ R * scale
        v[:, 0] *= stretch
        local[pick] = v
        local_n[pick] = normals[pick] @ R
    assert np.abs(local).max() < 32000

    blend_of = {v: k for k, v in blends.items()}

    def main_limb(limb):
        if limb < FIRST_BLEND:
            return limb
        a, b, share = blend_of[limb - FIRST_BLEND]
        return b if share > 4 else a

    triangles = []
    for t, uv in zip(I, wedge):
        uv = uv.copy()
        # pymeshlab keeps glTF's orientation; whole repeats are dropped, textures wrap
        uv -= np.floor(uv.min(0))
        st = np.clip(np.round(uv * size * 32), -32768, 32767).astype(int)
        corners = []
        for i in range(3):
            v = t[i]
            n = np.clip(np.round(local_n[v] * 127), -127, 127).astype(int)
            p = np.round(local[v]).astype(int)
            corners.append((int(moved[v]), int(p[0]), int(p[1]), int(p[2]), int(st[i, 0]), int(st[i, 1]),
                            int(n[0]), int(n[1]), int(n[2])))
        limbs = {main_limb(c[0]) for c in corners}
        # A triangle from one leg or arm to the other would stretch across the body when they move apart
        crossing = any(limbs & set(left) and limbs & set(right) for left, right in (
            ((L_THIGH, L_SHIN, L_FOOT), (R_THIGH, R_SHIN, R_FOOT)),
            ((L_UPPER, L_FORE, L_HAND), (R_UPPER, R_FORE, R_HAND))))
        if len(set(corners)) == 3 and not crossing:
            triangles.append(corners)
    out += [(texture, b) for b in make_batches(triangles)]


def write_model(path, ref, scale, textures, blends, chunks):
    out = bytearray(b"RLNK" + struct.pack("<II", 3, len(textures)))
    for size, tunic, cutout, pixels in textures:
        out += struct.pack("<HHBB", size, size, tunic, cutout) + pixels
    out += struct.pack("<I", len(blends))
    for a, b, share in blends:
        out += struct.pack("<BBBB", a, b, share, 0) + blend_transform(ref, scale, a, b).astype("<f4").tobytes()
    for chunk in CHUNKS:
        out += struct.pack("<I", len(chunks[chunk]))
        for texture, (verts, tris) in chunks[chunk]:
            runs = []
            for v in verts:
                if runs and runs[-1][0] == v[0]:
                    runs[-1][1] += 1
                else:
                    runs.append([v[0], 1])
            out += struct.pack("<HBBH", texture, len(runs), len(verts), len(tris))
            for limb, count in runs:
                out += struct.pack("<BB", limb, count)
            for v in verts:
                out += struct.pack("<hhhhhbbbB", v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8], 255)
            for t in tris:
                out += struct.pack("<BBB", *t)
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(out)
    return len(out)


def convert(age, settings, rig):
    meshes, names, parents, joints = load_glb(HERE / settings["file"])
    meshes = [m for m in meshes if not any(s in m["name"] for s in SKIP)]
    scale = settings["scale"]
    index = {n: i for i, n in enumerate(names)}
    limb_of_joint = joint_limbs(names, parents)

    # The cap's tail sticks straight out behind in the bind pose: let it hang
    droop = {index[n]: axis_rotation("x", a) for n, a in
             (("Ph_Cap_2", -15), ("Ph_Cap_3", -20), ("Ph_Cap_4", -20), ("Ph_Cap_5", -10)) if n in index}
    # Curled fingers for the closed hands
    fist = dict(droop)
    for side, sign in (("L", 1), ("R", -1)):
        for finger in "ABCDE":
            for part, angle in ((1, 55), (2, 75), (3, 60)):
                name = f"Finger_{finger}_{part}_{side}"
                if name in index:
                    fist[index[name]] = axis_rotation("y", sign * (angle * (0.45 if finger == "A" else 1.0)))
    rest = chain_transforms(parents, joints, droop)
    closed = chain_transforms(parents, joints, fist)
    posed_joints = np.array([rest[k][0] @ joints[k] + rest[k][1] for k in range(len(joints))])
    ref = reference_pose(rig, age, names, posed_joints, scale)

    textures, chunks = [], {c: [] for c in CHUNKS}
    blends = {}

    mouths = [face_pose(names, parents, joints, mouth=m) for m in MOUTHS]
    eyes = [face_pose(names, parents, joints, eyes=e) for e in EYES]

    for m in meshes:
        keep = next((share for k, share in settings["keep"].items() if k in m["name"]), 1.0)
        tunic = any(s in m["name"] for s in TUNIC)
        cutout = any(s in m["name"] for s in CUTOUT)
        size = 256 if any(s in m["name"] for s in BIG_TEXTURE) else 128
        texture = len(textures)
        textures.append((size, tunic, cutout, encode_texture(m["image"], size, tunic, cutout)))

        weights = np.zeros((len(m["P"]), FIRST_BLEND))
        for i in range(4):
            np.add.at(weights, (np.arange(len(m["P"])), limb_of_joint[m["J"][:, i]]), m["W"][:, i])
        vertex_limb = weights.argmax(1)

        if any(s in m["name"] for s in FACE):
            # The face is not simplified: its parts have to keep matching each other
            faces = m["I"]
            posed = pose_vertices(m, rest)

            def shape(pose):
                return pose_vertices(dict(m, P=posed), pose)

            def moving(poses):
                return np.any([np.abs(shape(p) - posed).max(1) > 1e-4 for p in poses], axis=0)

            if "Teeth" in m["name"]:
                in_mouth = np.ones(len(faces), bool)
            else:
                in_mouth = moving(mouths)[faces].any(1)
            in_eyes = moving(eyes)[faces].any(1) & ~in_mouth
            corners_uv = m["U"][faces]
            # What does not move with the expression includes the neck and chest skin, which has to follow the body
            still = ~(in_mouth | in_eyes)
            if still.any():
                used, I = np.unique(faces[still], return_inverse=True)
                base, moved = bind_limbs(weights[used], blends)
                emit(chunks["body"], ref, scale, blends, texture, size, posed[used], I.reshape(-1, 3), corners_uv[still], base, moved)
            groups = [("eyes_" + e, in_eyes, shape(p)) for e, p in zip(EYES, eyes)]
            # Teeth only show in an open mouth
            groups += [("mouth_" + n, in_mouth, shape(p)) for n, p in zip(MOUTHS, mouths)
                       if "Teeth" not in m["name"] or n != "closed"]
            for chunk, mask, P in groups:
                if mask.any():
                    used, I = np.unique(faces[mask], return_inverse=True)
                    # The throat moves with the chin but has to stay joined to the neck
                    base, moved = bind_limbs(weights[used], blends)
                    emit(chunks[chunk], ref, scale, blends, texture, size, P[used], I.reshape(-1, 3), corners_uv[mask], base, moved)
            continue

        corner = vertex_limb[m["I"]]
        is_left = (corner == L_HAND).all(1)
        is_right = (corner == R_HAND).all(1)
        parts = [("body", ~(is_left | is_right), rest), ("left_open", is_left, rest), ("left_fist", is_left, closed),
                 ("right_open", is_right, rest), ("right_fist", is_right, closed)]
        for chunk, mask, transforms in parts:
            if not mask.any():
                continue
            source = pose_vertices(m, transforms)
            faces = m["I"][mask]
            used, I = np.unique(faces, return_inverse=True)
            if keep < 1.0:
                P, I, wedge = decimate(source, m["U"], faces, max(min(len(faces), 60), keep * len(faces)))
                near = weights[used][nearest(P, source[used])]
            else:
                P, I, wedge, near = source[used], I.reshape(-1, 3), m["U"][faces], weights[used]
            base, moved = bind_limbs(near, blends)
            emit(chunks[chunk], ref, scale, blends, texture, size, P, I, wedge, base, moved)

    size = write_model(OUT / f"{age}.rlnk", ref, scale, textures, blends, chunks)
    print(age, "textures", len(textures), "blends", len(blends), "bytes", size,
          {c: sum(len(b[1][1]) for b in chunks[c]) for c in CHUNKS})


if __name__ == "__main__":
    rig = json.loads((HERE / "link_rig.json").read_text())
    for age, settings in AGES.items():
        convert(age, settings, rig)
