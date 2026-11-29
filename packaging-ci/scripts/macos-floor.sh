#!/usr/bin/env bash
# macOS deployment-floor comparison, shared by validate-macos-artifacts.sh and
# tests/test-macos-floor.sh.

version_le() { [[ "$(printf '%s\n' "$1" "$2" | sort -V | head -1)" == "$1" ]]; }

# Succeeds when a binary built for minos $2 can run on the declared floor $1.
minos_fits_floor() { version_le "$2" "$1"; }

# Reads `otool -l -arch all` output for one artifact on stdin, named $2, and
# checks every macOS slice against floor $1. Returns 0 when every slice fits,
# 1 when a slice is newer than the floor, 2 when no floor could be read.
macos_floor_listing_violations() {
    local floor="$1" label="$2" line kind="" value count=0 violations=0 n
    while IFS= read -r line; do
        case "$line" in
            *"cmd LC_BUILD_VERSION"*) kind=build; continue ;;
            *"cmd LC_VERSION_MIN_MACOSX"*) kind=legacy; continue ;;
        esac
        case "$kind" in
            build)
                [[ "$line" =~ ^[[:space:]]*minos[[:space:]]+([0-9]+(\.[0-9]+)*) ]] \
                    || continue
                value="${BASH_REMATCH[1]}" ;;
            legacy)
                [[ "$line" =~ ^[[:space:]]*version[[:space:]]+(0x[0-9a-fA-F]+|[0-9]+(\.[0-9]+)*) ]] \
                    || continue
                value="${BASH_REMATCH[1]}"
                if [[ "$value" == 0x* ]]; then
                    n=$((value))
                    value="$(((n >> 16) & 0xffff)).$(((n >> 8) & 0xff)).$((n & 0xff))"
                fi ;;
            *) continue ;;
        esac
        kind=""
        count=$((count + 1))
        if ! minos_fits_floor "$floor" "$value"; then
            printf '  %s: macOS %s is newer than the %s floor\n' \
                "$label" "$value" "$floor" >&2
            violations=$((violations + 1))
        fi
    done
    if (( violations > 0 )); then
        return 1
    fi
    if (( count == 0 )); then
        printf '  %s: no macOS deployment statement — cannot inspect\n' "$label" >&2
        return 2
    fi
    return 0
}
