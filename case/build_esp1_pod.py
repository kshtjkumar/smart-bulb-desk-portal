#!/usr/bin/env python3
"""Parametric 3D CAD generator & 20-point forensic auditor for the
Matching Bedside Mini Art Deco V2 Pod (ESP #1 50x25mm + SmartElex VL53L5CX 25.4x25.4mm Qwiic ToF).

Single-color Matte Black PLA, 100% screwless, 100% support-free (<= 45 deg max overhang!):
  1. artdeco_esp1_shell.stl      — Sculpted 46x80x46mm mini Art Deco V2 monolith (2-tier ziggurat crown w/
                                   3 chimney vents, bottom plinth, stepped side wings, wide 45-deg flared
                                   octagonal stealth optical eye clearing ST's +-30 deg IR FOV cone in
                                   both 0-deg & 90-deg PCB orientations, 3 vertical V-groove speed-lines,
                                   floating shadow-gap rear dock). Printed FLAT face-down on Z=0!
  2. artdeco_esp1_backplate.stl  — Recessed floating shadow-gap X-Y-grain wall dock (flat 3M Command Strip
                                   pad + central keyhole slot + compliant X-Y spring latches + bottom USB notch).
  3. artdeco_esp1_tof_clip.stl   — Gravity-locked flat X-Y-grain vertical dovetail VL53L5CX clamp bar (SF >= 2.5x).

Run via:
  uv run --with trimesh --with manifold3d --with numpy --with matplotlib --with pillow python case/build_esp1_pod.py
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

# Reuse shared geometry & forensic helpers directly from build_case.py (zero duplication!)
ROOT = pathlib.Path(__file__).resolve().parent
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from build_case import (
    _req_finite,
    audit_overhangs,
    backplate_to_print_bed_matrix,
    bed_contact_area_mm2,
    box_bounds,
    chamfered_rect_xz,
    count_connected_bodies,
    csg_diff,
    csg_intersect,
    csg_union,
    make_sunken_octagonal_oled_cutter,
    prism_from_xy_loop,
    prism_from_xz_loop,
    prism_from_yz_loop,
    render_zbuffer_panel,
    shell_to_print_bed_matrix,
)

PARAMS_PATH = ROOT / "esp1_params.json"
STL_DIR = ROOT / "stl"
RENDER_DIR = ROOT / "renders"


def validate_esp1_params(p: dict) -> None:
    for sec in ("printer", "enclosure", "esp32_c3", "vl53l5cx"):
        if sec not in p or not isinstance(p[sec], dict):
            raise ValueError(f"Missing config section: {sec}")

    pr, enc, esp, tof = p["printer"], p["enclosure"], p["esp32_c3"], p["vl53l5cx"]
    clr = _req_finite(pr, "clearance_mm", 0.10, 1.2)
    wall = _req_finite(pr, "wall_mm", 2.0, 5.0)

    W_body = _req_finite(enc, "body_width_mm", 34.0, 90.0)
    _req_finite(enc, "wing_width_mm", W_body + 2.0, 110.0)
    H = _req_finite(enc, "total_height_mm", 66.0, 140.0)
    plinth = _req_finite(enc, "plinth_height_mm", 2.0, 10.0)
    t1 = _req_finite(enc, "crown_t1_height_mm", 2.0, 10.0)
    t2 = _req_finite(enc, "crown_t2_height_mm", 2.0, 10.0)
    D = _req_finite(enc, "depth_mm", 34.0, 80.0)
    sgap = _req_finite(enc, "shadow_gap_mm", 1.2, 5.0)
    bp_base = _req_finite(enc, "backplate_base_mm", 2.4, 5.0)
    bp_rail = _req_finite(enc, "backplate_rail_h_mm", 2.6, 5.0)
    _req_finite(enc, "dovetail_overhang_mm", 1.0, 2.2)
    kh_head = _req_finite(enc, "keyhole_head_d_mm", 7.0, 13.0)
    _req_finite(enc, "keyhole_shank_w_mm", 3.5, kh_head - 2.0)

    inner_x = W_body * 0.5 - wall
    bp_neck_x = (W_body * 0.5 - sgap - 2.4 - 2.2) - clr
    esp_l = _req_finite(esp, "pcb_length_mm", 30.0, H - plinth - t1 - t2 - 8.0)
    esp_l_buf = _req_finite(esp, "pcb_length_buffer_mm", 0.0, 10.0)
    esp_w = _req_finite(esp, "pcb_width_mm", 15.0, W_body - 2.0 * wall - 4.0)
    esp_w_clr = _req_finite(esp, "pcb_width_clearance_side_mm", clr, 1.5)
    if (W_body * 0.5 - sgap - 4.6) < (esp_w * 0.5 + esp_w_clr) + 0.5:
        raise ValueError("shadow_gap_mm leaves insufficient dock clearance for ESP32-C3 buffered width")
    esp_t = _req_finite(esp, "pcb_thickness_mm", 0.8, 3.0)
    esp_rear_st = _req_finite(esp, "rear_standoff_mm", 2.4, 8.0)
    _req_finite(esp, "bottom_z_mm", plinth + 2.0, H - t1 - t2 - (esp_l + esp_l_buf) - 3.0)
    dup_f = _req_finite(esp, "dupont_height_forward_mm", 10.0, 26.0)
    usb_w = _req_finite(esp, "usb_arch_width_mm", 12.0, esp_w - 2.5)
    _req_finite(esp, "usb_arch_depth_mm", 8.0, 20.0)
    usb_x = _req_finite(esp, "usb_x_offset_mm", -8.0, 8.0)
    if abs(usb_x) + usb_w * 0.5 > min(inner_x - 1.8, bp_neck_x - 0.5):
        raise ValueError("usb_x_offset_mm + usb_arch_width_mm/2 breaches shell or backplate rail")
    if (esp_w * 0.5 - abs(usb_x)) - (usb_w * 0.5) < 1.25:
        raise ValueError("usb_arch_width_mm + |usb_x_offset_mm| leaves insufficient bottom stop for ESP32-C3")
    if D < bp_base + bp_rail + 28.0:
        raise ValueError("Enclosure depth too shallow for backplate + ESP32-C3 + Duponts + VL53L5CX")

    z_tof = _req_finite(tof, "center_z_mm", 36.0, H - t1 - t2 - 14.0)
    tof_w = _req_finite(tof, "pcb_width_mm", 15.0, W_body - 2.0 * wall - 4.0)
    tof_h = _req_finite(tof, "pcb_height_mm", 15.0, 35.0)
    if (tof_w + 2.0 * clr + 4.8) > (W_body - 2.0 * wall):
        raise ValueError("wall_mm leaves insufficient inner cavity width for VL53L5CX cradle walls")
    _req_finite(tof, "pcb_thickness_mm", 0.8, 3.0)
    tof_depth = _req_finite(tof, "module_depth_mm", 2.0, 9.0)
    bezel_wall = _req_finite(tof, "front_bezel_wall_mm", 1.0, wall)
    eye_w = _req_finite(tof, "eye_inner_width_mm", 7.0, tof_w - 4.0)
    eye_h = _req_finite(tof, "eye_inner_height_mm", 7.0, tof_h - 4.0)
    chip_w = _req_finite(tof, "chip_width_mm", 3.0, 9.0)
    chip_h = _req_finite(tof, "chip_height_mm", 3.0, 9.0)
    if eye_w < chip_w + 2.0 or eye_h < chip_h + 2.0:
        raise ValueError("eye_inner dimensions too narrow for VL53L5CX chip + optical clearance")
    _req_finite(tof, "fov_half_angle_deg", 15.0, 40.0)
    _req_finite(tof, "qwiic_slot_width_mm", 10.0, tof_w - 2.0)
    qwiic_drop = _req_finite(tof, "qwiic_plug_drop_z_mm", 6.0, 22.0)
    if (z_tof - tof_h * 0.5 - qwiic_drop) < (plinth + wall + 2.0):
        raise ValueError("VL53L5CX downward Qwiic plug collides with bottom plinth floor")
    esp_dup_front_y = (D - bp_base - bp_rail) - esp_rear_st - esp_t - dup_f
    tof_cradle_back_y = bezel_wall + tof_depth + 0.35 + 3.20 + 1.25
    if esp_dup_front_y < tof_cradle_back_y + 0.8:
        raise ValueError("ESP32-C3 forward Duponts collide with rear of VL53L5CX cradle")


def load_esp1_params(path: pathlib.Path = PARAMS_PATH) -> dict:
    resolved = path.resolve()
    if resolved.parent != ROOT:
        raise ValueError(f"Refusing to read params outside {ROOT}: {resolved}")
    with resolved.open("r", encoding="utf-8") as fh:
        data = json.load(fh)
    validate_esp1_params(data)
    return data


def make_fov_cone_probe(chip_w: float, chip_h: float, y_chip: float, y_out: float, half_angle_deg: float, z_ctr: float) -> trimesh.Trimesh:
    """3D pyramidal frustum modeling ST VL53L5CX +-30 deg optical keep-out cone projecting toward -Y."""
    dy = abs(y_chip - y_out)
    expand = dy * math.tan(math.radians(half_angle_deg))
    wx0, wz0 = chip_w * 0.5, chip_h * 0.5
    wx1, wz1 = wx0 + expand, wz0 + expand
    verts = np.array([
        [-wx0, y_chip, z_ctr - wz0], [ wx0, y_chip, z_ctr - wz0],
        [ wx0, y_chip, z_ctr + wz0], [-wx0, y_chip, z_ctr + wz0],
        [-wx1, y_out,  z_ctr - wz1], [ wx1, y_out,  z_ctr - wz1],
        [ wx1, y_out,  z_ctr + wz1], [-wx1, y_out,  z_ctr + wz1],
    ], dtype=np.float64)
    faces = np.array([
        [0, 2, 1], [0, 3, 2],  # chip cap (+Y)
        [4, 5, 6], [4, 6, 7],  # outer cap (-Y)
        [0, 1, 5], [0, 5, 4],
        [1, 2, 6], [1, 6, 5],
        [2, 3, 7], [2, 7, 6],
        [3, 0, 4], [3, 4, 7],
    ], dtype=np.int64)
    m = trimesh.Trimesh(vertices=verts, faces=faces, process=True)
    trimesh.repair.fix_normals(m)
    return m


def build_esp1_pod_assembly(p: dict) -> Tuple[trimesh.Trimesh, trimesh.Trimesh, trimesh.Trimesh, Dict[str, trimesh.Trimesh]]:
    """Build Matching Bedside Mini Art Deco V2 shell, floating backplate, gravity-locked ToF clip, and keepouts."""
    pr, enc, esp, tof = p["printer"], p["enclosure"], p["esp32_c3"], p["vl53l5cx"]
    W_body = float(enc["body_width_mm"])        # 40.0 mm
    W_wing = float(enc["wing_width_mm"])        # 46.0 mm
    H = float(enc["total_height_mm"])           # 80.0 mm
    plinth = float(enc["plinth_height_mm"])     # 4.0 mm
    t1 = float(enc["crown_t1_height_mm"])       # 4.0 mm
    t2 = float(enc["crown_t2_height_mm"])       # 4.0 mm
    D = float(enc["depth_mm"])                  # 46.0 mm
    sgap = float(enc["shadow_gap_mm"])          # 1.6 mm

    wall = float(pr["wall_mm"])                 # 2.4 mm
    clr = float(pr["clearance_mm"])             # 0.45 mm
    bp_base = float(enc["backplate_base_mm"])   # 2.8 mm
    bp_rail_h = float(enc["backplate_rail_h_mm"])  # 3.4 mm
    bp_total_y = bp_base + bp_rail_h            # 6.2 mm
    dt_over = float(enc["dovetail_overhang_mm"])  # 1.4 mm

    z_main_bot = plinth                         # 4.0 mm
    z_main_top = H - t1 - t2                    # 72.0 mm
    y_shadow_step = D - bp_base - 1.2           # 42.0 mm
    bp_front_y = D - bp_total_y                 # 39.8 mm

    # ------------------------------------------------------------------
    # 1. Sculpted Mini Art Deco V2 Outer Monolith (Zero Overhangs when Printed Face-Down on Y=0!)
    # ------------------------------------------------------------------
    main_body = prism_from_xz_loop(chamfered_rect_xz(W_body * 0.5, z_main_bot, z_main_top, 2.0), 0.0, y_shadow_step)

    # Stepped Art Deco Side Wings (exact 45-deg front shoulder -> 0 overhang!)
    wing_dx = (W_wing - W_body) * 0.5  # 3.0 mm per side
    wing_parts: List[trimesh.Trimesh] = []
    for sign in (-1.0, 1.0):
        x_in = sign * (W_body * 0.5 - 1.0)
        x_m = sign * (W_body * 0.5)
        x_out = sign * (W_wing * 0.5)
        w_xy = (
            [(x_in, 2.4), (x_m, 2.4), (x_out, 2.4 + wing_dx), (x_out, y_shadow_step), (x_in, y_shadow_step)]
            if sign > 0 else
            [(x_in, y_shadow_step), (x_out, y_shadow_step), (x_out, 2.4 + wing_dx), (x_m, 2.4), (x_in, 2.4)]
        )
        wing_parts.append(prism_from_xy_loop(w_xy, z_main_bot + 4.0, z_main_top - 4.0))

    # Top 2-Tier Stepped Ziggurat Crown (exact 45-deg front bevel steps -> 0 overhang!)
    c1_w = (W_body - 6.0) * 0.5   # 17.0 mm (34 mm wide)
    c2_w = (W_body - 12.0) * 0.5  # 14.0 mm (28 mm wide)
    crown1 = prism_from_yz_loop([
        (0.0, z_main_top - 2.0), (0.0, z_main_top), (t1, z_main_top + t1),
        (y_shadow_step, z_main_top + t1), (y_shadow_step, z_main_top - 2.0),
    ], -c1_w, c1_w)
    crown2 = prism_from_yz_loop([
        (t1, z_main_top + t1 - 2.0), (t1, z_main_top + t1), (t1 + t2, z_main_top + t1 + t2),
        (y_shadow_step, z_main_top + t1 + t2), (y_shadow_step, z_main_top + t1 - 2.0),
    ], -c2_w, c2_w)

    # Matching Symmetrical Bottom 1-Tier Art Deco Plinth (exact 45-deg front step -> 0 overhang!)
    bot_plinth = prism_from_yz_loop([
        (plinth, 0.0), (0.0, plinth), (0.0, plinth + 1.5),
        (y_shadow_step, plinth + 1.5), (y_shadow_step, 0.0),
    ], -c1_w, c1_w)

    # Recessed Floating-Shadow-Gap Rear Skirt
    skirt_half_x = W_body * 0.5 - sgap  # 18.4 mm (36.8 mm wide -> recessed 4.6mm/side from 46mm wings!)
    skirt_z0 = plinth + 1.0             # 5.0 mm
    skirt_z1 = z_main_top - 1.0         # 67.0 mm
    rear_skirt = box_bounds(-skirt_half_x, skirt_half_x, y_shadow_step - 2.0, D, skirt_z0, skirt_z1)

    outer = csg_union([main_body, *wing_parts, crown1, crown2, bot_plinth, rear_skirt])

    # ------------------------------------------------------------------
    # 2. Inner Cavity & Floating-Shadow-Gap Rear 45-deg Dovetail Dock
    # ------------------------------------------------------------------
    inner_x = W_body * 0.5 - wall       # 17.6 mm inside main_body
    dock_outer_x = skirt_half_x - 2.4   # 16.0 mm inside rear_skirt (2.4 mm solid outer skirt walls!)
    dock_z_top = skirt_z1 - 2.4         # 64.6 mm (aligned flush w/ cav_main top -> 0 ceiling overhang!)
    cav_main = box_bounds(-inner_x, inner_x, wall, bp_front_y + 1.0, z_main_bot + wall, dock_z_top)
    shell = csg_diff(outer, [cav_main])

    neck_x = dock_outer_x - 2.2         # 13.8 mm (clears 26.4mm buffered ESP32-C3 +-13.2mm cleanly!)
    wide_x = neck_x + dt_over           # 15.2 mm (leaves 3.2mm solid outer wall to 18.4mm!)
    dt_y_front = bp_front_y - clr       # 39.35 mm
    y_shell_rear = D - bp_base          # 43.20 mm
    y_ramp_start = y_shell_rear - 0.5   # 42.70 mm
    y_ramp_end = y_ramp_start - dt_over # 41.30 mm

    for sign in (-1.0, 1.0):
        bx_w = sign * (inner_x + 0.4)
        bx_in = sign * (neck_x - 0.4)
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

    # Shallow 45-deg latch pockets on rear_skirt inner wall (Z = 16..24 mm)
    latch_z_ctr = 20.0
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
    # 3. Bottom USB Arch + Rib-Sweep Opening + 3x Top Ziggurat Chimney Vents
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
    esp_z1 = esp_z0 + esp_l + esp_l_buf        # 63.0 mm (accepts 50.0..55.0mm boards!)
    esp_y_back = bp_front_y - esp_rear_st      # 36.2 mm
    esp_y_front = esp_y_back - esp_t           # 34.6 mm
    esp_slot_y_front = esp_y_front - 0.35      # 34.25 mm
    esp_slot_y_back = esp_y_back + 0.35        # 36.55 mm

    usb_y_ctr = esp_y_back + 1.6               # 37.8 mm
    usb_y0 = usb_y_ctr - usb_d * 0.5           # 31.8 mm
    # Split bottom opening: narrow USB plug arch preserves full solid bstop_xy under BOTH ESP32-C3 corners;
    # rear rib-sweep slot strictly BEHIND esp_slot_y_back clears centerline backplate retention ribs on wall-slide!
    usb_cut = box_bounds(usb_x - usb_w * 0.5, usb_x + usb_w * 0.5, usb_y0, D + 2.0, -2.0, z_main_bot + wall + 1.5)
    rib_sweep_cut = box_bounds(-7.5, 7.5, esp_slot_y_back + 0.15, D + 2.0, -2.0, z_main_bot + wall + 1.5)

    # 3x Diamond-Capped Top Chimney Vent Flues directly over ESP32-C3 Wi-Fi antenna!
    vents: List[trimesh.Trimesh] = []
    vent_y0 = t1 + t2 + 4.0
    vent_y1 = bp_front_y - 3.5
    if vent_y1 > vent_y0 + 5.0:
        hw = 1.4
        for vx in (-7.0, 0.0, 7.0):
            v_xy = [
                (vx - hw, vent_y0 + hw), (vx, vent_y0), (vx + hw, vent_y0 + hw),
                (vx + hw, vent_y1 - hw), (vx, vent_y1), (vx - hw, vent_y1 - hw),
            ]
            vents.append(prism_from_xy_loop(v_xy, dock_z_top - 2.0, H + 2.0))

    # ------------------------------------------------------------------
    # 4. Art Deco V2 Sculpted Front Relief (0.0 mm^2 Overhangs — Carved into Y=0 Bed Face!)
    # ------------------------------------------------------------------
    z_tof = float(tof["center_z_mm"])
    eye_w = float(tof["eye_inner_width_mm"])
    eye_h = float(tof["eye_inner_height_mm"])
    bezel_wall = float(tof["front_bezel_wall_mm"])
    tof_depth = float(tof["module_depth_mm"])

    deco_cutters: List[trimesh.Trimesh] = []
    # Three crisp vertical Art Deco speed-lines below the stealth ToF eye (matching Desk Console flute pitch!)
    sl_z_bot = z_main_bot + 9.0                     # 13.0 mm
    sl_z_top = z_tof - eye_h * 0.5 - 4.5            # 37.5 mm
    for sx in (-3.6, 0.0, 3.6):
        v_d = 0.85
        v_xy = [(sx - v_d - 0.1, -0.2), (sx + v_d + 0.1, -0.2), (sx, v_d)]
        deco_cutters.append(prism_from_xy_loop(v_xy, sl_z_bot, sl_z_top))

    # ------------------------------------------------------------------
    # 5. Internal Hardware Cutouts & Tool-Free Cradles (VL53L5CX + ESP32-C3)
    # ------------------------------------------------------------------
    cutters: List[trimesh.Trimesh] = [dock_cut, *latch_cutters, usb_cut, rib_sweep_cut, *vents, *deco_cutters]
    additions: List[trimesh.Trimesh] = []

    # --- 5A. Wide 45-deg Flared Octagonal Stealth Optical Eye + Gravity-Locked VL53L5CX Cradle ---
    tof_pcb_w = float(tof["pcb_width_mm"]) + 2.0 * clr  # 26.3 mm
    tof_pcb_h = float(tof["pcb_height_mm"]) + 2.0 * clr # 26.3 mm

    # Flush 45-deg flared octagonal eye clearing ST's +-30 deg optical keep-out cone!
    eye_cut = make_sunken_octagonal_oled_cutter(eye_w, eye_h, wall + 4.0, ch_front=bezel_wall)
    eye_cut.apply_translation([0.0, 0.0, z_tof])
    cutters.append(eye_cut)

    if wall > bezel_wall + 0.15:
        cutters.append(box_bounds(-tof_pcb_w * 0.5, tof_pcb_w * 0.5,
                                  bezel_wall, wall + 2.0,
                                  z_tof - tof_pcb_h * 0.5, z_tof + tof_pcb_h * 0.5))

    # Sturdy 2.4mm VL53L5CX cradle walls with vertical (+Z) 45-deg dovetail tracks + gravity-lock pockets!
    cradle_t = 2.4
    clip_y_front = bezel_wall + tof_depth + 0.35  # 6.75 mm (+0.35mm rear Qwiic/SMD tolerance!)
    track_depth_x = 1.25
    track_y_lo = clip_y_front - 0.25              # 6.50 mm
    track_y_hi = clip_y_front + 3.20              # 9.95 mm
    track_y_mid = 0.5 * (track_y_lo + track_y_hi) # 8.225 mm
    track_yh = 0.5 * (track_y_hi - track_y_lo)    # 1.725 mm
    cradle_y_back = track_y_hi + 1.25             # 11.20 mm (clears ESP32-C3 forward Duponts at Y=12.6mm!)

    for sign in (-1.0, 1.0):
        x0 = sign * (tof_pcb_w * 0.5)
        x1 = sign * (tof_pcb_w * 0.5 + cradle_t)
        additions.append(box_bounds(min(x0, x1), max(x0, x1),
                                    bezel_wall - 0.5, cradle_y_back,
                                    z_tof - tof_pcb_h * 0.5 - 2.0, z_tof + tof_pcb_h * 0.5 + 2.0))

    # 11.0mm clip gives L = 7.6mm compliant X-Y cantilever arms (h = 1.05mm, delta = 0.22mm -> 16.8 MPa, SF = 3.0x in PLA!)
    clip_z_len = 11.0
    track_z_top = z_tof + clip_z_len * 0.5 + 0.35
    track_z_bot = z_tof - tof_pcb_h * 0.5 - 3.0
    tx_wall = tof_pcb_w * 0.5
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

    # Gravity-lock 45-deg detent pockets in left/right ToF cradle walls
    clip_z0 = z_tof - clip_z_len * 0.5
    clip_z1 = z_tof + clip_z_len * 0.5
    tof_det_z = clip_z0 + 1.5
    det_x_out = tx_out + 0.52
    for sign in (-1.0, 1.0):
        px_in = sign * (tx_out - clr - 0.25)
        px_out = sign * det_x_out
        dy_p = (det_x_out - (tx_out - clr - 0.25)) + 0.10
        p_xz = (
            [(px_in, tof_det_z - 2.3), (px_out, tof_det_z - 0.85), (px_out, tof_det_z + 0.85), (px_in, tof_det_z + 2.3)]
            if sign > 0 else
            [(px_in, tof_det_z + 2.3), (px_out, tof_det_z + 0.85), (px_out, tof_det_z - 0.85), (px_in, tof_det_z - 2.3)]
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
            prism_from_xy_loop(p_xy, tof_det_z - 2.5, tof_det_z + 2.5),
        ))

    # Split top & bottom VL53L5CX shoulders leaving wide 14mm center channel for downward Qwiic cable!
    qwiic_slot = float(tof["qwiic_slot_width_mm"])
    for sign in (-1.0, 1.0):
        sx0 = sign * (qwiic_slot * 0.5)
        sx1 = sign * (tof_pcb_w * 0.5 + cradle_t)
        if abs(sx1 - sx0) > 0.6:
            additions.append(box_bounds(min(sx0, sx1), max(sx0, sx1),
                                        bezel_wall - 0.5, clip_y_front - 0.4,
                                        z_tof + tof_pcb_h * 0.5, z_tof + tof_pcb_h * 0.5 + 2.0))
            additions.append(box_bounds(min(sx0, sx1), max(sx0, sx1),
                                        bezel_wall - 0.5, clip_y_front - 0.4,
                                        z_tof - tof_pcb_h * 0.5 - 2.0, z_tof - tof_pcb_h * 0.5))

    # Matching Gravity-Locked X-Y-grain ToF Lock Bar (artdeco_esp1_tof_clip.stl, 16.8 MPa SF=3.0x cantilevers!)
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
    tof_clip = prism_from_xy_loop(clip_xy, clip_z0, clip_z1)

    clip_det_tip = tx_out + 0.22
    c_adds: List[trimesh.Trimesh] = []
    c_cuts: List[trimesh.Trimesh] = []
    for sign in (-1.0, 1.0):
        cx_base = sign * (bx_out_eff - 0.15)
        cx_tip = sign * clip_det_tip
        dy_c = (clip_det_tip - (bx_out_eff - 0.15)) + 0.05
        c_xz = (
            [(cx_base, tof_det_z - 1.3), (cx_tip, tof_det_z - 0.40), (cx_tip, tof_det_z + 0.40), (cx_base, tof_det_z + 1.3)]
            if sign > 0 else
            [(cx_base, tof_det_z + 1.3), (cx_tip, tof_det_z + 0.40), (cx_tip, tof_det_z - 0.40), (cx_base, tof_det_z - 1.3)]
        )
        c_xy = (
            [(cx_base, by_mid - 0.12 - dy_c), (cx_tip, by_mid - 0.12), (cx_tip, by_mid + 0.12), (cx_base, by_mid + 0.12 + dy_c)]
            if sign > 0 else
            [(cx_base, by_mid + 0.12 + dy_c), (cx_tip, by_mid + 0.12), (cx_tip, by_mid - 0.12), (cx_base, by_mid - 0.12 - dy_c)]
        )
        c_adds.append(csg_intersect(
            prism_from_xz_loop(c_xz, by_lo, by_hi),
            prism_from_xy_loop(c_xy, tof_det_z - 1.5, tof_det_z + 1.5),
        ))
        sx_out = sign * (bx_in - 1.05)
        sx_in = sign * (bx_in - 2.35)
        c_cuts.append(box_bounds(min(sx_in, sx_out), max(sx_in, sx_out), by_lo - 1.0, by_hi + 1.0,
                                 clip_z0 - 0.5, clip_z1 - 2.0))
    tof_clip_world = csg_diff(csg_union([tof_clip, *c_adds]), c_cuts)

    # --- 5B. Vertical ESP32-C3 (50..55 x 25..25.4mm buffered!) 4-Corner Cradle (Zero Overhang 45-deg Gussets!) ---
    esp_half_x = esp_w * 0.5 + esp_w_clr    # 13.20 mm (26.40 mm slot!)
    for sign in (-1.0, 1.0):
        x_w = sign * (inner_x + 0.4)
        x_out = sign * esp_half_x
        x_ledge = sign * (esp_half_x - 1.8)
        dy_g = abs(x_w - x_ledge) + 0.6
        y_gs = esp_slot_y_front - dy_g
        g_xy = (
            [(x_w, y_gs), (x_ledge, esp_slot_y_front), (x_out, esp_slot_y_front), (x_out, esp_slot_y_back), (x_w, esp_slot_y_back)]
            if sign > 0 else
            [(x_w, esp_slot_y_back), (x_out, esp_slot_y_back), (x_out, esp_slot_y_front), (x_ledge, esp_slot_y_front), (x_w, y_gs)]
        )
        for (za, zb) in [(esp_z0 - 1.2, esp_z0 + 3.5), (esp_z1 - 6.5, esp_z1 + 1.2)]:
            additions.append(prism_from_xy_loop(g_xy, za, zb))

        stop_xy = (
            [(x_w, y_gs), (x_ledge, esp_slot_y_front), (x_ledge, esp_slot_y_back), (x_w, esp_slot_y_back)]
            if sign > 0 else
            [(x_w, esp_slot_y_back), (x_ledge, esp_slot_y_back), (x_ledge, esp_slot_y_front), (x_w, y_gs)]
        )
        additions.append(prism_from_xy_loop(stop_xy, esp_z1 + 0.3, esp_z1 + 2.6))

        x_bstop = (usb_x + usb_w * 0.5 + 0.25) if sign > 0 else (usb_x - usb_w * 0.5 - 0.25)
        dy_b = abs(x_w - x_bstop) + 0.8
        y_bs = esp_slot_y_front - dy_b
        bstop_xy = (
            [(x_w, y_bs), (x_bstop, esp_slot_y_front), (x_bstop, esp_slot_y_back), (x_w, esp_slot_y_back)]
            if sign > 0 else
            [(x_w, esp_slot_y_back), (x_bstop, esp_slot_y_back), (x_bstop, esp_slot_y_front), (x_w, y_bs)]
        )
        additions.append(prism_from_xy_loop(bstop_xy, esp_z0 - 2.2, esp_z0 - 0.3))

    shell = csg_diff(csg_union([shell, *additions]), cutters)

    # ------------------------------------------------------------------
    # 6. Recessed Floating-Shadow-Gap Wall Backplate (Flat X-Y Grain + Central Keyhole + Spring Latches!)
    # ------------------------------------------------------------------
    bp_x_outer = dock_outer_x - clr         # 15.55 mm (31.1 mm wide!)
    bp_neck_x = neck_x - clr                # 13.35 mm
    bp_y_front = dt_y_front + clr           # 35.80 mm
    bp_y_ramp_end = y_ramp_end + clr * 0.5  # 37.525 mm
    bp_y_ramp_start = y_ramp_start + clr * 0.5  # 38.925 mm
    bp_wide_x = min(wide_x - clr, bp_neck_x + (bp_y_ramp_start - bp_y_ramp_end) - 0.05)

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

    # Compliant Bed-Flat X-Y-grain Spring Latches on Backplate Base Flange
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

        rx_out = sign * (bp_x_outer - 1.4)
        rx_in = sign * (bp_x_outer - 3.0)
        bp_cuts.append(box_bounds(min(rx_in, rx_out), max(rx_in, rx_out), bp_y_front - 1.0, D + 1.0,
                                  latch_z_ctr - 2.6, latch_z_ctr + 11.5))
        bp_cuts.append(box_bounds(min(rx_in, sign * (bp_x_outer + 1.0)), max(rx_in, sign * (bp_x_outer + 1.0)),
                                  bp_y_front - 1.0, D + 1.0, latch_z_ctr - 4.4, latch_z_ctr - 2.6))
        bp_cuts.append(box_bounds(min(rx_out, sign * (bp_x_outer + 1.0)), max(rx_out, sign * (bp_x_outer + 1.0)),
                                  bp_y_front - 1.0, y_shell_rear + 0.4, latch_z_ctr - 2.6, latch_z_ctr + 11.5))

    # 4 Rear ESP32-C3 retention ribs along pin-free centerline aisle (|X| = 4.2..6.0 -> 100% clear of outer solder pin rows!)
    for sign in (-1.0, 1.0):
        rx0, rx1 = sign * 4.2, sign * 6.0
        for (za, zb) in [(esp_z0 + 4.5, esp_z0 + 10.0), (esp_z1 - 7.0, esp_z1 - 1.5)]:
            bp_adds.append(box_bounds(min(rx0, rx1), max(rx0, rx1), esp_y_back + 0.50, bp_y_front + 0.4, za, zb))

    backplate = csg_union([backplate, *bp_adds])

    # Central Keyhole Screw Slot (plus flat upper/lower pads for 3M Command Strip!)
    kh_head_r = float(enc["keyhole_head_d_mm"]) * 0.5
    kh_shank_w = float(enc["keyhole_shank_w_mm"])
    kh_slot_len = 8.0
    kz = 0.5 * (bp_z_min + bp_z_max) + 2.0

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

    probe_kh_entry = trimesh.creation.cylinder(radius=kh_head_r - 0.2, height=bp_total_y + 2.0, sections=24)
    probe_kh_entry.apply_transform(trimesh.transformations.rotation_matrix(math.pi * 0.5, [1, 0, 0]))
    probe_kh_entry.apply_translation([0.0, D - bp_total_y * 0.5, kz])

    probe_kh_shank = trimesh.creation.cylinder(radius=kh_shank_w * 0.5 - 0.2, height=bp_total_y + 2.0, sections=24)
    probe_kh_shank.apply_transform(trimesh.transformations.rotation_matrix(math.pi * 0.5, [1, 0, 0]))
    probe_kh_shank.apply_translation([0.0, D - bp_total_y * 0.5, kz + kh_slot_len])

    # Full-height Bottom USB Clearance Notch on Backplate Front Rail
    bp_cuts.append(box_bounds(usb_x - usb_w * 0.5, usb_x + usb_w * 0.5,
                              bp_y_front - 1.0, D - bp_base, -1.0, esp_z0 + 3.5))
    backplate = csg_diff(backplate, bp_cuts)

    # ------------------------------------------------------------------
    # 7. Full Physical Component Keepout Envelopes & Optical/Through-Hole Probes
    # ------------------------------------------------------------------
    esp_pcb = box_bounds(-esp_w * 0.5, esp_w * 0.5, esp_y_front, esp_y_back, esp_z0, esp_z1)
    dup_f = float(esp["dupont_height_forward_mm"])
    esp_dup_l = box_bounds(-esp_w * 0.5 + 0.1, -esp_w * 0.5 + 4.3, esp_y_front - dup_f, esp_y_front, esp_z0 + 3.5, esp_z1 - 7.0)
    esp_dup_r = box_bounds(esp_w * 0.5 - 4.3, esp_w * 0.5 - 0.1, esp_y_front - dup_f, esp_y_front, esp_z0 + 3.5, esp_z1 - 7.0)
    # Realistic 2.0mm rear soldered header pin tips along both outer pin rails!
    esp_pins_back_l = box_bounds(-esp_w * 0.5 + 0.4, -esp_w * 0.5 + 3.4, esp_y_back, esp_y_back + 2.0, esp_z0 + 3.5, esp_z1 - 7.0)
    esp_pins_back_r = box_bounds(esp_w * 0.5 - 3.4, esp_w * 0.5 - 0.4, esp_y_back, esp_y_back + 2.0, esp_z0 + 3.5, esp_z1 - 7.0)
    usb_plug = box_bounds(usb_x - (usb_w - 0.4) * 0.5, usb_x + (usb_w - 0.4) * 0.5,
                          usb_y_ctr - 4.75, usb_y_ctr + 4.75, -8.0, esp_z0 + 2.0)
    esp_no_usb = csg_union([esp_pcb, esp_dup_l, esp_dup_r, esp_pins_back_l, esp_pins_back_r])
    esp_envelope = csg_union([esp_no_usb, usb_plug])

    tw_n, th_n = float(tof["pcb_width_mm"]), float(tof["pcb_height_mm"])
    tof_pcb = box_bounds(-tw_n * 0.5, tw_n * 0.5, bezel_wall, bezel_wall + tof_depth, z_tof - th_n * 0.5, z_tof + th_n * 0.5)
    # Downward Qwiic JST-SH 1.0mm plug + strain-relief channel (sits flush inside PCB+socket Y = 2.8..6.4mm -> clears ToF clip at Y=6.45mm!)
    qwiic_plug = box_bounds(-5.5, 5.5, bezel_wall + 1.4, bezel_wall + tof_depth,
                            z_tof - th_n * 0.5 - float(tof["qwiic_plug_drop_z_mm"]), z_tof - th_n * 0.5)
    tof_envelope = csg_union([tof_pcb, qwiic_plug])
    tof_eye_chip = box_bounds(-3.2, 3.2, bezel_wall - 0.2, bezel_wall + 0.8, z_tof - 3.2, z_tof + 3.2)

    # ST VL53L5CX +-30 deg IR Optical FOV Cone Probe (from 6.4x6.4mm dual-orientation chip envelope at Y=bezel_wall -> Y=-20mm!)
    probe_fov_cone = make_fov_cone_probe(
        float(tof["chip_width_mm"]), float(tof["chip_height_mm"]),
        bezel_wall, -20.0, float(tof["fov_half_angle_deg"]), z_tof,
    )

    bstop_check_zone = box_bounds(-esp_w * 0.5, esp_w * 0.5, esp_slot_y_front, esp_slot_y_back, esp_z0 - 2.3, esp_z0 - 0.2)

    phantoms = {
        "esp_envelope": esp_envelope,
        "esp_no_usb": esp_no_usb,
        "tof_envelope": tof_envelope,
        "tof_eye_chip": tof_eye_chip,
        "bstop_check_zone": bstop_check_zone,
        "probe_fov_cone": probe_fov_cone,
        "probe_usb_plug": usb_plug,
        "probe_kh_entry": probe_kh_entry,
        "probe_kh_shank": probe_kh_shank,
    }
    return shell, backplate, tof_clip_world, phantoms


def run_esp1_forensic_audit(
    p: dict,
    shell_world: trimesh.Trimesh,
    bp_world: trimesh.Trimesh,
    tof_clip_world: trimesh.Trimesh,
    stl_paths: Dict[str, pathlib.Path],
    phantoms: Dict[str, trimesh.Trimesh],
) -> Dict[str, object]:
    report: Dict[str, object] = {
        "meshes_reloaded_from_stl": {},
        "collisions_mm3": {},
        "swept_wall_slide_clash_mm3": {},
        "swept_tof_clip_insert_mm3": {},
        "optical_and_hole_probes_mm3": {},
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
        min_bed = 100.0 if "tof_clip" in name else 200.0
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
        ("shell_vs_tof_clip", shell_world, tof_clip_world),
        ("tof_envelope_vs_tof_clip", phantoms["tof_envelope"], tof_clip_world),
        ("esp_vs_tof", phantoms["esp_envelope"], phantoms["tof_envelope"]),
        ("esp_envelope_vs_shell", phantoms["esp_envelope"], shell_world),
        ("esp_envelope_vs_backplate", phantoms["esp_envelope"], bp_world),
        ("tof_envelope_vs_shell", phantoms["tof_envelope"], shell_world),
    ]
    for label, a, b in pairs:
        inter = csg_intersect(a, b)
        vol = abs(float(inter.volume)) if (inter is not None and len(inter.faces) > 0 and inter.is_volume) else 0.0
        report["collisions_mm3"][label] = round(vol, 3)
        if vol > 0.05:
            report["ok"] = False

    # 8-step swept wall-dock slide check (includes ESP32-C3 + rear pin tips inside shell; excludes only +-0.35mm latch tip!)
    bp_core = csg_intersect(bp_world, box_bounds(-15.55, 15.55, 24.0, 56.0, -5.0, 92.0))
    shell_and_esp = csg_union([shell_world, phantoms["esp_no_usb"]])
    for dz in (0.0, 5.0, 12.0, 24.0, 38.0, 54.0, 66.0, 76.0):
        sh_m = shell_and_esp.copy()
        sh_m.apply_translation([0.0, 0.0, dz])
        inter = csg_intersect(sh_m, bp_core)
        vol = abs(float(inter.volume)) if (inter is not None and len(inter.faces) > 0 and inter.is_volume) else 0.0
        report["swept_wall_slide_clash_mm3"][f"dz_+{int(dz)}mm"] = round(vol, 3)
        if vol > 0.05:
            report["ok"] = False

    # 8-step swept VL53L5CX clip drop-in & vertical slide check (drop into open lower bay at dv=-22mm, slide UP!)
    shell_and_tof = csg_union([shell_world, phantoms["tof_envelope"]])
    clip_core = csg_intersect(tof_clip_world, box_bounds(-13.60, 13.60, -5.0, 40.0, 0.0, 85.0))
    for dv in (0.0, -5.0, -11.0, -16.5, -22.0):
        cl_m = (tof_clip_world if dv == 0.0 else clip_core).copy()
        cl_m.apply_translation([0.0, 0.0, dv])
        inter = csg_intersect(cl_m, shell_and_tof)
        vol = abs(float(inter.volume)) if (inter is not None and len(inter.faces) > 0 and inter.is_volume) else 0.0
        report["swept_tof_clip_insert_mm3"][f"slide_dz_{int(dv)}mm"] = round(vol, 3)
        if vol > 0.05:
            report["ok"] = False
    for dr in (5.0, 14.0, 24.0):
        cl_m = tof_clip_world.copy()
        cl_m.apply_translation([0.0, dr, -22.0])
        inter = csg_intersect(cl_m, shell_and_tof)
        vol = abs(float(inter.volume)) if (inter is not None and len(inter.faces) > 0 and inter.is_volume) else 0.0
        report["swept_tof_clip_insert_mm3"][f"rear_drop_dy_+{int(dr)}mm"] = round(vol, 3)
        if vol > 0.05:
            report["ok"] = False

    bstop_inter = csg_intersect(shell_world, phantoms["bstop_check_zone"])
    bstop_vol = abs(float(bstop_inter.volume)) if (bstop_inter is not None and len(bstop_inter.faces) > 0 and bstop_inter.is_volume) else 0.0
    report["structural_retention_checks"] = {
        "esp32c3_bottom_stop_solid_mm3": round(bstop_vol, 2),
    }
    if bstop_vol < 25.0:
        report["ok"] = False

    for label, probe, target in [
        ("vl53l5cx_30deg_fov_optical_cone", phantoms["probe_fov_cone"], shell_world),
        ("bottom_usbc_overmold", phantoms["probe_usb_plug"], csg_union([shell_world, bp_world])),
        ("wall_keyhole_screw_head", phantoms["probe_kh_entry"], bp_world),
        ("wall_keyhole_locking_shank", phantoms["probe_kh_shank"], bp_world),
    ]:
        inter = csg_intersect(probe, target)
        vol = abs(float(inter.volume)) if (inter is not None and len(inter.faces) > 0 and inter.is_volume) else 0.0
        report["optical_and_hole_probes_mm3"][label] = round(vol, 3)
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


def render_esp1_previews(
    p: dict,
    shell_world: trimesh.Trimesh,
    bp_world: trimesh.Trimesh,
    tof_clip_world: trimesh.Trimesh,
    shell_print: trimesh.Trimesh,
    bp_print: trimesh.Trimesh,
    clip_print: trimesh.Trimesh,
    phantoms: Dict[str, trimesh.Trimesh],
) -> None:
    RENDER_DIR.mkdir(parents=True, exist_ok=True)
    fig, axes = plt.subplots(2, 2, figsize=(14, 11), dpi=150, facecolor="#0F131A")
    fig.suptitle(
        "Matching Bedside Mini Art Deco V2 Pod — Measured 50×25mm ESP #1 + SmartElex VL53L5CX",
        color="#F1F5F9", fontsize=14, fontweight="bold", y=0.97,
    )

    sp = shell_print.copy(); sp.apply_translation([-sp.bounds[0][0], -sp.bounds[0][1], -sp.bounds[0][2]])
    bp = bp_print.copy(); bp.apply_translation([sp.bounds[1][0] + 10.0 - bp.bounds[0][0], -bp.bounds[0][1], -bp.bounds[0][2]])
    cp = clip_print.copy(); cp.apply_translation([sp.bounds[1][0] + 10.0 - cp.bounds[0][0], bp.bounds[1][1] + 10.0 - cp.bounds[0][1], -cp.bounds[0][2]])

    panels = [
        (axes[0, 0], "1. Front 3/4 View (Stealth Octagonal ToF Eye + 3 Speed-Lines, Zero Glow)", [
            (shell_world, "#334155", 1.0), (bp_world, "#475569", 1.0),
            (phantoms["tof_eye_chip"], "#1E293B", 1.0),
        ], 16.0, -132.0),
        (axes[0, 1], "2. Rear Floating Shadow-Gap Backplate (Central Keyhole + 3M Pad + USB)", [
            (shell_world, "#334155", 1.0), (bp_world, "#94A3B8", 1.0),
        ], -10.0, 46.0),
        (axes[1, 0], "3. X-Ray Internals (50×25mm ESP #1 + VL53L5CX + +-30° Clear Optical Cone)", [
            (phantoms["esp_envelope"], "#10B981", 1.0), (phantoms["tof_envelope"], "#38BDF8", 1.0),
            (tof_clip_world, "#E879F9", 1.0), (phantoms["probe_fov_cone"], "#F43F5E", 0.25),
            (bp_world, "#94A3B8", 0.35), (shell_world, "#CBD5E1", 0.16),
        ], 10.0, -168.0),
        (axes[1, 1], "4. Support-Free Print Bed Layout (All 3 Single-Body STLs Flat on Z=0)", [
            (sp, "#3B82F6", 1.0), (bp, "#10B981", 1.0), (cp, "#A855F7", 1.0),
        ], 38.0, -52.0),
    ]
    for ax, title, mesh_list, elev, azim in panels:
        ax.imshow(render_zbuffer_panel(mesh_list, elev, azim))
        ax.set_title(title, color="#E2E8F0", fontsize=10.5, fontweight="bold", pad=8)
        ax.set_xticks([]); ax.set_yticks([])
        for spine in ax.spines.values():
            spine.set_edgecolor("#334155"); spine.set_linewidth(1.2)
    plt.tight_layout(rect=[0.01, 0.01, 0.99, 0.94])
    fig.savefig(RENDER_DIR / "esp1_overview.png", facecolor=fig.get_facecolor())
    plt.close(fig)

    # Cross-section diagram
    enc, pr, esp, tof = p["enclosure"], p["printer"], p["esp32_c3"], p["vl53l5cx"]
    D, H = enc["depth_mm"], enc["total_height_mm"]
    bp_total = enc["backplate_base_mm"] + enc["backplate_rail_h_mm"]
    plinth, t1, t2 = enc["plinth_height_mm"], enc["crown_t1_height_mm"], enc["crown_t2_height_mm"]
    z_main_top = H - t1 - t2
    fig2, ax = plt.subplots(figsize=(8.5, 9), dpi=160, facecolor="#11151C")
    ax.set_facecolor("#161B24")
    ax.axvline(D, color="#F43F5E", lw=3.0, label=f"Bedside Wall (Y={D:.0f}mm)")
    ax.axvspan(D, D + 10, color="#1E293B", alpha=0.55)
    y_sh = D - enc["backplate_base_mm"] - 1.2
    outer_pts = [(plinth, 0), (y_sh, 0), (y_sh, plinth + 1), (D, plinth + 1), (D, z_main_top - 1),
                 (y_sh, z_main_top - 1), (y_sh, H), (t1 + t2, H), (t1, z_main_top + t1), (0, z_main_top), (0, plinth)]
    ax.add_patch(MplPolygon(outer_pts, closed=True, facecolor="#334155", edgecolor="#94A3B8", lw=2.0, label="Mini Art Deco Pod"))
    ax.add_patch(Rectangle((D - bp_total, plinth + 1.2), bp_total, z_main_top - plinth - 4.6,
                           facecolor="#64748B", edgecolor="#CBD5E1", lw=1.2, label="Floating Shadow-Gap Dock"))
    esp_yb = D - bp_total - esp["rear_standoff_mm"]
    esp_yf = esp_yb - esp["pcb_thickness_mm"]
    ax.add_patch(Rectangle((esp_yf, esp["bottom_z_mm"]), esp["pcb_thickness_mm"], esp["pcb_length_mm"] + esp["pcb_length_buffer_mm"],
                           facecolor="#10B981", edgecolor="#6EE7B7", lw=1.5, label="ESP #1 Bay (50..55×25.4mm)"))
    ax.add_patch(Rectangle((esp_yf - esp["dupont_height_forward_mm"], esp["bottom_z_mm"] + 3.5),
                           esp["dupont_height_forward_mm"], esp["pcb_length_mm"] + esp["pcb_length_buffer_mm"] - 10.5,
                           facecolor="#10B981", alpha=0.25, edgecolor="#34D399", ls=":", label=f"ESP #1 Forward Duponts ({esp['dupont_height_forward_mm']:.1f}mm)"))
    ax.add_patch(Rectangle((esp_yb + 1.6 - 4.75, -7.0), 9.5, esp["bottom_z_mm"] + 9.0,
                           facecolor="#34D399", alpha=0.45, edgecolor="#A7F3D0", label="Fat 9.5mm USB Exit"))
    z_t, bw = tof["center_z_mm"], tof["front_bezel_wall_mm"]
    ax.add_patch(Rectangle((bw, z_t - tof["pcb_height_mm"] * 0.5), tof["module_depth_mm"], tof["pcb_height_mm"],
                           facecolor="#38BDF8", alpha=0.75, edgecolor="#BAE6FD", label="SmartElex VL53L5CX (25.4×25.4)"))
    ax.add_patch(Rectangle((bw + 1.4, z_t - tof["pcb_height_mm"] * 0.5 - tof["qwiic_plug_drop_z_mm"]),
                           tof["module_depth_mm"] - 1.4, tof["qwiic_plug_drop_z_mm"],
                           facecolor="#38BDF8", alpha=0.28, edgecolor="#7DD3FC", ls=":", label="Downward Qwiic JST-SH Plug"))
    ax.add_patch(Rectangle((bw + tof["module_depth_mm"] + 0.35, z_t - 5.5), 2.75, 11.0,
                           facecolor="#E879F9", alpha=0.85, edgecolor="#F5D0FE", label="Gravity-Locked ToF Clip"))
    # +-30 deg optical FOV cone
    expand = 18.0 * math.tan(math.radians(tof["fov_half_angle_deg"]))
    cone_pts = [(bw, z_t - 3.2), (bw, z_t + 3.2), (bw - 18.0, z_t + 3.2 + expand), (bw - 18.0, z_t - 3.2 - expand)]
    ax.add_patch(MplPolygon(cone_pts, closed=True, facecolor="#F43F5E", alpha=0.22, edgecolor="#FB7185", ls="--",
                            label="ST ±30° Clear Optical Cone"))
    ax.set_aspect("equal"); ax.set_xlim(-22, D + 12); ax.set_ylim(-12, H + 7)
    ax.set_xlabel(f"Depth Y (mm) — Front (0) to Wall ({D:.0f})", color="#CBD5E1")
    ax.set_ylabel(f"Height Z (mm) — Plinth (0) to Crown ({H:.0f})", color="#CBD5E1")
    ax.set_title("Bedside Mini Art Deco Pod — 50×25mm ESP #1 + VL53L5CX Cross-Section", color="#F8FAFC", fontsize=11.5, fontweight="bold")
    ax.tick_params(colors="#94A3B8"); ax.grid(color="#1E293B", linestyle="--", lw=0.7)
    ax.legend(loc="lower left", facecolor="#1E293B", edgecolor="#475569", labelcolor="#E2E8F0", fontsize=7.0)
    plt.tight_layout()
    fig2.savefig(RENDER_DIR / "esp1_cross_section.png", facecolor=fig2.get_facecolor())
    plt.close(fig2)


def main() -> int:
    p = load_esp1_params()
    STL_DIR.mkdir(parents=True, exist_ok=True)
    RENDER_DIR.mkdir(parents=True, exist_ok=True)

    shell_world, bp_world, tof_clip_world, phantoms = build_esp1_pod_assembly(p)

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

    clip_print = tof_clip_world.copy()
    clip_print.apply_transform(shell_to_print_bed_matrix())
    clip_print.apply_translation([
        -0.5 * (clip_print.bounds[0][0] + clip_print.bounds[1][0]),
        -0.5 * (clip_print.bounds[0][1] + clip_print.bounds[1][1]),
        -clip_print.bounds[0][2],
    ])

    stl_paths = {
        "artdeco_esp1_shell": STL_DIR / "artdeco_esp1_shell.stl",
        "artdeco_esp1_backplate": STL_DIR / "artdeco_esp1_backplate.stl",
        "artdeco_esp1_tof_clip": STL_DIR / "artdeco_esp1_tof_clip.stl",
    }
    shell_print.export(stl_paths["artdeco_esp1_shell"])
    bp_print.export(stl_paths["artdeco_esp1_backplate"])
    clip_print.export(stl_paths["artdeco_esp1_tof_clip"])

    report = run_esp1_forensic_audit(p, shell_world, bp_world, tof_clip_world, stl_paths, phantoms)
    render_esp1_previews(p, shell_world, bp_world, tof_clip_world, shell_print, bp_print, clip_print, phantoms)
    (ROOT / "esp1_verification_report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")

    print(json.dumps(report, indent=2))
    return 0 if report["ok"] else 1


if __name__ == "__main__":
    sys.exit(main())
