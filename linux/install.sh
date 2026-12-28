#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
NO_ENV=0

for arg in "$@"; do
  case "$arg" in
    --no-env) NO_ENV=1 ;;
    -h|--help)
      echo "Usage: ./install.sh [--no-env]"
      echo "  --no-env   Ne modifie pas automatiquement ~/.local/share/longshot/profiles/default/longshot_env.txt"
      exit 0
      ;;
    *)
      echo "Option inconnue : $arg" >&2
      exit 1
      ;;
  esac
done

DATA_HOME="${XDG_DATA_HOME:-$HOME/.local/share}"
CONFIG_HOME="${XDG_CONFIG_HOME:-$HOME/.config}"
INSTALL_DIR="$DATA_HOME/renodx-zelda-oot-longshot"
LAYER_DIR="$DATA_HOME/vulkan/implicit_layer.d"
CONFIG_DIR="$CONFIG_HOME/renodx-zelda-oot-longshot"
BIN_DIR="$HOME/.local/bin"

SO_SRC="$SCRIPT_DIR/libVkLayer_renodx_zelda_oot_longshot.so"
CTL_SRC="$SCRIPT_DIR/renodx-longshot-ctl.py"
INI_SRC="$SCRIPT_DIR/renodx-longshot.ini"
MANIFEST_DST="$LAYER_DIR/VkLayer_renodx_zelda_oot_longshot.json"
SO_DST="$INSTALL_DIR/libVkLayer_renodx_zelda_oot_longshot.so"
CTL_DST="$INSTALL_DIR/renodx-longshot-ctl.py"
INI_DST="$CONFIG_DIR/renodx-longshot.ini"
BIN_LINK="$BIN_DIR/renodx-longshot-ctl"

for f in "$SO_SRC" "$CTL_SRC" "$INI_SRC"; do
  if [[ ! -f "$f" ]]; then
    echo "Erreur : fichier manquant : $f" >&2
    exit 1
  fi
done

mkdir -p "$INSTALL_DIR" "$LAYER_DIR" "$CONFIG_DIR" "$BIN_DIR"

echo "[1/5] Installation de la bibliotheque Vulkan et de l'outil de controle..."
install -m 0755 "$SO_SRC" "$SO_DST"
install -m 0755 "$CTL_SRC" "$CTL_DST"
ln -sf "$CTL_DST" "$BIN_LINK"

echo "[2/5] Generation du manifeste Vulkan implicit layer..."
python3 - "$SO_DST" "$MANIFEST_DST" <<'PY'
import json, sys
from pathlib import Path

so_path = sys.argv[1]
manifest_path = Path(sys.argv[2])
manifest = {
    "file_format_version": "1.2.0",
    "layer": {
        "name": "VK_LAYER_RENODX_zelda_oot_longshot",
        "type": "GLOBAL",
        "library_path": so_path,
        "api_version": "1.3.275",
        "implementation_version": "1",
        "description": "RenoDX HDR layer for The Legend of Zelda: Ocarina of Time Switch 2 (Longshot)",
        "functions": {
            "vkNegotiateLoaderLayerInterfaceVersion": "renodx_NegotiateLoaderLayerInterfaceVersion",
            "vkGetInstanceProcAddr": "renodx_GetInstanceProcAddr",
            "vkGetDeviceProcAddr": "renodx_GetDeviceProcAddr",
        },
        "enable_environment": {"LONGSHOT_RENODX": "1"},
        "disable_environment": {"DISABLE_RENODX_LONGSHOT": "1"},
    },
}
manifest_path.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
PY

echo "[3/5] Configuration initiale ($INI_DST)..."
if [[ ! -f "$INI_DST" ]]; then
  install -m 0644 "$INI_SRC" "$INI_DST"
  echo "  -> Fichier par defaut cree."
else
  echo "  -> Fichier existant conserve."
fi

echo "[4/5] Activation dans le profil Longshot par defaut..."
DEFAULT_PROFILE="$HOME/.local/share/longshot/profiles/default"
if [[ "$NO_ENV" -eq 1 ]]; then
  echo "  -> Ignore (--no-env). Pour activer manuellement :"
  echo "     LONGSHOT_RENODX=1 %command%  (Steam)"
  echo "     ou ajoutez LONGSHOT_RENODX=1 dans longshot_env.txt de votre profil."
elif [[ -d "$DEFAULT_PROFILE" ]]; then
  python3 "$CTL_DST" enable-profile "$DEFAULT_PROFILE"
else
  echo "  -> Profil par defaut introuvable ($DEFAULT_PROFILE)."
  echo "     Si vous utilisez un profil personnalise ou portable, executez :"
  echo "       renodx-longshot-ctl enable-profile /chemin/vers/votre/profil"
  echo "     Ou ajoutez dans les options de lancement Steam :"
  echo "       LONGSHOT_RENODX=1 %command%"
fi

echo "[5/5] Verification..."
LDD_OUT="$(ldd "$SO_DST")"
echo "$LDD_OUT" | sed 's/^/  /'
if echo "$LDD_OUT" | grep -q "not found"; then
  echo "ERREUR : une bibliotheque systeme est introuvable pour $SO_DST" >&2
  exit 1
fi

if command -v vulkaninfo >/dev/null 2>&1; then
  if LONGSHOT_RENODX=1 vulkaninfo --summary 2>/dev/null | grep -q "VK_LAYER_RENODX_zelda_oot_longshot"; then
    echo "  -> OK : VK_LAYER_RENODX_zelda_oot_longshot detecte par Vulkan !"
  else
    echo "  -> ATTENTION : vulkaninfo --summary n'a pas liste VK_LAYER_RENODX_zelda_oot_longshot."
  fi
else
  echo "  -> (vulkaninfo non installe : verification du loader Vulkan ignoree)"
fi

echo ""
echo "Installation terminee !"
echo "  - Couche Vulkan : $SO_DST"
echo "  - Manifeste     : $MANIFEST_DST"
echo "  - Reglages INI  : $INI_DST"
echo "  - Commande CLI  : $BIN_LINK"
echo ""
case ":${PATH:-}:" in
  *":$BIN_DIR:"*) ;;
  *)
    echo "Note : $BIN_DIR n'est pas encore dans votre PATH."
    echo "Vous pouvez lancer l'outil avec : $BIN_LINK ui"
    echo "(ou ajouter 'export PATH=\"\$HOME/.local/bin:\$PATH\"' a votre ~/.bashrc)"
    echo ""
    ;;
esac
echo "Rappel obligatoire dans Longshot (touche Inser) :"
echo "  Display -> HDR = Native (the game's)"
echo "  Display -> HDR -> HDR tone mapper = PsychoV35"
echo "Puis pour regler en direct pendant le jeu : renodx-longshot-ctl ui"
