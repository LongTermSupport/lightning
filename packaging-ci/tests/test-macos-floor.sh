#!/usr/bin/env bash
# The deployment floor must accept a binary built for the same or an older
# macOS and flag one built for a newer macOS (GitHub issue #97), so the bundle
# never claims support a bundled Mach-O cannot honour.
set -Eeuo pipefail
SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
# shellcheck source=../scripts/macos-floor.sh
source "$SCRIPT_DIR/../scripts/macos-floor.sh"

failures=0
check() {
    local desc="$1" floor="$2" minos="$3" want="$4" got
    if minos_fits_floor "$floor" "$minos"; then got=ok; else got=flagged; fi
    if [[ "$got" == "$want" ]]; then
        printf '  ok: %s\n' "$desc"
    else
        printf '  FAIL: %s (floor %s, minos %s: %s, wanted %s)\n' \
            "$desc" "$floor" "$minos" "$got" "$want" >&2
        failures=$((failures + 1))
    fi
}

check "an older minos fits the floor" 26.0 11.0 ok
check "an equal minos fits the floor" 26.0 26.0 ok
check "a patch-newer minos is flagged" 26.0 26.0.1 flagged
check "a newer minos is flagged" 26.0 27.0 flagged

if (( failures > 0 )); then
    printf '%d deployment-floor comparisons wrong\n' "$failures" >&2
    exit 1
fi
printf 'macOS deployment-floor comparison tests passed\n'
