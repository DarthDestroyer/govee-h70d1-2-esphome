#!/usr/bin/env python3
"""
Szenen aus der Govee-Effektbibliothek holen und als ESPHome-Effekte ausgeben.

Benutzung (am PC, mit Internet):
    pip install requests
    python govee_scenes.py H70D1                # alle Szenen
    python govee_scenes.py H70D1 eis glitzer    # nur Namen, die einen Begriff enthalten
    python govee_scenes.py H70D1 8737           # nur diesen Szenen-Code
    python govee_scenes.py H70D1 8737 --raw     # Rohdaten (JSON) dieser Szene

Beruecksichtigt modellspezifische Abweichungen ("specialEffect") und gibt den
Szenentyp ("sceneType") mit aus - beides bestimmt das Paketformat.
"""
import json
import sys

import requests

APP_VERSION = "6.5.02"
HEADERS = {
    "AppVersion": APP_VERSION,
    "User-Agent": f"GoveeHome/{APP_VERSION} (com.ihoment.GoVeeSensor; build:2; iOS 16.5.0) Alamofire/5.6.4",
}


def effective(eff: dict, scene: dict, sku: str) -> dict:
    """Werte fuer dieses Modell, ggf. aus specialEffect ueberschrieben."""
    out = {
        "code": eff.get("sceneCode") or scene.get("sceneCode"),
        "param": eff.get("scenceParam", ""),
        "type": eff.get("sceneType", scene.get("sceneType")),
        "special": False,
    }
    for sp in eff.get("specialEffect") or []:
        skus = sp.get("supportSku") or []
        if isinstance(skus, str):
            skus = [s.strip() for s in skus.split(",")]
        if sku.upper() in [s.upper() for s in skus]:
            out["special"] = True
            if sp.get("scenceParam"):
                out["param"] = sp["scenceParam"]
            if sp.get("sceneCode"):
                out["code"] = sp["sceneCode"]
            if sp.get("sceneType") is not None:
                out["type"] = sp["sceneType"]
    return out


def main() -> None:
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    raw = "--raw" in sys.argv
    if not args:
        print(__doc__)
        sys.exit(1)
    sku = args[0]
    terms = [t.lower() for t in args[1:]]
    url = f"https://app2.govee.com/appsku/v1/light-effect-libraries?sku={sku}"
    resp = requests.get(url, headers=HEADERS, timeout=15)
    resp.raise_for_status()
    cats = resp.json().get("data", {}).get("categories", [])
    if not cats:
        print(f"# Keine Szenen fuer {sku} in der Bibliothek.")
        return

    names = set()
    count = 0
    for cat in cats:
        for scene in cat.get("scenes", []):
            for eff in scene.get("lightEffects", []):
                name = eff.get("scenceName") or scene.get("sceneName", "Szene")
                e = effective(eff, scene, sku)
                if terms and not any(t in name.lower() or t == str(e["code"]) for t in terms):
                    continue
                if raw:
                    print(json.dumps({"scene": {k: v for k, v in scene.items() if k != "lightEffects"},
                                      "effect": eff}, indent=2, ensure_ascii=False))
                    continue
                base = name
                n = 2
                while name in names:
                    name = f"{base} {n}"
                    n += 1
                names.add(name)
                note = " (modellspezifisch)" if e["special"] else ""
                print(f"# {cat.get('categoryName', '')}{note}")
                print("- govee_scene:")
                print(f'    name: "{name}"')
                print(f"    code: {e['code']}")
                if e["type"] is not None:
                    print(f"    type: {e['type']}")
                if e["param"]:
                    print(f'    param: "{e["param"]}"')
                count += 1
    if not raw:
        print(f"# {count} Szene(n)")


if __name__ == "__main__":
    main()
