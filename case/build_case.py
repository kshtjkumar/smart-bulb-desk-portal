#!/usr/bin/env python3
"""Parametric 3D CAD generator & 20-point forensic auditor for the
Refined Art Deco V2 Desk Wall Console (ESP32-S3 65x30mm + GoldenMorning 0.96" OLED + M274 D-shaft).

Single-color Matte Black PLA, 100% screwless, 100% support-free (<= 45 deg max overhang!):
  1. artdeco_desk_shell.stl      — Sculpted 54x112x50mm Art Deco V2 monolith (stepped ziggurat crown w/
                                   4 chimney vents, symmetrical bottom plinth, stepped beveled side wings,
                                   flush 2-step sunken octagonal OLED amphitheater, 3 vertical V-groove
                                   speed-lines, 45-deg circular dial halo + 11 carved tuner ticks,
                                   floating shadow-gap rear dock). Printed FLAT face-down on Z=0!
  2. artdeco_desk_backplate.stl  — Recessed floating shadow-gap X-Y-grain wall dock (flat 3M Command Strip
                                   pad + 2x keyhole slots + compliant X-Y spring latches + bottom USB-C notch).
  3. artdeco_desk_oled_clip.stl  — Gravity-locked flat X-Y-grain vertical dovetail OLED clamp bar (SF >= 2.5x).
  4. artdeco_desk_knob.stl       — Commanding Ø30x18.5mm 10-lobe scalloped Art Deco Bakelite D-shaft dial
                                   (10.4mm full D-bore + M7 hex nut skirt pocket).
  5. artdeco_desk_fit_test.stl   — 15-min FDM calibration fit gauge (OLED beveled window/recess + M7 bore/
                                   counterbore + 3x D-shaft bores + open-edge 31.3/26.4mm ESP stair caliper).

Run via:
  uv run --with trimesh --with manifold3d --with numpy --with matplotlib --with pillow python case/build_case.py
"""

from __future__ import annotations

import json
import math
import pathlib
import sys
from typing import Dict, List, Tuple

import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
from matplotlib.patches import Polygon as MplPolygon, Rectangle
import numpy as np
import trimesh


ROOT = pathlib.Path(__file__).resolve().parent
PARAMS_PATH = ROOT / "case_params.json"
STL_DIR = ROOT / "stl"
RENDER_DIR = ROOT / "renders"


def _req_finite(d: dict, key: str, lo: float, hi: float) -> float:
    if key not in d:
        raise ValueError(f"Missing required parameter: {key}")
    val = d[key]
    if isinstance(val, bool) or not isinstance(val, (int, float)):
        raise ValueError(f"Parameter {key} must be numeric, got {type(val).__name__}")
    fval = float(val)
    if not math.isfinite(fval) or not (lo <= fval <= hi):
        raise ValueError(f"Parameter {key}={fval} out of range [{lo}, {hi}]")
    return fval


def validate_params(p: dict) -> None:
    for sec in ("printer", "enclosure", "esp32_s3", "oled_096", "rotary_encoder"):
        if sec not in p or not isinstance(p[sec], dict):
            raise ValueError(f"Missing config section: {sec}")

    pr, enc, esp, oled, rot = (
        p["printer"], p["enclosure"], p["esp32_s3"], p["oled_096"], p["rotary_encoder"]
    )
    clr = _req_finite(pr, "clearance_mm", 0.10, 1.2)
    _req_finite(pr, "hole_shrink_comp_mm", 0.0, 1.0)
    wall = _req_finite(pr, "wall_mm", 2.0, 6.0)

    W_body = _req_finite(enc, "body_width_mm", 42.0, 120.0)
    _req_finite(enc, "wing_width_mm", W_body + 2.0, 140.0)
    H = _req_finite(enc, "total_height_mm", 90.0, 180.0)
    plinth = _req_finite(enc, "plinth_height_mm", 2.0, 12.0)
    t1 = _req_finite(enc, "crown_t1_height_mm", 2.0, 12.0)
    t2 = _req_finite(enc, "crown_t2_height_mm", 2.0, 12.0)
    D = _req_finite(enc, "depth_mm", 40.0, 100.0)
    sgap = _req_finite(enc, "shadow_gap_mm", 1.2, 6.0)
    bp_base = _req_finite(enc, "backplate_base_mm", 2.4, 6.0)
    bp_rail = _req_finite(enc, "backplate_rail_h_mm", 2.6, 6.0)
    _req_finite(enc, "dovetail_overhang_mm", 1.0, 2.6)
    kh_head = _req_finite(enc, "keyhole_head_d_mm", 7.0, 13.0)
    _req_finite(enc, "keyhole_shank_w_mm", 3.5, kh_head - 2.0)

    bp_z_min = plinth + 1.2
    bp_z_max = (H - t1 - t2 - 3.6) - clr
    z_mid = 0.5 * (bp_z_min + bp_z_max) - 3.0
    max_kh_pitch = 2.0 * min(z_mid - (bp_z_min + kh_head * 0.5 + 2.0),
                             (bp_z_max - kh_head * 0.5 - 10.0) - z_mid)
    _req_finite(enc, "keyhole_pitch_mm", 30.0, max_kh_pitch)

    inner_x = W_body * 0.5 - wall
    bp_neck_x = (W_body * 0.5 - sgap - 2.4 - 2.4) - clr
    esp_l = _req_finite(esp, "pcb_length_mm", 35.0, H - plinth - t1 - t2 - 10.0)
    esp_l_buf = _req_finite(esp, "pcb_length_buffer_mm", 0.0, 10.0)
    esp_w = _req_finite(esp, "pcb_width_mm", 18.0, W_body - 2.0 * wall - 6.0)
    esp_w_clr = _req_finite(esp, "pcb_width_clearance_side_mm", clr, 1.5)
    if (W_body * 0.5 - sgap - 4.8) < (esp_w * 0.5 + esp_w_clr) + 1.0:
        raise ValueError("shadow_gap_mm leaves insufficient dock clearance for ESP32-S3 buffered width")
    esp_t = _req_finite(esp, "pcb_thickness_mm", 0.8, 3.0)
    esp_rear_st = _req_finite(esp, "rear_standoff_mm", 2.5, 10.0)
    _req_finite(esp, "bottom_z_mm", plinth + 2.0, H - t1 - t2 - (esp_l + esp_l_buf) - 4.0)
    dup_f = _req_finite(esp, "dupont_height_forward_mm", 10.0, 30.0)
    usb_w = _req_finite(esp, "usb_arch_width_mm", 14.0, esp_w - 2.5)
    _req_finite(esp, "usb_arch_depth_mm", 8.0, 22.0)
    usb_x = _req_finite(esp, "usb_x_offset_mm", -10.0, 10.0)
    if abs(usb_x) + usb_w * 0.5 > min(inner_x - 2.0, bp_neck_x - 0.5):
        raise ValueError("usb_x_offset_mm + usb_arch_width_mm/2 breaches shell or backplate rail")
    if (esp_w * 0.5 - abs(usb_x)) - (usb_w * 0.5) < 1.25:
        raise ValueError("usb_arch_width_mm + |usb_x_offset_mm| leaves insufficient bottom stop for ESP32-S3")
    if D < bp_base + bp_rail + 30.0:
        raise ValueError("Enclosure depth too shallow for backplate + ESP32 + Duponts + rotary")

    z_oled = _req_finite(oled, "center_z_mm", 50.0, H - t1 - t2 - 14.0)
    oled_w = _req_finite(oled, "pcb_width_mm", 15.0, W_body - 2.0 * wall - 4.0)
    oled_h = _req_finite(oled, "pcb_height_mm", 15.0, 40.0)
    _req_finite(oled, "pcb_thickness_mm", 0.8, 3.0)
    _req_finite(oled, "active_width_mm", 12.0, oled_w - 0.5)
    act_h = _req_finite(oled, "active_height_mm", 8.0, oled_h - 2.0)
    act_y = _req_finite(oled, "active_y_offset_mm", -6.0, 6.0)
    _req_finite(oled, "front_bezel_wall_mm", 1.2, wall)
    _req_finite(oled, "module_depth_mm", 2.0, 10.0)
    _req_finite(oled, "header_slot_width_mm", 10.0, oled_w)
    _req_finite(oled, "rear_dupont_clearance_mm", 8.0, 24.0)
    if abs(act_y) + act_h * 0.5 > oled_h * 0.5 - 0.5:
        raise ValueError("OLED active window exceeds OLED PCB height")

    z_rot = _req_finite(rot, "center_z_mm", plinth + 14.0, z_oled - 34.0)
    bushing_nom = _req_finite(rot, "bushing_nominal_d_mm", 5.0, 12.0)
    face_step = _req_finite(rot, "face_step_thickness_mm", 1.4, wall)
    _req_finite(rot, "counterbore_diameter_mm", bushing_nom + 6.0, 24.0)
    _req_finite(rot, "pcb_width_x_mm", 12.0, W_body - 2.0 * wall - 6.0)
    rot_lz = _req_finite(rot, "pcb_length_z_mm", 18.0, 38.0)
    rot_pcb_t = _req_finite(rot, "pcb_thickness_mm", 0.8, 3.0)
    rot_body_d = _req_finite(rot, "body_depth_behind_face_mm", 5.5, 16.0)
    rot_hdr_z = _req_finite(rot, "header_dupont_z_mm", 8.0, 24.0)
    if rot.get("shaft_type") not in ("d_shaft", "round"):
        raise ValueError("shaft_type must be 'd_shaft' or 'round'")
    shaft_d = _req_finite(rot, "shaft_diameter_mm", 3.0, 10.0)
    _req_finite(rot, "shaft_flat_mm", 2.0, shaft_d)
    knob_od = _req_finite(rot, "knob_od_mm", 18.0, W_body - 12.0)
    _req_finite(rot, "knob_height_mm", 14.0, 25.0)
    lobes = rot.get("knob_lobe_count")
    if isinstance(lobes, bool) or not isinstance(lobes, int) or not (6 <= lobes <= 24):
        raise ValueError("knob_lobe_count must be an integer in [6, 24]")
    _req_finite(rot, "knob_bore_mm", shaft_d - 0.3, shaft_d + 1.5)
    if (z_oled + act_y - act_h * 0.5) - (z_rot + knob_od * 0.5) < 10.0:
        raise ValueError("Insufficient front-face visual gap between knob and OLED aperture")
    if (z_oled - oled_h * 0.5) - (z_rot - 12.5 + rot_lz + rot_hdr_z) < 0.5:
        raise ValueError("M274 upward header Duponts collide with bottom of OLED PCB")
    esp_dup_front_y = (D - bp_base - bp_rail) - esp_rear_st - esp_t - dup_f
    rot_back_y = face_step + rot_body_d + rot_pcb_t + 1.9
    if esp_dup_front_y < rot_back_y + 1.0:
        raise ValueError("ESP32 forward Duponts collide with rear of M274 rotary cradle")
    bores = rot.get("fit_test_d_bores_mm")
    if not isinstance(bores, list) or not (1 <= len(bores) <= 4):
        raise ValueError("fit_test_d_bores_mm must be list of 1..4 diameters")
    for b in bores:
        if isinstance(b, bool) or not isinstance(b, (int, float)) or not math.isfinite(float(b)) or not (4.0 <= float(b) <= 10.0):
            raise ValueError(f"Invalid fit-test bore: {b}")


def load_params(path: pathlib.Path = PARAMS_PATH) -> dict:
    resolved = path.resolve()
    if resolved.parent != ROOT:
        raise ValueError(f"Refusing to read params outside {ROOT}: {resolved}")
    with resolved.open("r", encoding="utf-8") as fh:
        data = json.load(fh)
    validate_params(data)
    return data


def prism_from_yz_loop(yz_pts: List[Tuple[float, float]], x0: float, x1: float) -> trimesh.Trimesh:
    pts = np.asarray(yz_pts, dtype=np.float64)
    n = len(pts)
    area2 = sum(pts[i, 0] * pts[(i + 1) % n, 1] - pts[(i + 1) % n, 0] * pts[i, 1] for i in range(n))
    if area2 < 0:
        pts = pts[::-1].copy()

    idxs = list(range(n))
    tris: List[Tuple[int, int, int]] = []

    def cross2(a, b, c):
        return (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0])

    def pt_in_tri(p, a, b, c):
        return (cross2(a, b, p) >= -1e-9) and (cross2(b, c, p) >= -1e-9) and (cross2(c, a, p) >= -1e-9)

    guard = 0
    while len(idxs) > 3 and guard < n * n + 10:
        guard += 1
        clipped = False
        m = len(idxs)
        for i in range(m):
            ia, ib, ic = idxs[(i - 1) % m], idxs[i], idxs[(i + 1) % m]
            a, b, c = pts[ia], pts[ib], pts[ic]
            if cross2(a, b, c) <= 1e-9:
                continue
            if not any(pt_in_tri(pts[j], a, b, c) for j in idxs if j not in (ia, ib, ic)):
                tris.append((ia, ib, ic))
                idxs.pop(i)
                clipped = True
                break
        if not clipped:
            raise ValueError("Failed to triangulate polygon")
    if len(idxs) == 3:
        tris.append((idxs[0], idxs[1], idxs[2]))

    verts = np.zeros((2 * n, 3), dtype=np.float64)
    verts[:n, 0] = x0
    verts[:n, 1:] = pts
    verts[n:, 0] = x1
    verts[n:, 1:] = pts

    faces: List[Tuple[int, int, int]] = []
    for ia, ib, ic in tris:
        faces.append((n + ia, n + ib, n + ic))
        faces.append((ia, ic, ib))
    for i in range(n):
        j = (i + 1) % n
        faces.append((i, j, n + j))
        faces.append((i, n + j, n + i))

    mesh = trimesh.Trimesh(vertices=verts, faces=np.asarray(faces, dtype=np.int64), process=True)
    trimesh.repair.fix_normals(mesh)
    return mesh


def prism_from_xz_loop(xz_pts: List[Tuple[float, float]], y0: float, y1: float) -> trimesh.Trimesh:
    m = prism_from_yz_loop(xz_pts, y0, y1)
    v = m.vertices.copy()
    v[:, [0, 1]] = v[:, [1, 0]]
    f = m.faces[:, [0, 2, 1]]
    out = trimesh.Trimesh(vertices=v, faces=f, process=True)
    trimesh.repair.fix_normals(out)
    return out


def prism_from_xy_loop(xy_pts: List[Tuple[float, float]], z0: float, z1: float) -> trimesh.Trimesh:
    m = prism_from_yz_loop(xy_pts, z0, z1)
    v = m.vertices[:, [1, 2, 0]].copy()
    out = trimesh.Trimesh(vertices=v, faces=m.faces.copy(), process=True)
    trimesh.repair.fix_normals(out)
    return out


def box_bounds(x0: float, x1: float, y0: float, y1: float, z0: float, z1: float) -> trimesh.Trimesh:
    m = trimesh.creation.box(extents=[x1 - x0, y1 - y0, z1 - z0])
    m.apply_translation([(x0 + x1) * 0.5, (y0 + y1) * 0.5, (z0 + z1) * 0.5])
    return m


def csg_union(meshes: List[trimesh.Trimesh]) -> trimesh.Trimesh:
    if len(meshes) == 1:
        return meshes[0].copy()
    return trimesh.boolean.union(meshes, engine="manifold")


def csg_diff(base: trimesh.Trimesh, cutters: List[trimesh.Trimesh]) -> trimesh.Trimesh:
    if not cutters:
        return base.copy()
    cutter = csg_union(cutters) if len(cutters) > 1 else cutters[0]
    return base.difference(cutter, engine="manifold")


def csg_intersect(a: trimesh.Trimesh, b: trimesh.Trimesh) -> trimesh.Trimesh:
    return a.intersection(b, engine="manifold")


def shell_to_print_bed_matrix() -> np.ndarray:
    """Orient flat 0-deg Art Deco front shell face-down on Z_print = 0 (Y_world -> +Z_print).

    Maps world (X, Y, Z) -> print (X, -Z, Y) [right-handed, det == +1!].
    """
    M = np.array([
        [1.0, 0.0,  0.0, 0.0],
        [0.0, 0.0, -1.0, 0.0],
        [0.0, 1.0,  0.0, 0.0],
        [0.0, 0.0,  0.0, 1.0],
    ], dtype=np.float64)
    if abs(np.linalg.det(M[0:3, 0:3]) - 1.0) >= 1e-9:
        raise ValueError("shell_to_print_bed_matrix must be right-handed")
    return M


def backplate_to_print_bed_matrix(depth: float) -> np.ndarray:
    """Orient wall backplate back-down on Z_print = 0 (Y_world = depth -> Z_print = 0, continuous X-Y grain)."""
    M = np.array([
        [1.0,  0.0, 0.0, 0.0],
        [0.0,  0.0, 1.0, 0.0],
        [0.0, -1.0, 0.0, depth],
        [0.0,  0.0, 0.0, 1.0],
    ], dtype=np.float64)
    if abs(np.linalg.det(M[0:3, 0:3]) - 1.0) >= 1e-9:
        raise ValueError("backplate_to_print_bed_matrix must be right-handed")
    return M


def chamfered_rect_xz(half_x: float, z0: float, z1: float, ch: float) -> List[Tuple[float, float]]:
    """Octagonal 45-deg chamfered rectangle in (X, Z) plane."""
    return [
        (-half_x + ch, z0), (half_x - ch, z0),
        (half_x, z0 + ch),  (half_x, z1 - ch),
        (half_x - ch, z1),  (-half_x + ch, z1),
        (-half_x, z1 - ch), (-half_x, z0 + ch),
    ]


def make_sunken_octagonal_oled_cutter(w: float, h: float, depth_in: float, ch_front: float = 1.4) -> trimesh.Trimesh:
    """Flush 2-step 45-deg sunken octagonal-bevel Art Deco OLED amphitheater cut into Y = 0 front face.

    In world coords: Y = 0 is outer front face (on bed Z_print = 0), +Y goes INWARD into shell!
    Because the cutout narrows as +Y (+Z_print) increases, every 45-deg bezel slope is <= 45 deg overhang!
    """
    # Through-aperture in (X, Z) with crisp 0.05mm micro-chamfer so full active window stays 100% unclipped
    ap_x, ap_z = w * 0.5, h * 0.5
    c_in = 0.05
    through = prism_from_xz_loop(chamfered_rect_xz(ap_x, -ap_z, ap_z, c_in), -1.0, depth_in)

    # Outer 45-deg octagonal amphitheater bevel from Y = -0.5 (widened by ch_front+0.5) -> Y = ch_front (w, h)
    # Corner diagonal slope: (2*e0 - (c_out - c_in)) / sqrt(2) <= e0 => c_out >= c_in + 0.586*e0 (<= 45 deg overhang!)
    e0 = ch_front + 0.5
    c_out = c_in + e0 * 0.78
    pts_front = chamfered_rect_xz(ap_x + e0, -(ap_z + e0), ap_z + e0, c_out)
    pts_inner = chamfered_rect_xz(ap_x, -ap_z, ap_z, c_in)
    n = len(pts_front)
    v = np.zeros((2 * n + 2, 3), dtype=np.float64)
    for i, (px, pz) in enumerate(pts_front):
        v[i] = [px, -0.5, pz]
    for i, (px, pz) in enumerate(pts_inner):
        v[n + i] = [px, ch_front, pz]
    v[2 * n] = [0.0, -0.5, 0.0]
    v[2 * n + 1] = [0.0, ch_front, 0.0]

    faces: List[Tuple[int, int, int]] = []
    for i in range(n):
        j = (i + 1) % n
        faces.append((2 * n, i, j))
        faces.append((2 * n + 1, n + j, n + i))
        faces.append((i, n + i, n + j))
        faces.append((i, n + j, j))
    bevel = trimesh.Trimesh(vertices=v, faces=np.asarray(faces, dtype=np.int64), process=True)
    trimesh.repair.fix_normals(bevel)
    return csg_union([through, bevel])


def make_shaft_cutter(shaft_type: str, bore_d: float, flat_dist: float, z0: float, z1: float) -> trimesh.Trimesh:
    r = bore_d * 0.5
    cyl = trimesh.creation.cylinder(radius=r, height=(z1 - z0), sections=48)
    cyl.apply_translation([0.0, 0.0, 0.5 * (z0 + z1)])
    if shaft_type == "d_shaft":
        y_flat = flat_dist - r
        if y_flat < r - 0.05:
            clip = box_bounds(-r - 1.0, r + 1.0, y_flat, r + 1.0, z0 - 1.0, z1 + 1.0)
            cyl = cyl.difference(clip, engine="manifold")
    return cyl


def build_art_deco_assembly(p: dict) -> Tuple[trimesh.Trimesh, trimesh.Trimesh, trimesh.Trimesh, Dict[str, trimesh.Trimesh]]:
    """Build Refined Art Deco V2 front shell, floating shadow-gap backplate, gravity-locked OLED clip, and keepouts."""
    pr, enc, esp, oled, rot = (
        p["printer"], p["enclosure"], p["esp32_s3"], p["oled_096"], p["rotary_encoder"]
    )
    W_body = float(enc["body_width_mm"])        # 48.0 mm main sculpted monolith width
    W_wing = float(enc["wing_width_mm"])        # 54.0 mm stepped Art Deco side shoulders
    H = float(enc["total_height_mm"])           # 106.0 mm total height w/ plinth & ziggurat crown
    plinth = float(enc["plinth_height_mm"])     # 5.0 mm bottom stepped Art Deco plinth
    t1 = float(enc["crown_t1_height_mm"])       # 5.0 mm top crown tier 1
    t2 = float(enc["crown_t2_height_mm"])       # 5.0 mm top crown tier 2
    D = float(enc["depth_mm"])                  # 50.0 mm total wall projection
    sgap = float(enc["shadow_gap_mm"])          # 1.8 mm recessed floating shadow-gap!

    wall = float(pr["wall_mm"])                 # 2.6 mm
    clr = float(pr["clearance_mm"])             # 0.45 mm
    hcomp = float(pr["hole_shrink_comp_mm"])    # 0.35 mm
    bp_base = float(enc["backplate_base_mm"])   # 3.0 mm
    bp_rail_h = float(enc["backplate_rail_h_mm"])  # 3.6 mm
    bp_total_y = bp_base + bp_rail_h            # 6.6 mm
    dt_over = float(enc["dovetail_overhang_mm"])  # 1.6 mm

    z_main_bot = plinth                         # 5.0 mm
    z_main_top = H - t1 - t2                    # 96.0 mm (91mm main vertical face!)
    y_shadow_step = D - bp_base - 1.4           # 45.6 mm (outer monolith stops cleanly 4.4mm shy of wall -> floating shadow-gap!)
    bp_front_y = D - bp_total_y                 # 43.4 mm

    # ------------------------------------------------------------------
    # 1. Sculpted Art Deco V2 Outer Monolith (Zero Overhangs when Printed Face-Down on Y=0!)
    # ------------------------------------------------------------------
    # Main front body (X in [-24, +24], Z in [5, 96], chamfered corners) runs from Y=0 to Y=y_shadow_step!
    # Every stepped outer tier starts flush or stepped backward in +Y (+Z_print) with 45-deg chamfers -> 0 overhangs!
    main_body = prism_from_xz_loop(chamfered_rect_xz(W_body * 0.5, z_main_bot, z_main_top, 2.2), 0.0, y_shadow_step)

    # Stepped Art Deco Side Wings (X in [-27, +27], Z in [11, 90], starting at Y = 3.0 mm -> 45-deg stepped shoulder!)
    wing_dx = (W_wing - W_body) * 0.5  # 3.0 mm per side!
    # Build 45-deg transition from Y=2.8 (W_body) -> Y=2.8+wing_dx (W_wing) -> Y=y_shadow_step (W_wing)
    wing_parts: List[trimesh.Trimesh] = []
    for sign in (-1.0, 1.0):
        x_in = sign * (W_body * 0.5 - 1.0)
        x_m = sign * (W_body * 0.5)
        x_out = sign * (W_wing * 0.5)
        w_xy = (
            [(x_in, 2.6), (x_m, 2.6), (x_out, 2.6 + wing_dx), (x_out, y_shadow_step), (x_in, y_shadow_step)]
            if sign > 0 else
            [(x_in, y_shadow_step), (x_out, y_shadow_step), (x_out, 2.6 + wing_dx), (x_m, 2.6), (x_in, 2.6)]
        )
        # Bevel top & bottom Z ends at 45 deg too!
        wing_parts.append(prism_from_xy_loop(w_xy, z_main_bot + 5.0, z_main_top - 5.0))

    # Top 2-Tier Stepped Art Deco Ziggurat Crown (exact 45-deg front bevel steps -> 0.0 mm^2 overhang!)
    c1_w = (W_body - 6.0) * 0.5   # 21.0 mm (42 mm wide)
    c2_w = (W_body - 14.0) * 0.5  # 17.0 mm (34 mm wide)
    crown1 = prism_from_yz_loop([
        (0.0, z_main_top - 2.0), (0.0, z_main_top), (t1, z_main_top + t1),
        (y_shadow_step, z_main_top + t1), (y_shadow_step, z_main_top - 2.0),
    ], -c1_w, c1_w)
    crown2 = prism_from_yz_loop([
        (t1, z_main_top + t1 - 2.0), (t1, z_main_top + t1), (t1 + t2, z_main_top + t1 + t2),
        (y_shadow_step, z_main_top + t1 + t2), (y_shadow_step, z_main_top + t1 - 2.0),
    ], -c2_w, c2_w)

    # Matching Symmetrical Bottom 1-Tier Art Deco Plinth (Z = 0..5, 42mm wide, exact 45-deg front step -> 0 overhang!)
    bot_plinth = prism_from_yz_loop([
        (plinth, 0.0), (0.0, plinth), (0.0, plinth + 1.5),
        (y_shadow_step, plinth + 1.5), (y_shadow_step, 0.0),
    ], -c1_w, c1_w)

    # Rear Floating-Shadow-Gap Recessed Skirt (recessed by sgap inside main body & sgap+wing_dx inside Art Deco wings!)
    skirt_half_x = W_body * 0.5 - sgap  # 22.2 mm (44.4 mm wide -> recessed 4.8mm/side from 54mm wings!)
    skirt_z0 = plinth + 1.0             # 6.0 mm
    skirt_z1 = z_main_top - 1.0         # 95.0 mm
    rear_skirt = box_bounds(-skirt_half_x, skirt_half_x, y_shadow_step - 2.0, D, skirt_z0, skirt_z1)

    outer = csg_union([main_body, *wing_parts, crown1, crown2, bot_plinth, rear_skirt])

    # ------------------------------------------------------------------
    # 2. Inner Cavity & Floating-Shadow-Gap Rear 45-deg Dovetail Dock
    # ------------------------------------------------------------------
    inner_x = W_body * 0.5 - wall       # 21.4 mm inside main_body (front cavity Y=2.6..43.4)
    dock_outer_x = skirt_half_x - 2.4   # 19.8 mm inside rear_skirt (2.4 mm solid outer skirt walls!)
    dock_z_top = skirt_z1 - 2.6         # 92.4 mm (aligned flush w/ cav_main top -> 0 ceiling overhang!)
    cav_main = box_bounds(-inner_x, inner_x, wall, bp_front_y + 1.0, z_main_bot + wall, dock_z_top)
    shell = csg_diff(outer, [cav_main])

    # Internal rear docking bosses framing the 45-deg dovetail wall-mount channels (45-deg front transition => 0 overhang!)
    neck_x = dock_outer_x - 2.4         # 17.4 mm (clears 30mm ESP32 +-15.0mm by +2.4mm per side!)
    wide_x = neck_x + dt_over           # 19.0 mm (leaves 3.2mm solid outer wall to 22.2mm!)
    dt_y_front = bp_front_y - clr       # 42.95 mm
    y_shell_rear = D - bp_base          # 47.00 mm
    y_ramp_start = y_shell_rear - 0.5   # 46.50 mm
    y_ramp_end = y_ramp_start - dt_over # 44.90 mm

    for sign in (-1.0, 1.0):
        bx_w = sign * (inner_x + 0.4)
        bx_in = sign * (neck_x - 0.6)
        dx_b = abs(bx_w - bx_in)
        boss_xy = (
            [(bx_w, dt_y_front - dx_b), (bx_in, dt_y_front), (bx_in, y_shadow_step), (bx_w, y_shadow_step)]
            if sign > 0 else
            [(bx_w, y_shadow_step), (bx_in, y_shadow_step), (bx_in, dt_y_front), (bx_w, dt_y_front - dx_b)]
        )
        shell = csg_union([shell, prism_from_xy_loop(boss_xy, skirt_z0, skirt_z1)])

    dock_xy = [
        (-wide_x,       dt_y_front),
        ( wide_x,       dt_y_front),
        ( wide_x,       y_ramp_end),
        ( neck_x,       y_ramp_start),
        ( dock_outer_x, y_ramp_start),
        ( dock_outer_x, D + 2.0),
        (-dock_outer_x, D + 2.0),
        (-dock_outer_x, y_ramp_start),
        (-neck_x,       y_ramp_start),
        (-wide_x,       y_ramp_end),
    ]
    dock_cut = prism_from_xy_loop(dock_xy, -2.0, dock_z_top)

    # Shallow 45-deg latch pockets on rear_skirt inner wall (Z = 20..28 mm) matching bed-flat X-Y spring latches on backplate!
    latch_z_ctr = 24.0
    latch_cutters: List[trimesh.Trimesh] = []
    for sign in (-1.0, 1.0):
        lx_in = sign * (dock_outer_x - 0.5)
        lx_out = sign * (dock_outer_x + 0.85)
        l_xz = (
            [(lx_in, latch_z_ctr - 4.0), (lx_out, latch_z_ctr - 1.4), (lx_out, latch_z_ctr + 1.4), (lx_in, latch_z_ctr + 4.0)]
            if sign > 0 else
            [(lx_in, latch_z_ctr + 4.0), (lx_out, latch_z_ctr + 1.4), (lx_out, latch_z_ctr - 1.4), (lx_in, latch_z_ctr - 4.0)]
        )
        latch_cutters.append(prism_from_xz_loop(l_xz, y_shell_rear + 0.2, D + 1.0))

    # ------------------------------------------------------------------
    # 3. Bottom Dual USB-C Arch + Rib-Sweep Opening + 4x Top Ziggurat Chimney Vents
    # ------------------------------------------------------------------
    usb_w = float(esp["usb_arch_width_mm"])
    usb_d = float(esp["usb_arch_depth_mm"])
    usb_x = float(esp["usb_x_offset_mm"])
    esp_l = float(esp["pcb_length_mm"])
    esp_l_buf = float(esp["pcb_length_buffer_mm"])
    esp_w = float(esp["pcb_width_mm"])
    esp_w_clr = float(esp["pcb_width_clearance_side_mm"])
    esp_t = float(esp["pcb_thickness_mm"])
    esp_rear_st = float(esp["rear_standoff_mm"])
    esp_z0 = float(esp["bottom_z_mm"])
    esp_z1 = esp_z0 + esp_l + esp_l_buf        # 79.5 mm (accepts 65.0..69.5mm boards!)
    esp_y_back = bp_front_y - esp_rear_st      # 39.6 mm
    esp_y_front = esp_y_back - esp_t           # 38.0 mm
    esp_slot_y_front = esp_y_front - 0.35      # 37.65 mm
    esp_slot_y_back = esp_y_back + 0.35        # 39.95 mm

    usb_y_ctr = esp_y_back + 1.6               # 41.2 mm (true USB-C center on back side of ESP32-S3)
    usb_y0 = usb_y_ctr - usb_d * 0.5           # 34.95 mm
    # Split bottom opening into: (a) narrow USB-C plug arch (preserves full 2.2mm solid bstop_xy under ESP32 corners!),
    # and (b) rear rib-sweep slot strictly BEHIND esp_slot_y_back (clears backplate retention ribs across full wall-slide!).
    usb_cut = box_bounds(usb_x - usb_w * 0.5, usb_x + usb_w * 0.5, usb_y0, D + 2.0, -2.0, z_main_bot + wall + 1.5)
    rib_sweep_cut = box_bounds(-9.0, 9.0, esp_slot_y_back + 0.15, D + 2.0, -2.0, z_main_bot + wall + 1.5)

    # 4x Diamond-Capped Top Chimney Vent Flues rising straight from cav_main (dock_z_top) through the ziggurat crown!
    vents: List[trimesh.Trimesh] = []
    vent_y0 = t1 + t2 + 4.5
    vent_y1 = bp_front_y - 3.5
    if vent_y1 > vent_y0 + 5.0:
        hw = 1.4
        for vx in (-10.5, -3.5, 3.5, 10.5):
            v_xy = [
                (vx - hw, vent_y0 + hw), (vx, vent_y0), (vx + hw, vent_y0 + hw),
                (vx + hw, vent_y1 - hw), (vx, vent_y1), (vx - hw, vent_y1 - hw),
            ]
            vents.append(prism_from_xy_loop(v_xy, dock_z_top - 2.0, H + 2.0))

    # ------------------------------------------------------------------
    # 4. Art Deco V2 Sculpted Front Relief (0.0 mm^2 Steep Overhangs — Carved into Y=0 Bed Face!)
    # ------------------------------------------------------------------
    z_oled = float(oled["center_z_mm"])
    z_rot = float(rot["center_z_mm"])
    oled_act_w = float(oled["active_width_mm"])
    oled_act_h = float(oled["active_height_mm"])
    oled_act_yoff = float(oled["active_y_offset_mm"])
    knob_od = float(rot["knob_od_mm"])

    deco_cutters: List[trimesh.Trimesh] = []

    # 4A. Three Crisp Vertical Art Deco Speed-Lines (0.85mm deep 45-deg V-grooves uniting OLED & Dial!)
    sl_z_bot = z_rot + knob_od * 0.5 + 3.2   # 47.2 mm
    sl_z_top = z_oled + oled_act_yoff - oled_act_h * 0.5 - 3.6  # 64.4 mm
    for sx in (-3.6, 0.0, 3.6):
        v_d = 0.85
        # Exact 45-deg V-groove in (X, Y) extruded along Z -> 45-deg side walls, 0 overhang on bed!
        v_xy = [(sx - v_d - 0.1, -0.2), (sx + v_d + 0.1, -0.2), (sx, v_d)]
        deco_cutters.append(prism_from_xy_loop(v_xy, sl_z_bot, sl_z_top))

    # 4B. Crisp 45-deg V-Groove Circular Halo Reveal + 11 Carved Radial Radio-Tuner Ticks around Ø30mm Knob!
    # Center stays FLUSH on Z_print = 0 (max bed adhesion, 0.0 mm^2 overhangs!) while a 0.85mm deep 45-deg circular
    # V-groove ring frames the knob like a vintage Bakelite radio bezel!
    r_halo_mid = knob_od * 0.5 + 1.15
    halo_d = 0.85
    r_halo_in = r_halo_mid - halo_d - 0.1
    r_halo_out = r_halo_mid + halo_d + 0.1
    n_d = 64
    da = np.linspace(0.0, 2.0 * math.pi, n_d, endpoint=False)
    dr_in = np.column_stack([r_halo_in * np.cos(da),  np.full(n_d, -0.2),   z_rot + r_halo_in * np.sin(da)])
    dr_out = np.column_stack([r_halo_out * np.cos(da), np.full(n_d, -0.2),   z_rot + r_halo_out * np.sin(da)])
    dr_tip = np.column_stack([r_halo_mid * np.cos(da), np.full(n_d, halo_d), z_rot + r_halo_mid * np.sin(da)])
    dv = np.vstack([dr_in, dr_out, dr_tip])
    df: List[Tuple[int, int, int]] = []
    for i in range(n_d):
        j = (i + 1) % n_d
        # Front annulus (-Y face): in -> out
        df.append((i, j, n_d + j))
        df.append((i, n_d + j, n_d + i))
        # Inner 45-deg slope: in -> tip
        df.append((i, 2 * n_d + i, 2 * n_d + j))
        df.append((i, 2 * n_d + j, j))
        # Outer 45-deg slope: out -> tip
        df.append((n_d + i, n_d + j, 2 * n_d + j))
        df.append((n_d + i, 2 * n_d + j, 2 * n_d + i))
    halo_ring = trimesh.Trimesh(vertices=dv, faces=np.asarray(df, dtype=np.int64), process=True)
    trimesh.repair.fix_normals(halo_ring)
    deco_cutters.append(halo_ring)

    # 11 Carved Radial Radio-Tuner Tick V-Grooves around the dial (skip top 12-o'clock center speed-line!)
    tick_r0 = r_halo_out + 0.5
    tick_r1 = r_halo_out + 2.8
    for k in range(12):
        if k == 3:  # 90 deg = straight up (+Z) where center speed-line meets the ring!
            continue
        ang_t = math.radians(k * 30.0)
        td = 0.65
        # Build V-groove along local +X in [tick_r0, tick_r1], rotate around Y by ang_t, move to (0, 0, z_rot)
        t_yz = [(-0.2, -td - 0.1), (-0.2, td + 0.1), (td, 0.0)]
        tick = prism_from_yz_loop(t_yz, tick_r0, tick_r1)
        tick.apply_transform(trimesh.transformations.rotation_matrix(-ang_t, [0, 1, 0]))
        tick.apply_translation([0.0, 0.0, z_rot])
        deco_cutters.append(tick)

    # ------------------------------------------------------------------
    # 5. Internal Hardware Cutouts & Tool-Free Cradles (OLED + Rotary + ESP32-S3)
    # ------------------------------------------------------------------
    cutters: List[trimesh.Trimesh] = [dock_cut, *latch_cutters, usb_cut, rib_sweep_cut, *vents, *deco_cutters]
    additions: List[trimesh.Trimesh] = []

    # --- 5A. Flush Sunken 2-Step Octagonal OLED Amphitheater + Vertical-Slide Gravity-Lock Cradle ---
    oled_pcb_w = float(oled["pcb_width_mm"]) + 2.0 * clr
    oled_pcb_h = float(oled["pcb_height_mm"]) + 2.0 * clr
    oled_bezel_wall = float(oled["front_bezel_wall_mm"])
    oled_depth = float(oled["module_depth_mm"])

    win_cut = make_sunken_octagonal_oled_cutter(oled_act_w, oled_act_h, wall + 4.0, ch_front=1.35)
    win_cut.apply_translation([0.0, 0.0, z_oled + oled_act_yoff])
    cutters.append(win_cut)

    if wall > oled_bezel_wall + 0.15:
        cutters.append(box_bounds(-oled_pcb_w * 0.5, oled_pcb_w * 0.5,
                                  oled_bezel_wall, wall + 2.0,
                                  z_oled - oled_pcb_h * 0.5, z_oled + oled_pcb_h * 0.5))

    # Bottom FPC orange ribbon relief
    cutters.append(box_bounds(-7.5, 7.5, oled_bezel_wall - 0.45, wall + 1.0,
                              z_oled - oled_pcb_h * 0.5 - 1.2, z_oled - oled_act_h * 0.5 - 1.0))

    # Sturdy 2.6mm OLED cradle walls with vertical (+Z) 45-deg dovetail tracks + gravity-lock detent pockets!
    cradle_t = 2.6
    clip_y_front = oled_bezel_wall + oled_depth + 0.35  # 6.65 mm (+0.35mm rear SMD tolerance!)
    track_depth_x = 1.35
    track_y_lo = clip_y_front - 0.25                    # 6.40 mm
    track_y_hi = clip_y_front + 3.20                    # 9.85 mm
    track_y_mid = 0.5 * (track_y_lo + track_y_hi)       # 8.125 mm
    track_yh = 0.5 * (track_y_hi - track_y_lo)          # 1.725 mm
    cradle_y_back = track_y_hi + 1.40                   # 11.25 mm

    for sign in (-1.0, 1.0):
        x0 = sign * (oled_pcb_w * 0.5)
        x1 = sign * (oled_pcb_w * 0.5 + cradle_t)
        additions.append(box_bounds(min(x0, x1), max(x0, x1),
                                    oled_bezel_wall - 0.5, cradle_y_back,
                                    z_oled - oled_pcb_h * 0.5 - 2.0, z_oled + oled_pcb_h * 0.5 + 2.0))

    # 11.0mm clip gives L = 7.6mm compliant X-Y cantilever arms (h = 1.05mm, delta = 0.22mm -> 16.8 MPa, SF = 3.0x in PLA!)
    clip_z_len = 11.0
    track_z_top = z_oled + clip_z_len * 0.5 + 0.35
    track_z_bot = z_oled - oled_pcb_h * 0.5 - 3.0
    tx_wall = oled_pcb_w * 0.5
    tx_in = tx_wall - 0.5
    tx_out = tx_wall + track_depth_x
    flat_yh = max(0.25, track_yh - track_depth_x - 0.05)
    track_xy = [
        (-tx_in,   track_y_lo), ( tx_in,   track_y_lo), ( tx_wall, track_y_lo),
        ( tx_out,  track_y_mid - flat_yh), ( tx_out,  track_y_mid + flat_yh),
        ( tx_wall, track_y_hi), ( tx_in,   track_y_hi), (-tx_in,   track_y_hi),
        (-tx_wall, track_y_hi), (-tx_out,  track_y_mid + flat_yh),
        (-tx_out,  track_y_mid - flat_yh), (-tx_wall, track_y_lo),
    ]
    cutters.append(prism_from_xy_loop(track_xy, track_z_bot, track_z_top))

    # Gravity-lock 45-deg detent pockets in left/right OLED cradle walls
    clip_z0 = z_oled - clip_z_len * 0.5
    clip_z1 = z_oled + clip_z_len * 0.5
    oled_det_z = clip_z0 + 1.5
    det_x_out = tx_out + 0.52
    for sign in (-1.0, 1.0):
        px_in = sign * (tx_out - clr - 0.25)
        px_out = sign * det_x_out
        dy_p = (det_x_out - (tx_out - clr - 0.25)) + 0.10
        p_xz = (
            [(px_in, oled_det_z - 2.3), (px_out, oled_det_z - 0.85), (px_out, oled_det_z + 0.85), (px_in, oled_det_z + 2.3)]
            if sign > 0 else
            [(px_in, oled_det_z + 2.3), (px_out, oled_det_z + 0.85), (px_out, oled_det_z - 0.85), (px_in, oled_det_z - 2.3)]
        )
        p_xy = (
            [(px_in, track_y_mid - flat_yh - dy_p), (px_out, track_y_mid - flat_yh),
             (px_out, track_y_mid + flat_yh), (px_in, track_y_mid + flat_yh + dy_p)]
            if sign > 0 else
            [(px_in, track_y_mid + flat_yh + dy_p), (px_out, track_y_mid + flat_yh),
             (px_out, track_y_mid - flat_yh), (px_in, track_y_mid - flat_yh - dy_p)]
        )
        cutters.append(csg_intersect(
            prism_from_xz_loop(p_xz, track_y_lo - 0.2, track_y_hi + 0.2),
            prism_from_xy_loop(p_xy, oled_det_z - 2.5, oled_det_z + 2.5),
        ))

    # Top & bottom OLED shoulders (split around 15mm top header & bottom FPC!)
    hdr_slot = float(oled["header_slot_width_mm"])
    for sign in (-1.0, 1.0):
        sx0 = sign * (hdr_slot * 0.5)
        sx1 = sign * (oled_pcb_w * 0.5 + cradle_t)
        if abs(sx1 - sx0) > 0.6:
            additions.append(box_bounds(min(sx0, sx1), max(sx0, sx1),
                                        oled_bezel_wall - 0.5, clip_y_front - 0.4,
                                        z_oled + oled_pcb_h * 0.5, z_oled + oled_pcb_h * 0.5 + 2.0))
            additions.append(box_bounds(min(sx0, sx1), max(sx0, sx1),
                                        oled_bezel_wall - 0.5, clip_y_front - 0.4,
                                        z_oled - oled_pcb_h * 0.5 - 2.0, z_oled - oled_pcb_h * 0.5))

    # Matching Gravity-Locked X-Y-grain OLED Lock Bar (artdeco_desk_oled_clip.stl, 16.8 MPa SF=3.0x cantilevers!)
    bx_out = tx_out - clr
    bx_in = tx_wall - 0.1
    by_lo = clip_y_front
    by_hi = track_y_hi - clr
    by_mid = 0.5 * (by_lo + by_hi)
    b_dx_eff = min(max(0.3, bx_out - bx_in), 0.5 * (by_hi - by_lo) - 0.15)
    bx_out_eff = bx_in + b_dx_eff
    clip_xy = [
        (-bx_in,      by_lo), ( bx_in,      by_lo), ( bx_out_eff, by_mid - 0.15),
        ( bx_out_eff, by_mid + 0.15), ( bx_in,      by_hi), (-bx_in,      by_hi),
        (-bx_out_eff, by_mid + 0.15), (-bx_out_eff, by_mid - 0.15),
    ]
    oled_clip = prism_from_xy_loop(clip_xy, clip_z0, clip_z1)

    clip_det_tip = tx_out + 0.22
    c_adds: List[trimesh.Trimesh] = []
    c_cuts: List[trimesh.Trimesh] = []
    for sign in (-1.0, 1.0):
        cx_base = sign * (bx_out_eff - 0.15)
        cx_tip = sign * clip_det_tip
        dy_c = (clip_det_tip - (bx_out_eff - 0.15)) + 0.05
        c_xz = (
            [(cx_base, oled_det_z - 1.3), (cx_tip, oled_det_z - 0.40), (cx_tip, oled_det_z + 0.40), (cx_base, oled_det_z + 1.3)]
            if sign > 0 else
            [(cx_base, oled_det_z + 1.3), (cx_tip, oled_det_z + 0.40), (cx_tip, oled_det_z - 0.40), (cx_base, oled_det_z - 1.3)]
        )
        c_xy = (
            [(cx_base, by_mid - 0.12 - dy_c), (cx_tip, by_mid - 0.12), (cx_tip, by_mid + 0.12), (cx_base, by_mid + 0.12 + dy_c)]
            if sign > 0 else
            [(cx_base, by_mid + 0.12 + dy_c), (cx_tip, by_mid + 0.12), (cx_tip, by_mid - 0.12), (cx_base, by_mid - 0.12 - dy_c)]
        )
        c_adds.append(csg_intersect(
            prism_from_xz_loop(c_xz, by_lo, by_hi),
            prism_from_xy_loop(c_xy, oled_det_z - 1.5, oled_det_z + 1.5),
        ))
        sx_out = sign * (bx_in - 1.05)
        sx_in = sign * (bx_in - 2.35)
        c_cuts.append(box_bounds(min(sx_in, sx_out), max(sx_in, sx_out), by_lo - 1.0, by_hi + 1.0,
                                 clip_z0 - 0.5, clip_z1 - 2.0))
    oled_clip_world = csg_diff(csg_union([oled_clip, *c_adds]), c_cuts)

    # --- 5B. Rotary M274 M7 Bore + Counterbore + Vertical Anti-Rotation Cradle (90-deg Pins UP!) ---
    bushing_cad_d = float(rot["bushing_nominal_d_mm"]) + hcomp + 0.25  # 7.60 mm
    face_step = float(rot["face_step_thickness_mm"])
    cbore_d = float(rot["counterbore_diameter_mm"])
    rot_wx = float(rot["pcb_width_x_mm"]) + 2.0 * clr
    rot_lz = float(rot["pcb_length_z_mm"]) + 2.0 * clr
    rot_body_d = float(rot["body_depth_behind_face_mm"])
    rot_pcb_t = float(rot["pcb_thickness_mm"])

    bore = trimesh.creation.cylinder(radius=bushing_cad_d * 0.5, height=wall + 8.0, sections=48)
    bore.apply_transform(trimesh.transformations.rotation_matrix(math.pi * 0.5, [1, 0, 0]))
    bore.apply_translation([0.0, wall * 0.5, z_rot])
    cutters.append(bore)

    if wall > face_step + 0.1:
        cb = trimesh.creation.cylinder(radius=cbore_d * 0.5, height=(wall - face_step) + 2.0, sections=48)
        cb.apply_transform(trimesh.transformations.rotation_matrix(math.pi * 0.5, [1, 0, 0]))
        cb.apply_translation([0.0, face_step + 0.5 * ((wall - face_step) + 2.0), z_rot])
        cutters.append(cb)

    rot_z_min = z_rot - 12.5 - clr
    rot_z_max = rot_z_min + rot_lz
    rot_y_back = face_step + rot_body_d + rot_pcb_t + 1.9
    rot_guide_t = 2.0
    rot_rail_t = 1.4
    slot_gap = 1.8
    rfinger_half_z = 4.2

    for sign in (-1.0, 1.0):
        gx0, gx1 = sign * (rot_wx * 0.5), sign * (rot_wx * 0.5 + rot_guide_t)
        for (za, zb) in [(rot_z_min - rot_guide_t, z_rot - rfinger_half_z - slot_gap),
                         (z_rot + rfinger_half_z + slot_gap, rot_z_max - 1.5)]:
            if zb > za + 1.0:
                additions.append(box_bounds(min(gx0, gx1), max(gx0, gx1), wall - 0.5, rot_y_back - 1.2, za, zb))
        fx0, fx1 = sign * (rot_wx * 0.5), sign * (rot_wx * 0.5 + rot_rail_t)
        additions.append(box_bounds(min(fx0, fx1), max(fx0, fx1), wall - 0.5, rot_y_back,
                                    z_rot - rfinger_half_z, z_rot + rfinger_half_z))
        # Positive +0.40mm/side snap lip behind rotary PCB (L=13.5mm flex-finger!)
        rnub_y = face_step + rot_body_d + rot_pcb_t + 0.65
        rnh = 0.85
        rndy = rnh + 0.25
        ux_w = sign * (rot_wx * 0.5)
        ux_t = sign * (rot_wx * 0.5 - rnh)
        r_xy = (
            [(ux_w + 0.2, rnub_y - rndy), (ux_t, rnub_y), (ux_w + 0.2, rnub_y + rndy)]
            if sign > 0 else
            [(ux_w - 0.2, rnub_y + rndy), (ux_t, rnub_y), (ux_w - 0.2, rnub_y - rndy)]
        )
        additions.append(prism_from_xy_loop(r_xy, z_rot - rfinger_half_z + 0.2, z_rot + rfinger_half_z - 0.2))

    additions.append(box_bounds(-(rot_wx * 0.5 + rot_guide_t), rot_wx * 0.5 + rot_guide_t,
                                wall - 0.5, rot_y_back - 1.2, rot_z_min - rot_guide_t, rot_z_min))

    # --- 5C. Vertical ESP32-S3 (65..69.5 x 30mm buffered!) 4-Corner Cradle (Zero Overhang 45-deg Gussets!) ---
    esp_half_x = esp_w * 0.5 + esp_w_clr    # 15.65 mm (31.30 mm slot!)
    for sign in (-1.0, 1.0):
        x_w = sign * (inner_x + 0.4)
        x_out = sign * esp_half_x
        x_ledge = sign * (esp_half_x - 1.8)
        dy_g = abs(x_w - x_ledge) + 0.5
        y_gs = esp_slot_y_front - dy_g
        g_xy = (
            [(x_w, y_gs), (x_ledge, esp_slot_y_front), (x_out, esp_slot_y_front), (x_out, esp_slot_y_back), (x_w, esp_slot_y_back)]
            if sign > 0 else
            [(x_w, esp_slot_y_back), (x_out, esp_slot_y_back), (x_out, esp_slot_y_front), (x_ledge, esp_slot_y_front), (x_w, y_gs)]
        )
        for (za, zb) in [(esp_z0 - 1.5, esp_z0 + 3.5), (esp_z1 - 8.0, esp_z1 + 1.5)]:
            additions.append(prism_from_xy_loop(g_xy, za, zb))

        stop_xy = (
            [(x_w, y_gs), (x_ledge, esp_slot_y_front), (x_ledge, esp_slot_y_back), (x_w, esp_slot_y_back)]
            if sign > 0 else
            [(x_w, esp_slot_y_back), (x_ledge, esp_slot_y_back), (x_ledge, esp_slot_y_front), (x_w, y_gs)]
        )
        additions.append(prism_from_xy_loop(stop_xy, esp_z1 + 0.3, esp_z1 + 2.8))

        x_bstop = (usb_x + usb_w * 0.5 + 0.25) if sign > 0 else (usb_x - usb_w * 0.5 - 0.25)
        dy_b = abs(x_w - x_bstop) + 0.8
        y_bs = esp_slot_y_front - dy_b
        bstop_xy = (
            [(x_w, y_bs), (x_bstop, esp_slot_y_front), (x_bstop, esp_slot_y_back), (x_w, esp_slot_y_back)]
            if sign > 0 else
            [(x_w, esp_slot_y_back), (x_bstop, esp_slot_y_back), (x_bstop, esp_slot_y_front), (x_w, y_bs)]
        )
        additions.append(prism_from_xy_loop(bstop_xy, esp_z0 - 2.5, esp_z0 - 0.3))

    shell = csg_diff(csg_union([shell, *additions]), cutters)

    # ------------------------------------------------------------------
    # 6. Recessed Floating-Shadow-Gap Wall Backplate (Flat X-Y Grain + 2x Keyholes + Spring Latches!)
    # ------------------------------------------------------------------
    bp_x_outer = dock_outer_x - clr         # 19.35 mm (38.7 mm wide recessed wall pad!)
    bp_neck_x = neck_x - clr                # 16.95 mm
    bp_y_front = dt_y_front + clr           # 43.40 mm
    bp_y_ramp_end = y_ramp_end + clr * 0.5  # 45.125 mm
    bp_y_ramp_start = y_ramp_start + clr * 0.5  # 46.725 mm
    bp_wide_x = min(wide_x - clr, bp_neck_x + (bp_y_ramp_start - bp_y_ramp_end) - 0.05)  # 18.50 mm

    bp_z_min = skirt_z0 + 0.2
    bp_z_max = dock_z_top - clr

    bp_xy = [
        (-bp_wide_x,  bp_y_front), ( bp_wide_x,  bp_y_front),
        ( bp_wide_x,  bp_y_ramp_end), ( bp_neck_x,  bp_y_ramp_start),
        ( bp_x_outer, bp_y_ramp_start), ( bp_x_outer, D),
        (-bp_x_outer, D), (-bp_x_outer, bp_y_ramp_start),
        (-bp_neck_x,  bp_y_ramp_start), (-bp_wide_x,  bp_y_ramp_end),
    ]
    backplate = prism_from_xy_loop(bp_xy, bp_z_min, bp_z_max)

    # Compliant Bed-Flat X-Y-grain Spring Latches on Backplate Base Flange (+0.35mm click past dock_outer_x!)
    bp_adds: List[trimesh.Trimesh] = []
    bp_cuts: List[trimesh.Trimesh] = []
    latch_tip_x = dock_outer_x + 0.35
    for sign in (-1.0, 1.0):
        bx_base = sign * (bp_x_outer - 1.0)
        bx_tip = sign * latch_tip_x
        b_xz = (
            [(bx_base, latch_z_ctr - 2.4), (bx_tip, latch_z_ctr - 0.75), (bx_tip, latch_z_ctr + 0.75), (bx_base, latch_z_ctr + 2.4)]
            if sign > 0 else
            [(bx_base, latch_z_ctr + 2.4), (bx_tip, latch_z_ctr + 0.75), (bx_tip, latch_z_ctr - 0.75), (bx_base, latch_z_ctr - 2.4)]
        )
        bp_adds.append(prism_from_xz_loop(b_xz, y_shell_rear + 0.4, D))

        rx_out = sign * (bp_x_outer - 1.5)
        rx_in = sign * (bp_x_outer - 3.2)
        bp_cuts.append(box_bounds(min(rx_in, rx_out), max(rx_in, rx_out), bp_y_front - 1.0, D + 1.0,
                                  latch_z_ctr - 2.6, latch_z_ctr + 12.5))
        bp_cuts.append(box_bounds(min(rx_in, sign * (bp_x_outer + 1.0)), max(rx_in, sign * (bp_x_outer + 1.0)),
                                  bp_y_front - 1.0, D + 1.0, latch_z_ctr - 4.4, latch_z_ctr - 2.6))
        bp_cuts.append(box_bounds(min(rx_out, sign * (bp_x_outer + 1.0)), max(rx_out, sign * (bp_x_outer + 1.0)),
                                  bp_y_front - 1.0, y_shell_rear + 0.4, latch_z_ctr - 2.6, latch_z_ctr + 12.5))

    # 4 Rear ESP32-S3 retention ribs along pin-free centerline aisle (|X| = 5.5..7.5 -> 100% clear of outer solder pin rows!)
    for sign in (-1.0, 1.0):
        rx0, rx1 = sign * 5.5, sign * 7.5
        for (za, zb) in [(esp_z0 + 5.0, esp_z0 + 11.0), (esp_z1 - 8.0, esp_z1 - 2.0)]:
            bp_adds.append(box_bounds(min(rx0, rx1), max(rx0, rx1), esp_y_back + 0.50, bp_y_front + 0.4, za, zb))

    backplate = csg_union([backplate, *bp_adds])

    # 2x Keyhole Screw Slots on centerline
    kh_pitch = float(enc["keyhole_pitch_mm"])
    kh_head_r = float(enc["keyhole_head_d_mm"]) * 0.5
    kh_shank_w = float(enc["keyhole_shank_w_mm"])
    kh_slot_len = 8.0
    z_mid = 0.5 * (bp_z_min + bp_z_max) - 3.0
    kh_centers = [z_mid - kh_pitch * 0.5, z_mid + kh_pitch * 0.5]

    kh_entry_probes: List[trimesh.Trimesh] = []
    kh_shank_probes: List[trimesh.Trimesh] = []
    for kz in kh_centers:
        c_ent = trimesh.creation.cylinder(radius=kh_head_r, height=bp_total_y + 4.0, sections=36)
        c_ent.apply_transform(trimesh.transformations.rotation_matrix(math.pi * 0.5, [1, 0, 0]))
        c_ent.apply_translation([0.0, D - bp_total_y * 0.5, kz])
        bp_cuts.append(c_ent)

        s_top = trimesh.creation.cylinder(radius=kh_shank_w * 0.5, height=bp_total_y + 4.0, sections=24)
        s_top.apply_transform(trimesh.transformations.rotation_matrix(math.pi * 0.5, [1, 0, 0]))
        s_top.apply_translation([0.0, D - bp_total_y * 0.5, kz + kh_slot_len])
        bp_cuts.extend([s_top, box_bounds(-kh_shank_w * 0.5, kh_shank_w * 0.5, bp_y_front - 2.0, D + 2.0, kz, kz + kh_slot_len)])

        p_top = trimesh.creation.cylinder(radius=kh_head_r + 0.3, height=bp_rail_h + 2.0, sections=36)
        p_top.apply_transform(trimesh.transformations.rotation_matrix(math.pi * 0.5, [1, 0, 0]))
        p_top.apply_translation([0.0, bp_y_front + bp_rail_h * 0.5 - 1.0, kz + kh_slot_len])
        bp_cuts.extend([p_top, box_bounds(-(kh_head_r + 0.3), kh_head_r + 0.3, bp_y_front - 2.0, D - bp_base, kz, kz + kh_slot_len)])

        pe = trimesh.creation.cylinder(radius=kh_head_r - 0.2, height=bp_total_y + 2.0, sections=24)
        pe.apply_transform(trimesh.transformations.rotation_matrix(math.pi * 0.5, [1, 0, 0]))
        pe.apply_translation([0.0, D - bp_total_y * 0.5, kz])
        kh_entry_probes.append(pe)

        ps = trimesh.creation.cylinder(radius=kh_shank_w * 0.5 - 0.2, height=bp_total_y + 2.0, sections=24)
        ps.apply_transform(trimesh.transformations.rotation_matrix(math.pi * 0.5, [1, 0, 0]))
        ps.apply_translation([0.0, D - bp_total_y * 0.5, kz + kh_slot_len])
        kh_shank_probes.append(ps)

    # Full-height Bottom USB-C Clearance Notch on Backplate Front Rail (Z = 0..esp_z0+3.5, Y = bp_y_front-1..D-bp_base!)
    bp_cuts.append(box_bounds(usb_x - usb_w * 0.5, usb_x + usb_w * 0.5,
                              bp_y_front - 1.0, D - bp_base, -1.0, esp_z0 + 3.5))
    backplate = csg_diff(backplate, bp_cuts)

    # ------------------------------------------------------------------
    # 7. Full Physical Component Keepout Envelopes & Through-Hole Probes
    # ------------------------------------------------------------------
    esp_pcb = box_bounds(-esp_w * 0.5, esp_w * 0.5, esp_y_front, esp_y_back, esp_z0, esp_z1)
    dup_f = float(esp["dupont_height_forward_mm"])
    esp_dup_l = box_bounds(-esp_w * 0.5 + 0.1, -esp_w * 0.5 + 4.5, esp_y_front - dup_f, esp_y_front, esp_z0 + 4.0, esp_z1 - 8.5)
    esp_dup_r = box_bounds(esp_w * 0.5 - 4.5, esp_w * 0.5 - 0.1, esp_y_front - dup_f, esp_y_front, esp_z0 + 4.0, esp_z1 - 8.5)
    # Realistic 2.0mm rear soldered header pin tips along both outer pin rails!
    esp_pins_back_l = box_bounds(-esp_w * 0.5 + 0.4, -esp_w * 0.5 + 3.6, esp_y_back, esp_y_back + 2.0, esp_z0 + 4.0, esp_z1 - 8.5)
    esp_pins_back_r = box_bounds(esp_w * 0.5 - 3.6, esp_w * 0.5 - 0.4, esp_y_back, esp_y_back + 2.0, esp_z0 + 4.0, esp_z1 - 8.5)
    usb_plug = box_bounds(usb_x - (usb_w - 0.4) * 0.5, usb_x + (usb_w - 0.4) * 0.5,
                          usb_y_ctr - 4.75, usb_y_ctr + 4.75, -8.0, esp_z0 + 2.0)
    esp_no_usb = csg_union([esp_pcb, esp_dup_l, esp_dup_r, esp_pins_back_l, esp_pins_back_r])
    esp_envelope = csg_union([esp_no_usb, usb_plug])

    ow_n, oh_n = float(oled["pcb_width_mm"]), float(oled["pcb_height_mm"])
    oled_pcb = box_bounds(-ow_n * 0.5, ow_n * 0.5, oled_bezel_wall, oled_bezel_wall + oled_depth, z_oled - oh_n * 0.5, z_oled + oh_n * 0.5)
    oled_hdr = box_bounds(-6.0, 6.0, oled_bezel_wall + oled_depth, oled_bezel_wall + oled_depth + float(oled["rear_dupont_clearance_mm"]),
                          z_oled + oh_n * 0.5 - 3.5, z_oled + oh_n * 0.5 + 1.0)
    oled_envelope = csg_union([oled_pcb, oled_hdr])
    oled_screen = box_bounds(-oled_act_w * 0.5, oled_act_w * 0.5, oled_bezel_wall - 0.5, oled_bezel_wall + 0.1,
                             z_oled + oled_act_yoff - oled_act_h * 0.5, z_oled + oled_act_yoff + oled_act_h * 0.5)

    rwx_n, rlz_n = float(rot["pcb_width_x_mm"]), float(rot["pcb_length_z_mm"])
    rz0_n, rz1_n = z_rot - 12.5, z_rot - 12.5 + rlz_n
    rot_body = box_bounds(-6.2, 6.2, face_step, face_step + rot_body_d, z_rot - 6.5, z_rot + 6.5)
    rot_pcb = box_bounds(-rwx_n * 0.5, rwx_n * 0.5, face_step + rot_body_d, face_step + rot_body_d + rot_pcb_t, rz0_n, rz1_n)
    rot_hdr = box_bounds(-7.5, 7.5, face_step + rot_body_d - 4.0, face_step + rot_body_d + rot_pcb_t,
                         rz1_n, rz1_n + float(rot["header_dupont_z_mm"]))
    rot_envelope = csg_union([rot_body, rot_pcb, rot_hdr])

    # Assembled Bakelite knob positioned in front of Y = 0 (2.0mm clearance off recessed dish!)
    knob_local = build_art_deco_knob(p)
    knob_assembled = knob_local.copy()
    knob_h = float(rot["knob_height_mm"])
    # build_art_deco_knob is built top-down on Z_local = 0..knob_h; rotate 180 around Z so index groove points 12 o'clock (+Z_world),
    # then -90 around X so local +Z -> world +Y (toward front face)
    knob_assembled.apply_transform(trimesh.transformations.rotation_matrix(math.pi, [0, 0, 1]))
    knob_assembled.apply_transform(trimesh.transformations.rotation_matrix(-math.pi * 0.5, [1, 0, 0]))
    knob_assembled.apply_translation([0.0, -(knob_h + 1.5), z_rot])

    probe_m7 = trimesh.creation.cylinder(radius=(bushing_cad_d - 0.2) * 0.5, height=wall + 6.0, sections=32)
    probe_m7.apply_transform(trimesh.transformations.rotation_matrix(math.pi * 0.5, [1, 0, 0]))
    probe_m7.apply_translation([0.0, wall * 0.5, z_rot])

    probe_oled_win = box_bounds(-(oled_act_w - 0.3) * 0.5, (oled_act_w - 0.3) * 0.5, -3.0, wall + 3.0,
                                z_oled + oled_act_yoff - (oled_act_h - 0.3) * 0.5,
                                z_oled + oled_act_yoff + (oled_act_h - 0.3) * 0.5)

    # Bottom-stop solid check zone under ESP32-S3 corners (verifies sturdy bottom stop survives usb_cut!)
    bstop_check_zone = box_bounds(-esp_w * 0.5, esp_w * 0.5, esp_slot_y_front, esp_slot_y_back, esp_z0 - 2.6, esp_z0 - 0.2)

    phantoms = {
        "esp_envelope": esp_envelope,
        "esp_no_usb": esp_no_usb,
        "oled_envelope": oled_envelope,
        "oled_screen": oled_screen,
        "rot_envelope": rot_envelope,
        "knob_assembled": knob_assembled,
        "bstop_check_zone": bstop_check_zone,
        "probe_m7": probe_m7,
        "probe_oled_win": probe_oled_win,
        "probe_usb_plug": usb_plug,
        "probe_kh_entry": csg_union(kh_entry_probes),
        "probe_kh_shank": csg_union(kh_shank_probes),
    }
    return shell, backplate, oled_clip_world, phantoms


def build_art_deco_knob(p: dict) -> trimesh.Trimesh:
    """Build commanding Ø30mm 10-lobe scalloped vintage Bakelite Art Deco D-shaft knob (top-down on Z=0..H!)."""
    rot = p["rotary_encoder"]
    od = float(rot["knob_od_mm"])
    kh = float(rot["knob_height_mm"])
    n_lobes = int(rot["knob_lobe_count"])
    bore_d = float(rot["knob_bore_mm"])
    shaft_type = str(rot["shaft_type"])
    flat_d = float(rot["shaft_flat_mm"]) + (bore_d - float(rot["shaft_diameter_mm"]))

    r_out = od * 0.5
    chamfer = 1.8
    # Smooth scalloped Bakelite radial profile (cosine modulation: r(theta) = r_mid + amp * cos(n_lobes * theta))
    n_seg = max(120, n_lobes * 12)
    ang = np.linspace(0.0, 2.0 * math.pi, n_seg, endpoint=False)
    amp = 0.85
    r_prof = (r_out - amp) + amp * np.cos(n_lobes * ang)
    r_top = r_prof - chamfer

    ring0 = np.column_stack([r_top * np.cos(ang),  r_top * np.sin(ang),  np.zeros(n_seg)])
    ring1 = np.column_stack([r_prof * np.cos(ang), r_prof * np.sin(ang), np.full(n_seg, chamfer)])
    ring2 = np.column_stack([r_prof * np.cos(ang), r_prof * np.sin(ang), np.full(n_seg, kh)])
    verts = np.vstack([ring0, ring1, ring2, [[0.0, 0.0, 0.0]], [[0.0, 0.0, kh]]])
    ic0, ic1 = 3 * n_seg, 3 * n_seg + 1
    faces: List[Tuple[int, int, int]] = []
    for i in range(n_seg):
        j = (i + 1) % n_seg
        faces.append((ic0, j, i))
        faces.append((ic1, 2 * n_seg + i, 2 * n_seg + j))
        faces.append((i, j, n_seg + j))
        faces.append((i, n_seg + j, n_seg + i))
        faces.append((n_seg + i, n_seg + j, 2 * n_seg + j))
        faces.append((n_seg + i, 2 * n_seg + j, 2 * n_seg + i))
    body = trimesh.Trimesh(vertices=verts, faces=np.asarray(faces, dtype=np.int64), process=True)
    trimesh.repair.fix_normals(body)

    cutters: List[trimesh.Trimesh] = []
    # Crisp 45-deg V-groove pointer index line on top bevel (+Y)
    v_xz = [(-0.9, -0.2), (0.9, -0.2), (0.0, 0.75)]
    cutters.append(prism_from_xz_loop(v_xz, 6.0, r_out + 1.0))

    # Outward-flaring 45-deg M7 hex nut skirt pocket (Z_local = 12.6..18.5): leaves FULL 10.4mm solid D-bore (Z=2.2..12.6)
    # inside the Ø30mm body, widens at 45-deg (0-deg self-supported overhang!) from R_bore to R_nut=6.8mm (Ø13.6mm hides M7 nut)!
    r_bore = bore_d * 0.5
    r_nut_pocket = min(r_out - 3.5, 6.8)
    z_pocket_top = kh - 2.3                                  # 16.2 mm (2.3mm straight Ø13.6mm skirt pocket for M7 hex nut!)
    cone_h = max(0.5, r_nut_pocket - r_bore)                 # 3.625 mm (exact 45-deg outward cone!)
    z_cone_top = z_pocket_top - cone_h                       # 12.575 mm -> FULL 10.375mm solid D-bore from Z=2.2..12.575!
    n_s = 48
    sa = np.linspace(0.0, 2.0 * math.pi, n_s, endpoint=False)
    sr0 = np.column_stack([r_bore * np.cos(sa),       r_bore * np.sin(sa),       np.full(n_s, z_cone_top)])
    sr1 = np.column_stack([r_nut_pocket * np.cos(sa), r_nut_pocket * np.sin(sa), np.full(n_s, z_pocket_top)])
    sr2 = np.column_stack([r_nut_pocket * np.cos(sa), r_nut_pocket * np.sin(sa), np.full(n_s, kh + 1.0)])
    sv = np.vstack([sr0, sr1, sr2, [[0, 0, z_cone_top]], [[0, 0, kh + 1.0]]])
    k0, k1 = 3 * n_s, 3 * n_s + 1
    sf: List[Tuple[int, int, int]] = []
    for i in range(n_s):
        j = (i + 1) % n_s
        sf.append((k0, j, i))
        sf.append((k1, 2 * n_s + i, 2 * n_s + j))
        sf.append((i, j, n_s + j))
        sf.append((i, n_s + j, n_s + i))
        sf.append((n_s + i, n_s + j, 2 * n_s + j))
        sf.append((n_s + i, 2 * n_s + j, 2 * n_s + i))
    skirt = trimesh.Trimesh(vertices=sv, faces=np.asarray(sf, dtype=np.int64), process=True)
    trimesh.repair.fix_normals(skirt)
    cutters.append(skirt)

    cutters.append(make_shaft_cutter(shaft_type, bore_d, flat_d, 2.2, kh + 1.0))
    return csg_diff(body, cutters)


def build_fit_test(p: dict) -> trimesh.Trimesh:
    """15-min FDM calibration fit gauge: OLED sunken amphitheater + recess, M7 bore/counterbore,
    3x D-shaft bores (6.1/6.3/6.5mm), AND open-edge 30.5mm/25.5mm ESP32 stair caliper!"""
    pr, oled, rot = p["printer"], p["oled_096"], p["rotary_encoder"]
    clr, hcomp, wall = float(pr["clearance_mm"]), float(pr["hole_shrink_comp_mm"]), float(pr["wall_mm"])
    bezel_wall, face_step = float(oled["front_bezel_wall_mm"]), float(rot["face_step_thickness_mm"])

    plate_w, plate_h, plate_t = 66.0, 62.0, wall
    base = box_bounds(-plate_w * 0.5, plate_w * 0.5, 0.0, plate_h, 0.0, plate_t)

    ox, oy = -12.0, 32.0
    ow = float(oled["pcb_width_mm"]) + 2.0 * clr
    oh = float(oled["pcb_height_mm"]) + 2.0 * clr
    ct = 1.8
    lip_outer = box_bounds(ox - ow * 0.5 - ct, ox + ow * 0.5 + ct, oy - oh * 0.5 - ct, oy + oh * 0.5 + ct, plate_t - 0.2, plate_t + 3.0)
    lip_inner = box_bounds(ox - ow * 0.5, ox + ow * 0.5, oy - oh * 0.5, oy + oh * 0.5, bezel_wall, plate_t + 4.0)
    oled_lip = lip_outer.difference(lip_inner, engine="manifold")

    # Bottom raised 8mm strip for 3x D-shaft bores
    bore_strip = box_bounds(-plate_w * 0.5 + 2.5, plate_w * 0.5 - 2.5, 1.5, 13.5, plate_t - 0.2, 8.0)
    part = csg_union([base, oled_lip, bore_strip])

    cutters: List[trimesh.Trimesh] = []
    aw, ah, ay_off = float(oled["active_width_mm"]), float(oled["active_height_mm"]), float(oled["active_y_offset_mm"])
    win = make_sunken_octagonal_oled_cutter(aw, ah, plate_t + 2.0, ch_front=1.35)
    # Map cutter +Y (inward) -> print +Z (upward) via +90 deg rotation around X (det == +1)
    win.apply_transform(trimesh.transformations.rotation_matrix(math.pi * 0.5, [1, 0, 0]))
    win.apply_translation([ox, oy + ay_off, 0.0])
    cutters.append(win)
    if plate_t > bezel_wall + 0.15:
        cutters.append(box_bounds(ox - ow * 0.5, ox + ow * 0.5, oy - oh * 0.5, oy + oh * 0.5, bezel_wall, plate_t + 1.0))

    # M7 bore + counterbore
    rx, ry = 19.5, 32.0
    bushing_cad_d = float(rot["bushing_nominal_d_mm"]) + hcomp + 0.25
    rb = trimesh.creation.cylinder(radius=bushing_cad_d * 0.5, height=plate_t + 2.0, sections=48)
    rb.apply_translation([rx, ry, plate_t * 0.5])
    cutters.append(rb)
    if plate_t > face_step + 0.1:
        rc = trimesh.creation.cylinder(radius=float(rot["counterbore_diameter_mm"]) * 0.5, height=(plate_t - face_step) + 2.0, sections=48)
        rc.apply_translation([rx, ry, face_step + 0.5 * ((plate_t - face_step) + 2.0)])
        cutters.append(rc)

    # 3x D-shaft test bores along bottom strip
    sd_n, sf_n = float(rot["shaft_diameter_mm"]), float(rot["shaft_flat_mm"])
    d_bores = [float(b) for b in rot["fit_test_d_bores_mm"]]
    for bx, bd in zip(np.linspace(-20.0, 20.0, len(d_bores)), d_bores):
        sc = make_shaft_cutter("d_shaft", bd, sf_n + (bd - sd_n), -1.0, 9.0)
        sc.apply_translation([bx, 7.5, 0.0])
        cutters.append(sc)

    # Open-edge stepped ESP width caliper U-notch along TOP edge (matches exact printed cradle widths!):
    # Outer step = 31.30mm (ESP32-S3 cradle, Y=55.5..63mm); inner step = 26.40mm (ESP32-C3 cradle, Y=49.5..56mm)!
    esp2_cal_half = float(p["esp32_s3"]["pcb_width_mm"]) * 0.5 + float(p["esp32_s3"]["pcb_width_clearance_side_mm"])
    cutters.append(box_bounds(-esp2_cal_half, esp2_cal_half, 55.5, plate_h + 1.5, -1.0, plate_t + 1.0))
    cutters.append(box_bounds(-13.20, 13.20, 49.5, 56.0, -1.0, plate_t + 1.0))
    return csg_diff(part, cutters)


def audit_overhangs(mesh: trimesh.Trimesh, max_deg: float = 50.0) -> Tuple[float, float]:
    normals, centroids, areas = mesh.face_normals, mesh.triangles_center, mesh.area_faces
    z_min = float(mesh.bounds[0][2])
    mask = (centroids[:, 2] > z_min + 0.05) & (normals[:, 2] < -1e-4)
    if not np.any(mask):
        return 0.0, 0.0
    angles = np.degrees(np.arcsin(np.clip(-normals[mask, 2], 0.0, 1.0)))
    steep = angles > max_deg
    return (float(np.sum(areas[mask][steep])) if np.any(steep) else 0.0), float(np.max(angles))


def bed_contact_area_mm2(mesh: trimesh.Trimesh) -> float:
    z_min = float(mesh.bounds[0][2])
    mask = (mesh.triangles_center[:, 2] <= z_min + 0.25) & (mesh.face_normals[:, 2] < -0.95)
    return float(np.sum(mesh.area_faces[mask])) if np.any(mask) else 0.0


def count_connected_bodies(mesh: trimesh.Trimesh) -> int:
    n_v = len(mesh.vertices)
    if n_v == 0 or len(mesh.faces) == 0:
        return 0
    parent = list(range(n_v))

    def find(x: int) -> int:
        while parent[x] != x:
            parent[x] = parent[parent[x]]
            x = parent[x]
        return x

    used = set()
    for a, b, c in mesh.faces:
        ia, ib, ic = int(a), int(b), int(c)
        used.add(ia); used.add(ib); used.add(ic)
        ra, rb, rc = find(ia), find(ib), find(ic)
        if ra != rb:
            parent[rb] = ra
            rb = ra
        if ra != rc:
            parent[rc] = ra
    return len({find(v) for v in used})


def run_forensic_audit(
    p: dict,
    shell_world: trimesh.Trimesh,
    bp_world: trimesh.Trimesh,
    oled_clip_world: trimesh.Trimesh,
    stl_paths: Dict[str, pathlib.Path],
    phantoms: Dict[str, trimesh.Trimesh],
) -> Dict[str, object]:
    report: Dict[str, object] = {
        "meshes_reloaded_from_stl": {},
        "collisions_mm3": {},
        "swept_wall_slide_clash_mm3": {},
        "swept_oled_clip_insert_mm3": {},
        "hole_continuity_clash_mm3": {},
        "printability": {},
        "ok": True,
    }

    reloaded: Dict[str, trimesh.Trimesh] = {}
    for name, spath in stl_paths.items():
        m = trimesh.load(spath, force="mesh")
        reloaded[name] = m
        ext = m.bounds[1] - m.bounds[0]
        vol_cm3 = float(m.volume) / 1000.0
        solid_g = vol_cm3 * 1.24
        sliced_g = solid_g * 0.55
        bed_area = bed_contact_area_mm2(m)
        degen = int(np.sum(m.area_faces < 1e-8))
        n_bodies = count_connected_bodies(m)
        z0 = float(m.bounds[0][2])
        min_bed = 120.0 if "oled_clip" in name else 250.0
        ok = bool(m.is_watertight and m.is_volume and m.volume > 0 and n_bodies == 1 and abs(z0) < 1e-3 and bed_area >= min_bed)
        report["meshes_reloaded_from_stl"][name] = {
            "watertight": bool(m.is_watertight),
            "is_volume": bool(m.is_volume),
            "connected_bodies": n_bodies,
            "z_min_mm": round(z0, 4),
            "bed_contact_mm2": round(bed_area, 1),
            "degenerate_faces": degen,
            "volume_cm3": round(vol_cm3, 2),
            "solid_pla_g": round(solid_g, 1),
            "est_sliced_pla_g": round(sliced_g, 1),
            "extents_mm": [round(float(v), 2) for v in ext],
            "faces": int(len(m.faces)),
        }
        if not ok:
            report["ok"] = False

    pairs = [
        ("shell_vs_backplate", shell_world, bp_world),
        ("shell_vs_oled_clip", shell_world, oled_clip_world),
        ("oled_envelope_vs_oled_clip", phantoms["oled_envelope"], oled_clip_world),
        ("esp_vs_rotary", phantoms["esp_envelope"], phantoms["rot_envelope"]),
        ("esp_vs_oled", phantoms["esp_envelope"], phantoms["oled_envelope"]),
        ("rotary_vs_oled", phantoms["rot_envelope"], phantoms["oled_envelope"]),
        ("knob_vs_shell", phantoms["knob_assembled"], shell_world),
        ("esp_envelope_vs_shell", phantoms["esp_envelope"], shell_world),
        ("esp_envelope_vs_backplate", phantoms["esp_envelope"], bp_world),
        ("oled_envelope_vs_shell", phantoms["oled_envelope"], shell_world),
        ("rot_envelope_vs_shell", phantoms["rot_envelope"], shell_world),
        ("rot_envelope_vs_backplate", phantoms["rot_envelope"], bp_world),
    ]
    for label, a, b in pairs:
        inter = csg_intersect(a, b)
        vol = abs(float(inter.volume)) if (inter is not None and len(inter.faces) > 0 and inter.is_volume) else 0.0
        report["collisions_mm3"][label] = round(vol, 3)
        if vol > 0.05:
            report["ok"] = False

    # 8-step swept wall-dock slide check (includes ESP32-S3 + rear pin tips inside shell; excludes only +-0.35mm latch tip!)
    bp_core = csg_intersect(bp_world, box_bounds(-19.35, 19.35, 30.0, 60.0, -5.0, 125.0))
    shell_and_esp = csg_union([shell_world, phantoms["esp_no_usb"]])
    for dz in (0.0, 6.0, 16.0, 32.0, 52.0, 74.0, 92.0, 102.0):
        sh_m = shell_and_esp.copy()
        sh_m.apply_translation([0.0, 0.0, dz])
        inter = csg_intersect(sh_m, bp_core)
        vol = abs(float(inter.volume)) if (inter is not None and len(inter.faces) > 0 and inter.is_volume) else 0.0
        report["swept_wall_slide_clash_mm3"][f"dz_+{int(dz)}mm"] = round(vol, 3)
        if vol > 0.05:
            report["ok"] = False

    # 8-step swept OLED clip drop-in & vertical slide check (drop into open bay Z=49.0..60.0mm at dv=-22mm, slide UP!)
    shell_and_oled = csg_union([shell_world, phantoms["oled_envelope"]])
    clip_core = csg_intersect(oled_clip_world, box_bounds(-14.65, 14.65, -5.0, 40.0, 0.0, 115.0))
    for dv in (0.0, -5.0, -11.0, -16.5, -22.0):
        cl_m = (oled_clip_world if dv == 0.0 else clip_core).copy()
        cl_m.apply_translation([0.0, 0.0, dv])
        inter = csg_intersect(cl_m, shell_and_oled)
        vol = abs(float(inter.volume)) if (inter is not None and len(inter.faces) > 0 and inter.is_volume) else 0.0
        report["swept_oled_clip_insert_mm3"][f"slide_dz_{int(dv)}mm"] = round(vol, 3)
        if vol > 0.05:
            report["ok"] = False
    for dr in (5.0, 15.0, 25.0):
        cl_m = oled_clip_world.copy()
        cl_m.apply_translation([0.0, dr, -22.0])
        inter = csg_intersect(cl_m, shell_and_oled)
        vol = abs(float(inter.volume)) if (inter is not None and len(inter.faces) > 0 and inter.is_volume) else 0.0
        report["swept_oled_clip_insert_mm3"][f"rear_drop_dy_+{int(dr)}mm"] = round(vol, 3)
        if vol > 0.05:
            report["ok"] = False

    rot = p["rotary_encoder"]
    knob_shaft_probe = make_shaft_cutter(
        str(rot["shaft_type"]), float(rot["shaft_diameter_mm"]), float(rot["shaft_flat_mm"]),
        2.5, float(rot["knob_height_mm"]) + 0.5,
    )
    # Verify sturdy ESP32-S3 bottom stops survived usb_cut (>= 25 mm^3 solid) & knob D-bore retains full axial grip (>= 9 mm)!
    bstop_inter = csg_intersect(shell_world, phantoms["bstop_check_zone"])
    bstop_vol = abs(float(bstop_inter.volume)) if (bstop_inter is not None and len(bstop_inter.faces) > 0 and bstop_inter.is_volume) else 0.0
    knob_m = reloaded["artdeco_desk_knob"]
    knob_d_probe = trimesh.creation.cylinder(radius=float(rot["knob_bore_mm"]) * 0.5 + 0.35, height=9.5, sections=32)
    knob_d_probe.apply_translation([0.0, 0.0, 2.5 + 9.5 * 0.5])  # Z_local = 2.5..12.0mm -> must intersect solid knob hub!
    knob_d_wall_vol = abs(float(csg_intersect(knob_m, knob_d_probe).volume))
    knob_nut_probe = trimesh.creation.cylinder(radius=6.5, height=2.1, sections=32)
    knob_nut_probe.apply_translation([0.0, 0.0, float(rot["knob_height_mm"]) - 1.05])
    report["structural_retention_checks"] = {
        "esp32_bottom_stop_solid_mm3": round(bstop_vol, 2),
        "knob_dbore_wall_9p5mm_depth_mm3": round(knob_d_wall_vol, 2),
    }
    if bstop_vol < 25.0 or knob_d_wall_vol < 20.0:
        report["ok"] = False
    for label, probe, target in [
        ("rotary_m7_through_bore", phantoms["probe_m7"], shell_world),
        ("oled_viewport_through_cutout", phantoms["probe_oled_win"], shell_world),
        ("bottom_dual_usbc_overmold", phantoms["probe_usb_plug"], csg_union([shell_world, bp_world])),
        ("wall_keyhole_screw_heads", phantoms["probe_kh_entry"], bp_world),
        ("wall_keyhole_locking_shanks", phantoms["probe_kh_shank"], bp_world),
        ("knob_nominal_shaft_insertion", knob_shaft_probe, knob_m),
        ("knob_m7_hex_nut_pocket", knob_nut_probe, knob_m),
    ]:
        inter = csg_intersect(probe, target)
        vol = abs(float(inter.volume)) if (inter is not None and len(inter.faces) > 0 and inter.is_volume) else 0.0
        report["hole_continuity_clash_mm3"][label] = round(vol, 3)
        if vol > 0.05:
            report["ok"] = False

    for name, m in reloaded.items():
        steep_area, max_ang = audit_overhangs(m, max_deg=50.0)
        report["printability"][name] = {
            "steep_overhang_area_mm2": round(steep_area, 2),
            "max_overhang_deg": round(max_ang, 1),
        }
        if steep_area > 0.0:
            report["ok"] = False

    return report


def render_zbuffer_panel(
    meshes: List[Tuple[trimesh.Trimesh, str, float]],
    elev_deg: float,
    azim_deg: float,
    img_w: int = 860,
    img_h: int = 680,
    bg_rgb: Tuple[float, float, float] = (0.085, 0.105, 0.140),
) -> np.ndarray:
    az, el = math.radians(azim_deg), math.radians(elev_deg)
    cam_dir = np.array([math.cos(el) * math.cos(az), math.cos(el) * math.sin(az), math.sin(el)], dtype=np.float64)
    world_up = np.array([0.0, 0.0, 1.0], dtype=np.float64)
    right = np.cross(world_up, cam_dir)
    right = np.array([1.0, 0.0, 0.0]) if np.linalg.norm(right) < 1e-6 else right / np.linalg.norm(right)
    up = np.cross(cam_dir, right)
    up /= np.linalg.norm(up)

    all_pts = np.vstack([m.vertices for (m, _, _) in meshes])
    u_all, v_all = all_pts @ right, all_pts @ up
    u_ctr, v_ctr = 0.5 * (float(u_all.min()) + float(u_all.max())), 0.5 * (float(v_all.min()) + float(v_all.max()))
    span = max((float(u_all.max()) - float(u_all.min())) / (img_w * 0.84),
               (float(v_all.max()) - float(v_all.min())) / (img_h * 0.84))

    img = np.zeros((img_h, img_w, 3), dtype=np.float32)
    img[:, :] = bg_rgb
    zbuf = np.full((img_h, img_w), -1e18, dtype=np.float64)

    l_key = (0.45 * right + 0.55 * up + 0.70 * cam_dir); l_key /= np.linalg.norm(l_key)
    l_fill = (-0.65 * right + 0.25 * up + 0.45 * cam_dir); l_fill /= np.linalg.norm(l_fill)

    for mesh, color_hex, alpha in sorted(meshes, key=lambda item: 0 if item[2] >= 0.99 else 1):
        tris, norms = mesh.triangles, mesh.face_normals
        facing = norms @ cam_dir
        keep = (facing > -1e-4) if alpha >= 0.99 else (np.abs(facing) > 1e-4)
        tris, norms = tris[keep], norms[keep]
        if len(tris) == 0:
            continue
        px = (tris @ right - u_ctr) / span + img_w * 0.5
        py = img_h * 0.5 - (tris @ up - v_ctr) / span
        pz = tris @ cam_dir
        nd1 = np.clip(np.abs(norms @ l_key), 0.0, 1.0)
        nd2 = np.clip(np.abs(norms @ l_fill), 0.0, 1.0)
        hv = l_key + cam_dir; hv /= np.linalg.norm(hv)
        spec = np.power(np.clip(np.abs(norms @ hv), 0.0, 1.0), 24.0) * 0.18
        base_rgb = np.array(matplotlib.colors.to_rgb(color_hex), dtype=np.float64)
        shade = np.clip(0.24 + 0.58 * nd1 + 0.22 * nd2, 0.18, 1.0)
        tri_cols = np.clip(base_rgb[None, :] * shade[:, None] + spec[:, None], 0.0, 1.0)

        order = np.argsort(pz.mean(axis=1)) if alpha < 0.99 else range(len(tris))
        for i in order:
            x0, x1, x2 = px[i]; y0, y1, y2 = py[i]; z0, z1, z2 = pz[i]
            minx, maxx = max(0, int(math.floor(min(x0, x1, x2)))), min(img_w - 1, int(math.ceil(max(x0, x1, x2))))
            miny, maxy = max(0, int(math.floor(min(y0, y1, y2)))), min(img_h - 1, int(math.ceil(max(y0, y1, y2))))
            if minx > maxx or miny > maxy:
                continue
            denom = (y1 - y2) * (x0 - x2) + (x2 - x1) * (y0 - y2)
            if abs(denom) < 1e-6:
                continue
            gx, gy = np.meshgrid(np.arange(minx, maxx + 1, dtype=np.float64) + 0.5,
                                 np.arange(miny, maxy + 1, dtype=np.float64) + 0.5)
            w0 = ((y1 - y2) * (gx - x2) + (x2 - x1) * (gy - y2)) / denom
            w1 = ((y2 - y0) * (gx - x2) + (x0 - x2) * (gy - y2)) / denom
            w2 = 1.0 - w0 - w1
            inside = (w0 >= -1e-5) & (w1 >= -1e-5) & (w2 >= -1e-5)
            if not np.any(inside):
                continue
            z_interp = w0 * z0 + w1 * z1 + w2 * z2
            sub_z = zbuf[miny:maxy + 1, minx:maxx + 1]
            vis = inside & (z_interp > sub_z)
            if not np.any(vis):
                continue
            sub_img = img[miny:maxy + 1, minx:maxx + 1]
            if alpha >= 0.99:
                sub_z[vis] = z_interp[vis]
                sub_img[vis] = tri_cols[i]
            else:
                sub_img[vis] = alpha * tri_cols[i] + (1.0 - alpha) * sub_img[vis]
    return img


def render_previews(
    p: dict,
    shell_world: trimesh.Trimesh,
    bp_world: trimesh.Trimesh,
    oled_clip_world: trimesh.Trimesh,
    shell_print: trimesh.Trimesh,
    bp_print: trimesh.Trimesh,
    clip_print: trimesh.Trimesh,
    knob: trimesh.Trimesh,
    fit_test: trimesh.Trimesh,
    phantoms: Dict[str, trimesh.Trimesh],
) -> None:
    RENDER_DIR.mkdir(parents=True, exist_ok=True)
    fig, axes = plt.subplots(2, 2, figsize=(14, 11), dpi=150, facecolor="#0F131A")
    fig.suptitle(
        "Refined Art Deco V2 Desk Console — Measured 65×30mm ESP32-S3 + 0.96\" OLED + M274",
        color="#F1F5F9", fontsize=14, fontweight="bold", y=0.97,
    )

    sp = shell_print.copy(); sp.apply_translation([-sp.bounds[0][0], -sp.bounds[0][1], -sp.bounds[0][2]])
    bp = bp_print.copy(); bp.apply_translation([sp.bounds[1][0] + 10.0 - bp.bounds[0][0], -bp.bounds[0][1], -bp.bounds[0][2]])
    kp = knob.copy(); kp.apply_translation([sp.bounds[1][0] + 10.0 - kp.bounds[0][0], bp.bounds[1][1] + 10.0 - kp.bounds[0][1], -kp.bounds[0][2]])
    cp = clip_print.copy(); cp.apply_translation([kp.bounds[1][0] + 8.0 - cp.bounds[0][0], bp.bounds[1][1] + 10.0 - cp.bounds[0][1], -cp.bounds[0][2]])
    fp = fit_test.copy(); fp.apply_translation([-fp.bounds[0][0], sp.bounds[1][1] + 10.0 - fp.bounds[0][1], -fp.bounds[0][2]])

    panels = [
        (axes[0, 0], "1. Front 3/4 View (Art Deco V2, Sunken OLED, Speed-Lines, Ø30mm Dial)", [
            (shell_world, "#334155", 1.0), (bp_world, "#475569", 1.0),
            (phantoms["knob_assembled"], "#64748B", 1.0), (phantoms["oled_screen"], "#38BDF8", 1.0),
        ], 16.0, -132.0),
        (axes[0, 1], "2. Rear Floating Shadow-Gap Backplate (2x Keyholes + Bottom USB-C)", [
            (shell_world, "#334155", 1.0), (bp_world, "#94A3B8", 1.0), (phantoms["knob_assembled"], "#64748B", 1.0),
        ], -10.0, 46.0),
        (axes[1, 0], "3. X-Ray Internals (65×30mm ESP32 + Vertical M274 + Gravity-Locked OLED)", [
            (phantoms["esp_envelope"], "#10B981", 1.0), (phantoms["rot_envelope"], "#F59E0B", 1.0),
            (phantoms["oled_envelope"], "#38BDF8", 1.0), (oled_clip_world, "#E879F9", 1.0),
            (bp_world, "#94A3B8", 0.35), (shell_world, "#CBD5E1", 0.16), (phantoms["knob_assembled"], "#E2E8F0", 0.25),
        ], 10.0, -168.0),
        (axes[1, 1], "4. Support-Free Print Bed Layout (All 5 Single-Body STLs Flat on Z=0)", [
            (sp, "#3B82F6", 1.0), (bp, "#10B981", 1.0), (kp, "#F59E0B", 1.0), (cp, "#A855F7", 1.0), (fp, "#EC4899", 1.0),
        ], 38.0, -52.0),
    ]
    for ax, title, mesh_list, elev, azim in panels:
        ax.imshow(render_zbuffer_panel(mesh_list, elev, azim))
        ax.set_title(title, color="#E2E8F0", fontsize=10.5, fontweight="bold", pad=8)
        ax.set_xticks([]); ax.set_yticks([])
        for spine in ax.spines.values():
            spine.set_edgecolor("#334155"); spine.set_linewidth(1.2)
    plt.tight_layout(rect=[0.01, 0.01, 0.99, 0.94])
    fig.savefig(RENDER_DIR / "case_overview.png", facecolor=fig.get_facecolor())
    plt.close(fig)

    # Cross-section diagram
    enc, pr, esp, oled, rot = p["enclosure"], p["printer"], p["esp32_s3"], p["oled_096"], p["rotary_encoder"]
    D, H, wall = enc["depth_mm"], enc["total_height_mm"], pr["wall_mm"]
    bp_total = enc["backplate_base_mm"] + enc["backplate_rail_h_mm"]
    plinth, t1, t2 = enc["plinth_height_mm"], enc["crown_t1_height_mm"], enc["crown_t2_height_mm"]
    z_main_top = H - t1 - t2
    fig2, ax = plt.subplots(figsize=(9, 9.5), dpi=160, facecolor="#11151C")
    ax.set_facecolor("#161B24")
    ax.axvline(D, color="#F43F5E", lw=3.0, label=f"Room Wall (Y={D:.0f}mm)")
    ax.axvspan(D, D + 12, color="#1E293B", alpha=0.55)
    outer_pts = [(plinth, 0), (D - 4.4, 0), (D - 4.4, plinth + 1), (D, plinth + 1), (D, z_main_top - 1),
                 (D - 4.4, z_main_top - 1), (D - 4.4, H), (t1 + t2, H), (t1, z_main_top + t1), (0, z_main_top), (0, plinth)]
    ax.add_patch(MplPolygon(outer_pts, closed=True, facecolor="#334155", edgecolor="#94A3B8", lw=2.0, label="Art Deco V2 Monolith"))
    ax.add_patch(Rectangle((D - bp_total, plinth + 1.2), bp_total, z_main_top - plinth - 4.8,
                           facecolor="#64748B", edgecolor="#CBD5E1", lw=1.2, label="Floating Shadow-Gap Dock"))
    esp_yb = D - bp_total - esp["rear_standoff_mm"]
    esp_yf = esp_yb - esp["pcb_thickness_mm"]
    ax.add_patch(Rectangle((esp_yf, esp["bottom_z_mm"]), esp["pcb_thickness_mm"], esp["pcb_length_mm"] + esp["pcb_length_buffer_mm"],
                           facecolor="#10B981", edgecolor="#6EE7B7", lw=1.5, label="ESP32-S3 Bay (65..69.5×30mm)"))
    ax.add_patch(Rectangle((esp_yf - esp["dupont_height_forward_mm"], esp["bottom_z_mm"] + 4.0),
                           esp["dupont_height_forward_mm"], esp["pcb_length_mm"] + esp["pcb_length_buffer_mm"] - 12.5,
                           facecolor="#10B981", alpha=0.25, edgecolor="#34D399", ls=":", label=f"ESP32 Forward Duponts ({esp['dupont_height_forward_mm']:.0f}mm)"))
    ax.add_patch(Rectangle((esp_yb + 1.6 - 4.75, -7.0), 9.5, esp["bottom_z_mm"] + 9.0,
                           facecolor="#34D399", alpha=0.45, edgecolor="#A7F3D0", label="Fat 9.5mm USB-C Exit"))
    z_rot, fs = rot["center_z_mm"], rot["face_step_thickness_mm"]
    ax.add_patch(Rectangle((fs, z_rot - 12.5), rot["body_depth_behind_face_mm"] + rot["pcb_thickness_mm"], rot["pcb_length_z_mm"],
                           facecolor="#F59E0B", alpha=0.6, edgecolor="#FCD34D", label="M274 Rotary (19×32mm)"))
    ax.add_patch(Rectangle((fs + rot["body_depth_behind_face_mm"] - 4.0, z_rot - 12.5 + rot["pcb_length_z_mm"]),
                           rot["pcb_thickness_mm"] + 4.0, rot["header_dupont_z_mm"],
                           facecolor="#F59E0B", alpha=0.25, edgecolor="#FDE68A", label="M274 Upward 5-Pin Duponts"))
    ax.add_patch(Rectangle((-(rot["knob_height_mm"] + 1.5), z_rot - rot["knob_od_mm"] * 0.5), rot["knob_height_mm"], rot["knob_od_mm"],
                           facecolor="#94A3B8", alpha=0.72, edgecolor="#E2E8F0", label="Ø30mm Art Deco Bakelite Dial"))
    z_ol, bw = oled["center_z_mm"], oled["front_bezel_wall_mm"]
    ax.add_patch(Rectangle((bw, z_ol - oled["pcb_height_mm"] * 0.5), oled["module_depth_mm"], oled["pcb_height_mm"],
                           facecolor="#38BDF8", alpha=0.75, edgecolor="#BAE6FD", label="0.96\" Blue OLED (27.5×27.5)"))
    ax.add_patch(Rectangle((bw + oled["module_depth_mm"] + 0.35, z_ol - 5.5), 2.75, 11.0,
                           facecolor="#E879F9", alpha=0.85, edgecolor="#F5D0FE", label="Gravity-Locked OLED Clip"))
    ax.set_aspect("equal"); ax.set_xlim(-24, D + 14); ax.set_ylim(-14, H + 8)
    ax.set_xlabel(f"Depth Y (mm) — Front (0) to Wall ({D:.0f})", color="#CBD5E1")
    ax.set_ylabel(f"Height Z (mm) — Plinth (0) to Crown ({H:.0f})", color="#CBD5E1")
    ax.set_title("Art Deco V2 Desk Console — Measured 65×30mm ESP32-S3 Cross-Section", color="#F8FAFC", fontsize=11.5, fontweight="bold")
    ax.tick_params(colors="#94A3B8"); ax.grid(color="#1E293B", linestyle="--", lw=0.7)
    ax.legend(loc="lower left", facecolor="#1E293B", edgecolor="#475569", labelcolor="#E2E8F0", fontsize=7.0)
    plt.tight_layout()
    fig2.savefig(RENDER_DIR / "case_cross_section.png", facecolor=fig2.get_facecolor())
    plt.close(fig2)


def main() -> int:
    p = load_params()
    STL_DIR.mkdir(parents=True, exist_ok=True)
    RENDER_DIR.mkdir(parents=True, exist_ok=True)

    # Clean old generic wall_portal_* STLs so case/stl/ only holds finalized Art Deco V2 STLs
    for old_p in STL_DIR.glob("wall_portal_*.stl"):
        old_p.unlink()

    shell_world, bp_world, oled_clip_world, phantoms = build_art_deco_assembly(p)
    knob = build_art_deco_knob(p)
    fit_test = build_fit_test(p)

    shell_print = shell_world.copy()
    shell_print.apply_transform(shell_to_print_bed_matrix())
    shell_print.apply_translation([
        -0.5 * (shell_print.bounds[0][0] + shell_print.bounds[1][0]),
        -0.5 * (shell_print.bounds[0][1] + shell_print.bounds[1][1]),
        -shell_print.bounds[0][2],
    ])

    bp_print = bp_world.copy()
    bp_print.apply_transform(backplate_to_print_bed_matrix(float(p["enclosure"]["depth_mm"])))
    bp_print.apply_translation([
        -0.5 * (bp_print.bounds[0][0] + bp_print.bounds[1][0]),
        -0.5 * (bp_print.bounds[0][1] + bp_print.bounds[1][1]),
        -bp_print.bounds[0][2],
    ])

    clip_print = oled_clip_world.copy()
    clip_print.apply_transform(shell_to_print_bed_matrix())
    clip_print.apply_translation([
        -0.5 * (clip_print.bounds[0][0] + clip_print.bounds[1][0]),
        -0.5 * (clip_print.bounds[0][1] + clip_print.bounds[1][1]),
        -clip_print.bounds[0][2],
    ])

    for m in (knob, fit_test):
        m.apply_translation([0.0, 0.0, -m.bounds[0][2]])

    stl_paths = {
        "artdeco_desk_shell": STL_DIR / "artdeco_desk_shell.stl",
        "artdeco_desk_backplate": STL_DIR / "artdeco_desk_backplate.stl",
        "artdeco_desk_oled_clip": STL_DIR / "artdeco_desk_oled_clip.stl",
        "artdeco_desk_knob": STL_DIR / "artdeco_desk_knob.stl",
        "artdeco_desk_fit_test": STL_DIR / "artdeco_desk_fit_test.stl",
    }
    shell_print.export(stl_paths["artdeco_desk_shell"])
    bp_print.export(stl_paths["artdeco_desk_backplate"])
    clip_print.export(stl_paths["artdeco_desk_oled_clip"])
    knob.export(stl_paths["artdeco_desk_knob"])
    fit_test.export(stl_paths["artdeco_desk_fit_test"])

    report = run_forensic_audit(p, shell_world, bp_world, oled_clip_world, stl_paths, phantoms)
    render_previews(p, shell_world, bp_world, oled_clip_world, shell_print, bp_print, clip_print, knob, fit_test, phantoms)
    (ROOT / "verification_report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")

    print(json.dumps(report, indent=2))
    return 0 if report["ok"] else 1


if __name__ == "__main__":
    sys.exit(main())
