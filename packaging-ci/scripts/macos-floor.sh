#!/usr/bin/env bash
# macOS deployment-floor comparison, shared by validate-macos-artifacts.sh and
# tests/test-macos-floor.sh.

version_le() { [[ "$(printf '%s\n' "$1" "$2" | sort -V | head -1)" == "$1" ]]; }

# Succeeds when a binary built for minos $2 can run on the declared floor $1.
minos_fits_floor() { version_le "$2" "$1"; }
