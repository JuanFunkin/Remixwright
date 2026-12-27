#!/usr/bin/env python3
"""Turns the Link recreation models (GLB) into the files the "remake-style Link" option draws.

Usage (from the repository root): python3 remix-models/link/convert.py
Needs numpy, Pillow and pymeshlab. Writes soh/assets/custom/remix/link/{adult,child}.rlnk (packed into soh.o2r).

Every vertex is bound rigidly to one of Link's limbs, so the game's own animations move the model. The game's skeleton
comes from link_rig.json ("Export Link Rig" in the Remix menu).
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
AGES = {
    "adult": dict(file="adult_link.glb", scale=310.0, triangles=13000),
    "child": dict(file="young_link.glb", scale=270.0, triangles=12000),
}
# The game draws its own sword, shield and items. The mouth stays shut, so its inside is not needed.
SKIP = ("Weapon", "Teeth")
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

CHUNKS = ("body", "left_open", "left_fist", "right_open", "right_fist")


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
        wrist = J["Left wrist" if s == "L" else "Right wrist"]
        ref[limb] = (wrist, frame(J["Finger_C_1_" + s] - wrist, back), 1.0)
    return ref


def decimate(P, U, I, target, drop_below=0):
    """Quadric decimation keeping texture coordinates. Returns positions and, per triangle, corner uvs."""
    used, I = np.unique(I, return_inverse=True)
    I = I.reshape(-1, 3)
    P, U = P[used], U[used]
    ms = pymeshlab.MeshSet()
    ms.add_mesh(pymeshlab.Mesh(vertex_matrix=P, face_matrix=I, v_tex_coords_matrix=U))
    ms.compute_texcoord_transfer_vertex_to_wedge()
    ms.meshing_merge_close_vertices(threshold=pymeshlab.PercentageValue(0.001))
    if drop_below:
        # Loose stitches turn into spikes once simplified
        ms.meshing_remove_connected_component_by_face_number(mincomponentsize=drop_below)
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

    total = sum(len(m["I"]) for m in meshes)
    # Faces and hands keep more detail than their share, hair less
    weight = {"Hairs": 0.8, "Face": 2.2, "Eye": 2.5, "Hand": 2.0, "Skin": 1.6, "Vest": 2.0, "Angin": 2.0, "Cloth": 2.0}
    wanted = [len(m["I"]) * next((w for k, w in weight.items() if k in m["name"]), 1.0) for m in meshes]
    budget = [max(min(len(m["I"]), 180), settings["triangles"] * w / sum(wanted)) for m, w in zip(meshes, wanted)]

    textures, chunks = [], {c: [] for c in CHUNKS}
    for m, mesh_budget in zip(meshes, budget):
        tunic = any(s in m["name"] for s in TUNIC)
        cutout = any(s in m["name"] for s in CUTOUT)
        size = 256 if any(s in m["name"] for s in BIG_TEXTURE) else 128
        texture = len(textures)
        textures.append((size, tunic, cutout, encode_texture(m["image"], size, tunic, cutout)))

        dominant = m["J"][np.arange(len(m["J"])), m["W"].argmax(1)]
        vertex_limb = limb_of_joint[dominant]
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
            target = max(min(len(faces), 60), mesh_budget * len(faces) / len(m["I"]))
            P, I, wedge = decimate(source, m["U"], faces, target, 60 if "AlphaMask" in m["name"] else 0)
            used = np.unique(faces)
            limb = vertex_limb[used][nearest(P, source[used])]
            normals = to_game(vertex_normals(P, I))
            game = to_game(P)

            local = np.zeros_like(game)
            local_n = np.zeros_like(game)
            for k in np.unique(limb):
                origin, R, stretch = ref[k]
                pick = limb == k
                v = (game[pick] - origin) @ R * scale
                v[:, 0] *= stretch
                local[pick] = v
                local_n[pick] = normals[pick] @ R
            assert np.abs(local).max() < 32000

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
                    corners.append((int(limb[v]), int(p[0]), int(p[1]), int(p[2]), int(st[i, 0]), int(st[i, 1]),
                                    int(n[0]), int(n[1]), int(n[2])))
                limbs = {c[0] for c in corners}
                # A triangle from one leg or arm to the other would stretch across the body when they move apart
                crossing = any(limbs & set(left) and limbs & set(right) for left, right in (
                    ((L_THIGH, L_SHIN, L_FOOT), (R_THIGH, R_SHIN, R_FOOT)),
                    ((L_UPPER, L_FORE, L_HAND), (R_UPPER, R_FORE, R_HAND))))
                if len(set(corners)) == 3 and not crossing:
                    triangles.append(corners)
            chunks[chunk] += [(texture, b) for b in make_batches(triangles)]

    out = bytearray(b"RLNK" + struct.pack("<II", 1, len(textures)))
    for size, tunic, cutout, pixels in textures:
        out += struct.pack("<HHBB", size, size, tunic, cutout) + pixels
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
    OUT.mkdir(parents=True, exist_ok=True)
    (OUT / f"{age}.rlnk").write_bytes(out)
    print(age, "textures", len(textures), "bytes", len(out),
          {c: sum(len(b[1][1]) for b in chunks[c]) for c in CHUNKS})


if __name__ == "__main__":
    rig = json.loads((HERE / "link_rig.json").read_text())
    for age, settings in AGES.items():
        convert(age, settings, rig)
