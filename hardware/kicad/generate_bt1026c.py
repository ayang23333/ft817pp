#!/usr/bin/env python3
"""Generate the BT1026C replacement schematic (electrical design review draft)."""

import importlib.util
import re
from pathlib import Path

HERE = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location("kicad_base", HERE / "generate_kicad.py")
base = importlib.util.module_from_spec(spec)
spec.loader.exec_module(base)

project = "ft817pp_bt1026c"
sb = base.SchematicBuilder(project)
libraries = []
direct_nets = {"PWR_FUSED", "PWR_PROTECTED", "RX_SELECTED", "RX_LIMIT", "TX_AC",
               "TX_ATTEN", "PTT_ARMED", "CAT_RX_FILTER", "CAT_TX_FILTER"}
terminals = {}


def custom(name, pins, width=10.16, height=None):
    """Make a self-contained symbol; pin coordinates use normal KiCad Y-up units."""
    if height is None:
        height = max(10.16, max(abs(y) for _, _, _, y in pins) * 2 + 5.08)
    half = width / 2
    short = name.split(":")[-1]
    lines = [
        f'\t\t(symbol "{name}"',
        '\t\t\t(pin_names (offset 1.016))',
        '\t\t\t(exclude_from_sim no) (in_bom yes) (on_board yes)',
        '\t\t\t(property "Reference" "U" (at 0 0 0) (effects (font (size 1.27 1.27))))',
        '\t\t\t(property "Value" "" (at 0 0 0) (effects (font (size 1.27 1.27))))',
        f'\t\t\t(property "Footprint" "{"ft817pp:FSC-BT1026C" if short == "FSC_BT1026C" else ""}" (at 0 0 0) (effects (font (size 1.27 1.27)) (hide yes)))',
        f'\t\t\t(symbol "{short}_0_1" (rectangle (start {-half:.2f} {height/2:.2f}) (end {half:.2f} {-height/2:.2f}) (stroke (width 0.254) (type default)) (fill (type background))))',
        f'\t\t\t(symbol "{short}_1_1"',
    ]
    for num, label, side, y in pins:
        x = -half - 5.08 if side == "L" else half + 5.08
        angle = 0 if side == "L" else 180
        lines.append(
            f'\t\t\t\t(pin passive line (at {x:.2f} {y:.2f} {angle}) (length 5.08) '
            f'(name "{label}" (effects (font (size 0.8 0.8)))) '
            f'(number "{num}" (effects (font (size 0.8 0.8)))))'
        )
    lines += ['\t\t\t)', '\t\t)']
    libraries.append("\n".join(lines))
    return {n: (side, y, width / 2 + 5.08) for n, _, side, y in pins}


def part(lib, ref, value, x, y, pinmap, nets, footprint="", note=""):
    x = round(x / 1.27) * 1.27
    y = round(y / 1.27) * 1.27
    rotation = 0
    if ref[0] in ("R", "C") or ref == "F1":
        device = {"R": "R", "C": "C", "F": "Polyfuse_Small"}[ref[0]]
        lib = f"Device:{device}"
        reach = 2.54 if ref == "F1" else 3.81
        pinmap = {"1": ("L", 0, reach), "2": ("R", 0, reach)}
        rotation = 90
    elif ref == "D1":
        lib = "Device:D_Schottky"
        pinmap = {"1": ("R", 0, 3.81), "2": ("L", 0, 3.81)}
        rotation = 180
    elif ref == "S1":
        pinmap = {"1": ("L", -2.54, 5.08), "2": ("R", 0, 5.08), "3": ("L", 2.54, 5.08)}
        rotation = 180
    compact = lib.startswith("Device:") or ref == "S1"
    sb.add_symbol(lib, ref, value, x, y, rotation, footprint, list(pinmap),
                  ref_offset=(0, -5 if compact else -7),
                  val_offset=(0, 5 if compact else 7), description=note)
    if rotation == 90:
        # KiCad rotates symbol fields with the body. Keep the visible text horizontal.
        sb.items[-1] = re.sub(
            r'(\(property "(?:Reference|Value)" "[^"]+" \(at [\d.]+ [\d.]+) 0\)',
            r'\1 90)', sb.items[-1],
        )
    for num, (side, py, reach) in pinmap.items():
        px = x + (-reach if side == "L" else reach)
        ay = y - py
        net = nets.get(num)
        if net in direct_nets:
            terminals.setdefault(net, []).append((px, ay))
        elif net:
            ox = px + (-5.08 if side == "L" else 5.08)
            sb.add_wire(px, ay, ox, ay, f"{ref}_{num}")
            if net == "GND":
                sb.add_power("GND", ox, ay)
            else:
                sb.add_label(net, ox, ay, justify="right" if side == "L" else "left", tag=f"{ref}_{num}_net")
        else:
            sb.add_no_connect(px, ay, f"{ref}_{num}_nc")


def radio_connector(ref, value, positions, x, y, nets):
    name = f"Mini-DIN-{positions}_Shielded"
    library_id = f"ft817pp:{name}"
    symbol = base.extract_symbol_sexpr(HERE / "ft817pp.kicad_sym", name)
    libraries.append(base.rename_lib_symbol(symbol, name, library_id))
    pins = {}
    for pin in symbol.split("(pin passive line")[1:]:
        px, py, angle = map(float, re.search(r"\(at ([^)]+)\)", pin)[1].split())
        number = re.search(r'\(number "([^"]+)"', pin)[1]
        pins[number] = (px, py, angle)
    assert set(pins) == {str(i) for i in range(1, positions + 2)}
    sb.add_symbol(library_id, ref, value, x, y, 0,
                  f"ft817pp:MD-{positions}Pin_Reverse", list(pins),
                  ref_offset=(11.43, -10.16), val_offset=(11.43, -7.62))
    for number, (px, py, angle) in pins.items():
        ax, ay = base.sch_pin(x, y, 0, px, py)
        tag = f"{ref}_{number}"
        if number not in nets:
            sb.add_no_connect(ax, ay, tag)
            continue
        if angle in (0, 180):
            ox = ax + (-7.62 if angle == 0 else 7.62)
            sb.add_wire(ax, ay, ox, ay, tag)
            if nets[number] == "GND":
                sb.add_power("GND", ox, ay)
            else:
                sb.add_label(nets[number], ox, ay,
                             justify="right" if angle == 0 else "left", tag=f"{tag}_label")
        else:
            oy = ay + (7.62 if angle == 90 else -7.62)
            sb.add_wire(ax, ay, ax, oy, tag)
            if nets[number] == "GND":
                sb.add_power("GND", ax, oy)
                if ref == "J1":
                    sb.add_power("PWR_FLAG", ax, oy)
            else:
                sb.add_label(nets[number], ax, oy, tag=f"{tag}_label")


for power_symbol in ("GND", "PWR_FLAG"):
    definition = base.extract_symbol_sexpr(base.SYM_DIR / "power.kicad_sym", power_symbol)
    libraries.append(base.rename_lib_symbol(definition, power_symbol, f"power:{power_symbol}"))
two = custom("ft817pp_bt1026c:TwoPin", [("1", "A", "L", 0), ("2", "B", "R", 0)], 5.08)
ldo = custom("ft817pp_bt1026c:TPS7B8633", [("1", "VIN", "L", 5.08), ("2", "EN", "L", 0), ("3", "GND", "L", -5.08), ("4", "NC", "R", -5.08), ("5", "VOUT", "R", 5.08)], 15.24, 17.78)
mos_id = "Transistor_FET:Q_NMOS_GSD"
mos_symbol = base.extract_symbol_sexpr(base.SYM_DIR / "Transistor_FET.kicad_sym", "Q_NMOS_GSD")
libraries.append(base.rename_lib_symbol(mos_symbol, "Q_NMOS_GSD", mos_id))

pin_names = [
    "GND", "NC/AIO4", "AIO5", "PCM_CLK", "PCM_IN", "PCM_OUT", "PCM_SYNC", "RESET",
    "PCM_MCLK", "PIO6", "PIO7", "PIO8", "BT_TX", "BT_RX", "BT_CTS", "BT_RTS",
    "LED0", "LED1", "LED2", "PIO3", "PIO2", "GND", "PIO52", "PIO53", "PIO54", "NC",
    "PIO20", "PIO21", "VCHG_SENSE", "CHG_EXT", "3V3_OUT", "GND", "VBAT_IN", "SYS_CTRL",
    "1V8_OUT", "VDD_IO", "USB_DP", "USB_DN", "VCC_CHG", "MIC_RP", "MIC_RN", "NC",
    "MIC_LP", "MIC_LN", "MIC_BIAS", "SPK_RN", "SPK_RP", "SPK_LN", "SPK_LP", "GND", "EXT_ANT", "GND",
]
btpins = [(str(i), pin_names[i-1], "L" if i <= 26 else "R", (13.5-i)*2.54 if i <= 26 else (39.5-i)*2.54) for i in range(1, 53)]
bt = custom("ft817pp_bt1026c:FSC_BT1026C", btpins, 45.72, 73.66)

switch = base.extract_symbol_sexpr(base.SYM_DIR / "Switch.kicad_sym", "SW_SPDT")
libraries.append(base.rename_lib_symbol(switch, "SW_SPDT", "Switch:SW_SPDT"))
for device in ("R", "C", "Polyfuse_Small", "D_Schottky"):
    definition = base.extract_symbol_sexpr(base.SYM_DIR / "Device.kicad_sym", device)
    libraries.append(base.rename_lib_symbol(definition, device, f"Device:{device}"))
sw = {"1": ("R", 2.54, 5.08), "2": ("L", 0, 5.08), "3": ("R", -2.54, 5.08)}

sb.add_text("FSC-BT1026C + FT-817: HFP audio, BLE GATT CAT/PTT", 20, 16, bold=True)
sb.add_text("Electrical review draft - verify BT1026C UART format and PIO fail-safe before assembly", 20, 23, size=1.5)

part("ft817pp_bt1026c:FSC_BT1026C", "U1", "FSC-BT1026C", 178, 104, bt,
     {"1":"GND","8":"RESET_N","13":"BT_UART_TX","14":"BT_UART_RX","22":"GND",
      "27":"PTT_PIO20","32":"GND","33":"+3V3","34":"SYS_CTRL","36":"+3V3",
      "43":"MIC_LP","44":"MIC_LN","49":"SPK_LP","50":"GND",
      "51":"RF_ANT","52":"GND"}, "ft817pp:FSC-BT1026C")
radio_connector("J1", "FT817_DATA", 6, 350.52, 78.74,
                {"1":"FT817_DATA_IN","2":"GND","3":"FT817_PTT","4":"FT817_DATA_OUT_9600",
                 "5":"FT817_DATA_OUT_1200","7":"GND"})
radio_connector("J2", "FT817_ACC", 8, 350.52, 129.54,
                {"1":"FT817_13V8","3":"GND","4":"FT817_CAT_TXD","5":"FT817_CAT_RXD","9":"GND"})

sb.add_text("POWER: ACC 13.8 V -> fuse -> reverse diode -> 3.3 V LDO", 20, 43, size=1.5, bold=True)
part("ft817pp_bt1026c:TwoPin", "F1", "300mA/30V", 37, 57, two,
     {"1":"FT817_13V8","2":"PWR_FUSED"}, "Fuse:Fuse_1206_3216Metric")
part("ft817pp_bt1026c:TwoPin", "D1", "B5819W", 65, 57, two,
     {"1":"PWR_PROTECTED","2":"PWR_FUSED"}, "Diode_SMD:D_SOD-123")
part("ft817pp_bt1026c:TPS7B8633", "U2", "TPS7B8633QKVURQ1", 104, 58, ldo,
     {"1":"PWR_PROTECTED","2":"PWR_PROTECTED","3":"GND","5":"+3V3"},
     "Package_TO_SOT_SMD:TO-252-5_TabPin3")
for ref, val, x, y, n1, n2 in [
    ("C1","10uF/25V",79,78,"PWR_PROTECTED","GND"),
    ("C2","10uF/6.3V",111,79,"+3V3","GND"),
    ("C3","100nF",139,79,"+3V3","GND"),
    ("R1","100k",44,90,"+3V3","SYS_CTRL"),
    ("C4","2.2uF",74,90,"SYS_CTRL","GND"),
    ("R2","10k",104,90,"+3V3","RESET_N"),
]:
    part("ft817pp_bt1026c:TwoPin",ref,val,x,y,two,{"1":n1,"2":n2},
         ("Capacitor_SMD:C_0805_2012Metric" if ref.startswith("C") else "Resistor_SMD:R_0805_2012Metric"))

sb.add_text("RX: manual 1200 / 9600 selection, common AC-coupled input", 20, 113, size=1.5, bold=True)
part("Switch:SW_SPDT", "S1", "JS102011SAQN", 67, 133, sw,
     {"1":"FT817_DATA_OUT_1200","2":"RX_SELECTED","3":"FT817_DATA_OUT_9600"},
     "Button_Switch_SMD:SW_SPDT_CK_JS102011SAQN")
for ref,val,x,y,n1,n2 in [
    ("R3","1k",106,133,"RX_SELECTED","RX_LIMIT"),
    ("C5","1uF",135,133,"RX_LIMIT","MIC_LP"),
    ("C6","1uF",105,146,"GND","MIC_LN"),
]:
    part("ft817pp_bt1026c:TwoPin",ref,val,x,y,two,{"1":n1,"2":n2},
         "Capacitor_SMD:C_0805_2012Metric" if ref.startswith("C") else "Resistor_SMD:R_0805_2012Metric")
sb.add_text("S1 pad 2 common; verify HFP bandwidth/processing in both positions", 20, 159, size=1.25)

sb.add_text("CAT: BLE UART -> protected FT-817 ACC", 234, 155, size=1.5, bold=True)
for ref,val,x,y,n1,n2 in [
    ("R4","1k",258,171,"BT_UART_TX","CAT_TX_FILTER"),
    ("C9","220pF",304,171,"CAT_TX_FILTER","GND"),
    ("R5","10k",258,187,"FT817_CAT_TXD","CAT_RX_FILTER"),
    ("R6","20k",304,187,"CAT_RX_FILTER","GND"),
    ("C10","100pF",304,199,"CAT_RX_FILTER","GND"),
]:
    footprint = ("Capacitor_SMD:C_0805_2012Metric" if ref.startswith("C")
                 else "Resistor_SMD:R_0805_2012Metric")
    part("ft817pp_bt1026c:TwoPin", ref, val, x, y, two, {"1": n1, "2": n2}, footprint)
sb.add_text("Verify UART framing and voltage levels on both sides", 234, 208, size=1.25)

sb.add_text("TX: Bluetooth speaker output -> attenuated DATA IN", 20, 185, size=1.5, bold=True)
for ref,val,x,y,n1,n2 in [
    ("C7","1uF",44,205,"SPK_LP","TX_AC"),
    ("R7","10k",76,205,"TX_AC","TX_ATTEN"),
    ("R8","1k",108,219,"TX_ATTEN","GND"),
    ("C8","4.7uF",136,205,"TX_ATTEN","FT817_DATA_IN"),
]:
    part("ft817pp_bt1026c:TwoPin",ref,val,x,y,two,{"1":n1,"2":n2},
         "Capacitor_SMD:C_0805_2012Metric" if ref.startswith("C") else "Resistor_SMD:R_0805_2012Metric")
sb.add_text("SPK_LN unused here; single-ended output level/linearity needs bench approval", 20, 235, size=1.25)

sb.add_text("PTT: GPIO-driven open drain; disabled until firmware fail-safe verified", 234, 217, size=1.5, bold=True)
part("ft817pp_bt1026c:TwoPin","JP1","DNP / PTT_ENABLE",259,234,two,
     {"1":"PTT_PIO20","2":"PTT_ARMED"},"Connector_PinHeader_2.54mm:PinHeader_1x02_P2.54mm_Vertical")
part("ft817pp_bt1026c:TwoPin","R9","1k",296,234,two,
     {"1":"PTT_ARMED","2":"PTT_GATE"},"Resistor_SMD:R_0805_2012Metric")
part("ft817pp_bt1026c:TwoPin","R10","100k",296,251,two,
     {"1":"PTT_GATE","2":"GND"},"Resistor_SMD:R_0805_2012Metric")
q_x, q_y = 350.52, 237.49
sb.add_symbol(mos_id, "Q1", "AO3400A", q_x, q_y, 0, "Package_TO_SOT_SMD:SOT-23",
              ["1", "2", "3"], ref_offset=(11.43, -2.54), val_offset=(11.43, 2.54))
sb.add_wire(q_x - 5.08, q_y, q_x - 10.16, q_y, "q1_gate")
sb.add_label("PTT_GATE", q_x - 10.16, q_y, justify="right", tag="q1_gate_label")
sb.add_wire(q_x + 2.54, q_y + 5.08, q_x + 2.54, q_y + 8.89, "q1_source")
sb.add_power("GND", q_x + 2.54, q_y + 8.89)
sb.add_wire(q_x + 2.54, q_y - 5.08, q_x + 2.54, q_y - 8.89, "q1_drain")
sb.add_label("FT817_PTT", q_x + 2.54, q_y - 8.89, tag="q1_drain_label")
sb.add_text("BLE/HFP disconnect and TOT must release PIO; do not fit JP1 before test", 234, 266, size=1.25)

sb.add_text("RF_ANT: fit U.FL only for the external antenna variant", 20, 265, size=1.25)
part("ft817pp_bt1026c:TwoPin", "J3", "U.FL", 108, 263, two,
     {"1":"RF_ANT","2":"GND"}, "Connector_Coaxial:U.FL_Hirose_U.FL-R-SMT-1_Vertical")

for net, points in terminals.items():
    points.sort()
    if net in ("CAT_RX_FILTER", "CAT_TX_FILTER"):
        (start_x, start_y), (end_x, end_y), *branch = points
        label_x = start_x + 7.62
        sb.add_wire(start_x, start_y, label_x, start_y, net + "_input")
        if branch:
            branch_x, branch_y = branch[0]
            tee_x = end_x - 5.08
            sb.add_wire(label_x, start_y, tee_x, end_y, net + "_main")
            sb.add_wire(tee_x, end_y, end_x, end_y, net + "_divider")
            sb.add_wire(tee_x, end_y, tee_x, branch_y, net + "_drop")
            sb.add_wire(tee_x, branch_y, branch_x, branch_y, net + "_capacitor")
            sb.add_junction(tee_x, end_y, net + "_junction")
        else:
            sb.add_wire(label_x, start_y, end_x, end_y, net + "_capacitor")
        label = "BT_UART_RX" if net == "CAT_RX_FILTER" else "FT817_CAT_RXD"
        sb.add_label(label, label_x, start_y, tag=net + "_label")
        continue
    if net == "PWR_PROTECTED":
        (source_x, source_y), (cap_x, cap_y), (vin_x, vin_y), (en_x, en_y) = points
        assert en_x == vin_x and vin_y < source_y < en_y < cap_y
        sb.add_wire(source_x, source_y, cap_x, source_y, "supply_from_diode")
        sb.add_wire(cap_x, source_y, cap_x, en_y, "supply_to_en_row")
        sb.add_wire(cap_x, en_y, cap_x, cap_y, "supply_to_input_cap")
        sb.add_wire(cap_x, source_y, cap_x, vin_y, "supply_to_vin_row")
        sb.add_wire(cap_x, vin_y, vin_x, vin_y, "supply_to_vin")
        sb.add_wire(cap_x, en_y, en_x, en_y, "supply_to_en")
        sb.add_junction(cap_x, source_y, "supply_branch")
        sb.add_junction(cap_x, en_y, "supply_enable_branch")
        sb.add_label(net, source_x, source_y, tag="supply_label")
        continue
    (left_x, left_y), (right_x, right_y), *branch = points
    if branch:
        # The TX attenuation resistor branches from the audio path to ground.
        assert net == "TX_ATTEN" and left_y == branch[0][1]
        end_x, end_y = branch[0]
        sb.add_wire(left_x, left_y, right_x, left_y, f"{net}_input")
        sb.add_wire(right_x, left_y, end_x, end_y, f"{net}_output")
        sb.add_wire(right_x, left_y, right_x, right_y, f"{net}_shunt")
        sb.add_junction(right_x, left_y, f"{net}_junction")
    else:
        assert left_y == right_y, net
        sb.add_wire(left_x, left_y, right_x, right_y, f"{net}_wire")
    sb.add_label(net, left_x, left_y, tag=f"{net}_label")

content = "\n".join([
    "(kicad_sch", "\t(version 20260306)", '\t(generator "eeschema")', '\t(generator_version "10.0")',
    f'\t(uuid "{sb.root_uuid}")', '\t(paper "A3")',
    '\t(title_block (title "ft817pp BT1026C HFP bridge - electrical review draft") (date "2026-12-09") (rev "BT1026C-R0"))',
    "\t(lib_symbols", *libraries, "\t)", *sb.items,
    '\t(sheet_instances (path "/" (page "1")))', ")", "",
])
(HERE / f"{project}.kicad_sch").write_text(content, encoding="utf-8")

local_symbols = [block.replace('(symbol "ft817pp_bt1026c:', '(symbol "', 1)
                 for block in libraries if block.startswith('\t\t(symbol "ft817pp_bt1026c:')]
(HERE / f"{project}.kicad_sym").write_text("\n".join([
    '(kicad_symbol_lib', '\t(version 20241209)', '\t(generator "ft817pp_bt1026c")',
    *local_symbols, ')', '',
]), encoding="utf-8")

table = HERE / "sym-lib-table"
table_text = table.read_text(encoding="utf-8")
entry = f'  (lib (name "{project}")(type "KiCad")(uri "${{KIPRJMOD}}/{project}.kicad_sym")(options "")(descr "BT1026C concept symbols"))\n'
if f'(name "{project}")' not in table_text:
    table.write_text(table_text.rstrip().removesuffix(')') + entry + ')\n', encoding="utf-8")
