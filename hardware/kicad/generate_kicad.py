#!/usr/bin/env python3
"""
Generate complete KiCad 10 project & schematic for ft817pp
(Seeed Studio XIAO ESP32-C3 <-> Yaesu FT-817 BLE Audio + CAT + PTT Bridge).
Matches docs/pinout.md verified hardware (including R5 = 3.3k, Vd = 2.02V).
"""

import csv
import json
import math
import uuid
from pathlib import Path

OUT_DIR = Path(__file__).resolve().parent
SYM_DIR = Path("/Applications/KiCad/KiCad.app/Contents/SharedSupport/symbols")


def uid(seed: str) -> str:
    return str(uuid.uuid5(uuid.NAMESPACE_URL, f"ft817pp:{seed}"))


def extract_symbol_sexpr(lib_file: Path, sym_name: str) -> str:
    txt = lib_file.read_text(encoding="utf-8")
    token = f'(symbol "{sym_name}"'
    idx = txt.find(token)
    if idx < 0:
        raise ValueError(f"Symbol {sym_name} not found in {lib_file}")
    depth = 0
    for i in range(idx, len(txt)):
        c = txt[i]
        if c == "(":
            depth += 1
        elif c == ")":
            depth -= 1
            if depth == 0:
                return txt[idx : i + 1]
    raise ValueError(f"Unbalanced parens for {sym_name}")


def rename_lib_symbol(sexpr: str, old_name: str, new_lib_id: str) -> str:
    return sexpr.replace(f'(symbol "{old_name}"', f'(symbol "{new_lib_id}"', 1)


def make_xiao_symbol(sym_name: str) -> str:
    """Custom clean 14-pin Seeed Studio XIAO ESP32-C3 schematic symbol."""
    left_pins = [
        ("1",  "D0/GPIO2/ADC1_CH2", "bidirectional", 15.24),
        ("2",  "D1/GPIO3/PWM",      "bidirectional", 10.16),
        ("3",  "D2/GPIO4/ADC1_CH4", "bidirectional",  5.08),
        ("4",  "D3/GPIO5/CAT_RX",   "bidirectional",  0.00),
        ("5",  "D4/GPIO6/PTT",      "bidirectional", -5.08),
        ("6",  "D5/GPIO7/CAT_TX",   "bidirectional", -10.16),
        ("7",  "D6/GPIO21/TX0",     "bidirectional", -15.24),
    ]
    right_pins = [
        ("14", "5V",                "power_in",      15.24),
        ("13", "GND",               "power_in",      10.16),
        ("12", "3V3",               "power_out",      5.08),
        ("11", "D10/GPIO10",        "bidirectional",  0.00),
        ("10", "D9/GPIO9/BOOT",     "bidirectional", -5.08),
        ("9",  "D8/GPIO8",          "bidirectional", -10.16),
        ("8",  "D7/GPIO20/RX0",     "bidirectional", -15.24),
    ]
    lines = [
        f'\t\t(symbol "{sym_name}"',
        '\t\t\t(pin_names (offset 1.016))',
        '\t\t\t(exclude_from_sim no)',
        '\t\t\t(in_bom yes)',
        '\t\t\t(on_board yes)',
        '\t\t\t(property "Reference" "U" (at 0 21.59 0) (effects (font (size 1.27 1.27))))',
        '\t\t\t(property "Value" "Seeed_XIAO_ESP32C3" (at 0 -21.59 0) (effects (font (size 1.27 1.27))))',
        '\t\t\t(property "Footprint" "ft817pp:Seeed_XIAO_ESP32C3" (at 0 -24.13 0) (effects (font (size 1.27 1.27)) (hide yes)))',
        '\t\t\t(property "Datasheet" "https://wiki.seeedstudio.com/XIAO_ESP32C3_Getting_Started/" (at 0 0 0) (effects (font (size 1.27 1.27)) (hide yes)))',
        '\t\t\t(symbol "Seeed_XIAO_ESP32C3_0_1"',
        '\t\t\t\t(rectangle (start -17.78 19.05) (end 17.78 -19.05) (stroke (width 0.254) (type default)) (fill (type background)))',
        '\t\t\t)',
        '\t\t\t(symbol "Seeed_XIAO_ESP32C3_1_1"',
    ]
    for num, name, ptype, y in left_pins:
        lines.append(
            f'\t\t\t\t(pin {ptype} line (at -22.86 {y:.2f} 0) (length 5.08)'
            f' (name "{name}" (effects (font (size 1.143 1.143))))'
            f' (number "{num}" (effects (font (size 1.143 1.143)))))'
        )
    for num, name, ptype, y in right_pins:
        lines.append(
            f'\t\t\t\t(pin {ptype} line (at 22.86 {y:.2f} 180) (length 5.08)'
            f' (name "{name}" (effects (font (size 1.143 1.143))))'
            f' (number "{num}" (effects (font (size 1.143 1.143)))))'
        )
    lines.append('\t\t\t)')
    lines.append('\t\t)')
    return "\n".join(lines)


def make_tps7b8650_symbol(sym_name: str) -> str:
    """Custom clean 5-pin TI TPS7B8650QKVURQ1 (TO-252-5, 40V->5V 500mA LDO w/ EN) symbol."""
    short_name = sym_name.split(":")[-1]
    lines = [
        f'\t\t(symbol "{sym_name}"',
        '\t\t\t(pin_names (offset 1.016))',
        '\t\t\t(exclude_from_sim no)',
        '\t\t\t(in_bom yes)',
        '\t\t\t(on_board yes)',
        '\t\t\t(property "Reference" "U" (at 0 7.62 0) (effects (font (size 1.27 1.27))))',
        '\t\t\t(property "Value" "TPS7B8650QKVURQ1" (at 0 -7.62 0) (effects (font (size 1.27 1.27))))',
        '\t\t\t(property "Footprint" "Package_TO_SOT_SMD:TO-252-5_TabPin3" (at 0 0 0) (effects (font (size 1.27 1.27)) (hide yes)))',
        '\t\t\t(property "Datasheet" "https://www.ti.com/lit/ds/symlink/tps7b86-q1.pdf" (at 0 0 0) (effects (font (size 1.27 1.27)) (hide yes)))',
        f'\t\t\t(symbol "{short_name}_0_1"',
        '\t\t\t\t(rectangle (start -7.62 5.08) (end 7.62 -5.08) (stroke (width 0.254) (type default)) (fill (type background)))',
        '\t\t\t)',
        f'\t\t\t(symbol "{short_name}_1_1"',
        '\t\t\t\t(pin power_in line (at -10.16 2.54 0) (length 2.54) (name "IN" (effects (font (size 1.016 1.016)))) (number "1" (effects (font (size 1.016 1.016)))))',
        '\t\t\t\t(pin input line (at -10.16 -2.54 0) (length 2.54) (name "EN" (effects (font (size 1.016 1.016)))) (number "2" (effects (font (size 1.016 1.016)))))',
        '\t\t\t\t(pin power_in line (at 0 -7.62 90) (length 2.54) (name "GND" (effects (font (size 1.016 1.016)))) (number "3" (effects (font (size 1.016 1.016)))))',
        '\t\t\t\t(pin no_connect line (at 10.16 -2.54 180) (length 2.54) (name "NC" (effects (font (size 1.016 1.016)))) (number "4" (effects (font (size 1.016 1.016)))))',
        '\t\t\t\t(pin power_out line (at 10.16 2.54 180) (length 2.54) (name "OUT" (effects (font (size 1.016 1.016)))) (number "5" (effects (font (size 1.016 1.016)))))',
        '\t\t\t)',
        '\t\t)',
    ]
    return "\n".join(lines)


def make_shielded_minidin_symbol(base_sym_name: str, new_sym_name: str, shield_num: str,
                                 sh_x: float, sh_y: float, fp_name: str) -> str:
    """Derive shielded Mini-DIN-6/8 symbol from KiCad official symbol + shield tab pin."""
    s = extract_symbol_sexpr(SYM_DIR / "Connector.kicad_sym", base_sym_name)
    short_new = new_sym_name.split(":")[-1]
    s = rename_lib_symbol(s, base_sym_name, new_sym_name)
    s = s.replace(f'(symbol "{base_sym_name}_0_1"', f'(symbol "{short_new}_0_1"')
    s = s.replace(f'(symbol "{base_sym_name}_1_1"', f'(symbol "{short_new}_1_1"')
    # Append shield pin inside the _1_1 sub-symbol (right before its closing ')' and embedded_fonts)
    pin_sexpr = (
        f'\n\t\t\t(pin passive line\n'
        f'\t\t\t\t(at {sh_x:.2f} {sh_y:.2f} 90)\n'
        f'\t\t\t\t(length 2.54)\n'
        f'\t\t\t\t(name "SH"\n'
        f'\t\t\t\t\t(effects (font (size 1.016 1.016)))\n'
        f'\t\t\t\t)\n'
        f'\t\t\t\t(number "{shield_num}"\n'
        f'\t\t\t\t\t(effects (font (size 1.016 1.016)))\n'
        f'\t\t\t\t)\n'
        f'\t\t\t)'
    )
    anchor = "\n\t\t)\n\t\t(embedded_fonts"
    idx = s.rfind(anchor)
    if idx < 0:
        idx = s.rfind("\n\t\t)")
    if idx < 0:
        raise ValueError(f"Could not find sub-symbol end in {base_sym_name}")
    s = s[:idx] + pin_sexpr + s[idx:]
    s = s.replace('(property "Footprint" ""', f'(property "Footprint" "{fp_name}"', 1)
    return s


def sch_pin(sym_x: float, sym_y: float, sym_rot: int, pin_x: float, pin_y: float) -> tuple[float, float]:
    rad = math.radians(sym_rot)
    rx = pin_x * math.cos(rad) - pin_y * math.sin(rad)
    ry = pin_x * math.sin(rad) + pin_y * math.cos(rad)
    return (round(sym_x + rx, 4), round(sym_y - ry, 4))


class SchematicBuilder:
    def __init__(self, project_name: str):
        self.project_name = project_name
        self.root_uuid = uid("root_sheet")
        self.items: list[str] = []
        self.pwr_idx = 1
        self.bom_rows: list[dict] = []

    def add_wire(self, x1: float, y1: float, x2: float, y2: float, tag: str):
        if abs(x1 - x2) < 1e-4 and abs(y1 - y2) < 1e-4:
            return
        self.items.append(
            f'\t(wire (pts (xy {x1:.2f} {y1:.2f}) (xy {x2:.2f} {y2:.2f}))\n'
            f'\t\t(stroke (width 0) (type default))\n'
            f'\t\t(uuid "{uid(tag)}")\n'
            f'\t)'
        )

    def add_junction(self, x: float, y: float, tag: str):
        self.items.append(
            f'\t(junction\n\t\t(at {x:g} {y:g})\n\t\t(diameter 1.016)\n\t\t(color 0 0 0 0)\n\t\t(uuid "{uid(tag)}")\n\t)'
        )

    def add_no_connect(self, x: float, y: float, tag: str):
        self.items.append(f'\t(no_connect (at {x:.2f} {y:.2f}) (uuid "{uid(tag)}"))')

    def add_label(self, text: str, x: float, y: float, rot: int = 0, justify: str = "left", tag: str = ""):
        self.items.append(
            f'\t(label "{text}" (at {x:.2f} {y:.2f} {rot}) (fields_autoplaced yes)\n'
            f'\t\t(effects (font (size 1.27 1.27)) (justify {justify} bottom))\n'
            f'\t\t(uuid "{uid(tag or f"lbl:{text}:{x}:{y}")}")\n'
            f'\t)'
        )

    def add_text(self, text: str, x: float, y: float, size: float = 2.032, bold: bool = False, tag: str = ""):
        b = " (bold yes)" if bold else ""
        esc = text.replace("\\", "\\\\").replace('"', '\\"').replace("\n", "\\n")
        self.items.append(
            f'\t(text "{esc}" (exclude_from_sim no) (at {x:.2f} {y:.2f} 0)\n'
            f'\t\t(effects (font (size {size:.3f} {size:.3f}){b}) (justify left top))\n'
            f'\t\t(uuid "{uid(tag or f"txt:{x}:{y}:{text[:20]}")}")\n'
            f'\t)'
        )

    def add_box(self, x1: float, y1: float, x2: float, y2: float, tag: str):
        self.items.append(
            f'\t(rectangle (start {x1:.2f} {y1:.2f}) (end {x2:.2f} {y2:.2f})\n'
            f'\t\t(stroke (width 0.254) (type dash) (color 70 110 160 1))\n'
            f'\t\t(fill (type none))\n'
            f'\t\t(uuid "{uid(tag)}")\n'
            f'\t)'
        )

    def add_symbol(
        self,
        lib_id: str,
        ref: str,
        value: str,
        x: float,
        y: float,
        rot: int,
        footprint: str,
        pins: list[str],
        ref_offset: tuple[float, float] = (3.81, -1.27),
        val_offset: tuple[float, float] = (3.81, 1.27),
        text_justify: str = "",
        in_bom: bool = True,
        on_board: bool = True,
        description: str = "",
    ):
        inst_uuid = uid(f"sym:{ref}:{x}:{y}")
        rx, ry = x + ref_offset[0], y + ref_offset[1]
        vx, vy = x + val_offset[0], y + val_offset[1]
        hide_ref = " (hide yes)" if ref.startswith("#") else ""
        just_str = f" (justify {text_justify})" if text_justify else ""
        pin_lines = "\n".join(
            f'\t\t(pin "{p}" (uuid "{uid(f"pin:{ref}:{p}:{x}:{y}")}"))' for p in pins
        )
        self.items.append(
            f'\t(symbol (lib_id "{lib_id}") (at {x:.2f} {y:.2f} {rot}) (unit 1)\n'
            f'\t\t(exclude_from_sim no) (in_bom {"yes" if in_bom else "no"}) (on_board {"yes" if on_board else "no"}) (dnp no)\n'
            f'\t\t(uuid "{inst_uuid}")\n'
            f'\t\t(property "Reference" "{ref}" (at {rx:.2f} {ry:.2f} 0)\n'
            f'\t\t\t(effects (font (size 1.27 1.27)){just_str}{hide_ref})\n'
            f'\t\t)\n'
            f'\t\t(property "Value" "{value}" (at {vx:.2f} {vy:.2f} 0)\n'
            f'\t\t\t(effects (font (size 1.27 1.27)){just_str})\n'
            f'\t\t)\n'
            f'\t\t(property "Footprint" "{footprint}" (at {x:.2f} {y:.2f} 0)\n'
            f'\t\t\t(effects (font (size 1.27 1.27)) (hide yes))\n'
            f'\t\t)\n'
            f'\t\t(property "Datasheet" "" (at {x:.2f} {y:.2f} 0)\n'
            f'\t\t\t(effects (font (size 1.27 1.27)) (hide yes))\n'
            f'\t\t)\n'
            f'{pin_lines}\n'
            f'\t\t(instances (project "{self.project_name}" (path "/{self.root_uuid}" (reference "{ref}") (unit 1))))\n'
            f'\t)'
        )
        if in_bom and not ref.startswith("#"):
            self.bom_rows.append({
                "Reference": ref,
                "Value": value,
                "Footprint": footprint,
                "Description": description,
            })

    def add_power(self, pwr_name: str, x: float, y: float, rot: int = 0, val_off: tuple[float, float] | None = None):
        ref = f"#PWR{self.pwr_idx:03d}"
        self.pwr_idx += 1
        if val_off is None:
            if pwr_name in ("+3V3", "+5V"):
                val_off = (0, -3.56)
            elif pwr_name == "PWR_FLAG":
                val_off = (0, -3.05) if rot == 0 else (0, 3.05)
            else:
                val_off = (0, 3.81)
        if pwr_name == "PWR_FLAG":
            ref = f"#FLG{self.pwr_idx:03d}"
        self.add_symbol(
            lib_id=f"power:{pwr_name}",
            ref=ref,
            value=pwr_name,
            x=x,
            y=y,
            rot=rot,
            footprint="",
            pins=["1"],
            ref_offset=(0, 6.35),
            val_offset=val_off,
            in_bom=False,
            on_board=False,
        )


def build_schematic():
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    sb = SchematicBuilder("ft817pp")

    # 1. Native KiCad 10 lib_symbols
    lib_blocks = []
    for lib_file, sym_name, lib_id in [
        ("Device.kicad_sym", "R", "Device:R"),
        ("Device.kicad_sym", "C", "Device:C"),
        ("Device.kicad_sym", "Polyfuse_Small", "Device:Polyfuse_Small"),
        ("Device.kicad_sym", "D_Schottky", "Device:D_Schottky"),
        ("Transistor_FET.kicad_sym", "Q_NMOS_GSD", "Transistor_FET:Q_NMOS_GSD"),
        ("Mechanical.kicad_sym", "MountingHole_Pad", "Mechanical:MountingHole_Pad"),
        ("power.kicad_sym", "+3V3", "power:+3V3"),
        ("power.kicad_sym", "+5V", "power:+5V"),
        ("power.kicad_sym", "GND", "power:GND"),
        ("power.kicad_sym", "PWR_FLAG", "power:PWR_FLAG"),
    ]:
        s = extract_symbol_sexpr(SYM_DIR / lib_file, sym_name)
        s = rename_lib_symbol(s, sym_name, lib_id)
        lib_blocks.append(s)
    lib_blocks.append(make_xiao_symbol("ft817pp:Seeed_XIAO_ESP32C3"))
    lib_blocks.append(make_tps7b8650_symbol("ft817pp:TPS7B8650QKVURQ1"))
    lib_blocks.append(make_shielded_minidin_symbol("Mini-DIN-6", "ft817pp:Mini-DIN-6_Shielded", "7", 0.0, -7.62, "ft817pp:MD-6Pin_Reverse"))
    lib_blocks.append(make_shielded_minidin_symbol("Mini-DIN-8", "ft817pp:Mini-DIN-8_Shielded", "9", 2.54, -7.62, "ft817pp:MD-8Pin_Reverse"))

    # =========================================================================
    # A3 Landscape (420 x 297 mm) — roomy 2-column grid, clear of Title Block
    # =========================================================================

    # -------------------------------------------------------------------------
    # Box A (Top-Left): U1 Seeed XIAO ESP32-C3
    # -------------------------------------------------------------------------
    sb.add_box(17.78, 17.78, 144.78, 91.44, "box_mcu")
    sb.add_text("MCU: Seeed Studio XIAO ESP32-C3 (BLE 5.0 Only, WiFi Disabled)", 20.32, 20.32, bold=True)

    ux, uy = 81.28, 58.42
    sb.add_symbol(
        lib_id="ft817pp:Seeed_XIAO_ESP32C3",
        ref="U1",
        value="Seeed_XIAO_ESP32C3",
        x=ux,
        y=uy,
        rot=0,
        footprint="ft817pp:Seeed_XIAO_ESP32C3",
        pins=[str(i) for i in range(1, 15)],
        ref_offset=(0, -21.59),
        val_offset=(0, 21.59),
        description="Seeed Studio XIAO ESP32-C3 Module (BLE 5.0, 4MB Flash)",
    )

    u1_left = [
        (15.24, "AUDIO_ADC_1200"),
        (10.16, "AUDIO_DAC"),
        (5.08,  "AUDIO_ADC_9600"),
        (0.00,  "CAT_RX"),
        (-5.08, "PTT_CTRL"),
        (-10.16, "CAT_TX"),
        (-15.24, None),
    ]
    for i, (py_sym, net) in enumerate(u1_left):
        px, py = sch_pin(ux, uy, 0, -22.86, py_sym)
        if net:
            sb.add_wire(px, py, px - 17.78, py, f"u1_l_{i}")
            sb.add_label(net, px - 17.78, py, rot=0, justify="left", tag=f"u1_ll_{i}")
        else:
            sb.add_no_connect(px, py, f"u1_nc_l_{i}")

    # U1 Power pins (right top)
    px5, py5 = sch_pin(ux, uy, 0, 22.86, 15.24)
    sb.add_wire(px5, py5, px5 + 10.16, py5, "u1_5v_w")
    sb.add_wire(px5 + 10.16, py5, px5 + 10.16, py5 - 7.62, "u1_5v_u")
    sb.add_power("+5V", px5 + 10.16, py5 - 7.62)

    pxg, pyg = sch_pin(ux, uy, 0, 22.86, 10.16)
    sb.add_wire(pxg, pyg, pxg + 20.32, pyg, "u1_gnd_w")
    sb.add_wire(pxg + 20.32, pyg, pxg + 20.32, pyg + 7.62, "u1_gnd_d")
    sb.add_power("GND", pxg + 20.32, pyg + 7.62)
    sb.add_wire(pxg + 20.32, pyg, pxg + 30.48, pyg, "u1_gnd_flg_w")
    sb.add_junction(pxg + 20.32, pyg, "u1_gnd_flg_j")
    sb.add_power("PWR_FLAG", pxg + 30.48, pyg)

    px3, py3 = sch_pin(ux, uy, 0, 22.86, 5.08)
    sb.add_wire(px3, py3, px3 + 10.16, py3, "u1_3v3_w")
    sb.add_power("+3V3", px3 + 10.16, py3)

    for i, py_sym in enumerate([0.00, -5.08, -10.16, -15.24]):
        px, py = sch_pin(ux, uy, 0, 22.86, py_sym)
        sb.add_no_connect(px, py, f"u1_nc_r_{i}")

    # -------------------------------------------------------------------------
    # Box 0 (Upper-Mid-Left): ACC +13.8V -> 5V Auto-Shutdown LDO (TPS7B8650)
    # -------------------------------------------------------------------------
    sb.add_box(17.78, 93.98, 144.78, 154.94, "box_pwr")
    sb.add_text("0. Power: ACC +13.8V -> 5V LDO (TPS7B8650, Auto-Shutdown via CAT TXD)", 20.32, 96.52, size=1.778, bold=True)

    py_pwr = 114.30
    f1x = 38.10
    sb.add_symbol("Device:Polyfuse_Small", "F1", "300mA/30V", f1x, py_pwr, 90, "Fuse:Fuse_1206_3216Metric", ["1", "2"],
                  ref_offset=(0, -3.56), val_offset=(0, 3.56), description="ACC +13.8V Resettable PTC Fuse (300mA hold, 30V, 1206)")
    f1_p1 = sch_pin(f1x, py_pwr, 90, 0, 2.54)
    f1_p2 = sch_pin(f1x, py_pwr, 90, 0, -2.54)
    sb.add_wire(20.32, py_pwr, f1_p1[0], py_pwr, "pwr_13v8_in")
    sb.add_label("FT817_13V8", 20.32, py_pwr, justify="left", tag="pwr_13v8_l")

    d1x = 50.80
    sb.add_symbol("Device:D_Schottky", "D1", "B5819W", d1x, py_pwr, 180, "Diode_SMD:D_SOD-123", ["1", "2"],
                  ref_offset=(0, -3.56), val_offset=(0, 3.56), description="13.8V Input Reverse-Polarity & Backfeed Schottky Diode (40V 1A, SOD-123)")
    d1_a = sch_pin(d1x, py_pwr, 180, 3.81, 0)
    d1_k = sch_pin(d1x, py_pwr, 180, -3.81, 0)
    sb.add_wire(f1_p2[0], py_pwr, d1_a[0], py_pwr, "pwr_f1_d1")

    c10x, c10y = 60.96, 121.92
    sb.add_symbol("Device:C", "C10", "10uF/25V", c10x, c10y, 0, "Capacitor_SMD:C_0805_2012Metric", ["1", "2"],
                  ref_offset=(-3.18, -1.27), val_offset=(-3.18, 1.27), text_justify="right", description="LDO Input Bulk Ceramic Cap (25V X5R/X7R, 0805)")
    sb.add_wire(d1_k[0], py_pwr, c10x, py_pwr, "pwr_d1_c10")
    sb.add_wire(c10x, py_pwr, *sch_pin(c10x, c10y, 0, 0, 3.81), "pwr_c10_t")
    sb.add_junction(c10x, py_pwr, "pwr_c10_j")
    sb.add_wire(c10x, py_pwr, c10x, 106.68, "pwr_vin_flg_w")
    sb.add_power("PWR_FLAG", c10x, 106.68)
    sb.add_wire(*sch_pin(c10x, c10y, 0, 0, -3.81), c10x, 129.54, "pwr_c10_g")
    sb.add_power("GND", c10x, 129.54)

    c11x, c11y = 68.58, 121.92
    sb.add_symbol("Device:C", "C11", "100nF", c11x, c11y, 0, "Capacitor_SMD:C_0603_1608Metric", ["1", "2"],
                  ref_offset=(3.18, -1.27), val_offset=(3.18, 1.27), text_justify="left", description="LDO Input HF Bypass Cap (25V X7R, 0603)")
    sb.add_wire(c10x, py_pwr, c11x, py_pwr, "pwr_c10_c11")
    sb.add_wire(c11x, py_pwr, *sch_pin(c11x, c11y, 0, 0, 3.81), "pwr_c11_t")
    sb.add_junction(c11x, py_pwr, "pwr_c11_j")
    sb.add_wire(*sch_pin(c11x, c11y, 0, 0, -3.81), c11x, 129.54, "pwr_c11_g")
    sb.add_power("GND", c11x, 129.54)

    u2x, u2y = 91.44, 116.84
    sb.add_symbol(
        lib_id="ft817pp:TPS7B8650QKVURQ1",
        ref="U2",
        value="TPS7B8650QKVURQ1",
        x=u2x,
        y=u2y,
        rot=0,
        footprint="Package_TO_SOT_SMD:TO-252-5_TabPin3",
        pins=["1", "2", "3", "4", "5"],
        ref_offset=(0, -9.53),
        val_offset=(0, -7.11),
        description="TI 40V->5V 500mA LDO w/ Active-High EN & <4uA Shutdown (TO-252-5)",
    )
    u2_in = sch_pin(u2x, u2y, 0, -10.16, 2.54)
    u2_en = sch_pin(u2x, u2y, 0, -10.16, -2.54)
    u2_gnd = sch_pin(u2x, u2y, 0, 0.0, -7.62)
    u2_nc = sch_pin(u2x, u2y, 0, 10.16, -2.54)
    u2_out = sch_pin(u2x, u2y, 0, 10.16, 2.54)

    sb.add_wire(c11x, py_pwr, u2_in[0], u2_in[1], "pwr_c11_u2in")
    sb.add_wire(u2_gnd[0], u2_gnd[1], u2_gnd[0], 129.54, "pwr_u2_gnd")
    sb.add_power("GND", u2_gnd[0], 129.54)
    sb.add_no_connect(u2_nc[0], u2_nc[1], "pwr_u2_nc4")

    c13x, c13y = 106.68, 121.92
    sb.add_symbol("Device:C", "C13", "22uF", c13x, c13y, 0, "Capacitor_SMD:C_0805_2012Metric", ["1", "2"],
                  ref_offset=(3.18, -1.27), val_offset=(3.18, 1.27), text_justify="left", description="LDO Output Bulk Ceramic Cap for BLE RF Peaks (22uF 10V X5R/X7R, 0805)")
    sb.add_wire(u2_out[0], u2_out[1], c13x, py_pwr, "pwr_u2_c13")
    sb.add_wire(c13x, py_pwr, *sch_pin(c13x, c13y, 0, 0, 3.81), "pwr_c13_t")
    sb.add_junction(c13x, py_pwr, "pwr_c13_j")
    sb.add_wire(*sch_pin(c13x, c13y, 0, 0, -3.81), c13x, 129.54, "pwr_c13_g")
    sb.add_power("GND", c13x, 129.54)

    c14x, c14y = 116.84, 121.92
    sb.add_symbol("Device:C", "C14", "100nF", c14x, c14y, 0, "Capacitor_SMD:C_0603_1608Metric", ["1", "2"],
                  ref_offset=(3.18, -1.27), val_offset=(3.18, 1.27), text_justify="left", description="LDO Output HF Bypass Cap (0603)")
    sb.add_wire(c13x, py_pwr, c14x, py_pwr, "pwr_c13_c14")
    sb.add_wire(c14x, py_pwr, *sch_pin(c14x, c14y, 0, 0, 3.81), "pwr_c14_t")
    sb.add_junction(c14x, py_pwr, "pwr_c14_j")
    sb.add_wire(*sch_pin(c14x, c14y, 0, 0, -3.81), c14x, 129.54, "pwr_c14_g")
    sb.add_power("GND", c14x, 129.54)

    d2x = 127.00
    sb.add_symbol("Device:D_Schottky", "D2", "B5819W", d2x, py_pwr, 180, "Diode_SMD:D_SOD-123", ["1", "2"],
                  ref_offset=(0, -3.56), val_offset=(0, 3.56), description="USB-C Backfeed Blocking OR-ing Schottky Diode (40V 1A, SOD-123)")
    d2_a = sch_pin(d2x, py_pwr, 180, 3.81, 0)
    d2_k = sch_pin(d2x, py_pwr, 180, -3.81, 0)
    sb.add_wire(c14x, py_pwr, d2_a[0], py_pwr, "pwr_c14_d2")
    sb.add_wire(d2_k[0], py_pwr, 137.16, py_pwr, "pwr_d2_5v")
    sb.add_wire(137.16, py_pwr, 137.16, 106.68, "pwr_5v_u")
    sb.add_power("+5V", 137.16, 106.68)
    sb.add_wire(137.16, py_pwr, 137.16, 124.46, "pwr_5v_flg_w")
    sb.add_junction(137.16, py_pwr, "pwr_5v_flg_j")
    sb.add_power("PWR_FLAG", 137.16, 124.46, rot=180)

    # Radio Power-ON Sense (ACC Pin 4 TXD -> RC Hold -> U2 EN)
    py_en = 137.16
    r16x = 45.72
    sb.add_symbol("Device:R", "R16", "47k", r16x, py_en, 90, "Resistor_SMD:R_0603_1608Metric", ["1", "2"],
                  ref_offset=(0, -3.56), val_offset=(0, 3.56), description="LDO EN Sense Series Resistor (Isolates C12 from CAT TXD)")
    r16_p1 = sch_pin(r16x, py_en, 90, 0, 3.81)
    r16_p2 = sch_pin(r16x, py_en, 90, 0, -3.81)
    sb.add_wire(20.32, py_en, r16_p1[0], py_en, "en_txd_in")
    sb.add_label("FT817_CAT_TXD", 20.32, py_en, justify="left", tag="en_txd_l")

    r17x, r17y = 55.88, 142.24
    sb.add_symbol("Device:R", "R17", "220k", r17x, r17y, 0, "Resistor_SMD:R_0603_1608Metric", ["1", "2"],
                  ref_offset=(-3.18, -1.27), val_offset=(-3.18, 1.27), text_justify="right", description="LDO EN Pull-Down Resistor (Ensures Off when Radio Off)")
    sb.add_wire(r16_p2[0], py_en, r17x, py_en, "en_r16_r17")
    sb.add_wire(r17x, py_en, *sch_pin(r17x, r17y, 0, 0, 3.81), "en_r17_t")
    sb.add_junction(r17x, py_en, "en_r17_j")
    sb.add_wire(*sch_pin(r17x, r17y, 0, 0, -3.81), r17x, 149.86, "en_r17_g")
    sb.add_power("GND", r17x, 149.86)

    c12x, c12y = 68.58, 142.24
    sb.add_symbol("Device:C", "C12", "2.2uF", c12x, c12y, 0, "Capacitor_SMD:C_0603_1608Metric", ["1", "2"],
                  ref_offset=(3.18, -1.27), val_offset=(3.18, 1.27), text_justify="left", description="LDO EN RC Hold Cap (tau~85ms bridges CAT TXD data pulses)")
    sb.add_wire(r17x, py_en, c12x, py_en, "en_r17_c12")
    sb.add_wire(c12x, py_en, *sch_pin(c12x, c12y, 0, 0, 3.81), "en_c12_t")
    sb.add_junction(c12x, py_en, "en_c12_j")
    sb.add_wire(*sch_pin(c12x, c12y, 0, 0, -3.81), c12x, 149.86, "en_c12_g")
    sb.add_power("GND", c12x, 149.86)

    sb.add_wire(c12x, py_en, 78.74, py_en, "en_c12_r")
    sb.add_wire(78.74, py_en, 78.74, u2_en[1], "en_up")
    sb.add_wire(78.74, u2_en[1], u2_en[0], u2_en[1], "en_u2")
    sb.add_text("ON: TXD=5V -> EN=4.1V (tau=85ms holds CAT dips)\nOFF: TXD=0V -> EN=0V (Ishdn<4uA)\nD2 blocks USB-C 5V backfeed into U2", 81.28, 139.70, size=1.20)

    # -------------------------------------------------------------------------
    # Box B (Mid-Left): J1 FT-817 DATA (Mini-DIN-6) & J2 ACC (Mini-DIN-8)
    # -------------------------------------------------------------------------
    sb.add_box(17.78, 157.48, 144.78, 228.60, "box_conn")
    sb.add_text("Yaesu FT-817 Interfaces (DATA Mini-DIN-6 & ACC Mini-DIN-8)", 20.32, 160.02, bold=True)

    # J1: Mini-DIN-6 Male Board-Mount Plug (DATA, Shield Pin 7 -> GND)
    j1x, j1y = 76.20, 175.26
    sb.add_symbol(
        lib_id="ft817pp:Mini-DIN-6_Shielded",
        ref="J1",
        value="FT817_DATA",
        x=j1x,
        y=j1y,
        rot=0,
        footprint="ft817pp:MD-6Pin_Reverse",
        pins=["1", "2", "3", "4", "5", "6", "7"],
        ref_offset=(0, -8.89),
        val_offset=(-12.70, -8.89),
        text_justify="right",
        description="Yaesu FT-817 DATA Male Plug (Mini-DIN-6 Board-Mount Reverse, Ref: BG6LH)",
    )
    p = sch_pin(j1x, j1y, 0, 7.62, 2.54)
    sb.add_wire(p[0], p[1], p[0] + 30.48, p[1], "j1_p5")
    sb.add_label("FT817_DATA_OUT_1200", p[0] + 30.48, p[1], justify="right", tag="j1_l5")
    p = sch_pin(j1x, j1y, 0, 7.62, 0.0)
    sb.add_wire(p[0], p[1], p[0] + 25.40, p[1], "j1_p3")
    sb.add_label("FT817_PTT", p[0] + 25.40, p[1], justify="right", tag="j1_l3")
    p = sch_pin(j1x, j1y, 0, 7.62, -2.54)
    sb.add_wire(p[0], p[1], p[0] + 25.40, p[1], "j1_p1")
    sb.add_label("FT817_DATA_IN", p[0] + 25.40, p[1], justify="right", tag="j1_l1")

    p = sch_pin(j1x, j1y, 0, -7.62, -2.54)
    sb.add_wire(p[0], p[1], p[0] - 10.16, p[1], "j1_p2a")
    sb.add_wire(p[0] - 10.16, p[1], p[0] - 10.16, p[1] + 7.62, "j1_p2b")
    sb.add_power("GND", p[0] - 10.16, p[1] + 7.62)
    # Shield Pin 7 -> GND
    p7 = sch_pin(j1x, j1y, 0, 0.0, -7.62)
    sb.add_wire(p7[0], p7[1], p7[0], p7[1] + 2.54, "j1_sh_a")
    sb.add_wire(p7[0], p7[1] + 2.54, p[0] - 10.16, p7[1] + 2.54, "j1_sh_b")
    sb.add_junction(p[0] - 10.16, p7[1] + 2.54, "j1_sh_j")

    p = sch_pin(j1x, j1y, 0, -7.62, 0.0)
    sb.add_wire(p[0], p[1], p[0] - 33.02, p[1], "j1_p4")
    sb.add_label("FT817_DATA_OUT_9600", p[0] - 33.02, p[1], justify="left", tag="j1_l4")
    sb.add_no_connect(*sch_pin(j1x, j1y, 0, -7.62, 2.54), "j1_nc6")

    # J2: Mini-DIN-8 Male Board-Mount Plug (ACC, Pin 1 -> FT817_13V8, Shield Pin 9 -> GND)
    j2x, j2y = 76.20, 205.74
    sb.add_symbol(
        lib_id="ft817pp:Mini-DIN-8_Shielded",
        ref="J2",
        value="FT817_ACC",
        x=j2x,
        y=j2y,
        rot=0,
        footprint="ft817pp:MD-8Pin_Reverse",
        pins=["1", "2", "3", "4", "5", "6", "7", "8", "9"],
        ref_offset=(0, -12.70),
        val_offset=(-15.24, -12.70),
        text_justify="right",
        description="Yaesu FT-817 ACC Male Plug (Mini-DIN-8 Board-Mount Reverse, Ref: BG6LH)",
    )
    # Pin 1 (+13.8V unswitched) -> FT817_13V8
    p1 = sch_pin(j2x, j2y, 0, 7.62, -2.54)
    sb.add_wire(p1[0], p1[1], p1[0] + 27.94, p1[1], "j2_p1")
    sb.add_label("FT817_13V8", p1[0] + 27.94, p1[1], justify="right", tag="j2_l1")

    # Pin 3 (GND) -> routed up/right cleanly clear of Pin 1 wire
    p3 = sch_pin(j2x, j2y, 0, 7.62, 0.0)
    sb.add_wire(p3[0], p3[1], p3[0] + 10.16, p3[1], "j2_p3a")
    sb.add_wire(p3[0] + 10.16, p3[1], p3[0] + 10.16, p3[1] - 7.62, "j2_p3b")
    sb.add_wire(p3[0] + 10.16, p3[1] - 7.62, p3[0] + 17.78, p3[1] - 7.62, "j2_p3c")
    sb.add_wire(p3[0] + 17.78, p3[1] - 7.62, p3[0] + 17.78, p3[1] - 5.08, "j2_p3d")
    sb.add_power("GND", p3[0] + 17.78, p3[1] - 5.08)

    # Shield Pin 9 -> GND right below
    p9 = sch_pin(j2x, j2y, 0, 2.54, -7.62)
    sb.add_wire(p9[0], p9[1], p9[0] + 7.62, p9[1], "j2_sh_a")
    sb.add_wire(p9[0] + 7.62, p9[1], p9[0] + 7.62, p9[1] + 5.08, "j2_sh_b")
    sb.add_power("GND", p9[0] + 7.62, p9[1] + 5.08)

    p = sch_pin(j2x, j2y, 0, 0.0, -7.62)
    sb.add_wire(p[0], p[1], p[0], p[1] + 7.62, "j2_p4a")
    sb.add_wire(p[0], p[1] + 7.62, p[0] + 30.48, p[1] + 7.62, "j2_p4b")
    sb.add_label("FT817_CAT_TXD", p[0] + 30.48, p[1] + 7.62, justify="right", tag="j2_l4")

    p = sch_pin(j2x, j2y, 0, -7.62, 0.0)
    sb.add_wire(p[0], p[1], p[0] - 25.40, p[1], "j2_p5")
    sb.add_label("FT817_CAT_RXD", p[0] - 25.40, p[1], justify="left", tag="j2_l5")

    for pnum, (lx, ly) in [
        ("2", (-7.62, -2.54)),
        ("6", (7.62, 2.54)),
        ("7", (0.0, 7.62)),
        ("8", (-7.62, 2.54)),
    ]:
        sb.add_no_connect(*sch_pin(j2x, j2y, 0, lx, ly), f"j2_nc_{pnum}")

    # H1: FT-817 Rear Panel M8 GND Thumbscrew Anchor Pad
    h1x, h1y = 132.08, 205.74
    sb.add_symbol(
        lib_id="Mechanical:MountingHole_Pad",
        ref="H1",
        value="FT817_GND_LUG",
        x=h1x,
        y=h1y,
        rot=0,
        footprint="ft817pp:FT-817_GND_terminal_8.4mm_M8_Pad_TopBottom",
        pins=["1"],
        ref_offset=(0, -6.35),
        val_offset=(0, -3.81),
        in_bom=False,
        description="FT-817 Rear GND Thumbscrew Anchor Hole (M8, Ref: BG6LH)",
    )
    h1p = sch_pin(h1x, h1y, 0, 0.0, -2.54)
    sb.add_wire(h1p[0], h1p[1], h1p[0], h1p[1] + 5.08, "h1_gnd_w")
    sb.add_power("GND", h1p[0], h1p[1] + 5.08)

    sb.add_text("PCB Mount: J1 & J2 on F.Cu (0 deg, plugs face B.Cu), pitch = 15.875mm (Ref: BG6LH)", 20.32, 223.52, size=1.143)

    # -------------------------------------------------------------------------
    # Box 1A (Top-Right): RX 1200bps Audio Pre-Amp (AO3400A, R5=3.3k -> D0)
    # -------------------------------------------------------------------------
    sb.add_box(154.94, 17.78, 398.78, 91.44, "box_rx")
    sb.add_text("1A. RX 1200bps Pre-Amp: AO3400A (R5=3.3k, R2=1M/R3=1M, Gain ~2.8x, Vd=2.02V -> D0)", 157.48, 20.32, bold=True)

    c1x, c1y = 205.74, 60.96
    sb.add_symbol("Device:C", "C1", "1uF", c1x, c1y, 90, "Capacitor_SMD:C_0603_1608Metric", ["1", "2"],
                  ref_offset=(0, -3.81), val_offset=(0, 4.45), description="RX 1200bps DC-Blocking Cap")
    c1_p1 = sch_pin(c1x, c1y, 90, 0, 3.81)
    c1_p2 = sch_pin(c1x, c1y, 90, 0, -3.81)
    sb.add_wire(160.02, c1_p1[1], c1_p1[0], c1_p1[1], "rx_in_w")
    sb.add_label("FT817_DATA_OUT_1200", 160.02, c1_p1[1], justify="left", tag="rx_in_l")

    gx, gy = 226.06, 60.96
    sb.add_wire(c1_p2[0], c1_p2[1], gx, gy, "rx_c1_g")

    r3x, r3y = gx, 76.20
    sb.add_symbol("Device:R", "R3", "1M", r3x, r3y, 0, "Resistor_SMD:R_0603_1608Metric", ["1", "2"],
                  ref_offset=(3.18, -1.27), val_offset=(3.18, 1.27), text_justify="left", description="Q1 Gate Bias Lower Resistor")
    sb.add_wire(gx, gy, *sch_pin(r3x, r3y, 0, 0, 3.81), "rx_g_r3")
    sb.add_junction(gx, gy, "rx_g_j1")
    sb.add_wire(*sch_pin(r3x, r3y, 0, 0, -3.81), gx, 86.36, "rx_r3_gnd")
    sb.add_power("GND", gx, 86.36)

    r2x, r2y = 246.38, 53.34
    sb.add_symbol("Device:R", "R2", "1M", r2x, r2y, 0, "Resistor_SMD:R_0603_1608Metric", ["1", "2"],
                  ref_offset=(-3.18, -1.27), val_offset=(-3.18, 1.27), text_justify="right", description="Q1 Drain-Gate Self-Bias Resistor")
    r2_p1 = sch_pin(r2x, r2y, 0, 0, 3.81)
    r2_p2 = sch_pin(r2x, r2y, 0, 0, -3.81)

    q1x, q1y = 269.24, 60.96
    sb.add_symbol("Transistor_FET:Q_NMOS_GSD", "Q1", "AO3400A", q1x, q1y, 0, "Package_TO_SOT_SMD:SOT-23", ["1", "2", "3"],
                  ref_offset=(8.89, -1.27), val_offset=(8.89, 1.27), text_justify="left", description="N-Channel MOSFET RX 1200bps Pre-Amp (SOT-23)")
    q1_g = sch_pin(q1x, q1y, 0, -5.08, 0.0)
    q1_d = sch_pin(q1x, q1y, 0, 2.54, 5.08)
    q1_s = sch_pin(q1x, q1y, 0, 2.54, -5.08)

    sb.add_wire(gx, gy, r2x, gy, "rx_g_r2x")
    sb.add_wire(r2x, gy, q1_g[0], q1_g[1], "rx_r2x_q1g")
    sb.add_wire(r2x, r2_p2[1], r2x, gy, "rx_r2_g")
    sb.add_junction(r2x, gy, "rx_g_j2")

    dx, dy = q1_d[0], 45.72
    r1x, r1y = dx, 35.56
    sb.add_symbol("Device:R", "R1", "10k", r1x, r1y, 0, "Resistor_SMD:R_0603_1608Metric", ["1", "2"],
                  ref_offset=(3.18, -1.27), val_offset=(3.18, 1.27), text_justify="left", description="Q1 Drain Load Resistor")
    r1_p1 = sch_pin(r1x, r1y, 0, 0, 3.81)
    r1_p2 = sch_pin(r1x, r1y, 0, 0, -3.81)
    sb.add_wire(r1_p1[0], r1_p1[1], r1_p1[0], 29.21, "rx_r1_3v3")
    sb.add_power("+3V3", r1_p1[0], 29.21)
    sb.add_wire(r1_p2[0], r1_p2[1], dx, dy, "rx_r1_d")
    sb.add_wire(dx, dy, q1_d[0], q1_d[1], "rx_d_q1d")
    sb.add_wire(r2x, r2_p1[1], r2x, dy, "rx_r2_top")
    sb.add_wire(r2x, dy, dx, dy, "rx_r2_d")
    sb.add_junction(dx, dy, "rx_d_j1")

    r5x, r5y = q1_s[0], 76.20
    sb.add_symbol("Device:R", "R5", "3.3k", r5x, r5y, 0, "Resistor_SMD:R_0603_1608Metric", ["1", "2"],
                  ref_offset=(3.18, -1.27), val_offset=(3.18, 1.27), text_justify="left", description="Q1 Source Degeneration (Verified 3.3k, Gain~2.8x)")
    sb.add_wire(q1_s[0], q1_s[1], *sch_pin(r5x, r5y, 0, 0, 3.81), "rx_s_r5")
    sb.add_wire(*sch_pin(r5x, r5y, 0, 0, -3.81), r5x, 86.36, "rx_r5_gnd")
    sb.add_power("GND", r5x, 86.36)

    r4x, r4y = 309.88, dy
    sb.add_symbol("Device:R", "R4", "1k", r4x, r4y, 90, "Resistor_SMD:R_0603_1608Metric", ["1", "2"],
                  ref_offset=(0, -3.81), val_offset=(0, 3.81), description="RX 1200bps Anti-Aliasing Series Resistor")
    r4_p1 = sch_pin(r4x, r4y, 90, 0, 3.81)
    r4_p2 = sch_pin(r4x, r4y, 90, 0, -3.81)
    sb.add_wire(dx, dy, r4_p1[0], r4_p1[1], "rx_d_r4")

    c2x, c2y = 335.28, 60.96
    sb.add_symbol("Device:C", "C2", "1nF", c2x, c2y, 0, "Capacitor_SMD:C_0603_1608Metric", ["1", "2"],
                  ref_offset=(3.81, -1.27), val_offset=(3.81, 1.27), text_justify="left", description="RX 1200bps Anti-Aliasing Filter Cap (~14.5kHz)")
    sb.add_wire(r4_p2[0], dy, c2x, dy, "rx_r4_c2")
    sb.add_wire(c2x, dy, *sch_pin(c2x, c2y, 0, 0, 3.81), "rx_c2_top")
    sb.add_junction(c2x, dy, "rx_c2_j")
    sb.add_wire(*sch_pin(c2x, c2y, 0, 0, -3.81), c2x, 86.36, "rx_c2_gnd")
    sb.add_power("GND", c2x, 86.36)
    sb.add_wire(c2x, dy, 391.16, dy, "rx_out_w")
    sb.add_label("AUDIO_ADC_1200", 391.16, dy, justify="right", tag="rx_out_l")

    # -------------------------------------------------------------------------
    # Box 1B (Upper-Mid-Right): RX 9600bps Pre-Amp (AO3400A, 500mVpp -> 1.3Vpp -> D2)
    # -------------------------------------------------------------------------
    yoff = 78.74
    sb.add_box(154.94, 17.78 + yoff, 398.78, 91.44 + yoff, "box_rx96")
    sb.add_text("1B. RX 9600bps Pre-Amp: AO3400A (R22=3.3k, R20=470k/R21=1M, Gain ~2.6x -> 1.3Vpp, Vd~1.7V, 1.3Hz-14.5kHz -> D2)", 157.48, 20.32 + yoff, bold=True)

    c8x, c8y = 205.74, 60.96 + yoff
    sb.add_symbol("Device:C", "C8", "1uF", c8x, c8y, 90, "Capacitor_SMD:C_0603_1608Metric", ["1", "2"],
                  ref_offset=(0, -3.81), val_offset=(0, 4.45), description="RX 9600bps DC-Blocking Cap (-3dB @ 1.3Hz)")
    c8_p1 = sch_pin(c8x, c8y, 90, 0, 3.81)
    c8_p2 = sch_pin(c8x, c8y, 90, 0, -3.81)
    sb.add_wire(160.02, c8_p1[1], c8_p1[0], c8_p1[1], "rx96_in_w")
    sb.add_label("FT817_DATA_OUT_9600", 160.02, c8_p1[1], justify="left", tag="rx96_in_l")

    gx9, gy9 = 226.06, 60.96 + yoff
    sb.add_wire(c8_p2[0], c8_p2[1], gx9, gy9, "rx96_c8_g")

    r21x, r21y = gx9, 76.20 + yoff
    sb.add_symbol("Device:R", "R21", "1M", r21x, r21y, 0, "Resistor_SMD:R_0603_1608Metric", ["1", "2"],
                  ref_offset=(3.18, -1.27), val_offset=(3.18, 1.27), text_justify="left", description="Q3 Gate Bias Lower Resistor")
    sb.add_wire(gx9, gy9, *sch_pin(r21x, r21y, 0, 0, 3.81), "rx96_g_r21")
    sb.add_junction(gx9, gy9, "rx96_g_j1")
    sb.add_wire(*sch_pin(r21x, r21y, 0, 0, -3.81), gx9, 86.36 + yoff, "rx96_r21_gnd")
    sb.add_power("GND", gx9, 86.36 + yoff)

    r20x, r20y = 246.38, 53.34 + yoff
    sb.add_symbol("Device:R", "R20", "470k", r20x, r20y, 0, "Resistor_SMD:R_0603_1608Metric", ["1", "2"],
                  ref_offset=(-3.18, -1.27), val_offset=(-3.18, 1.27), text_justify="right", description="Q3 Drain-Gate Self-Bias Resistor (Centers Vd~1.7V for ADC1)")
    r20_p1 = sch_pin(r20x, r20y, 0, 0, 3.81)
    r20_p2 = sch_pin(r20x, r20y, 0, 0, -3.81)

    q3x, q3y = 269.24, 60.96 + yoff
    sb.add_symbol("Transistor_FET:Q_NMOS_GSD", "Q3", "AO3400A", q3x, q3y, 0, "Package_TO_SOT_SMD:SOT-23", ["1", "2", "3"],
                  ref_offset=(8.89, -1.27), val_offset=(8.89, 1.27), text_justify="left", description="N-Channel MOSFET RX 9600bps Pre-Amp (SOT-23)")
    q3_g = sch_pin(q3x, q3y, 0, -5.08, 0.0)
    q3_d = sch_pin(q3x, q3y, 0, 2.54, 5.08)
    q3_s = sch_pin(q3x, q3y, 0, 2.54, -5.08)

    sb.add_wire(gx9, gy9, r20x, gy9, "rx96_g_r20x")
    sb.add_wire(r20x, gy9, q3_g[0], q3_g[1], "rx96_r20x_q3g")
    sb.add_wire(r20x, r20_p2[1], r20x, gy9, "rx96_r20_g")
    sb.add_junction(r20x, gy9, "rx96_g_j2")

    dx9, dy9 = q3_d[0], 45.72 + yoff
    r19x, r19y = dx9, 35.56 + yoff
    sb.add_symbol("Device:R", "R19", "10k", r19x, r19y, 0, "Resistor_SMD:R_0603_1608Metric", ["1", "2"],
                  ref_offset=(3.18, -1.27), val_offset=(3.18, 1.27), text_justify="left", description="Q3 Drain Load Resistor")
    r19_p1 = sch_pin(r19x, r19y, 0, 0, 3.81)
    r19_p2 = sch_pin(r19x, r19y, 0, 0, -3.81)
    sb.add_wire(r19_p1[0], r19_p1[1], r19_p1[0], 29.21 + yoff, "rx96_r19_3v3")
    sb.add_power("+3V3", r19_p1[0], 29.21 + yoff)
    sb.add_wire(r19_p2[0], r19_p2[1], dx9, dy9, "rx96_r19_d")
    sb.add_wire(dx9, dy9, q3_d[0], q3_d[1], "rx96_d_q3d")
    sb.add_wire(r20x, r20_p1[1], r20x, dy9, "rx96_r20_top")
    sb.add_wire(r20x, dy9, dx9, dy9, "rx96_r20_d")
    sb.add_junction(dx9, dy9, "rx96_d_j1")

    r22x, r22y = q3_s[0], 76.20 + yoff
    sb.add_symbol("Device:R", "R22", "3.3k", r22x, r22y, 0, "Resistor_SMD:R_0603_1608Metric", ["1", "2"],
                  ref_offset=(3.18, -1.27), val_offset=(3.18, 1.27), text_justify="left", description="Q3 Source Degeneration (Gain ~2.6x, 500mVpp -> 1.3Vpp)")
    sb.add_wire(q3_s[0], q3_s[1], *sch_pin(r22x, r22y, 0, 0, 3.81), "rx96_s_r22")
    sb.add_wire(*sch_pin(r22x, r22y, 0, 0, -3.81), r22x, 86.36 + yoff, "rx96_r22_gnd")
    sb.add_power("GND", r22x, 86.36 + yoff)

    r18x, r18y = 309.88, dy9
    sb.add_symbol("Device:R", "R18", "1k", r18x, r18y, 90, "Resistor_SMD:R_0603_1608Metric", ["1", "2"],
                  ref_offset=(0, -3.81), val_offset=(0, 3.81), description="RX 9600bps Anti-Aliasing Series Resistor")
    r18_p1 = sch_pin(r18x, r18y, 90, 0, 3.81)
    r18_p2 = sch_pin(r18x, r18y, 90, 0, -3.81)
    sb.add_wire(dx9, dy9, r18_p1[0], r18_p1[1], "rx96_d_r18")

    c9x, c9y = 335.28, 60.96 + yoff
    sb.add_symbol("Device:C", "C9", "1nF", c9x, c9y, 0, "Capacitor_SMD:C_0603_1608Metric", ["1", "2"],
                  ref_offset=(3.81, -1.27), val_offset=(3.81, 1.27), text_justify="left", description="RX 9600bps Anti-Aliasing Cap (~14.5kHz)")
    sb.add_wire(r18_p2[0], dy9, c9x, dy9, "rx96_r18_c9")
    sb.add_wire(c9x, dy9, *sch_pin(c9x, c9y, 0, 0, 3.81), "rx96_c9_top")
    sb.add_junction(c9x, dy9, "rx96_c9_j")
    sb.add_wire(*sch_pin(c9x, c9y, 0, 0, -3.81), c9x, 86.36 + yoff, "rx96_c9_gnd")
    sb.add_power("GND", c9x, 86.36 + yoff)
    sb.add_wire(c9x, dy9, 391.16, dy9, "rx96_out_w")
    sb.add_label("AUDIO_ADC_9600", 391.16, dy9, justify="right", tag="rx96_out_l")

    # -------------------------------------------------------------------------
    # Box 2 (Lower-Right): Wideband TX Audio LPF + 1/17 Attenuator (1200/9600bps)
    # -------------------------------------------------------------------------
    sb.add_box(154.94, 175.26, 398.78, 223.52, "box_tx")
    sb.add_text("2. Wideband TX 2nd-Order RC LPF (1200/9600bps: -1.4dB@4.8kHz, -49dB@312kHz) + 1/17 Atten (~196mVpp)", 157.48, 177.80, bold=True)

    tx_y = 190.50
    tx_gnd_y = 218.44

    r6x = 198.12
    sb.add_symbol("Device:R", "R6", "2.2k", r6x, tx_y, 90, "Resistor_SMD:R_0603_1608Metric", ["1", "2"],
                  ref_offset=(0, -3.81), val_offset=(0, 3.81), description="TX 2nd-Order LPF Stage 1 Resistor")
    r6_p1 = sch_pin(r6x, tx_y, 90, 0, 3.81)
    r6_p2 = sch_pin(r6x, tx_y, 90, 0, -3.81)
    sb.add_wire(167.64, tx_y, r6_p1[0], tx_y, "tx_in_w")
    sb.add_label("AUDIO_DAC", 167.64, tx_y, justify="left", tag="tx_in_l")

    c3x = 220.98
    sb.add_symbol("Device:C", "C3", "4.7nF", c3x, 203.20, 0, "Capacitor_SMD:C_0603_1608Metric", ["1", "2"],
                  ref_offset=(3.81, -1.27), val_offset=(3.81, 1.27), text_justify="left", description="TX Wideband LPF Stage 1 Cap (1200/9600bps)")
    sb.add_wire(r6_p2[0], tx_y, c3x, tx_y, "tx_r6_c3")
    sb.add_wire(c3x, tx_y, *sch_pin(c3x, 203.20, 0, 0, 3.81), "tx_c3_t")
    sb.add_junction(c3x, tx_y, "tx_c3_j")
    sb.add_wire(*sch_pin(c3x, 203.20, 0, 0, -3.81), c3x, tx_gnd_y, "tx_c3_g")
    sb.add_power("GND", c3x, tx_gnd_y)

    r7x = 246.38
    sb.add_symbol("Device:R", "R7", "2.2k", r7x, tx_y, 90, "Resistor_SMD:R_0603_1608Metric", ["1", "2"],
                  ref_offset=(0, -3.81), val_offset=(0, 3.81), description="TX 2nd-Order LPF Stage 2 Resistor")
    r7_p1 = sch_pin(r7x, tx_y, 90, 0, 3.81)
    r7_p2 = sch_pin(r7x, tx_y, 90, 0, -3.81)
    sb.add_wire(c3x, tx_y, r7_p1[0], tx_y, "tx_c3_r7")

    c4x = 269.24
    sb.add_symbol("Device:C", "C4", "4.7nF", c4x, 203.20, 0, "Capacitor_SMD:C_0603_1608Metric", ["1", "2"],
                  ref_offset=(3.81, -1.27), val_offset=(3.81, 1.27), text_justify="left", description="TX Wideband LPF Stage 2 Cap (1200/9600bps)")
    sb.add_wire(r7_p2[0], tx_y, c4x, tx_y, "tx_r7_c4")
    sb.add_wire(c4x, tx_y, *sch_pin(c4x, 203.20, 0, 0, 3.81), "tx_c4_t")
    sb.add_junction(c4x, tx_y, "tx_c4_j")
    sb.add_wire(*sch_pin(c4x, 203.20, 0, 0, -3.81), c4x, tx_gnd_y, "tx_c4_g")
    sb.add_power("GND", c4x, tx_gnd_y)

    r8x = 294.64
    sb.add_symbol("Device:R", "R8", "10k", r8x, tx_y, 90, "Resistor_SMD:R_0603_1608Metric", ["1", "2"],
                  ref_offset=(0, -3.81), val_offset=(0, 3.81), description="TX Attenuator Series Resistor (1/17 -> 196mVpp for 1200/9600bps)")
    r8_p1 = sch_pin(r8x, tx_y, 90, 0, 3.81)
    r8_p2 = sch_pin(r8x, tx_y, 90, 0, -3.81)
    sb.add_wire(c4x, tx_y, r8_p1[0], tx_y, "tx_c4_r8")

    r9x = 317.50
    sb.add_symbol("Device:R", "R9", "1k", r9x, 203.20, 0, "Resistor_SMD:R_0603_1608Metric", ["1", "2"],
                  ref_offset=(3.18, -1.27), val_offset=(3.18, 1.27), text_justify="left", description="TX Attenuator Shunt Resistor")
    sb.add_wire(r8_p2[0], tx_y, r9x, tx_y, "tx_r8_r9")
    sb.add_wire(r9x, tx_y, *sch_pin(r9x, 203.20, 0, 0, 3.81), "tx_r9_t")
    sb.add_junction(r9x, tx_y, "tx_r9_j")
    sb.add_wire(*sch_pin(r9x, 203.20, 0, 0, -3.81), r9x, tx_gnd_y, "tx_r9_g")
    sb.add_power("GND", r9x, tx_gnd_y)

    c5x = 342.90
    sb.add_symbol("Device:C", "C5", "4.7uF", c5x, tx_y, 90, "Capacitor_SMD:C_0603_1608Metric", ["1", "2"],
                  ref_offset=(0, -3.81), val_offset=(0, 4.45), description="TX Wideband DC-Blocking Cap (-3dB @ 3.1Hz for 9600bps G3RUH)")
    c5_p1 = sch_pin(c5x, tx_y, 90, 0, 3.81)
    c5_p2 = sch_pin(c5x, tx_y, 90, 0, -3.81)
    sb.add_wire(r9x, tx_y, c5_p1[0], tx_y, "tx_r9_c5")
    sb.add_wire(c5_p2[0], tx_y, 386.08, tx_y, "tx_out_w")
    sb.add_label("FT817_DATA_IN", 386.08, tx_y, justify="right", tag="tx_out_l")

    # -------------------------------------------------------------------------
    # Box 3 (Bottom-Left): Hardware PTT Driver (AO3400A, D4 High=TX)
    # -------------------------------------------------------------------------
    sb.add_box(17.78, 231.14, 144.78, 281.94, "box_ptt")
    sb.add_text("3. Hardware PTT Driver (AO3400A, D4 High=TX)", 20.32, 233.68, bold=True)

    ptt_y = 256.54
    r10x = 50.80
    sb.add_symbol("Device:R", "R10", "1k", r10x, ptt_y, 90, "Resistor_SMD:R_0603_1608Metric", ["1", "2"],
                  ref_offset=(0, -3.81), val_offset=(0, 3.81), description="PTT Gate Series Resistor")
    r10_p1 = sch_pin(r10x, ptt_y, 90, 0, 3.81)
    r10_p2 = sch_pin(r10x, ptt_y, 90, 0, -3.81)
    sb.add_wire(22.86, ptt_y, r10_p1[0], ptt_y, "ptt_in_w")
    sb.add_label("PTT_CTRL", 22.86, ptt_y, justify="left", tag="ptt_in_l")

    r11x = 66.04
    sb.add_symbol("Device:R", "R11", "100k", r11x, 266.70, 0, "Resistor_SMD:R_0603_1608Metric", ["1", "2"],
                  ref_offset=(-3.18, -1.27), val_offset=(-3.18, 1.27), text_justify="right", description="PTT Gate Pull-Down Safety Resistor")
    sb.add_wire(r10_p2[0], ptt_y, r11x, ptt_y, "ptt_r10_r11")
    sb.add_wire(r11x, ptt_y, *sch_pin(r11x, 266.70, 0, 0, 3.81), "ptt_r11_t")
    sb.add_junction(r11x, ptt_y, "ptt_r11_j")
    sb.add_wire(*sch_pin(r11x, 266.70, 0, 0, -3.81), r11x, 276.86, "ptt_r11_g")
    sb.add_power("GND", r11x, 276.86)

    q2x, q2y = 83.82, ptt_y
    sb.add_symbol("Transistor_FET:Q_NMOS_GSD", "Q2", "AO3400A", q2x, q2y, 0, "Package_TO_SOT_SMD:SOT-23", ["1", "2", "3"],
                  ref_offset=(8.89, -1.27), val_offset=(8.89, 1.27), text_justify="left", description="N-Channel MOSFET PTT Open-Drain Switch (SOT-23)")
    q2_g = sch_pin(q2x, q2y, 0, -5.08, 0.0)
    q2_d = sch_pin(q2x, q2y, 0, 2.54, 5.08)
    q2_s = sch_pin(q2x, q2y, 0, 2.54, -5.08)
    sb.add_wire(r11x, ptt_y, q2_g[0], q2_g[1], "ptt_r11_q2g")
    sb.add_wire(q2_s[0], q2_s[1], q2_s[0], 276.86, "ptt_q2s_g")
    sb.add_power("GND", q2_s[0], 276.86)

    r12x, r12y = 104.14, 243.84
    sb.add_symbol("Device:R", "R12", "100", r12x, r12y, 90, "Resistor_SMD:R_0603_1608Metric", ["1", "2"],
                  ref_offset=(0, -3.81), val_offset=(0, 3.81), description="PTT Drain Protection Resistor")
    r12_p1 = sch_pin(r12x, r12y, 90, 0, 3.81)
    r12_p2 = sch_pin(r12x, r12y, 90, 0, -3.81)
    sb.add_wire(q2_d[0], q2_d[1], q2_d[0], r12y, "ptt_q2d_u")
    sb.add_wire(q2_d[0], r12y, r12_p1[0], r12y, "ptt_q2d_r12")
    sb.add_wire(r12_p2[0], r12y, 139.70, r12y, "ptt_out_w")
    sb.add_label("FT817_PTT", 139.70, r12y, justify="right", tag="ptt_out_l")

    # -------------------------------------------------------------------------
    # Box 4 (Bottom-Center, cleanly LEFT of Title Block X=300..410): CAT Level Match
    # -------------------------------------------------------------------------
    sb.add_box(154.94, 228.60, 287.02, 281.94, "box_cat")
    sb.add_text("4. CAT Level Match & Edge Filter (UART1 D5=TX / D3=RX)", 157.48, 231.14, bold=True)

    ct_y = 241.30
    r13x = 193.04
    sb.add_symbol("Device:R", "R13", "1k", r13x, ct_y, 90, "Resistor_SMD:R_0603_1608Metric", ["1", "2"],
                  ref_offset=(0, -3.81), val_offset=(0, 3.81), description="CAT TX Edge-Smoothing Series Resistor")
    r13_p1 = sch_pin(r13x, ct_y, 90, 0, 3.81)
    r13_p2 = sch_pin(r13x, ct_y, 90, 0, -3.81)
    sb.add_wire(162.56, ct_y, r13_p1[0], ct_y, "cat_tx_in")
    sb.add_label("CAT_TX", 162.56, ct_y, justify="left", tag="cat_tx_l")

    c6x = 218.44
    sb.add_symbol("Device:C", "C6", "220pF", c6x, 248.92, 0, "Capacitor_SMD:C_0603_1608Metric", ["1", "2"],
                  ref_offset=(3.81, -1.27), val_offset=(3.81, 1.27), text_justify="left", description="CAT TX RF Filter Cap")
    sb.add_wire(r13_p2[0], ct_y, c6x, ct_y, "cat_r13_c6")
    sb.add_wire(c6x, ct_y, *sch_pin(c6x, 248.92, 0, 0, 3.81), "cat_c6_t")
    sb.add_junction(c6x, ct_y, "cat_c6_j")
    sb.add_wire(*sch_pin(c6x, 248.92, 0, 0, -3.81), c6x, 256.54, "cat_c6_g")
    sb.add_power("GND", c6x, 256.54)
    sb.add_wire(c6x, ct_y, 279.40, ct_y, "cat_tx_out")
    sb.add_label("FT817_CAT_RXD", 279.40, ct_y, justify="right", tag="cat_tx_out_l")

    cr_y = 264.16
    r14x = 193.04
    sb.add_symbol("Device:R", "R14", "10k", r14x, cr_y, 90, "Resistor_SMD:R_0603_1608Metric", ["1", "2"],
                  ref_offset=(0, -3.81), val_offset=(0, 3.81), description="CAT RX 5V->3.3V Divider Upper Resistor")
    r14_p1 = sch_pin(r14x, cr_y, 90, 0, 3.81)
    r14_p2 = sch_pin(r14x, cr_y, 90, 0, -3.81)
    sb.add_wire(162.56, cr_y, r14_p1[0], cr_y, "cat_rx_in")
    sb.add_label("FT817_CAT_TXD", 162.56, cr_y, justify="left", tag="cat_rx_in_l")

    r15x = 213.36
    sb.add_symbol("Device:R", "R15", "20k", r15x, 271.78, 0, "Resistor_SMD:R_0603_1608Metric", ["1", "2"],
                  ref_offset=(-3.18, -1.27), val_offset=(-3.18, 1.27), text_justify="right", description="CAT RX 5V->3.3V Divider Lower Resistor")
    sb.add_wire(r14_p2[0], cr_y, r15x, cr_y, "cat_r14_r15")
    sb.add_wire(r15x, cr_y, *sch_pin(r15x, 271.78, 0, 0, 3.81), "cat_r15_t")
    sb.add_junction(r15x, cr_y, "cat_r15_j")
    sb.add_wire(*sch_pin(r15x, 271.78, 0, 0, -3.81), r15x, 276.86, "cat_r15_g")
    sb.add_power("GND", r15x, 276.86)

    c7x = 233.68
    sb.add_symbol("Device:C", "C7", "100pF", c7x, 271.78, 0, "Capacitor_SMD:C_0603_1608Metric", ["1", "2"],
                  ref_offset=(3.81, -1.27), val_offset=(3.81, 1.27), text_justify="left", description="CAT RX RF Filter Cap")
    sb.add_wire(r15x, cr_y, c7x, cr_y, "cat_r15_c7")
    sb.add_wire(c7x, cr_y, *sch_pin(c7x, 271.78, 0, 0, 3.81), "cat_c7_t")
    sb.add_junction(c7x, cr_y, "cat_c7_j")
    sb.add_wire(*sch_pin(c7x, 271.78, 0, 0, -3.81), c7x, 276.86, "cat_c7_g")
    sb.add_power("GND", c7x, 276.86)

    sb.add_wire(c7x, cr_y, 279.40, cr_y, "cat_rx_out")
    sb.add_label("CAT_RX", 279.40, cr_y, justify="right", tag="cat_rx_out_l")

    # =========================================================================
    # Write .kicad_sch
    # =========================================================================
    sch_content = "\n".join([
        '(kicad_sch',
        '\t(version 20260306)',
        '\t(generator "eeschema")',
        '\t(generator_version "10.0")',
        f'\t(uuid "{sb.root_uuid}")',
        '\t(paper "A3")',
        '\t(title_block',
        '\t\t(title "ft817pp - XIAO ESP32-C3 BLE Bridge (1200+9600)")',
        '\t\t(date "2026-12-08")',
        '\t\t(rev "v1.3")',
        '\t\t(comment 1 "PWR: ACC +13.8V -> F1/D1 -> TPS7B8650 5V LDO (TXD EN) -> D2 -> 5V")',
        '\t\t(comment 2 "RX: 1200bps AO3400A (R2=1M)->D0 | 9600bps AO3400A (R20=470k, ~1.3Vpp)->D2")',
        '\t\t(comment 3 "TX: 312.5kHz SD-PWM -> 4.7nF Wideband LPF + 1/17 Atten (~196mVpp) -> DATA Pin 1")',
        '\t\t(comment 4 "PTT: D4->AO3400A->DATA Pin 3 | CAT: UART1 D5(TX)/D3(RX)->ACC Pin 5/4")',
        '\t)',
        '\t(lib_symbols',
        "\n".join(lib_blocks),
        '\t)',
        "\n".join(sb.items),
        '\t(sheet_instances',
        '\t\t(path "/" (page "1"))',
        '\t)',
        ')',
        '',
    ])
    (OUT_DIR / "ft817pp.kicad_sch").write_text(sch_content, encoding="utf-8")

    # Local symbol library ft817pp.kicad_sym + sym-lib-table
    sym_lib = "\n".join([
        '(kicad_symbol_lib',
        '\t(version 20241209)',
        '\t(generator "ft817pp_export")',
        '\t(generator_version "1.2")',
        make_xiao_symbol("Seeed_XIAO_ESP32C3"),
        make_tps7b8650_symbol("TPS7B8650QKVURQ1"),
        make_shielded_minidin_symbol("Mini-DIN-6", "Mini-DIN-6_Shielded", "7", 0.0, -7.62, "ft817pp:MD-6Pin_Reverse"),
        make_shielded_minidin_symbol("Mini-DIN-8", "Mini-DIN-8_Shielded", "9", 2.54, -7.62, "ft817pp:MD-8Pin_Reverse"),
        ')',
        '',
    ])
    (OUT_DIR / "ft817pp.kicad_sym").write_text(sym_lib, encoding="utf-8")

    sym_lib_table = (
        '(sym_lib_table\n'
        '  (version 7)\n'
        '  (lib (name "ft817pp")(type "KiCad")(uri "${KIPRJMOD}/ft817pp.kicad_sym")(options "")(descr "Local ft817pp symbols"))\n'
        ')\n'
    )
    (OUT_DIR / "sym-lib-table").write_text(sym_lib_table, encoding="utf-8")

    # Project file, fp-lib-table, XIAO footprint, PCB skeleton, BOM
    pro = {
        "board": {"design_settings": {"defaults": {"board_outline_line_width": 0.1}}},
        "meta": {"filename": "ft817pp.kicad_pro", "version": 3},
        "net_settings": {"classes": [{"name": "Default", "clearance": 0.2, "track_width": 0.25}]},
        "schematic": {
            "drawing": {"default_line_thickness": 6.0, "default_text_size": 50.0},
            "meta": {"version": 1},
        },
    }
    (OUT_DIR / "ft817pp.kicad_pro").write_text(json.dumps(pro, indent=2) + "\n", encoding="utf-8")

    fp_lib_table = (
        '(fp_lib_table\n'
        '  (version 7)\n'
        '  (lib (name "ft817pp")(type "KiCad")(uri "${KIPRJMOD}/ft817pp.pretty")(options "")(descr "Local ft817pp footprints"))\n'
        ')\n'
    )
    (OUT_DIR / "fp-lib-table").write_text(fp_lib_table, encoding="utf-8")

    pretty_dir = OUT_DIR / "ft817pp.pretty"
    pretty_dir.mkdir(exist_ok=True)
    xiao_pads = []
    for i in range(7):
        y = round(-7.62 + i * 2.54, 2)
        xiao_pads.append(
            f'  (pad "{i+1}" thru_hole oval (at -7.62 {y:.2f}) (size 2.2 1.7) (drill 1.0) (layers "*.Cu" "*.Mask"))'
        )
        xiao_pads.append(
            f'  (pad "{14-i}" thru_hole oval (at 7.62 {y:.2f}) (size 2.2 1.7) (drill 1.0) (layers "*.Cu" "*.Mask"))'
        )
    xiao_fp = "\n".join([
        '(footprint "Seeed_XIAO_ESP32C3"',
        '  (version 20241229)',
        '  (generator "ft817pp_export")',
        '  (layer "F.Cu")',
        '  (descr "Seeed Studio XIAO ESP32-C3 14-pin Module (17.78x21.0mm, 2.54mm pitch)")',
        '  (property "Reference" "REF**" (at 0 -12.0) (layer "F.SilkS") (effects (font (size 1 1) (thickness 0.15))))',
        '  (property "Value" "Seeed_XIAO_ESP32C3" (at 0 12.0) (layer "F.Fab") (effects (font (size 1 1) (thickness 0.15))))',
        '  (fp_rect (start -8.89 -10.5) (end 8.89 10.5) (stroke (width 0.15) (type solid)) (fill none) (layer "F.SilkS"))',
        '  (fp_rect (start -4.5 -11.2) (end 4.5 -7.5) (stroke (width 0.12) (type solid)) (fill none) (layer "F.Fab"))',
        '  (fp_text user "USB-C" (at 0 -9.2) (layer "F.Fab") (effects (font (size 0.8 0.8) (thickness 0.12))))',
        *xiao_pads,
        ')',
        '',
    ])
    (pretty_dir / "Seeed_XIAO_ESP32C3.kicad_mod").write_text(xiao_fp, encoding="utf-8")

    # Board-mount Mini-DIN-6 & Mini-DIN-8 Male Reverse Plug footprints
    # Adapted from BG6LH/FT-81x-BT-DIGI-Adaptor (CC BY-NC-SA 4.0)
    md6_fp = "\n".join([
        '(footprint "MD-6Pin_Reverse"',
        '  (version 20241229)',
        '  (generator "ft817pp_export")',
        '  (layer "F.Cu")',
        '  (descr "6-pin Mini-DIN Male Vertical Board-Mount Reverse Plug for FT-817 DATA (Ref: BG6LH, CC BY-NC-SA 4.0)")',
        '  (tags "Mini-DIN 6-pin Male Reverse FT-817 DATA")',
        '  (attr through_hole)',
        '  (property "Reference" "REF**" (at 0 6.2) (layer "F.SilkS") (effects (font (size 1 1) (thickness 0.15))))',
        '  (property "Value" "MD-6Pin_Reverse" (at 0 8.0) (layer "F.Fab") (effects (font (size 1 1) (thickness 0.15))))',
        '  (fp_text user "1" (at 2.032 2.921) (layer "F.SilkS") (effects (font (size 1 1) (thickness 0.1)) (justify left bottom)))',
        '  (fp_text user "2" (at -2.921 3.048) (layer "F.SilkS") (effects (font (size 1 1) (thickness 0.1)) (justify left bottom)))',
        '  (fp_text user "3" (at 3.302 1.016) (layer "F.SilkS") (effects (font (size 1 1) (thickness 0.1)) (justify left bottom)))',
        '  (fp_text user "4" (at -4.191 1.016) (layer "F.SilkS") (effects (font (size 1 1) (thickness 0.1)) (justify left bottom)))',
        '  (fp_text user "5" (at 2.921 -0.889) (layer "F.SilkS") (effects (font (size 1 1) (thickness 0.1)) (justify left bottom)))',
        '  (fp_text user "6" (at -3.81 -1.016) (layer "F.SilkS") (effects (font (size 1 1) (thickness 0.1)) (justify left bottom)))',
        '  (fp_text user "GND" (at 0 -2.54) (layer "F.SilkS") (effects (font (size 1 1) (thickness 0.1))))',
        '  (fp_arc (start 2.2 -4.2) (mid 0 4.7413) (end -2.2 -4.2) (stroke (width 0.127) (type default)) (layer "F.SilkS"))',
        '  (fp_circle (center 0 0) (end 5.715 0) (stroke (width 0.05) (type default)) (fill none) (layer "F.CrtYd"))',
        '  (fp_circle (center 0 0) (end 4.5 0) (stroke (width 0.127) (type default)) (fill none) (layer "F.Fab"))',
        '  (pad "1" thru_hole rect (at 1 2.4) (size 1.6 1.3) (drill oval 1.2 0.9) (layers "*.Cu" "*.Mask"))',
        '  (pad "2" thru_hole oval (at -1 2.4) (size 1.6 1.3) (drill oval 1.2 0.9) (layers "*.Cu" "*.Mask"))',
        '  (pad "3" thru_hole oval (at 2.5 0.4) (size 1.6 1.3) (drill oval 1.2 0.9) (layers "*.Cu" "*.Mask"))',
        '  (pad "4" thru_hole oval (at -2.5 0.4) (size 1.6 1.3) (drill oval 1.2 0.9) (layers "*.Cu" "*.Mask"))',
        '  (pad "5" thru_hole oval (at 2 -1.6) (size 1.6 1.3) (drill oval 1.2 0.9) (layers "*.Cu" "*.Mask"))',
        '  (pad "6" thru_hole oval (at -2 -1.6) (size 1.6 1.3) (drill oval 1.2 0.9) (layers "*.Cu" "*.Mask"))',
        '  (pad "7" thru_hole oval (at 0 -4.4) (size 4 1.8) (drill oval 3.2 0.8) (layers "*.Cu" "*.Mask"))',
        ')',
        '',
    ])
    (pretty_dir / "MD-6Pin_Reverse.kicad_mod").write_text(md6_fp, encoding="utf-8")

    md8_fp = "\n".join([
        '(footprint "MD-8Pin_Reverse"',
        '  (version 20241229)',
        '  (generator "ft817pp_export")',
        '  (layer "F.Cu")',
        '  (descr "8-pin Mini-DIN Male Vertical Board-Mount Reverse Plug for FT-817 ACC (Ref: BG6LH, CC BY-NC-SA 4.0)")',
        '  (tags "Mini-DIN 8-pin Male Reverse FT-817 ACC")',
        '  (attr through_hole)',
        '  (property "Reference" "REF**" (at 0 6.2) (layer "F.SilkS") (effects (font (size 1 1) (thickness 0.15))))',
        '  (property "Value" "MD-8Pin_Reverse" (at 0 8.0) (layer "F.Fab") (effects (font (size 1 1) (thickness 0.15))))',
        '  (fp_text user "1" (at 2.032 3.048) (layer "F.SilkS") (effects (font (size 1 1) (thickness 0.1)) (justify left bottom)))',
        '  (fp_text user "2" (at -2.794 3.048) (layer "F.SilkS") (effects (font (size 1 1) (thickness 0.1)) (justify left bottom)))',
        '  (fp_text user "3" (at 3.302 1.143) (layer "F.SilkS") (effects (font (size 1 1) (thickness 0.1)) (justify left bottom)))',
        '  (fp_text user "4" (at -1.27 1.143) (layer "F.SilkS") (effects (font (size 1 1) (thickness 0.1)) (justify left bottom)))',
        '  (fp_text user "5" (at -4.191 1.143) (layer "F.SilkS") (effects (font (size 1 1) (thickness 0.1)) (justify left bottom)))',
        '  (fp_text user "6" (at 1.5 -2.2) (layer "F.SilkS") (effects (font (size 1 1) (thickness 0.1)) (justify left bottom)))',
        '  (fp_text user "7" (at -0.508 -2.2) (layer "F.SilkS") (effects (font (size 1 1) (thickness 0.1)) (justify left bottom)))',
        '  (fp_text user "8" (at -2.5 -2.2) (layer "F.SilkS") (effects (font (size 1 1) (thickness 0.1)) (justify left bottom)))',
        '  (fp_text user "GND" (at -5.715 -4.445) (layer "F.SilkS") (effects (font (size 1 1) (thickness 0.1)) (justify left)))',
        '  (fp_arc (start 2.2 -4.2) (mid 0 4.7413) (end -2.2 -4.2) (stroke (width 0.127) (type default)) (layer "F.SilkS"))',
        '  (fp_circle (center 0 0) (end 5.715 0) (stroke (width 0.05) (type default)) (fill none) (layer "F.CrtYd"))',
        '  (fp_circle (center 0 0) (end 4.5 0) (stroke (width 0.127) (type default)) (fill none) (layer "F.Fab"))',
        '  (pad "1" thru_hole rect (at 1 2.4) (size 1.6 1.3) (drill oval 1.2 0.9) (layers "*.Cu" "*.Mask"))',
        '  (pad "2" thru_hole oval (at -1 2.4) (size 1.6 1.3) (drill oval 1.2 0.9) (layers "*.Cu" "*.Mask"))',
        '  (pad "3" thru_hole oval (at 2.5 0.4) (size 1.6 1.3) (drill oval 1.2 0.9) (layers "*.Cu" "*.Mask"))',
        '  (pad "4" thru_hole oval (at 0.5 0.4) (size 1.6 1.3) (drill oval 1.2 0.9) (layers "*.Cu" "*.Mask"))',
        '  (pad "5" thru_hole oval (at -2.5 0.4) (size 1.6 1.3) (drill oval 1.2 0.9) (layers "*.Cu" "*.Mask"))',
        '  (pad "6" thru_hole oval (at 2 -1.6) (size 1.6 1.3) (drill oval 1.2 0.9) (layers "*.Cu" "*.Mask"))',
        '  (pad "7" thru_hole oval (at 0 -1.6) (size 1.6 1.3) (drill oval 1.2 0.9) (layers "*.Cu" "*.Mask"))',
        '  (pad "8" thru_hole oval (at -2 -1.6) (size 1.6 1.3) (drill oval 1.2 0.9) (layers "*.Cu" "*.Mask"))',
        '  (pad "9" thru_hole oval (at 0 -4.4) (size 4 1.8) (drill oval 3.2 0.8) (layers "*.Cu" "*.Mask"))',
        ')',
        '',
    ])
    (pretty_dir / "MD-8Pin_Reverse.kicad_mod").write_text(md8_fp, encoding="utf-8")

    gnd_lug_fp = "\n".join([
        '(footprint "FT-817_GND_terminal_8.4mm_M8_Pad_TopBottom"',
        '  (version 20241229)',
        '  (generator "ft817pp_export")',
        '  (layer "F.Cu")',
        '  (descr "FT-817 Rear Panel GND Thumbscrew Mounting Hole 8.4mm M8 (Ref: BG6LH, CC BY-NC-SA 4.0)")',
        '  (tags "mounting hole 8.4mm m8 FT-817 GND")',
        '  (attr through_hole exclude_from_pos_files)',
        '  (property "Reference" "REF**" (at 0 -6.985) (layer "F.SilkS") (effects (font (size 1 1) (thickness 0.15))))',
        '  (property "Value" "FT817_GND_LUG" (at 0 6.3) (layer "F.Fab") (effects (font (size 1 1) (thickness 0.15))))',
        '  (fp_circle (center 0 0) (end 4.1 0) (stroke (width 0.15) (type solid)) (fill none) (layer "Cmts.User"))',
        '  (fp_rect (start -5.715 -5.715) (end 5.715 5.715) (stroke (width 0.05) (type default)) (fill none) (layer "F.CrtYd"))',
        '  (pad "1" thru_hole circle (at 0 0) (size 10 10) (drill 9) (layers "*.Cu" "*.Mask"))',
        '  (pad "1" connect roundrect (at 0 0) (size 10.16 10.16) (layers "F.Cu" "F.Mask") (roundrect_rratio 0.05) (thermal_bridge_angle 45))',
        '  (pad "1" connect roundrect (at 0 0) (size 10.16 10.16) (layers "B.Cu" "B.Mask") (roundrect_rratio 0.05) (thermal_bridge_angle 45))',
        ')',
        '',
    ])
    (pretty_dir / "FT-817_GND_terminal_8.4mm_M8_Pad_TopBottom.kicad_mod").write_text(gnd_lug_fp, encoding="utf-8")

    # =========================================================================
    # Write ft817pp.kicad_pcb with exact FT-817 rear-panel Edge.Cuts + pre-placed J1, J2, H1
    # Coordinates adapted from BG6LH/FT-81x-BT-DIGI-Adaptor (CC BY-NC-SA 4.0)
    # =========================================================================
    j1_sch_uuid = uid(f"sym:J1:{j1x}:{j1y}")
    j2_sch_uuid = uid(f"sym:J2:{j2x}:{j2y}")
    h1_sch_uuid = uid(f"sym:H1:{h1x}:{h1y}")

    edge_cuts = [
        '  (gr_line (start 172.085 95.25) (end 183.882197 71.039659) (stroke (width 0.1) (type default)) (layer "Edge.Cuts"))',
        '  (gr_arc (start 103.505 64.77) (mid 104.062962 63.422962) (end 105.41 62.865) (stroke (width 0.1) (type default)) (layer "Edge.Cuts"))',
        '  (gr_arc (start 172.085 95.25) (mid 171.599903 96.034903) (end 170.815 96.52) (stroke (width 0.1) (type default)) (layer "Edge.Cuts"))',
        '  (gr_arc (start 92.71 96.52) (mid 91.362962 95.962038) (end 90.805 94.615) (stroke (width 0.1) (type default)) (layer "Edge.Cuts"))',
        '  (gr_line (start 92.71 96.52) (end 170.815 96.52) (stroke (width 0.1) (type default)) (layer "Edge.Cuts"))',
        '  (gr_arc (start 177.8 62.865) (mid 182.89456 65.424491) (end 183.882197 71.039659) (stroke (width 0.1) (type default)) (layer "Edge.Cuts"))',
        '  (gr_line (start 177.8 62.865) (end 156.21 62.865) (stroke (width 0.1) (type default)) (layer "Edge.Cuts"))',
        '  (gr_line (start 103.505 72.39) (end 103.505 64.77) (stroke (width 0.1) (type default)) (layer "Edge.Cuts"))',
        '  (gr_line (start 97.155 78.74) (end 92.71 78.74) (stroke (width 0.1) (type default)) (layer "Edge.Cuts"))',
        '  (gr_arc (start 138.43 62.865) (mid 139.777038 63.422962) (end 140.335 64.77) (stroke (width 0.1) (type default)) (layer "Edge.Cuts"))',
        '  (gr_arc (start 90.805 80.645) (mid 91.362962 79.297962) (end 92.71 78.74) (stroke (width 0.1) (type default)) (layer "Edge.Cuts"))',
        '  (gr_line (start 140.335 64.77) (end 140.335 69.215) (stroke (width 0.1) (type default)) (layer "Edge.Cuts"))',
        '  (gr_line (start 90.805 80.645) (end 90.805 94.615) (stroke (width 0.1) (type default)) (layer "Edge.Cuts"))',
        '  (gr_arc (start 103.505 72.39) (mid 101.645128 76.880128) (end 97.155 78.74) (stroke (width 0.1) (type default)) (layer "Edge.Cuts"))',
        '  (gr_line (start 138.43 62.865) (end 105.41 62.865) (stroke (width 0.1) (type default)) (layer "Edge.Cuts"))',
        '  (gr_line (start 154.305 64.77) (end 154.305 69.215) (stroke (width 0.1) (type default)) (layer "Edge.Cuts"))',
        '  (gr_arc (start 154.305 69.215) (mid 147.32 76.2) (end 140.335 69.215) (stroke (width 0.1) (type default)) (layer "Edge.Cuts"))',
        '  (gr_arc (start 154.305 64.77) (mid 154.862962 63.422962) (end 156.21 62.865) (stroke (width 0.1) (type default)) (layer "Edge.Cuts"))',
    ]

    pcb = "\n".join([
        '(kicad_pcb',
        '  (version 20241229)',
        '  (generator "ft817pp_export")',
        '  (generator_version "1.2")',
        '  (general (thickness 1.6))',
        '  (paper "A4")',
        '  (layers',
        '    (0 "F.Cu" signal)',
        '    (31 "B.Cu" signal)',
        '    (32 "B.Adhes" user "B.Adhesive")',
        '    (33 "F.Adhes" user "F.Adhesive")',
        '    (34 "B.Paste" user)',
        '    (35 "F.Paste" user)',
        '    (36 "B.SilkS" user "B.Silkscreen")',
        '    (37 "F.SilkS" user "F.Silkscreen")',
        '    (38 "B.Mask" user)',
        '    (39 "F.Mask" user)',
        '    (40 "Dwgs.User" user "User.Drawings")',
        '    (41 "Cmts.User" user "User.Comments")',
        '    (44 "Edge.Cuts" user)',
        '    (46 "B.CrtYd" user "B.Courtyard")',
        '    (47 "F.CrtYd" user "F.Courtyard")',
        '    (48 "B.Fab" user)',
        '    (49 "F.Fab" user)',
        '  )',
        '  (setup (pad_to_mask_clearance 0))',
        '  (net 0 "")',
        '  (net 1 "GND")',
        '  (net 2 "FT817_DATA_IN")',
        '  (net 3 "FT817_PTT")',
        '  (net 4 "FT817_DATA_OUT_9600")',
        '  (net 5 "FT817_DATA_OUT_1200")',
        '  (net 6 "FT817_CAT_TXD")',
        '  (net 7 "FT817_CAT_RXD")',
        '  (net 8 "FT817_13V8")',
        '  (gr_text "ft817pp BLE Bridge v1.3 (1200+9600)" (at 122 66.5) (layer "F.SilkS") (effects (font (size 1.2 1.2) (thickness 0.18))))',
        '  (gr_text "DATA 6P" (at 161.925 77.6) (layer "F.SilkS") (effects (font (size 1.0 1.0) (thickness 0.15))))',
        '  (gr_text "ACC 8P" (at 176.2 77.6) (layer "F.SilkS") (effects (font (size 1.0 1.0) (thickness 0.15))))',
        *edge_cuts,
        # Pre-placed J1: FT-817 DATA 6-pin Male Reverse Plug at (161.925, 69.215)
        '  (footprint "ft817pp:MD-6Pin_Reverse"',
        '    (layer "F.Cu")',
        f'    (uuid "{uid("pcb_fp_J1")}")',
        '    (at 161.925 69.215)',
        '    (locked yes)',
        '    (descr "6-pin Mini-DIN Male Vertical Board-Mount Reverse Plug for FT-817 DATA (Ref: BG6LH)")',
        '    (property "Reference" "J1" (at 0 6.2) (layer "F.SilkS") (effects (font (size 1 1) (thickness 0.15))))',
        '    (property "Value" "FT817_DATA" (at 0 10.2) (layer "F.Fab") (hide yes) (effects (font (size 1 1) (thickness 0.15))))',
        '    (property "Footprint" "ft817pp:MD-6Pin_Reverse" (at 0 0) (layer "F.Fab") (hide yes) (effects (font (size 1 1) (thickness 0.15))))',
        f'    (path "/{j1_sch_uuid}")',
        '    (attr through_hole)',
        '    (fp_text user "1" (at 2.032 2.921) (layer "F.SilkS") (effects (font (size 0.9 0.9) (thickness 0.12)) (justify left bottom)))',
        '    (fp_text user "2" (at -2.921 3.048) (layer "F.SilkS") (effects (font (size 0.9 0.9) (thickness 0.12)) (justify left bottom)))',
        '    (fp_text user "3" (at 3.302 1.016) (layer "F.SilkS") (effects (font (size 0.9 0.9) (thickness 0.12)) (justify left bottom)))',
        '    (fp_text user "4" (at -4.191 1.016) (layer "F.SilkS") (effects (font (size 0.9 0.9) (thickness 0.12)) (justify left bottom)))',
        '    (fp_text user "5" (at 2.921 -0.889) (layer "F.SilkS") (effects (font (size 0.9 0.9) (thickness 0.12)) (justify left bottom)))',
        '    (fp_text user "6" (at -3.81 -1.016) (layer "F.SilkS") (effects (font (size 0.9 0.9) (thickness 0.12)) (justify left bottom)))',
        '    (fp_text user "GND" (at 0 -2.54) (layer "F.SilkS") (effects (font (size 0.8 0.8) (thickness 0.12))))',
        '    (fp_arc (start 2.2 -4.2) (mid 0 4.7413) (end -2.2 -4.2) (stroke (width 0.127) (type default)) (layer "F.SilkS"))',
        '    (fp_circle (center 0 0) (end 5.715 0) (stroke (width 0.05) (type default)) (fill none) (layer "F.CrtYd"))',
        '    (fp_circle (center 0 0) (end 4.5 0) (stroke (width 0.127) (type default)) (fill none) (layer "F.Fab"))',
        '    (pad "1" thru_hole rect (at 1 2.4) (size 1.6 1.3) (drill oval 1.2 0.9) (layers "*.Cu" "*.Mask") (net 2 "FT817_DATA_IN"))',
        '    (pad "2" thru_hole oval (at -1 2.4) (size 1.6 1.3) (drill oval 1.2 0.9) (layers "*.Cu" "*.Mask") (net 1 "GND"))',
        '    (pad "3" thru_hole oval (at 2.5 0.4) (size 1.6 1.3) (drill oval 1.2 0.9) (layers "*.Cu" "*.Mask") (net 3 "FT817_PTT"))',
        '    (pad "4" thru_hole oval (at -2.5 0.4) (size 1.6 1.3) (drill oval 1.2 0.9) (layers "*.Cu" "*.Mask") (net 4 "FT817_DATA_OUT_9600"))',
        '    (pad "5" thru_hole oval (at 2 -1.6) (size 1.6 1.3) (drill oval 1.2 0.9) (layers "*.Cu" "*.Mask") (net 5 "FT817_DATA_OUT_1200"))',
        '    (pad "6" thru_hole oval (at -2 -1.6) (size 1.6 1.3) (drill oval 1.2 0.9) (layers "*.Cu" "*.Mask"))',
        '    (pad "7" thru_hole oval (at 0 -4.4) (size 4 1.8) (drill oval 3.2 0.8) (layers "*.Cu" "*.Mask") (net 1 "GND"))',
        '  )',
        # Pre-placed J2: FT-817 ACC 8-pin Male Reverse Plug at (177.800, 69.215) (exact 15.875mm pitch)
        '  (footprint "ft817pp:MD-8Pin_Reverse"',
        '    (layer "F.Cu")',
        f'    (uuid "{uid("pcb_fp_J2")}")',
        '    (at 177.8 69.215)',
        '    (locked yes)',
        '    (descr "8-pin Mini-DIN Male Vertical Board-Mount Reverse Plug for FT-817 ACC (Ref: BG6LH)")',
        '    (property "Reference" "J2" (at 0 6.2) (layer "F.SilkS") (effects (font (size 1 1) (thickness 0.15))))',
        '    (property "Value" "FT817_ACC" (at -1.5 10.2) (layer "F.Fab") (hide yes) (effects (font (size 1 1) (thickness 0.15))))',
        '    (property "Footprint" "ft817pp:MD-8Pin_Reverse" (at 0 0) (layer "F.Fab") (hide yes) (effects (font (size 1 1) (thickness 0.15))))',
        f'    (path "/{j2_sch_uuid}")',
        '    (attr through_hole)',
        '    (fp_text user "1" (at 2.032 3.048) (layer "F.SilkS") (effects (font (size 0.9 0.9) (thickness 0.12)) (justify left bottom)))',
        '    (fp_text user "2" (at -2.794 3.048) (layer "F.SilkS") (effects (font (size 0.9 0.9) (thickness 0.12)) (justify left bottom)))',
        '    (fp_text user "3" (at 3.302 1.143) (layer "F.SilkS") (effects (font (size 0.9 0.9) (thickness 0.12)) (justify left bottom)))',
        '    (fp_text user "4" (at -1.27 1.143) (layer "F.SilkS") (effects (font (size 0.9 0.9) (thickness 0.12)) (justify left bottom)))',
        '    (fp_text user "5" (at -4.191 1.143) (layer "F.SilkS") (effects (font (size 0.9 0.9) (thickness 0.12)) (justify left bottom)))',
        '    (fp_text user "6" (at 1.5 -2.2) (layer "F.SilkS") (effects (font (size 0.9 0.9) (thickness 0.12)) (justify left bottom)))',
        '    (fp_text user "7" (at -0.508 -2.2) (layer "F.SilkS") (effects (font (size 0.9 0.9) (thickness 0.12)) (justify left bottom)))',
        '    (fp_text user "8" (at -2.5 -2.2) (layer "F.SilkS") (effects (font (size 0.9 0.9) (thickness 0.12)) (justify left bottom)))',
        '    (fp_arc (start 2.2 -4.2) (mid 0 4.7413) (end -2.2 -4.2) (stroke (width 0.127) (type default)) (layer "F.SilkS"))',
        '    (fp_circle (center 0 0) (end 5.715 0) (stroke (width 0.05) (type default)) (fill none) (layer "F.CrtYd"))',
        '    (fp_circle (center 0 0) (end 4.5 0) (stroke (width 0.127) (type default)) (fill none) (layer "F.Fab"))',
        '    (pad "1" thru_hole rect (at 1 2.4) (size 1.6 1.3) (drill oval 1.2 0.9) (layers "*.Cu" "*.Mask") (net 8 "FT817_13V8"))',
        '    (pad "2" thru_hole oval (at -1 2.4) (size 1.6 1.3) (drill oval 1.2 0.9) (layers "*.Cu" "*.Mask"))',
        '    (pad "3" thru_hole oval (at 2.5 0.4) (size 1.6 1.3) (drill oval 1.2 0.9) (layers "*.Cu" "*.Mask") (net 1 "GND"))',
        '    (pad "4" thru_hole oval (at 0.5 0.4) (size 1.6 1.3) (drill oval 1.2 0.9) (layers "*.Cu" "*.Mask") (net 6 "FT817_CAT_TXD"))',
        '    (pad "5" thru_hole oval (at -2.5 0.4) (size 1.6 1.3) (drill oval 1.2 0.9) (layers "*.Cu" "*.Mask") (net 7 "FT817_CAT_RXD"))',
        '    (pad "6" thru_hole oval (at 2 -1.6) (size 1.6 1.3) (drill oval 1.2 0.9) (layers "*.Cu" "*.Mask"))',
        '    (pad "7" thru_hole oval (at 0 -1.6) (size 1.6 1.3) (drill oval 1.2 0.9) (layers "*.Cu" "*.Mask"))',
        '    (pad "8" thru_hole oval (at -2 -1.6) (size 1.6 1.3) (drill oval 1.2 0.9) (layers "*.Cu" "*.Mask"))',
        '    (pad "9" thru_hole oval (at 0 -4.4) (size 4 1.8) (drill oval 3.2 0.8) (layers "*.Cu" "*.Mask") (net 1 "GND"))',
        '  )',
        # Pre-placed H1: FT-817 Rear GND Thumbscrew Anchor Pad at (97.155, 88.900)
        '  (footprint "ft817pp:FT-817_GND_terminal_8.4mm_M8_Pad_TopBottom"',
        '    (layer "F.Cu")',
        f'    (uuid "{uid("pcb_fp_H1")}")',
        '    (at 97.155 88.9)',
        '    (locked yes)',
        '    (descr "FT-817 Rear Panel GND Thumbscrew Mounting Hole 8.4mm M8 (Ref: BG6LH)")',
        '    (property "Reference" "H1" (at 0 -6.985) (layer "F.SilkS") (effects (font (size 1 1) (thickness 0.15))))',
        '    (property "Value" "FT817_GND_LUG" (at 0 6.3) (layer "F.Fab") (hide yes) (effects (font (size 1 1) (thickness 0.15))))',
        '    (property "Footprint" "ft817pp:FT-817_GND_terminal_8.4mm_M8_Pad_TopBottom" (at 0 0) (layer "F.Fab") (hide yes) (effects (font (size 1 1) (thickness 0.15))))',
        f'    (path "/{h1_sch_uuid}")',
        '    (attr through_hole exclude_from_pos_files)',
        '    (fp_circle (center 0 0) (end 4.1 0) (stroke (width 0.15) (type solid)) (fill none) (layer "Cmts.User"))',
        '    (fp_rect (start -5.715 -5.715) (end 5.715 5.715) (stroke (width 0.05) (type default)) (fill none) (layer "F.CrtYd"))',
        '    (pad "1" thru_hole circle (at 0 0) (size 10 10) (drill 9) (layers "*.Cu" "*.Mask") (net 1 "GND"))',
        '    (pad "1" connect roundrect (at 0 0) (size 10.16 10.16) (layers "F.Cu" "F.Mask") (roundrect_rratio 0.05) (thermal_bridge_angle 45) (net 1 "GND"))',
        '    (pad "1" connect roundrect (at 0 0) (size 10.16 10.16) (layers "B.Cu" "B.Mask") (roundrect_rratio 0.05) (thermal_bridge_angle 45) (net 1 "GND"))',
        '  )',
        ')',
        '',
    ])
    (OUT_DIR / "ft817pp.kicad_pcb").write_text(pcb, encoding="utf-8")

    with open(OUT_DIR / "ft817pp_bom.csv", "w", newline="", encoding="utf-8") as f:
        w = csv.DictWriter(f, fieldnames=["Reference", "Value", "Footprint", "Description"])
        w.writeheader()
        for row in sb.bom_rows:
            w.writerow(row)

    print(f"Generated A3 KiCad project in {OUT_DIR} ({len(sb.bom_rows)} BOM components)")


if __name__ == "__main__":
    build_schematic()
