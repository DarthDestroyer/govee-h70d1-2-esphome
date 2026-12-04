"""Szenen aus der Govee-Effektbibliothek beim Kompilieren als Effekte anlegen.

    light:
      - platform: h70d1
        govee_scenes:
          sku: H70D1                    # Standard
          include: [Aurora, 8737]       # optional: nur diese (Name oder Code)
          exclude: [Party]              # optional
          max_age: 7d                   # Cache-Alter, danach neu laden

Die Bibliothek wird von app2.govee.com geladen und unter .esphome/ zwischengespeichert.
Ohne Internet wird der Cache benutzt, sonst die mitgelieferte Liste (scenes_<SKU>.json).
Selbst definierte govee_scene-Effekte (gleicher Code oder Name) haben Vorrang.
"""

import json
import logging
from pathlib import Path
import time

import esphome.config_validation as cv
from esphome.core import CORE

_LOGGER = logging.getLogger(__name__)

CONF_GOVEE_SCENES = "govee_scenes"
CONF_SKU = "sku"
CONF_INCLUDE = "include"
CONF_EXCLUDE = "exclude"
CONF_MAX_AGE = "max_age"

APP_VERSION = "6.5.02"
HEADERS = {
    "AppVersion": APP_VERSION,
    "User-Agent": f"GoveeHome/{APP_VERSION} (com.ihoment.GoVeeSensor; build:2; iOS 16.5.0) Alamofire/5.6.4",
}
URL = "https://app2.govee.com/appsku/v1/light-effect-libraries?sku={sku}"

_match = cv.ensure_list(cv.Any(cv.uint16_t, cv.string))

SCENES_SCHEMA = cv.Schema(
    {
        cv.Optional(CONF_SKU, default="H70D1"): cv.All(cv.string, cv.Upper),
        cv.Optional(CONF_INCLUDE, default=[]): _match,
        cv.Optional(CONF_EXCLUDE, default=[]): _match,
        cv.Optional(CONF_MAX_AGE, default="7d"): cv.positive_time_period_seconds,
    }
)


def _effective(eff: dict, scene: dict, sku: str) -> dict:
    """Werte fuer dieses Modell, ggf. aus specialEffect ueberschrieben."""
    out = {
        "name": eff.get("scenceName") or scene.get("sceneName") or "Szene",
        "code": eff.get("sceneCode") or scene.get("sceneCode"),
        "param": eff.get("scenceParam") or "",
        "type": eff.get("sceneType", scene.get("sceneType")),
    }
    for sp in eff.get("specialEffect") or []:
        skus = sp.get("supportSku") or []
        if isinstance(skus, str):
            skus = [s.strip() for s in skus.split(",")]
        if sku in [str(s).upper() for s in skus]:
            if sp.get("scenceParam"):
                out["param"] = sp["scenceParam"]
            if sp.get("sceneCode"):
                out["code"] = sp["sceneCode"]
            if sp.get("sceneType") is not None:
                out["type"] = sp["sceneType"]
    return out


def _parse_library(data: dict, sku: str) -> list[dict]:
    scenes = []
    for cat in data.get("data", {}).get("categories", []) or []:
        for scene in cat.get("scenes", []) or []:
            for eff in scene.get("lightEffects", []) or []:
                e = _effective(eff, scene, sku)
                if e["code"]:
                    e["category"] = cat.get("categoryName", "")
                    scenes.append(e)
    return scenes


def _download(sku: str) -> list[dict]:
    import requests  # in der ESPHome-Umgebung vorhanden

    resp = requests.get(URL.format(sku=sku), headers=HEADERS, timeout=15)
    resp.raise_for_status()
    scenes = _parse_library(resp.json(), sku)
    if not scenes:
        raise ValueError(f"Keine Szenen fuer {sku} in der Bibliothek")
    return scenes


def _load(sku: str, max_age: float) -> list[dict]:
    cache = None
    try:
        cache = Path(CORE.data_dir) / f"govee_scenes_{sku}.json"
    except Exception:  # noqa: BLE001 - z.B. ohne config_path
        pass

    if cache is not None and cache.is_file() and time.time() - cache.stat().st_mtime < max_age:
        return json.loads(cache.read_text(encoding="utf-8"))

    try:
        scenes = _download(sku)
        if cache is not None:
            cache.parent.mkdir(parents=True, exist_ok=True)
            cache.write_text(json.dumps(scenes, ensure_ascii=False, indent=1), encoding="utf-8")
        _LOGGER.info("Govee-Bibliothek %s geladen: %d Szenen", sku, len(scenes))
        return scenes
    except Exception as err:  # noqa: BLE001
        _LOGGER.warning("Govee-Bibliothek %s nicht erreichbar (%s)", sku, err)

    if cache is not None and cache.is_file():
        _LOGGER.warning("Nutze zwischengespeicherte Szenenliste %s", cache.name)
        return json.loads(cache.read_text(encoding="utf-8"))
    bundled = Path(__file__).parent / f"scenes_{sku}.json"
    if bundled.is_file():
        _LOGGER.warning("Nutze mitgelieferte Szenenliste %s", bundled.name)
        return json.loads(bundled.read_text(encoding="utf-8"))
    raise cv.Invalid(f"Keine Szenenliste fuer {sku} verfuegbar (kein Internet, kein Cache)")


def _matches(scene: dict, items) -> bool:
    name = str(scene["name"]).lower()
    for it in items:
        if isinstance(it, int) and it == scene["code"]:
            return True
        if isinstance(it, str) and (it.lower() == name or it == str(scene["code"])):
            return True
    return False


def add_library_scenes(config):
    """Vor der eigentlichen Validierung: govee_scenes -> govee_scene-Effekte."""
    if not isinstance(config, dict) or CONF_GOVEE_SCENES not in config:
        return config
    config = config.copy()
    opts = SCENES_SCHEMA(config.pop(CONF_GOVEE_SCENES) or {})
    if str(config.get("type", "main")).lower() != "main":
        raise cv.Invalid("govee_scenes gehoert zum Hauptlicht (platform: h70d1 ohne type)")

    scenes = _load(opts[CONF_SKU], opts[CONF_MAX_AGE].total_seconds)

    effects = list(config.get("effects") or [])
    names, codes = set(), set()
    for eff in effects:
        if isinstance(eff, dict):
            for val in eff.values():
                if isinstance(val, dict):
                    if val.get("name") is not None:
                        names.add(str(val["name"]).lower())
                    if val.get("code") is not None:
                        try:
                            codes.add(int(val["code"]))
                        except (TypeError, ValueError):
                            pass

    added = 0
    for sc in scenes:
        if opts[CONF_INCLUDE] and not _matches(sc, opts[CONF_INCLUDE]):
            continue
        if _matches(sc, opts[CONF_EXCLUDE]) or int(sc["code"]) in codes:
            continue
        base = str(sc["name"]).strip() or f"Szene {sc['code']}"
        name, n = base, 2
        while name.lower() in names:
            name = f"{base} {n}"
            n += 1
        names.add(name.lower())
        codes.add(int(sc["code"]))
        eff = {"name": name, "code": int(sc["code"])}
        if sc.get("param"):
            eff["param"] = sc["param"]
            if sc.get("type") is not None:
                eff["type"] = int(sc["type"])
        effects.append({"govee_scene": eff})
        added += 1

    _LOGGER.info("govee_scenes: %d Szene(n) als Effekt hinzugefuegt", added)
    config["effects"] = effects
    return config
