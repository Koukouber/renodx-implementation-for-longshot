#!/usr/bin/env bash
set -euo pipefail

DATA_HOME="${XDG_DATA_HOME:-$HOME/.local/share}"
INSTALL_DIR="$DATA_HOME/dlssg-open-longshot"
LAYER_JSON="$DATA_HOME/vulkan/implicit_layer.d/VkLayer_dlssg_open.json"
BIN_DIR="$HOME/.local/bin"

rm -f "$LAYER_JSON"
rm -f "$BIN_DIR/dlssg-open-longshot" "$BIN_DIR/dlssg-open-check"
rm -rf "$INSTALL_DIR"

echo "Desinstallation de dlssg-open-longshot terminee."
echo "Aucun fichier NVIDIA ni aucun reglage Longshot/RenoDX n'a ete modifie."
