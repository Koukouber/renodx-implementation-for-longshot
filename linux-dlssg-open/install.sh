#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
DATA_HOME="${XDG_DATA_HOME:-$HOME/.local/share}"
INSTALL_DIR="$DATA_HOME/dlssg-open-longshot"
LAYER_DIR="$DATA_HOME/vulkan/implicit_layer.d"
LAYER_JSON="$LAYER_DIR/VkLayer_dlssg_open.json"
BIN_DIR="$HOME/.local/bin"

is_elf64() {
  local f="$1"
  [ -r "$f" ] && [ -f "$f" ] || return 1
  local magic
  magic=$(od -An -tx1 -N5 "$f" 2>/dev/null | tr -d ' \n')
  [ "$magic" = "7f454c4602" ]
}

in_install_dir() {
  local p="$1"
  case "$p" in
    "$INSTALL_DIR"/*|"$INSTALL_DIR") return 0 ;;
    *) return 1 ;;
  esac
}

echo "[1/4] Recherche de la vraie bibliotheque 64-bit libnvidia-ml.so.1..."
FOUND_NVML=""

check_candidate() {
  local cand="$1"
  [ -n "$cand" ] || return 1
  [ -e "$cand" ] || return 1
  local resolved
  resolved=$(readlink -f "$cand" 2>/dev/null || return 1)
  if in_install_dir "$resolved"; then
    return 1
  fi
  if is_elf64 "$resolved"; then
    FOUND_NVML="$resolved"
    return 0
  fi
  return 1
}

if [ -n "${REAL_NVML:-}" ]; then
  if ! check_candidate "$REAL_NVML"; then
    echo "ERREUR : REAL_NVML='$REAL_NVML' introuvable ou pas un ELF 64-bit valide." >&2
    exit 1
  fi
fi

if [ -z "$FOUND_NVML" ] && command -v ldconfig >/dev/null 2>&1; then
  while IFS= read -r line; do
    cand="${line##*=> }"
    if check_candidate "$cand"; then
      break
    fi
  done < <(ldconfig -p 2>/dev/null | grep -E 'libnvidia-ml\.so\.1 .*x86-64' || true)
fi

if [ -z "$FOUND_NVML" ]; then
  for cand in \
    /usr/lib/libnvidia-ml.so.1 \
    /usr/lib64/libnvidia-ml.so.1 \
    /usr/lib/x86_64-linux-gnu/libnvidia-ml.so.1 \
    /lib/x86_64-linux-gnu/libnvidia-ml.so.1 \
    /run/opengl-driver/lib/libnvidia-ml.so.1; do
    if check_candidate "$cand"; then
      break
    fi
  done
fi

if [ -z "$FOUND_NVML" ]; then
  echo "ERREUR : libnvidia-ml.so.1 (64-bit NVIDIA) introuvable sur ce systeme." >&2
  echo "Verifiez que le pilote NVIDIA proprietaire ou nvidia-open est installe," >&2
  echo "ou relancez avec : REAL_NVML=/chemin/vers/libnvidia-ml.so.1 ./install.sh" >&2
  exit 1
fi

echo "  -> Trouvee : $FOUND_NVML"

echo "[2/4] Installation des fichiers dans $INSTALL_DIR..."
mkdir -p "$INSTALL_DIR" "$LAYER_DIR" "$BIN_DIR"
install -m 0755 "$SCRIPT_DIR/libnvidia-ml.so.1" "$INSTALL_DIR/libnvidia-ml.so.1"
install -m 0755 "$SCRIPT_DIR/libVkLayer_dlssg_open.so" "$INSTALL_DIR/libVkLayer_dlssg_open.so"
install -m 0755 "$SCRIPT_DIR/dlssg-open-longshot" "$INSTALL_DIR/dlssg-open-longshot"
install -m 0755 "$SCRIPT_DIR/dlssg-open-check" "$INSTALL_DIR/dlssg-open-check"
install -m 0644 "$SCRIPT_DIR/LICENSE" "$INSTALL_DIR/LICENSE"
ln -sfn "$FOUND_NVML" "$INSTALL_DIR/libdlssg_real_nvml.so"
ln -sfn "$INSTALL_DIR/dlssg-open-longshot" "$BIN_DIR/dlssg-open-longshot"
ln -sfn "$INSTALL_DIR/dlssg-open-check" "$BIN_DIR/dlssg-open-check"

echo "[3/4] Generation du manifeste Vulkan ($LAYER_JSON)..."
ESC_LIB=$(printf '%s' "$INSTALL_DIR/libVkLayer_dlssg_open.so" | sed 's/\\/\\\\/g; s/"/\\"/g')
cat > "$LAYER_JSON" <<EOF
{
  "file_format_version": "1.2.0",
  "layer": {
    "name": "VK_LAYER_DLSSG_OPEN_cubin",
    "type": "GLOBAL",
    "library_path": "$ESC_LIB",
    "api_version": "1.4.0",
    "implementation_version": "1",
    "description": "dlssg-open: retargets NGX CUDA kernels on vkCreateCuModuleNVX for RTX 30-series GPUs",
    "functions": {
      "vkNegotiateLoaderLayerInterfaceVersion": "dlssg_open_negotiate"
    },
    "enable_environment": {
      "DLSSG_OPEN_ENABLE": "1"
    },
    "disable_environment": {
      "DISABLE_DLSSG_OPEN": "1"
    }
  }
}
EOF

echo "[4/4] Verification..."
"$INSTALL_DIR/dlssg-open-check" || true

echo ""
echo "Installation terminee !"
echo "  - Couche Vulkan : $INSTALL_DIR/libVkLayer_dlssg_open.so"
echo "  - Shim NVML     : $INSTALL_DIR/libnvidia-ml.so.1 -> $FOUND_NVML"
echo "  - Manifeste     : $LAYER_JSON"
echo "  - Lanceur       : $BIN_DIR/dlssg-open-longshot"
echo "  - Diagnostic    : $BIN_DIR/dlssg-open-check"

case ":${PATH:-}:" in
  *":$BIN_DIR:"*) ;;
  *)
    echo ""
    echo "Note : $BIN_DIR n'est pas encore dans votre PATH."
    echo "Ajoutez 'export PATH=\"\$HOME/.local/bin:\$PATH\"' a ~/.bashrc ou appelez $BIN_DIR/dlssg-open-longshot."
    ;;
esac

echo ""
echo "Lancement de Longshot avec DLSS FG (RTX 3000) :"
echo "  dlssg-open-longshot ~/.local/share/longshot/versions/<version>/Longshot"
echo "  (ou avec RenoDX HDR : LONGSHOT_RENODX=1 dlssg-open-longshot --auto)"
