import base64

import esphome.codegen as cg
from esphome.components import light
from esphome.components.light.effects import register_rgb_effect
import esphome.config_validation as cv
from .scenes import add_library_scenes
from esphome.const import (
    CONF_BAUD_RATE,
    CONF_TYPE,
    CONF_DEFAULT_TRANSITION_LENGTH,
    CONF_GAMMA_CORRECT,
    CONF_NAME,
    CONF_OUTPUT_ID,
    CONF_RX_PIN,
    CONF_TX_PIN,
    PLATFORM_RTL87XX,
)

CONF_MIN_INTERVAL = "min_interval"
CONF_FRAME_GAP = "frame_gap"
CONF_SYNC_STATE = "sync_state"
CONF_QUERY_ON_BOOT = "query_on_boot"
CONF_RESTORE_COLOR_ON_TURN_ON = "restore_color_on_turn_on"
CONF_POLL_INTERVAL = "poll_interval"
CONF_ANSWER_TIME = "answer_time"
CONF_RESTORE_EFFECT_ON_TURN_ON = "restore_effect_on_turn_on"
CONF_PACKETS = "packets"
CONF_CODE = "code"
CONF_PARAM = "param"
CONF_SCENE_TYPE = "type"

govee_ns = cg.esphome_ns.namespace("govee_h70d1")
GoveeH70D1Light = govee_ns.class_("GoveeH70D1Light", light.LightOutput, cg.Component)
GoveeSceneEffect = govee_ns.class_("GoveeSceneEffect", light.LightEffect)
GoveeH70D1Segments = govee_ns.class_("GoveeH70D1Segments", light.AddressableLight)

CONF_H70D1_ID = "h70d1_id"
CONF_NUM_SEGMENTS = "num_segments"


# ---------------------------------------------------------------------------
# Govee-BLE-Pakete (20 Byte: 19 Daten + XOR-Pruefsumme)


def _finish(data: list[int]) -> list[int]:
    if len(data) > 19:
        raise cv.Invalid(f"BLE-Paket zu lang ({len(data)} Byte, max. 19 ohne Pruefsumme)")
    data = data + [0] * (19 - len(data))
    xor = 0
    for b in data:
        xor ^= b
    return data + [xor]


def _parse_packet(value) -> list[int]:
    value = cv.string_strict(value)
    hexstr = value.replace(" ", "").replace(":", "").replace("-", "")
    try:
        data = list(bytes.fromhex(hexstr))
    except ValueError as err:
        raise cv.Invalid(f"Kein gueltiger Hex-String: {value}") from err
    if len(data) == 20:
        xor = 0
        for b in data[:19]:
            xor ^= b
        if xor != data[19]:
            raise cv.Invalid(f"Pruefsumme falsch (erwartet {xor:02x}): {value}")
        return data
    return _finish(data)  # 1..19 Byte: auffuellen + Pruefsumme anhaengen


# Kopfbyte der "neuen" Govee-Szenen (sceneType 5, Daten beginnen mit 4A 0A).
# Die App ersetzt 0x4A durch 0x58 und sendet kein Typ-Byte (BLE-Mitschnitt H70D1).
TYPE5_LEAD = 0x58


def _scene_type(raw: bytes, scene_type):
    """sceneType bestimmen: "auto" -> 5 bei 4A 0A..., sonst 2."""
    if scene_type != "auto":
        return scene_type
    if len(raw) >= 2 and raw[0] == 0x4A and raw[1] == 0x0A:
        return 5
    return 2


def _encode_scene(code: int, param: str, scene_type="auto") -> list[int]:
    """Szene aus der Govee-Effektbibliothek (sceneCode + scenceParam) kodieren.

    Format wie die Govee-App (per BLE-Mitschnitt bestaetigt):
      a3 00 01 <Pakete> [Typ] Daten..., a3 01 ..., a3 ff ...; danach 33 05 04 <Code LE>
      Typ 2: Typ-Byte 02 vor den Daten.
      Typ 5: kein Typ-Byte, erstes Datenbyte 0x4A -> 0x58.
    """
    out: list[int] = []
    if param:
        raw = list(base64.b64decode(param))
        st = _scene_type(bytes(raw), scene_type)
        data = [0xA3, 0x00, 0x01, 0x00]
        if st == 5:
            if raw and raw[0] == 0x4A:
                raw[0] = TYPE5_LEAD
        elif st != "none":
            data.append(st)
        num_lines = 0
        last_marker = 1
        for b in raw:
            if len(data) % 19 == 0:
                num_lines += 1
                data.append(0xA3)
                last_marker = len(data)
                data.append(num_lines)
            data.append(b)
        data[last_marker] = 0xFF
        data[3] = num_lines + 1
        for i in range(0, len(data), 19):
            out += _finish(data[i : i + 19])
    out += _finish([0x33, 0x05, 0x04, code & 0xFF, (code >> 8) & 0xFF])
    return out


def _validate_scene(config):
    has_packets = CONF_PACKETS in config
    has_code = CONF_CODE in config
    if has_packets == has_code:
        raise cv.Invalid("Entweder 'packets' oder 'code' (+ optional 'param') angeben")
    return config


@register_rgb_effect(
    "govee_scene",
    GoveeSceneEffect,
    "Szene",
    {
        cv.Optional(CONF_PACKETS): cv.All(cv.ensure_list(_parse_packet), cv.Length(min=1, max=200)),
        cv.Optional(CONF_CODE): cv.uint16_t,
        cv.Optional(CONF_PARAM, default=""): cv.string,
        # sceneType aus der Govee-Bibliothek; "auto" erkennt Typ 5 an den Daten
        cv.Optional(CONF_SCENE_TYPE, default="auto"): cv.Any(
            cv.one_of("auto", "none", lower=True), cv.int_range(min=0, max=255)
        ),
    },
    _validate_scene,
)
async def govee_scene_effect_to_code(config, effect_id):
    var = cg.new_Pvariable(effect_id, config[CONF_NAME])
    if CONF_PACKETS in config:
        data = [b for pkt in config[CONF_PACKETS] for b in pkt]
    else:
        data = _encode_scene(config[CONF_CODE], config[CONF_PARAM], config[CONF_SCENE_TYPE])
    init = ", ".join(f"0x{b:02X}" for b in data)
    cg.add(var.set_data(cg.RawExpression(f"std::vector<uint8_t>{{{init}}}")))
    return var


# ---------------------------------------------------------------------------

MAIN_SCHEMA = light.RGB_LIGHT_SCHEMA.extend(
    {
        cv.GenerateID(CONF_OUTPUT_ID): cv.declare_id(GoveeH70D1Light),
        # PA14 = Pad "BT_TX" (WLAN -> LED-Controller), PA13 = Rueckweg
        cv.Optional(CONF_TX_PIN, default=14): cv.int_range(min=0, max=23),
        cv.Optional(CONF_RX_PIN, default=13): cv.int_range(min=0, max=23),
        cv.Optional(CONF_BAUD_RATE, default=2000000): cv.positive_int,
        cv.Optional(CONF_MIN_INTERVAL, default="100ms"): cv.positive_time_period_milliseconds,
        cv.Optional(CONF_FRAME_GAP, default="20ms"): cv.positive_time_period_milliseconds,
        cv.Optional(CONF_SYNC_STATE, default=True): cv.boolean,
        cv.Optional(CONF_QUERY_ON_BOOT, default=True): cv.boolean,
        # Beim Einschalten Farbe/Helligkeit aus Home Assistant erneut senden,
        # statt den zuletzt im Controller gespeicherten Modus (z.B. Szene) zu zeigen
        cv.Optional(CONF_RESTORE_COLOR_ON_TURN_ON, default=True): cv.boolean,
        # Status regelmaessig abfragen (Aenderungen aus der Govee-App), 0s = aus
        cv.Optional(CONF_POLL_INTERVAL, default="10s"): cv.positive_time_period_milliseconds,
        # Uhrzeit-Anfragen des Controllers (0xCA) mit der Systemzeit beantworten
        cv.Optional(CONF_ANSWER_TIME, default=True): cv.boolean,
        # Aus und wieder an (ohne neue Farbe): zuletzt aktive Szene erneut starten
        cv.Optional(CONF_RESTORE_EFFECT_ON_TURN_ON, default=True): cv.boolean,
        # Der Controller macht Gamma und Uebergaenge selbst
        cv.Optional(CONF_GAMMA_CORRECT, default=1.0): cv.positive_float,
        cv.Optional(CONF_DEFAULT_TRANSITION_LENGTH, default="0s"): cv.positive_time_period_milliseconds,
    }
).extend(cv.COMPONENT_SCHEMA)

SEGMENTS_SCHEMA = light.ADDRESSABLE_LIGHT_SCHEMA.extend(
    {
        cv.GenerateID(CONF_OUTPUT_ID): cv.declare_id(GoveeH70D1Segments),
        cv.GenerateID(CONF_H70D1_ID): cv.use_id(GoveeH70D1Light),
        cv.Optional(CONF_NUM_SEGMENTS, default=10): cv.int_range(min=1, max=16),
        # Mindestabstand zwischen zwei Updates (Effekte!)
        cv.Optional(CONF_MIN_INTERVAL, default="200ms"): cv.positive_time_period_milliseconds,
        cv.Optional(CONF_GAMMA_CORRECT, default=1.0): cv.positive_float,
        cv.Optional(CONF_DEFAULT_TRANSITION_LENGTH, default="0s"): cv.positive_time_period_milliseconds,
    }
).extend(cv.COMPONENT_SCHEMA)

CONFIG_SCHEMA = cv.All(
    add_library_scenes,
    cv.typed_schema(
        {"main": MAIN_SCHEMA, "segments": SEGMENTS_SCHEMA},
        default_type="main",
        lower=True,
    ),
    cv.only_on([PLATFORM_RTL87XX]),
)


async def to_code(config):
    if config[CONF_TYPE] == "segments":
        var = cg.new_Pvariable(config[CONF_OUTPUT_ID])
        await cg.register_component(var, config)
        await light.register_light(var, config)
        parent = await cg.get_variable(config[CONF_H70D1_ID])
        cg.add(var.set_parent(parent))
        cg.add(var.set_num_segments(config[CONF_NUM_SEGMENTS]))
        cg.add(var.set_min_interval(config[CONF_MIN_INTERVAL]))
        return

    var = cg.new_Pvariable(config[CONF_OUTPUT_ID])
    await cg.register_component(var, config)
    await light.register_light(var, config)
    cg.add(var.set_pins(config[CONF_TX_PIN], config[CONF_RX_PIN]))
    cg.add(var.set_baud_rate(config[CONF_BAUD_RATE]))
    cg.add(var.set_min_interval(config[CONF_MIN_INTERVAL]))
    cg.add(var.set_frame_gap(config[CONF_FRAME_GAP]))
    cg.add(var.set_sync_state(config[CONF_SYNC_STATE]))
    cg.add(var.set_query_on_boot(config[CONF_QUERY_ON_BOOT]))
    cg.add(var.set_restore_color_on_turn_on(config[CONF_RESTORE_COLOR_ON_TURN_ON]))
    cg.add(var.set_poll_interval(config[CONF_POLL_INTERVAL]))
    cg.add(var.set_answer_time(config[CONF_ANSWER_TIME]))
    cg.add(var.set_restore_effect_on_turn_on(config[CONF_RESTORE_EFFECT_ON_TURN_ON]))
