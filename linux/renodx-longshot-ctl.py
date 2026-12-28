#!/usr/bin/env python3
"""CLI and local Web UI controller for RenoDX Longshot Linux Vulkan Layer.

Pure Python 3 standard library only (zero external dependencies).
"""

from __future__ import annotations

import argparse
import json
import os
import sys
import threading
import time
import urllib.parse
import webbrowser
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from typing import Any

ENV_KEY = "LONGSHOT_RENODX"
ENV_LINE = "LONGSHOT_RENODX=1"

SETTINGS_SCHEMA: list[dict[str, Any]] = [
    {
        "key": "PresetOff",
        "section": "Options",
        "label": "Mode Vanilla (comparaison A/B)",
        "type": "bool",
        "default": 0,
        "min": 0,
        "max": 1,
        "step": 1,
        "unit": "",
        "help": "Active temporairement les reglages Vanilla (equivalant au bouton Preset Off de ReShade).",
    },
    {
        "key": "ToneMapPeakNits",
        "section": "Output",
        "label": "Luminosite maximale (Peak Brightness)",
        "type": "float",
        "default": 1000.0,
        "min": 48.0,
        "max": 4000.0,
        "step": 10.0,
        "unit": " nits",
        "help": "Pic lumineux de votre ecran HDR (ex: 1000 nits OLED, 600 nits LCD HDR600).",
    },
    {
        "key": "ToneMapGameNits",
        "section": "Output",
        "label": "Luminosite du jeu (Game Brightness)",
        "type": "float",
        "default": 203.0,
        "min": 48.0,
        "max": 500.0,
        "step": 1.0,
        "unit": " nits",
        "help": "Blanc de reference du jeu (203 nits recommande).",
    },
    {
        "key": "ToneMapUINits",
        "section": "Output",
        "label": "Luminosite de l'interface (UI Brightness)",
        "type": "float",
        "default": 203.0,
        "min": 48.0,
        "max": 500.0,
        "step": 1.0,
        "unit": " nits",
        "help": "Luminosite des menus, textes et icones.",
    },
    {
        "key": "GlobalColorSpace",
        "section": "Output",
        "label": "Espace colorimetrique (Global Color Space)",
        "type": "select",
        "default": 1,
        "min": 0,
        "max": 2,
        "step": 1,
        "options": [
            {"value": 0, "label": "Vanilla"},
            {"value": 1, "label": "BT709 (recommande)"},
            {"value": 2, "label": "DCI-P3"},
        ],
        "help": "Espace couleur de la scene HDR.",
    },
    {
        "key": "ToneMapTypeV3",
        "section": "Grading",
        "label": "Tonemapper",
        "type": "select",
        "default": 1,
        "min": 0,
        "max": 1,
        "step": 1,
        "options": [
            {"value": 0, "label": "Vanilla"},
            {"value": 1, "label": "PsychoV35 (recommande)"},
        ],
        "help": "Choix du tone mapper applique par RenoDX.",
    },
    {
        "key": "MidgrayMatching",
        "section": "Grading",
        "label": "Gris moyen (Midgray)",
        "type": "select",
        "default": 1,
        "min": 0,
        "max": 1,
        "step": 1,
        "options": [
            {"value": 0, "label": "Render"},
            {"value": 1, "label": "Vanilla (recommande)"},
        ],
        "help": "Correspondance du gris moyen avec le rendu d'origine.",
    },
    {
        "key": "VanillaSlope",
        "section": "Grading",
        "label": "Match Tone Slope",
        "type": "bool",
        "default": 1,
        "min": 0,
        "max": 1,
        "step": 1,
        "help": "Conserve la pente tonale d'origine.",
    },
    {
        "key": "ColorGradeConeContrast",
        "section": "Grading",
        "label": "Tone Slope",
        "type": "float",
        "default": 50.0,
        "min": 0.0,
        "max": 100.0,
        "step": 1.0,
        "unit": "",
        "help": "Contraste de pente tonale (50 = neutre).",
    },
    {
        "key": "FxGameHueClip",
        "section": "Grading",
        "label": "Hue Clip Emulation",
        "type": "float",
        "default": 50.0,
        "min": 0.0,
        "max": 100.0,
        "step": 1.0,
        "unit": "",
        "help": "Emule le comportement des teintes lumineuses du jeu.",
    },
    {
        "key": "ColorGradeExposure",
        "section": "Grading",
        "label": "Exposure",
        "type": "float",
        "default": 1.0,
        "min": 0.0,
        "max": 2.0,
        "step": 0.01,
        "unit": "x",
        "help": "Multiplicateur d'exposition (1.00x = neutre).",
    },
    {
        "key": "ColorGradeHighlights",
        "section": "Grading",
        "label": "Highlights",
        "type": "float",
        "default": 50.0,
        "min": 0.0,
        "max": 100.0,
        "step": 1.0,
        "unit": "",
        "help": "Hautes lumieres (50 = neutre).",
    },
    {
        "key": "ColorGradeShadows",
        "section": "Grading",
        "label": "Shadows",
        "type": "float",
        "default": 50.0,
        "min": 0.0,
        "max": 100.0,
        "step": 1.0,
        "unit": "",
        "help": "Ombres (50 = neutre).",
    },
    {
        "key": "ColorGradeContrast",
        "section": "Grading",
        "label": "Contrast",
        "type": "float",
        "default": 50.0,
        "min": 0.0,
        "max": 100.0,
        "step": 1.0,
        "unit": "",
        "help": "Contraste global (50 = neutre).",
    },
    {
        "key": "ColorGradeSaturation",
        "section": "Grading",
        "label": "Saturation",
        "type": "float",
        "default": 50.0,
        "min": 0.0,
        "max": 100.0,
        "step": 1.0,
        "unit": "",
        "help": "Saturation des couleurs (50 = neutre).",
    },
    {
        "key": "FxLocalExposure",
        "section": "Effects",
        "label": "Local Exposure (Vanilla uniquement)",
        "type": "float",
        "default": 0.0,
        "min": 0.0,
        "max": 100.0,
        "step": 1.0,
        "unit": "",
        "help": "Actif seulement si Tonemapper = Vanilla.",
    },
    {
        "key": "FxBloom",
        "section": "Effects",
        "label": "Bloom",
        "type": "float",
        "default": 50.0,
        "min": 0.0,
        "max": 100.0,
        "step": 1.0,
        "unit": "",
        "help": "Intensite du bloom (50 = neutre).",
    },
    {
        "key": "DebugAAStrength",
        "section": "Effects",
        "label": "AA Strength",
        "type": "float",
        "default": 0.0,
        "min": 0.0,
        "max": 100.0,
        "step": 1.0,
        "unit": "",
        "help": "0 recommande par l'auteur de zelda-oot-oz.",
    },
    {
        "key": "HdrAnalysis",
        "section": "HDR Analysis",
        "label": "Analyse HDR en direct",
        "type": "bool",
        "default": 1,
        "min": 0,
        "max": 1,
        "step": 1,
        "help": "Calcule Peak RGB (MaxCLL), Peak Y, FALL, Min, Gamut % et Histogramme (surcout quasi nul).",
    },
    {
        "key": "HdrAnalysisOverlay",
        "section": "HDR Analysis",
        "label": "Overlay visuel en jeu",
        "type": "select",
        "default": 0,
        "min": 0,
        "max": 2,
        "step": 1,
        "options": [
            {"value": 0, "label": "Off (normal)"},
            {"value": 1, "label": "Heatmap Nits"},
            {"value": 2, "label": "Gamut CSP"},
        ],
        "help": "Affiche directement la carte thermique en nits ou la carte de gamut (BT.709 / DCI-P3 / BT.2020) en jeu.",
    },
]

SCHEMA_BY_KEY = {item["key"]: item for item in SETTINGS_SCHEMA}
DEFAULTS = {item["key"]: item["default"] for item in SETTINGS_SCHEMA}


def get_config_dir() -> Path:
    env_dir = os.environ.get("RENODX_LONGSHOT_DIR", "").strip()
    if env_dir:
        return Path(env_dir)
    xdg = os.environ.get("XDG_CONFIG_HOME", "").strip()
    base = Path(xdg) if xdg else (Path.home() / ".config")
    return base / "renodx-zelda-oot-longshot"


def get_ini_path(cfg_dir: Path) -> Path:
    env_cfg = os.environ.get("RENODX_LONGSHOT_CONFIG", "").strip()
    return Path(env_cfg) if env_cfg else (cfg_dir / "renodx-longshot.ini")


def get_default_profile() -> Path:
    return Path.home() / ".local" / "share" / "longshot" / "profiles" / "default"


def clamp_value(key: str, raw: Any) -> int | float:
    spec = SCHEMA_BY_KEY[key]
    if spec["type"] in ("bool", "select"):
        if isinstance(raw, bool):
            val = 1 if raw else 0
        elif isinstance(raw, str):
            low = raw.strip().lower()
            if low in ("on", "true", "yes"):
                val = 1
            elif low in ("off", "false", "no"):
                val = 0
            else:
                val = int(float(low))
        else:
            val = int(raw)
        return max(int(spec["min"]), min(int(spec["max"]), val))
    fval = float(raw)
    return max(float(spec["min"]), min(float(spec["max"]), fval))


def format_ini_value(key: str, val: int | float) -> str:
    spec = SCHEMA_BY_KEY[key]
    if spec["type"] in ("bool", "select"):
        return str(int(val))
    if spec["step"] < 1.0:
        return f"{float(val):.2f}"
    fval = float(val)
    return str(int(round(fval))) if abs(fval - round(fval)) < 1e-6 else f"{fval:.2f}"


def read_settings(ini_path: Path) -> dict[str, int | float]:
    values: dict[str, int | float] = dict(DEFAULTS)
    if not ini_path.exists():
        return values
    for raw_line in ini_path.read_text(encoding="utf-8", errors="replace").splitlines():
        line = raw_line.strip()
        if not line or line.startswith((";", "#", "[")):
            continue
        if "=" not in line:
            continue
        k, v = line.split("=", 1)
        k = k.strip()
        v = v.strip()
        if k in SCHEMA_BY_KEY:
            try:
                values[k] = clamp_value(k, v)
            except ValueError:
                pass
    return values


def atomic_write_text(path: Path, text: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_suffix(path.suffix + ".tmp")
    tmp.write_text(text, encoding="utf-8")
    os.replace(tmp, path)


def write_settings(ini_path: Path, values: dict[str, int | float]) -> dict[str, int | float]:
    clean: dict[str, int | float] = {}
    for item in SETTINGS_SCHEMA:
        k = item["key"]
        clean[k] = clamp_value(k, values.get(k, item["default"]))
    lines = [
        "; Configuration RenoDX HDR pour Longshot (Linux Vulkan Layer)",
        "; Relu automatiquement a chaud pendant le jeu (~4x/s).",
        "",
        "[RenoDX]",
    ]
    current_section = None
    for item in SETTINGS_SCHEMA:
        sec = item["section"]
        if sec != current_section:
            current_section = sec
            lines.append(f"; --- {sec} ---")
        k = item["key"]
        lines.append(f"{k}={format_ini_value(k, clean[k])}")
    atomic_write_text(ini_path, "\n".join(lines) + "\n")
    return clean


def read_status_json(cfg_dir: Path) -> dict[str, Any]:
    p = cfg_dir / "renodx-longshot-status.json"
    if not p.exists():
        return {"active": False, "message": "Le jeu n'a pas encore cree de fichier de statut."}
    try:
        data = json.loads(p.read_text(encoding="utf-8", errors="replace"))
        data["exists"] = True
        return data
    except Exception as exc:
        return {"active": False, "message": f"Erreur de lecture du statut : {exc}"}


def read_log_tail(cfg_dir: Path, lines: int = 80) -> str:
    p = cfg_dir / "renodx-longshot.log"
    if not p.exists():
        return "(Aucun log pour l'instant — lancez le jeu avec LONGSHOT_RENODX=1)"
    content = p.read_text(encoding="utf-8", errors="replace").splitlines()
    return "\n".join(content[-max(1, lines) :])


def dump_action(cfg_dir: Path, action: str) -> dict[str, Any]:
    cfg_dir.mkdir(parents=True, exist_ok=True)
    arm_flag = cfg_dir / "renodx-dump-once.flag"
    now_flag = cfg_dir / "renodx-dump-now.flag"
    stop_flag = cfg_dir / "renodx-dump-stop.flag"
    if action == "arm":
        atomic_write_text(arm_flag, "1\n")
        return {"ok": True, "message": "Dump arme pour le prochain lancement (1x, arret auto)."}
    if action == "cancel":
        arm_flag.unlink(missing_ok=True)
        return {"ok": True, "message": "Dump programme annule."}
    if action == "now":
        stop_flag.unlink(missing_ok=True)
        atomic_write_text(now_flag, "1\n")
        return {"ok": True, "message": "Demande de dump immediat envoyee au jeu."}
    if action == "stop":
        now_flag.unlink(missing_ok=True)
        atomic_write_text(stop_flag, "1\n")
        return {"ok": True, "message": "Demande d'arret du dump envoyee au jeu."}
    raise ValueError(f"Action inconnue : {action}")


def reset_hdr_peak(cfg_dir: Path) -> dict[str, Any]:
    cfg_dir.mkdir(parents=True, exist_ok=True)
    atomic_write_text(cfg_dir / "renodx-hdr-reset-peak.flag", "1\n")
    return {"ok": True, "message": "Pic session remis a zero (envoye au jeu)."}


def format_hdr_cli(status: dict[str, Any]) -> str:
    if not status.get("exists"):
        return status.get("message", "Aucun statut disponible. Lancez d'abord Longshot avec LONGSHOT_RENODX=1.")
    hdr_label = status.get("hdr_output_label") or ("HDR10 (PQ BT.2020)" if status.get("hdr_output") else "SDR (HDR inactif)")
    ana = status.get("hdr_analysis") or {}
    enabled = bool(ana.get("enabled", False))
    overlay = int(ana.get("overlay", 0))
    overlay_names = {0: "Off (normal)", 1: "Heatmap Nits", 2: "Gamut CSP"}
    lines = [
        f"RenoDX HDR Analysis (v{status.get('version', '?')}) — {'ACTIF' if status.get('active') else 'ARRETE'}",
        f"Sortie   : {hdr_label} | Overlay : {overlay_names.get(overlay, str(overlay))}",
        f"Maj      : {status.get('updated', '-')}",
    ]
    if not enabled:
        lines.append("Analyse  : Desactivee (HdrAnalysis=0)")
        return "\n".join(lines) + "\n"
    if not ana.get("has_data"):
        lines.append("Analyse  : En attente d'images HDR...")
        return "\n".join(lines) + "\n"
    lines.extend([
        "",
        f"Peak RGB (MaxCLL) : {ana.get('peak_rgb_nits', 0.0):8.1f} nits  (Pic max session : {ana.get('session_peak_rgb_nits', 0.0):.1f} nits)",
        f"Peak Luminance Y  : {ana.get('peak_lum_nits', 0.0):8.1f} nits  (Pic max Y       : {ana.get('session_peak_lum_nits', 0.0):.1f} nits)",
        f"Moyenne (FALL)    : {ana.get('avg_lum_nits', 0.0):8.1f} nits  | Noir min : {ana.get('min_lum_nits', 0.0):.4f} nits",
        f"> SDR (203 nits)  : {ana.get('above_sdr_pct', 0.0):6.1f} %     | Clipped  : {ana.get('clipped_pct', 0.0):.2f} % | Echantillons : {ana.get('sample_count', 0)}",
        f"Gamut CSP         : BT.709 {ana.get('bt709_pct', 0.0):5.1f}% | DCI-P3 {ana.get('dcip3_pct', 0.0):5.1f}% | BT.2020 {ana.get('bt2020_pct', 0.0):5.1f}%",
        "",
        "Histogramme Nits :",
    ])
    labels = ana.get("hist_labels") or ["0", "0.1", "1", "10", "50", "100", "203", "300", "400", "600", "800", "1k", "1.5k", "2k", "4k", "4k+"]
    pcts = ana.get("hist_pct") or [0.0] * 16
    max_pct = max([float(p) for p in pcts] + [1.0])
    for i in range(min(16, len(labels), len(pcts))):
        p = float(pcts[i])
        bar_len = int(round((p / max_pct) * 28))
        bar = "#" * bar_len
        lines.append(f"  {labels[i]:>4s} nits | {bar:<28s} {p:5.1f}%")
    return "\n".join(lines) + "\n"


def build_state_payload(cfg_dir: Path, ini_path: Path) -> dict[str, Any]:
    return {
        "config_dir": str(cfg_dir),
        "ini_path": str(ini_path),
        "settings": read_settings(ini_path),
        "schema": SETTINGS_SCHEMA,
        "status": read_status_json(cfg_dir),
        "dump_armed_file": (cfg_dir / "renodx-dump-once.flag").exists(),
        "server_time": time.strftime("%Y-%m-%d %H:%M:%S"),
    }


def set_profile_env(profile_dir: Path, enable: bool) -> str:
    if not profile_dir.is_dir():
        raise FileNotFoundError(f"Dossier de profil introuvable : {profile_dir}")
    env_file = profile_dir / "longshot_env.txt"
    lines: list[str] = []
    if env_file.exists():
        lines = env_file.read_text(encoding="utf-8", errors="replace").splitlines()
    filtered = [l for l in lines if not l.strip().startswith(ENV_KEY + "=")]
    if enable:
        filtered.append(ENV_LINE)
    new_text = ("\n".join(filtered) + "\n") if filtered else ""
    atomic_write_text(env_file, new_text)
    if enable:
        return f"OK : {ENV_LINE} ajoute dans {env_file}"
    return f"OK : {ENV_KEY} retire de {env_file}"


WEB_HTML = r"""<!doctype html>
<html lang="fr">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>RenoDX Longshot — Controle Linux</title>
<style>
  :root {
    --bg: #0f131a;
    --panel: #171d27;
    --panel2: #1f2735;
    --border: #2c3649;
    --text: #e6ecf5;
    --muted: #94a3b8;
    --green: #4ade80;
    --amber: #fbbf24;
    --red: #f87171;
    --accent: #60a5fa;
  }
  * { box-sizing: border-box; }
  body {
    margin: 0; font-family: system-ui, -apple-system, Segoe UI, Roboto, sans-serif;
    background: var(--bg); color: var(--text); line-height: 1.45;
  }
  header {
    padding: 18px 24px; border-bottom: 1px solid var(--border);
    background: linear-gradient(90deg, #131924, #1b2434);
    display: flex; flex-wrap: wrap; justify-content: space-between; align-items: center; gap: 12px;
  }
  header h1 { margin: 0; font-size: 1.25rem; font-weight: 700; }
  header .sub { color: var(--muted); font-size: 0.85rem; }
  .wrap { max-width: 1120px; margin: 0 auto; padding: 20px; display: grid; grid-template-columns: 1.15fr 0.85fr; gap: 20px; }
  @media (max-width: 900px) { .wrap { grid-template-columns: 1fr; } }
  .card { background: var(--panel); border: 1px solid var(--border); border-radius: 12px; padding: 16px 18px; margin-bottom: 16px; }
  .card h2 { margin: 0 0 12px; font-size: 1rem; color: var(--accent); letter-spacing: 0.02em; }
  .row { display: grid; grid-template-columns: 1fr auto; gap: 6px 12px; align-items: center; margin-bottom: 12px; }
  .row label { font-size: 0.9rem; font-weight: 500; }
  .row .help { grid-column: 1 / -1; font-size: 0.78rem; color: var(--muted); margin-top: -2px; }
  .row input[type=range] { grid-column: 1 / -1; width: 100%; accent-color: var(--accent); }
  .row select, .row input[type=number] {
    background: var(--panel2); color: var(--text); border: 1px solid var(--border);
    border-radius: 6px; padding: 5px 8px; font-size: 0.88rem;
  }
  .val { font-variant-numeric: tabular-nums; font-size: 0.86rem; color: var(--accent); min-width: 72px; text-align: right; }
  .btns { display: flex; flex-wrap: wrap; gap: 8px; margin-top: 8px; }
  button {
    background: var(--panel2); color: var(--text); border: 1px solid var(--border);
    border-radius: 8px; padding: 8px 13px; cursor: pointer; font-size: 0.86rem; font-weight: 600;
  }
  button:hover { border-color: var(--accent); }
  button.primary { background: #2563eb; border-color: #3b82f6; }
  button.danger { background: #7f1d1d; border-color: #b91c1c; }
  button.warn { background: #78350f; border-color: #d97706; }
  .kv { display: flex; justify-content: space-between; padding: 5px 0; border-bottom: 1px solid rgba(255,255,255,0.05); font-size: 0.86rem; gap: 10px; }
  .kv:last-child { border-bottom: 0; }
  .pill { font-weight: 600; font-family: ui-monospace, SFMono-Regular, Menlo, monospace; font-size: 0.8rem; }
  .ok { color: var(--green); }
  .amber { color: var(--amber); }
  .err { color: var(--red); }
  .muted { color: var(--muted); }
  .warning-box { background: rgba(248,113,113,0.12); border: 1px solid var(--red); color: #fecaca; padding: 10px 12px; border-radius: 8px; margin: 10px 0; font-size: 0.85rem; }
  pre {
    background: #090c11; border: 1px solid var(--border); border-radius: 8px;
    padding: 10px; font-size: 0.76rem; overflow: auto; max-height: 260px; white-space: pre-wrap; color: #cbd5e1;
  }
  .toast { font-size: 0.8rem; color: var(--green); min-height: 1.2em; }
  .ana-head { display: flex; flex-wrap: wrap; justify-content: space-between; align-items: center; gap: 8px; margin-bottom: 10px; }
  .ana-head h2 { margin: 0; }
  .ana-actions { display: flex; flex-wrap: wrap; align-items: center; gap: 6px; margin-bottom: 12px; }
  .ana-toggle { display: inline-flex; align-items: center; gap: 5px; font-size: 0.82rem; color: var(--muted); margin-right: 4px; cursor: pointer; }
  .seg-btns { display: inline-flex; border: 1px solid var(--border); border-radius: 8px; overflow: hidden; }
  .seg-btns button { border: 0; border-right: 1px solid var(--border); border-radius: 0; padding: 5px 10px; font-size: 0.78rem; }
  .seg-btns button:last-child { border-right: 0; }
  .seg-btns button.active { background: #2563eb; color: #fff; }
  button.sm { padding: 5px 10px; font-size: 0.78rem; }
  .kpi-grid { display: grid; grid-template-columns: repeat(3, 1fr); gap: 8px; margin-bottom: 12px; }
  @media (max-width: 520px) { .kpi-grid { grid-template-columns: repeat(2, 1fr); } }
  .kpi { background: var(--panel2); border: 1px solid var(--border); border-radius: 8px; padding: 8px 10px; }
  .kpi-label { font-size: 0.7rem; color: var(--muted); text-transform: uppercase; letter-spacing: 0.04em; }
  .kpi-val { font-size: 1.05rem; font-weight: 700; font-variant-numeric: tabular-nums; margin-top: 2px; }
  .kpi-sub { font-size: 0.72rem; color: var(--muted); font-variant-numeric: tabular-nums; }
  .gamut-bar { display: flex; height: 10px; border-radius: 99px; overflow: hidden; background: #090c11; border: 1px solid var(--border); margin: 6px 0 4px; }
  .gamut-709 { background: #94a3b8; transition: width 0.2s; }
  .gamut-p3 { background: #4ade80; transition: width 0.2s; }
  .gamut-2020 { background: #3b82f6; transition: width 0.2s; }
  .gamut-txt { display: flex; justify-content: space-between; font-size: 0.76rem; color: var(--muted); font-variant-numeric: tabular-nums; gap: 6px; flex-wrap: wrap; }
  .hist-wrap { margin-top: 12px; }
  .hist-title { font-size: 0.76rem; color: var(--muted); margin-bottom: 6px; display: flex; justify-content: space-between; }
  .hist { display: grid; grid-template-columns: repeat(16, 1fr); gap: 3px; align-items: end; height: 86px; background: #090c11; border: 1px solid var(--border); border-radius: 8px; padding: 6px 5px 4px; }
  .hist-col { display: flex; flex-direction: column; align-items: center; justify-content: flex-end; height: 100%; }
  .hist-bar { width: 100%; min-height: 2px; border-radius: 3px 3px 0 0; transition: height 0.18s; }
  .hist-labels { display: grid; grid-template-columns: repeat(16, 1fr); gap: 3px; margin-top: 3px; font-size: 0.58rem; color: var(--muted); text-align: center; }
  .legend { display: flex; flex-wrap: wrap; gap: 8px; margin-top: 10px; padding: 8px 10px; background: #090c11; border: 1px solid var(--border); border-radius: 8px; font-size: 0.74rem; color: var(--muted); }
  .legend span { display: inline-flex; align-items: center; gap: 4px; }
  .sw { width: 10px; height: 10px; border-radius: 2px; display: inline-block; border: 1px solid rgba(255,255,255,0.2); }
</style>
</head>
<body>
<header>
  <div>
    <h1>RenoDX Longshot — Panneau Linux</h1>
    <div class="sub">Reglages HDR en direct (rechargement auto dans le jeu) • <span id="cfgPath">...</span></div>
  </div>
  <div class="btns">
    <button id="btnPreset" class="warn">Preset Off (Vanilla A/B)</button>
    <button id="btnReset">Reinitialiser tout</button>
  </div>
</header>
<div class="wrap">
  <div id="settingsCol"></div>
  <div>
    <div class="card">
      <div class="ana-head">
        <h2>Analyse HDR en direct (style Lilium)</h2>
        <span id="anaBadge" class="pill muted">...</span>
      </div>
      <div class="ana-actions">
        <label class="ana-toggle"><input type="checkbox" id="chkHdrAna" checked> Activee</label>
        <div class="seg-btns" role="group" aria-label="Overlay visuel">
          <button id="ovBtn0" data-ov="0" class="active">Normal</button>
          <button id="ovBtn1" data-ov="1">Heatmap Nits</button>
          <button id="ovBtn2" data-ov="2">Gamut CSP</button>
        </div>
        <button id="btnResetPeak" class="sm">Reset pic</button>
      </div>
      <div id="anaBody">
        <div class="kpi-grid">
          <div class="kpi"><div class="kpi-label">Peak RGB (MaxCLL)</div><div class="kpi-val" id="kPeakRgb">-</div><div class="kpi-sub">image courante</div></div>
          <div class="kpi"><div class="kpi-label">Pic max session</div><div class="kpi-val ok" id="kSessPeak">-</div><div class="kpi-sub" id="kSessY">Y max : -</div></div>
          <div class="kpi"><div class="kpi-label">Peak Luminance Y</div><div class="kpi-val" id="kPeakY">-</div><div class="kpi-sub">luminance BT.2020</div></div>
          <div class="kpi"><div class="kpi-label">Moyenne (FALL)</div><div class="kpi-val" id="kAvg">-</div><div class="kpi-sub">grille 8x8</div></div>
          <div class="kpi"><div class="kpi-label">Noir min</div><div class="kpi-val" id="kMin">-</div><div class="kpi-sub">100% pixels</div></div>
          <div class="kpi"><div class="kpi-label">&gt; SDR / Clipping</div><div class="kpi-val" id="kSdr">-</div><div class="kpi-sub" id="kClip">clip : -</div></div>
        </div>
        <div style="font-size:0.76rem;color:var(--muted)">Gamut CSP</div>
        <div class="gamut-bar">
          <div id="gBar709" class="gamut-709" style="width:100%"></div>
          <div id="gBarP3" class="gamut-p3" style="width:0%"></div>
          <div id="gBar2020" class="gamut-2020" style="width:0%"></div>
        </div>
        <div class="gamut-txt">
          <span><span class="sw" style="background:#94a3b8"></span> BT.709 : <b id="gTxt709">-</b></span>
          <span><span class="sw" style="background:#4ade80"></span> DCI-P3 : <b id="gTxtP3">-</b></span>
          <span><span class="sw" style="background:#3b82f6"></span> BT.2020 : <b id="gTxt2020">-</b></span>
        </div>
        <div class="hist-wrap">
          <div class="hist-title"><span>Histogramme Nits (0 -&gt; 4k+)</span><span id="kSamples">- echantillons</span></div>
          <div class="hist" id="histBars"></div>
          <div class="hist-labels" id="histLabels"></div>
        </div>
        <div id="anaLegend"></div>
      </div>
      <div class="toast" id="anaToast"></div>
    </div>
    <div class="card">
      <h2>Statut en direct</h2>
      <div id="statusBox" class="muted">Chargement...</div>
      <div id="warnBox"></div>
      <h2 style="margin-top:16px">Passes shader</h2>
      <div id="rolesBox" class="muted">En attente...</div>
    </div>
    <div class="card">
      <h2>Dump de shaders (1 clic)</h2>
      <div id="dumpState" class="kv"><span>Etat</span><span class="pill muted">...</span></div>
      <div class="btns">
        <button id="btnDumpArm" class="primary">Armer prochain lancement (1x)</button>
        <button id="btnDumpCancel">Annuler</button>
        <button id="btnDumpNow">Dumper maintenant</button>
        <button id="btnDumpStop" class="danger">Arreter</button>
      </div>
      <div class="toast" id="dumpToast"></div>
    </div>
    <div class="card">
      <h2>Logs recents</h2>
      <details open>
        <summary style="cursor:pointer;color:var(--muted);font-size:0.84rem;margin-bottom:8px">Afficher / masquer renodx-longshot.log</summary>
        <pre id="logPre">...</pre>
      </details>
    </div>
  </div>
</div>
<script>
let schema = [];
let settings = {};
let saveTimer = null;
let pendingPatch = {};
let uiDirtyUntil = 0;

const HIST_LABELS_DEFAULT = ['0', '0.1', '1', '10', '50', '100', '203', '300', '400', '600', '800', '1k', '1.5k', '2k', '4k', '4k+'];
const HIST_COLORS = [
  '#475569', '#64748b', '#78909c', '#94a3b8', '#cbd5e1', '#e2e8f0', '#f8fafc',
  '#22d3ee', '#38bdf8', '#4ade80', '#facc15', '#fb923c', '#f97316', '#ef4444', '#dc2626', '#e879f9'
];

function initHistogramDom() {
  const bars = document.getElementById('histBars');
  const lbls = document.getElementById('histLabels');
  bars.innerHTML = HIST_LABELS_DEFAULT.map((l, i) =>
    `<div class="hist-col" id="hCol${i}" title="${l} nits"><div class="hist-bar" id="hBar${i}" style="height:2px;background:${HIST_COLORS[i]}"></div></div>`
  ).join('');
  lbls.innerHTML = HIST_LABELS_DEFAULT.map(l => `<span>${l}</span>`).join('');
}

function esc(s) {
  return String(s).replace(/[&<>"']/g, c => ({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'}[c]));
}

function fmtVal(item, v) {
  if (item.step < 1) return Number(v).toFixed(2) + (item.unit || '');
  return Math.round(Number(v)) + (item.unit || '');
}

function renderControls() {
  const col = document.getElementById('settingsCol');
  const groups = {};
  for (const item of schema) {
    if (item.key === 'PresetOff') continue;
    (groups[item.section] ||= []).push(item);
  }
  let html = '';
  for (const [sec, items] of Object.entries(groups)) {
    html += `<div class="card"><h2>${esc(sec)}</h2>`;
    for (const item of items) {
      const val = settings[item.key] ?? item.default;
      if (item.type === 'select') {
        const opts = item.options.map(o => `<option value="${o.value}" ${Number(val)===o.value?'selected':''}>${esc(o.label)}</option>`).join('');
        html += `<div class="row"><label for="k_${item.key}">${esc(item.label)}</label><select id="k_${item.key}" data-key="${item.key}">${opts}</select><div class="help">${esc(item.help||'')}</div></div>`;
      } else if (item.type === 'bool') {
        html += `<div class="row"><label for="k_${item.key}">${esc(item.label)}</label><input type="checkbox" id="k_${item.key}" data-key="${item.key}" ${Number(val)?'checked':''}><div class="help">${esc(item.help||'')}</div></div>`;
      } else {
        html += `<div class="row"><label for="k_${item.key}">${esc(item.label)}</label><span class="val" id="v_${item.key}">${esc(fmtVal(item, val))}</span><input type="range" id="k_${item.key}" data-key="${item.key}" min="${item.min}" max="${item.max}" step="${item.step}" value="${val}"><div class="help">${esc(item.help||'')}</div></div>`;
      }
    }
    html += `</div>`;
  }
  col.innerHTML = html;
  for (const item of schema) {
    if (item.key === 'PresetOff') continue;
    const el = document.getElementById('k_' + item.key);
    if (!el) continue;
    const evt = item.type === 'float' ? 'input' : 'change';
    el.addEventListener(evt, () => {
      const v = item.type === 'bool' ? (el.checked ? 1 : 0) : Number(el.value);
      settings[item.key] = v;
      if (item.type === 'float') {
        document.getElementById('v_' + item.key).textContent = fmtVal(item, v);
      }
      syncAnalysisQuickControls();
      queueSave({[item.key]: v});
    });
  }
}

function syncAnalysisQuickControls() {
  const anaOn = Number(settings.HdrAnalysis ?? 1) === 1;
  const ov = Number(settings.HdrAnalysisOverlay ?? 0);
  const chk = document.getElementById('chkHdrAna');
  if (chk) chk.checked = anaOn;
  for (let i = 0; i < 3; i++) {
    const b = document.getElementById('ovBtn' + i);
    if (b) b.className = (ov === i) ? 'active' : '';
  }
}

function syncInputsFromSettings() {
  if (Date.now() < uiDirtyUntil) return;
  const presetBtn = document.getElementById('btnPreset');
  const off = Number(settings.PresetOff || 0) === 1;
  presetBtn.textContent = off ? 'Preset Off : ACTIF (Vanilla) — Revenir HDR' : 'Preset Off (Vanilla A/B)';
  presetBtn.className = off ? 'primary' : 'warn';
  for (const item of schema) {
    if (item.key === 'PresetOff') continue;
    const el = document.getElementById('k_' + item.key);
    if (!el) continue;
    const val = settings[item.key] ?? item.default;
    if (item.type === 'bool') el.checked = Number(val) === 1;
    else el.value = val;
    if (item.type === 'float') {
      const vl = document.getElementById('v_' + item.key);
      if (vl) vl.textContent = fmtVal(item, val);
    }
  }
  syncAnalysisQuickControls();
}

function queueSave(patch) {
  uiDirtyUntil = Date.now() + 800;
  Object.assign(pendingPatch, patch);
  clearTimeout(saveTimer);
  saveTimer = setTimeout(async () => {
    const body = pendingPatch;
    pendingPatch = {};
    const r = await fetch('/api/settings', {
      method: 'POST', headers: {'Content-Type': 'application/json'},
      body: JSON.stringify(body)
    });
    if (r.ok) {
      const data = await r.json();
      settings = data.settings;
    }
  }, 120);
}

function methodClass(m) {
  if (m === 'exact' || m === 'universal' || m === 'patched') return 'ok';
  if (m === 'skipped_wide_gamut') return 'amber';
  return 'muted';
}

function renderAnalysis(st) {
  const ana = st.hdr_analysis || {};
  const badge = document.getElementById('anaBadge');
  const legend = document.getElementById('anaLegend');
  const ov = Number(st.exists ? (ana.overlay ?? settings.HdrAnalysisOverlay ?? 0) : (settings.HdrAnalysisOverlay ?? 0));

  if (ov === 1) {
    legend.innerHTML = `<div class="legend">
      <span><i class="sw" style="background:#000"></i> 0</span>
      <span><i class="sw" style="background:#94a3b8"></i> SDR &le;203</span>
      <span><i class="sw" style="background:#22d3ee"></i> 203–400</span>
      <span><i class="sw" style="background:#4ade80"></i> 400–600</span>
      <span><i class="sw" style="background:#facc15"></i> 600–1k</span>
      <span><i class="sw" style="background:#fb923c"></i> 1k–2k</span>
      <span><i class="sw" style="background:#ef4444"></i> 2k–4k</span>
      <span><i class="sw" style="background:#e879f9"></i> &gt;4k / clip</span>
    </div>`;
  } else if (ov === 2) {
    legend.innerHTML = `<div class="legend">
      <span><i class="sw" style="background:#94a3b8"></i> BT.709 (gris)</span>
      <span><i class="sw" style="background:#4ade80"></i> DCI-P3 (vert)</span>
      <span><i class="sw" style="background:#3b82f6"></i> BT.2020 (bleu)</span>
    </div>`;
  } else {
    legend.innerHTML = '';
  }

  if (!st.exists || !st.active) {
    badge.className = 'pill muted';
    badge.textContent = st.exists ? 'Session arretee' : 'En attente du jeu';
  } else if (!ana.enabled) {
    badge.className = 'pill amber';
    badge.textContent = 'Desactivee';
  } else if (!ana.has_data) {
    badge.className = 'pill amber';
    badge.textContent = 'En attente d\'images...';
  } else {
    badge.className = 'pill ok';
    badge.textContent = 'En direct';
  }

  if (!ana.has_data) {
    ['kPeakRgb', 'kSessPeak', 'kPeakY', 'kAvg', 'kMin', 'kSdr'].forEach(id => {
      document.getElementById(id).textContent = '-';
    });
    document.getElementById('kSessY').textContent = 'Y max : -';
    document.getElementById('kClip').textContent = 'clip : -';
    document.getElementById('gTxt709').textContent = '-';
    document.getElementById('gTxtP3').textContent = '-';
    document.getElementById('gTxt2020').textContent = '-';
    document.getElementById('kSamples').textContent = '- echantillons';
    return;
  }

  const peakRgb = Number(ana.peak_rgb_nits || 0);
  const peakRef = Number(settings.ToneMapPeakNits || 1000);
  const peakEl = document.getElementById('kPeakRgb');
  peakEl.textContent = peakRgb.toFixed(1) + ' nits';
  peakEl.className = 'kpi-val ' + (peakRgb > peakRef * 1.02 ? 'err' : (peakRgb > 203 ? 'ok' : ''));

  document.getElementById('kSessPeak').textContent = Number(ana.session_peak_rgb_nits || 0).toFixed(1) + ' nits';
  document.getElementById('kSessY').textContent = 'Y max : ' + Number(ana.session_peak_lum_nits || 0).toFixed(1) + ' nits';
  document.getElementById('kPeakY').textContent = Number(ana.peak_lum_nits || 0).toFixed(1) + ' nits';
  document.getElementById('kAvg').textContent = Number(ana.avg_lum_nits || 0).toFixed(1) + ' nits';
  document.getElementById('kMin').textContent = Number(ana.min_lum_nits || 0).toFixed(4) + ' nits';
  document.getElementById('kSdr').textContent = Number(ana.above_sdr_pct || 0).toFixed(1) + ' %';
  const clipPct = Number(ana.clipped_pct || 0);
  const clipEl = document.getElementById('kClip');
  clipEl.textContent = 'clip : ' + clipPct.toFixed(2) + ' %';
  clipEl.style.color = clipPct > 0.5 ? 'var(--red)' : 'var(--muted)';

  const b709 = Number(ana.bt709_pct || 0);
  const bp3 = Number(ana.dcip3_pct || 0);
  const b2020 = Number(ana.bt2020_pct || 0);
  document.getElementById('gBar709').style.width = b709 + '%';
  document.getElementById('gBarP3').style.width = bp3 + '%';
  document.getElementById('gBar2020').style.width = b2020 + '%';
  document.getElementById('gTxt709').textContent = b709.toFixed(1) + '%';
  document.getElementById('gTxtP3').textContent = bp3.toFixed(1) + '%';
  document.getElementById('gTxt2020').textContent = b2020.toFixed(1) + '%';

  document.getElementById('kSamples').textContent = (ana.sample_count || 0) + ' echantillons';
  const pcts = ana.hist_pct || [];
  const labels = ana.hist_labels || HIST_LABELS_DEFAULT;
  const maxPct = Math.max(1, ...pcts.map(v => Number(v || 0)));
  for (let i = 0; i < 16; i++) {
    const p = Number(pcts[i] || 0);
    const h = p > 0 ? Math.max(3, Math.round((p / maxPct) * 72)) : 2;
    const bar = document.getElementById('hBar' + i);
    const col = document.getElementById('hCol' + i);
    if (bar) bar.style.height = h + 'px';
    if (col) col.title = `${labels[i] || i} nits : ${p.toFixed(2)}%`;
  }
}

function renderStatus(data) {
  document.getElementById('cfgPath').textContent = data.ini_path || '';
  const st = data.status || {};
  renderAnalysis(st);
  const sb = document.getElementById('statusBox');
  const rb = document.getElementById('rolesBox');
  const wb = document.getElementById('warnBox');
  if (!st.exists) {
    sb.innerHTML = `<div class="muted">${esc(st.message || 'En attente du lancement du jeu...')}</div>`;
    rb.innerHTML = `<div class="muted">Aucune donnee recue pour cette session.</div>`;
    wb.innerHTML = '';
  } else {
    const hdrCls = st.hdr_output ? 'ok' : 'amber';
    const hdrLabel = st.hdr_output_label || (st.hdr_output ? 'HDR10 (PQ BT.2020)' : 'SDR (HDR inactif)');
    const bdaCls = st.settings_address && st.settings_address !== '0x0' ? 'ok' : 'err';
    const lsMode = st.longshot_hdr_mode;
    const lsTm = st.longshot_hdr_tone_mapper;
    let lsText = 'Lecture config...';
    let lsCls = 'muted';
    if (lsMode === 2 && lsTm === 1) { lsText = 'Native + PsychoV35'; lsCls = 'ok'; }
    else if (lsMode !== -1 || lsTm !== -1) { lsText = `mode=${lsMode}, tone_mapper=${lsTm} (attendu 2 / 1)`; lsCls = 'amber'; }
    sb.innerHTML = `
      <div class="kv"><span>Etat session</span><span class="pill ${st.active?'ok':'muted'}">${st.active?'Actif':'Arrete'} (${esc(st.version||'')})</span></div>
      <div class="kv"><span>GPU</span><span class="pill">${esc(st.gpu||'-')}</span></div>
      <div class="kv"><span>Sortie</span><span class="pill ${hdrCls}">${esc(hdrLabel)}</span></div>
      <div class="kv"><span>Settings BDA</span><span class="pill ${bdaCls}">${esc(st.settings_address||'0x0')}</span></div>
      <div class="kv"><span>Longshot HDR</span><span class="pill ${lsCls}">${esc(lsText)}</span></div>
      <div class="kv"><span>Shaders integres</span><span class="pill">${esc(st.embedded_shaders??'-')} (+ fallback universel)</span></div>
    `;
    if (st.mismatch_warning) {
      wb.innerHTML = `<div class="warning-box">ATTENTION : Upscaler/Reconstruction remplace sans AA — risque de couleurs BT.2020 decalees !</div>`;
    } else wb.innerHTML = '';
    const roles = st.roles || [];
    rb.innerHTML = roles.map(r => `<div class="kv"><span>${esc(r.name)}</span><span class="pill ${methodClass(r.method)}">${esc(r.detail)}</span></div>`).join('');
  }
  const ds = document.getElementById('dumpState');
  const armed = !!data.dump_armed_file || !!st.dump_armed;
  if (st.dump_active) {
    ds.innerHTML = `<span>Etat</span><span class="pill amber">ACTIF (${st.dumped_count||0} fichiers -&gt; ${esc(st.dump_folder||'renodx-dump-once')})</span>`;
  } else if (armed) {
    ds.innerHTML = `<span>Etat</span><span class="pill amber">Arme pour le prochain lancement (1x)</span>`;
  } else {
    ds.innerHTML = `<span>Etat</span><span class="pill muted">Desactive</span>`;
  }
}

async function pollState() {
  try {
    const sr = await fetch('/api/state');
    if (sr.ok) {
      const data = await sr.json();
      if (!schema.length) {
        schema = data.schema;
        settings = data.settings;
        renderControls();
      } else if (Date.now() >= uiDirtyUntil) {
        settings = data.settings;
      }
      syncInputsFromSettings();
      renderStatus(data);
    }
  } catch (e) {}
}

async function pollLog() {
  try {
    const lr = await fetch('/api/log');
    if (lr.ok) {
      document.getElementById('logPre').textContent = await lr.text();
    }
  } catch (e) {}
}

async function sendDump(action) {
  const r = await fetch('/api/dump/' + action, {method: 'POST'});
  const d = await r.json();
  document.getElementById('dumpToast').textContent = d.message || '';
  pollState();
  pollLog();
}

document.getElementById('chkHdrAna').addEventListener('change', (e) => {
  const v = e.target.checked ? 1 : 0;
  settings.HdrAnalysis = v;
  const el = document.getElementById('k_HdrAnalysis');
  if (el) el.checked = v === 1;
  queueSave({HdrAnalysis: v});
});

for (let i = 0; i < 3; i++) {
  document.getElementById('ovBtn' + i).addEventListener('click', () => {
    settings.HdrAnalysisOverlay = i;
    const el = document.getElementById('k_HdrAnalysisOverlay');
    if (el) el.value = i;
    syncAnalysisQuickControls();
    queueSave({HdrAnalysisOverlay: i});
  });
}

document.getElementById('btnResetPeak').onclick = async () => {
  const r = await fetch('/api/hdr/reset-peak', {method: 'POST'});
  const d = await r.json();
  document.getElementById('anaToast').textContent = d.message || '';
  setTimeout(() => { document.getElementById('anaToast').textContent = ''; }, 2500);
  pollState();
};

document.getElementById('btnPreset').onclick = async () => {
  const next = Number(settings.PresetOff || 0) === 1 ? 0 : 1;
  settings.PresetOff = next;
  uiDirtyUntil = 0;
  await fetch('/api/settings', {method:'POST', headers:{'Content-Type':'application/json'}, body: JSON.stringify({PresetOff: next})});
  pollState();
};
document.getElementById('btnReset').onclick = async () => {
  const r = await fetch('/api/reset', {method: 'POST'});
  if (r.ok) {
    const d = await r.json();
    settings = d.settings;
    uiDirtyUntil = 0;
    syncInputsFromSettings();
  }
};
document.getElementById('btnDumpArm').onclick = () => sendDump('arm');
document.getElementById('btnDumpCancel').onclick = () => sendDump('cancel');
document.getElementById('btnDumpNow').onclick = () => sendDump('now');
document.getElementById('btnDumpStop').onclick = () => sendDump('stop');

initHistogramDom();
pollState();
pollLog();
setInterval(pollState, 250);
setInterval(pollLog, 1000);
</script>
</body>
</html>
"""


def run_ui(cfg_dir: Path, ini_path: Path, host: str, port: int, open_browser: bool) -> int:
    lock = threading.Lock()

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, format: str, *args: Any) -> None:  # noqa: A002
            return

        def _send_json(self, payload: Any, code: int = 200) -> None:
            raw = json.dumps(payload, ensure_ascii=False).encode("utf-8")
            self.send_response(code)
            self.send_header("Content-Type", "application/json; charset=utf-8")
            self.send_header("Cache-Control", "no-store")
            self.send_header("Content-Length", str(len(raw)))
            self.end_headers()
            self.wfile.write(raw)

        def _send_text(self, text: str, content_type: str, code: int = 200) -> None:
            raw = text.encode("utf-8")
            self.send_response(code)
            self.send_header("Content-Type", content_type)
            self.send_header("Cache-Control", "no-store")
            self.send_header("Content-Length", str(len(raw)))
            self.end_headers()
            self.wfile.write(raw)

        def do_GET(self) -> None:  # noqa: N802
            path = urllib.parse.urlparse(self.path).path
            if path in ("/", "/index.html"):
                self._send_text(WEB_HTML, "text/html; charset=utf-8")
            elif path == "/api/state":
                with lock:
                    payload = build_state_payload(cfg_dir, ini_path)
                self._send_json(payload)
            elif path == "/api/log":
                self._send_text(read_log_tail(cfg_dir, 80), "text/plain; charset=utf-8")
            else:
                self._send_json({"error": "Not found"}, 404)

        def do_POST(self) -> None:  # noqa: N802
            path = urllib.parse.urlparse(self.path).path
            length = int(self.headers.get("Content-Length", "0") or "0")
            body = self.rfile.read(min(length, 65536)) if length > 0 else b""
            if path == "/api/settings":
                try:
                    patch = json.loads(body.decode("utf-8") or "{}")
                    if not isinstance(patch, dict):
                        raise ValueError("JSON object expected")
                    with lock:
                        cur = read_settings(ini_path)
                        for k, v in patch.items():
                            if k in SCHEMA_BY_KEY:
                                cur[k] = clamp_value(k, v)
                        saved = write_settings(ini_path, cur)
                    self._send_json({"ok": True, "settings": saved})
                except Exception as exc:
                    self._send_json({"ok": False, "error": str(exc)}, 400)
            elif path == "/api/reset":
                with lock:
                    saved = write_settings(ini_path, dict(DEFAULTS))
                self._send_json({"ok": True, "settings": saved})
            elif path == "/api/hdr/reset-peak":
                try:
                    self._send_json(reset_hdr_peak(cfg_dir))
                except Exception as exc:
                    self._send_json({"ok": False, "error": str(exc)}, 400)
            elif path.startswith("/api/dump/"):
                action = path.split("/api/dump/", 1)[1]
                try:
                    self._send_json(dump_action(cfg_dir, action))
                except Exception as exc:
                    self._send_json({"ok": False, "error": str(exc)}, 400)
            else:
                self._send_json({"error": "Not found"}, 404)

    ThreadingHTTPServer.allow_reuse_address = True
    server = ThreadingHTTPServer((host, port), Handler)
    url = f"http://{host}:{server.server_address[1]}/"
    print(f"RenoDX Longshot UI ouverte sur {url} (Ctrl+C pour quitter)", flush=True)
    print(f"Fichier de reglages : {ini_path}", flush=True)
    if open_browser:
        threading.Timer(0.4, lambda: webbrowser.open(url)).start()
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        print("\nArret de l'interface.")
    finally:
        server.server_close()
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description="Controleur RenoDX Longshot (Linux Vulkan Layer)")
    sub = parser.add_subparsers(dest="cmd", required=True)

    p_ui = sub.add_parser("ui", help="Ouvre l'interface web locale de reglages en direct")
    p_ui.add_argument("--host", default="127.0.0.1")
    p_ui.add_argument("--port", type=int, default=8787)
    p_ui.add_argument("--no-browser", action="store_true")

    sub.add_parser("status", help="Affiche le statut en direct")
    p_hdr = sub.add_parser("hdr", help="Affiche l'analyse HDR style Lilium (Peak RGB, Y, FALL, Gamut, Histogramme)")
    p_hdr.add_argument("--watch", action="store_true", help="Rafraichit en continu (0.3 s)")
    sub.add_parser("hdr-reset", help="Remet a zero le pic max HDR de la session")

    p_log = sub.add_parser("log", help="Affiche la fin de renodx-longshot.log")
    p_log.add_argument("-n", "--lines", type=int, default=50)

    p_get = sub.add_parser("get", help="Lit un ou tous les reglages")
    p_get.add_argument("key", nargs="?")

    p_set = sub.add_parser("set", help="Modifie un reglage (rechargement a chaud)")
    p_set.add_argument("key")
    p_set.add_argument("value")

    p_po = sub.add_parser("preset-off", help="Active/desactive le mode Vanilla (comparaison A/B)")
    p_po.add_argument("state", choices=["on", "off", "1", "0"])

    sub.add_parser("reset", help="Reinitialise tous les reglages par defaut")
    sub.add_parser("dump-once", help="Arme un dump de shaders au prochain lancement (1x)")
    sub.add_parser("dump-cancel", help="Annule un dump programme")
    sub.add_parser("dump-now", help="Demarre un dump de shaders immediatement")
    sub.add_parser("dump-stop", help="Arrete le dump en cours")

    p_en = sub.add_parser("enable-profile", help="Ajoute LONGSHOT_RENODX=1 dans longshot_env.txt d'un profil")
    p_en.add_argument("profile_dir", nargs="?", default=str(get_default_profile()))

    p_dis = sub.add_parser("disable-profile", help="Retire LONGSHOT_RENODX=1 de longshot_env.txt d'un profil")
    p_dis.add_argument("profile_dir", nargs="?", default=str(get_default_profile()))

    args = parser.parse_args()
    cfg_dir = get_config_dir()
    ini_path = get_ini_path(cfg_dir)

    if args.cmd == "ui":
        return run_ui(cfg_dir, ini_path, args.host, args.port, not args.no_browser)
    if args.cmd == "status":
        st_txt = cfg_dir / "renodx-longshot-status.txt"
        if st_txt.exists():
            print(st_txt.read_text(encoding="utf-8", errors="replace"), end="")
        else:
            print(f"Aucun statut disponible ({st_txt}).")
            print("Lancez d'abord Longshot avec LONGSHOT_RENODX=1.")
        return 0
    if args.cmd == "hdr":
        if args.watch:
            try:
                while True:
                    sys.stdout.write("\x1b[2J\x1b[H")
                    sys.stdout.write(format_hdr_cli(read_status_json(cfg_dir)))
                    sys.stdout.write("\n(Ctrl+C pour quitter)\n")
                    sys.stdout.flush()
                    time.sleep(0.3)
            except KeyboardInterrupt:
                return 0
        print(format_hdr_cli(read_status_json(cfg_dir)), end="")
        return 0
    if args.cmd == "hdr-reset":
        print(reset_hdr_peak(cfg_dir)["message"])
        return 0
    if args.cmd == "log":
        print(read_log_tail(cfg_dir, args.lines))
        return 0
    if args.cmd == "get":
        cur = read_settings(ini_path)
        if args.key:
            if args.key not in SCHEMA_BY_KEY:
                print(f"Cle inconnue : {args.key}", file=sys.stderr)
                return 1
            print(format_ini_value(args.key, cur[args.key]))
        else:
            for item in SETTINGS_SCHEMA:
                k = item["key"]
                print(f"{k}={format_ini_value(k, cur[k])}")
        return 0
    if args.cmd == "set":
        if args.key not in SCHEMA_BY_KEY:
            print(f"Cle inconnue : {args.key}", file=sys.stderr)
            print("Cles valides : " + ", ".join(SCHEMA_BY_KEY.keys()), file=sys.stderr)
            return 1
        cur = read_settings(ini_path)
        cur[args.key] = clamp_value(args.key, args.value)
        saved = write_settings(ini_path, cur)
        print(f"{args.key}={format_ini_value(args.key, saved[args.key])}")
        return 0
    if args.cmd == "preset-off":
        cur = read_settings(ini_path)
        cur["PresetOff"] = 1 if args.state in ("on", "1") else 0
        write_settings(ini_path, cur)
        print(f"PresetOff={int(cur['PresetOff'])}")
        return 0
    if args.cmd == "reset":
        write_settings(ini_path, dict(DEFAULTS))
        print(f"Reglages reinitialises dans {ini_path}")
        return 0
    if args.cmd == "dump-once":
        print(dump_action(cfg_dir, "arm")["message"])
        return 0
    if args.cmd == "dump-cancel":
        print(dump_action(cfg_dir, "cancel")["message"])
        return 0
    if args.cmd == "dump-now":
        print(dump_action(cfg_dir, "now")["message"])
        return 0
    if args.cmd == "dump-stop":
        print(dump_action(cfg_dir, "stop")["message"])
        return 0
    if args.cmd == "enable-profile":
        print(set_profile_env(Path(args.profile_dir), True))
        return 0
    if args.cmd == "disable-profile":
        print(set_profile_env(Path(args.profile_dir), False))
        return 0
    return 1


if __name__ == "__main__":
    raise SystemExit(main())
