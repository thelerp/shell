#!/usr/bin/env bash
# Enforces the Lerp frontend/backend & single-toolkit architectural boundaries:
#   1. lerp-shell binary must NOT link liblerp-quick-items (all visual primitives come from LerpKit).
#   2. lerp/shell/src/ must NOT include BackdropShape.h, BarGlyphItem.h, QtQuick/private, or raw QSG* scenegraph types.
#   3. lerp/shell/src/{surfaces,overlays}/ must NOT directly call QProcess, QDBus*, /sys/class, or /proc/ (backend owns those).
set -euo pipefail

SRC_DIR="$1"
SHELL_BIN="$2"

fail=0

# 1. Binary linkage check: no liblerp-quick-items
if ldd "$SHELL_BIN" 2>/dev/null | grep -q "liblerp-quick-items"; then
    echo "FAIL: $SHELL_BIN links liblerp-quick-items; all visual primitives must come from LerpKit"
    fail=1
fi

# 2. Source check: no legacy quick-items, no raw QSG*, no QtQuick/private
if grep -rnE 'BackdropShape\.h|BarGlyphItem\.h|QtQuick/private|\bQSG(Node|ImageNode|GeometryNode|SimpleRectNode|Texture)\b' "$SRC_DIR"; then
    echo "FAIL: $SRC_DIR uses legacy quick-items or raw QtQuick/QSG internals instead of LerpKit"
    fail=1
fi

# 3. View purity check: no direct QProcess, QDBus, /sys/class, or /proc/ in surfaces/, panels/, or overlays/
if grep -rnE '\bQProcess\b|\bQDBus|/sys/class|/proc/' "$SRC_DIR/surfaces" "$SRC_DIR/panels" "$SRC_DIR/overlays"; then
    echo "FAIL: shell views in surfaces/, panels/, or overlays/ contain direct backend calls; route via SystemActions / lerp_shell_platform"
    fail=1
fi

if [[ "$fail" -ne 0 ]]; then
    exit 1
fi

echo "PASS: lerp-shell architectural boundaries verified (single LerpKit frontend + headless backend)"
