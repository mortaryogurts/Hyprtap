#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
RULE_SRC="$ROOT/udev/72-touchpad-uaccess.rules"
RULE_DST="/etc/udev/rules.d/72-touchpad-uaccess.rules"

if [[ ! -f "$RULE_SRC" ]]; then
    echo "error: missing $RULE_SRC" >&2
    exit 1
fi

sudo install -Dm644 "$RULE_SRC" "$RULE_DST"
sudo udevadm control --reload-rules
sudo udevadm trigger --action=change --subsystem-match=input
sudo udevadm settle

echo "Installed $RULE_DST"
echo "Touchpads should now be readable by the active seat user."
echo
echo "Load the plugin for this session with:"
echo "  hyprctl plugin load $ROOT/fourfinger-tap.so"
