#!/usr/bin/env bash
set -euo pipefail

mode="strict"
fail=0

for arg in "$@"; do
    case "$arg" in
        --allow-quick)
            mode="quick"
            continue
            ;;
        --strict)
            mode="strict"
            continue
            ;;
    esac

    bin="$arg"
    if [[ ! -x "$bin" ]]; then
        echo "FAIL: binary not found or not executable: $bin" >&2
        fail=1
        continue
    fi

    if [[ "$mode" == "strict" ]]; then
        if ldd "$bin" | grep -E 'libQt6Qml|libQt6Quick' >/dev/null 2>&1; then
            echo "FAIL: forbidden Qt6 QML/Quick dependency detected in $bin:" >&2
            ldd "$bin" | grep -E 'libQt6Qml|libQt6Quick' >&2
            fail=1
        else
            echo "OK: $bin has zero libQt6Qml/libQt6Quick dependencies"
        fi
    else
        # Qt6Quick itself transitively carries libQt6Qml.so.6; enforce zero direct
        # DT_NEEDED on libQt6Qml and zero QQml/QV4 symbol references in our binary.
        if readelf -d "$bin" | grep -E 'NEEDED.*libQt6Qml' >/dev/null 2>&1; then
            echo "FAIL: direct libQt6Qml DT_NEEDED detected in $bin" >&2
            fail=1
        elif nm -uD "$bin" | c++filt | grep -E 'QQml|QV4' >/dev/null 2>&1; then
            echo "FAIL: QQml/QV4 symbol usage detected in $bin:" >&2
            nm -uD "$bin" | c++filt | grep -E 'QQml|QV4' >&2
            fail=1
        else
            echo "OK: $bin has zero direct libQt6Qml linkage and zero QQml/QV4 symbols"
        fi
    fi
done

exit "$fail"
