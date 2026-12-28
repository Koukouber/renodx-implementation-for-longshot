#!/usr/bin/env bash
set -euo pipefail

PURGE=0
for arg in "$@"; do
  case "$arg" in
    --purge) PURGE=1 ;;
    -h|--help)
      echo "Usage: ./uninstall.sh [--purge]"
      echo "  --purge   Supprime aussi les reglages, logs et dumps dans ~/.config/renodx-zelda-oot-longshot"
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
MANIFEST_PATH="$DATA_HOME/vulkan/implicit_layer.d/VkLayer_renodx_zelda_oot_longshot.json"
CONFIG_DIR="$CONFIG_HOME/renodx-zelda-oot-longshot"
BIN_LINK="$HOME/.local/bin/renodx-longshot-ctl"
DEFAULT_PROFILE="$HOME/.local/share/longshot/profiles/default"

if [[ -f "$DEFAULT_PROFILE/longshot_env.txt" && -f "$INSTALL_DIR/renodx-longshot-ctl.py" ]]; then
  python3 "$INSTALL_DIR/renodx-longshot-ctl.py" disable-profile "$DEFAULT_PROFILE" || true
elif [[ -f "$DEFAULT_PROFILE/longshot_env.txt" ]]; then
  python3 - "$DEFAULT_PROFILE/longshot_env.txt" <<'PY'
import sys
from pathlib import Path
p = Path(sys.argv[1])
lines = [l for l in p.read_text(encoding="utf-8").splitlines() if l.strip() != "LONGSHOT_RENODX=1"]
p.write_text(("\n".join(lines) + "\n") if lines else "", encoding="utf-8")
PY
  echo "LONGSHOT_RENODX=1 retire de $DEFAULT_PROFILE/longshot_env.txt"
fi

rm -f "$MANIFEST_PATH"
rm -f "$BIN_LINK"
rm -f "$INSTALL_DIR/libVkLayer_renodx_zelda_oot_longshot.so"
rm -f "$INSTALL_DIR/renodx-longshot-ctl.py"
rmdir "$INSTALL_DIR" 2>/dev/null || true

if [[ "$PURGE" -eq 1 ]]; then
  rm -rf "$CONFIG_DIR"
  echo "Configuration et logs supprimes : $CONFIG_DIR"
else
  echo "Reglages conserves dans : $CONFIG_DIR (relancez avec --purge pour tout supprimer)"
fi

echo "Desinstallation terminee."
