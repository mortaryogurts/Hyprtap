#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
PLUGIN="$ROOT/fourfinger-tap.so"

strip_patch() {
    if [[ "$1" == *.* ]]; then
        printf '%s' "${1%.*}"
    else
        printf '%s' "$1"
    fi
}

# Compute the ABI string that a Hyprland header tree was built for.
# This mirrors __hyprland_api_get_client_hash() in plugins/PluginAPI.hpp.
header_abi() {
    local file="$1/hyprland/src/version.h"
    [[ -r "$file" ]] || return 1

    local commit aq hu hg hc hlg
    commit=$(sed -n 's/^#define GIT_COMMIT_HASH[[:space:]]*"\([^"]*\)".*/\1/p' "$file" | head -n 1)
    aq=$(sed -n 's/^#define AQUAMARINE_VERSION[[:space:]]*"\([^"]*\)".*/\1/p' "$file" | head -n 1)
    hu=$(sed -n 's/^#define HYPRUTILS_VERSION[[:space:]]*"\([^"]*\)".*/\1/p' "$file" | head -n 1)
    hg=$(sed -n 's/^#define HYPRGRAPHICS_VERSION[[:space:]]*"\([^"]*\)".*/\1/p' "$file" | head -n 1)
    hc=$(sed -n 's/^#define HYPRCURSOR_VERSION[[:space:]]*"\([^"]*\)".*/\1/p' "$file" | head -n 1)
    hlg=$(sed -n 's/^#define HYPRLANG_VERSION[[:space:]]*"\([^"]*\)".*/\1/p' "$file" | head -n 1)

    [[ -n "$commit" && -n "$aq" && -n "$hu" && -n "$hg" && -n "$hc" && -n "$hlg" ]] || return 1

    printf '%s_aq_%s_hu_%s_hg_%s_hc_%s_hlg_%s\n' \
        "$commit" "$(strip_patch "$aq")" "$(strip_patch "$hu")" "$(strip_patch "$hg")" "$(strip_patch "$hc")" "$(strip_patch "$hlg")"
}

running_abi() {
    hyprctl version -j 2>/dev/null | sed -n 's/.*"abiHash": "\([^"]*\)".*/\1/p' | head -n 1
}

RUNNING_ABI=$(running_abi)
if [[ -z "$RUNNING_ABI" ]]; then
    echo "error: cannot read the running Hyprland version. Is Hyprland running?" >&2
    exit 1
fi

candidates=()
[[ -n "${HYPRLAND_HEADERS:-}" ]] && candidates+=("$HYPRLAND_HEADERS")
candidates+=(/usr/include)
pkg_root=$(pkg-config --variable=prefix hyprland 2>/dev/null || true)
[[ -n "$pkg_root" ]] && candidates+=("$pkg_root")

HEADER_ROOT=""
for candidate in "${candidates[@]}"; do
    abi=$(header_abi "$candidate" 2>/dev/null || true)
    if [[ "$abi" == "$RUNNING_ABI" ]]; then
        HEADER_ROOT="$candidate"
        break
    fi
done

if [[ -z "$HEADER_ROOT" ]]; then
    echo "error: no installed Hyprland headers match the running Hyprland." >&2
    echo "  running ABI: $RUNNING_ABI" >&2
    for candidate in "${candidates[@]}"; do
        abi=$(header_abi "$candidate" 2>/dev/null || true)
        echo "  $candidate: ${abi:-headers not found}" >&2
    done
    echo >&2
    if [[ -r /usr/include/hyprland/src/version.h ]]; then
        echo "If you just updated the Hyprland package, restart Hyprland (log out and back in)," >&2
        echo "then run this script again so it can build against the new headers." >&2
    else
        echo "Install matching Hyprland headers, or run 'hyprpm update' if you use hyprpm headers," >&2
        echo "then run this script again." >&2
    fi
    exit 1
fi

echo "Building fourfinger-tap against $HEADER_ROOT"
make -B HEADER_ROOT="$HEADER_ROOT"
make test

if ! hyprctl version >/dev/null 2>&1; then
    echo "Hyprland is not running; built $PLUGIN. It will be loaded at the next login."
    exit 0
fi

if hyprctl plugin list 2>/dev/null | grep -q "Plugin fourfinger-tap"; then
    hyprctl plugin unload "$PLUGIN" >/dev/null 2>&1 || true
fi

hyprctl plugin load "$PLUGIN"
echo "Rebuilt and reloaded $PLUGIN"
