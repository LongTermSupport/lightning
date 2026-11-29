#!/usr/bin/env bash
# Offline proof for the pinned Automerge source (rust/tests/automerge_contract.rs).
#
# Builds a fixture crate from the versions already pinned in rust/Cargo.lock
# using only a vendored source directory and a fresh CARGO_HOME, runs the three
# smoke cases, then proves Cargo itself refuses a missing source or checksum.
# It also records the flate2 backend baseline/new artifact and package sizes and
# asserts the exact feature unification that selects zlib-rs.
#
# Requires: cargo on PATH, and a CARGO_HOME whose cache was populated by
# `cargo fetch --locked` for rust/Cargo.lock (the CI test jobs do that).
set -Eeuo pipefail

here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
repo=$(cd -- "$here/../../.." && pwd)
main_lock="$repo/rust/Cargo.lock"
test_src="$repo/rust/tests/automerge_contract.rs"
main_home=${CARGO_HOME:-$HOME/.cargo}
work=$(mktemp -d "${TMPDIR:-/tmp}/lightning-offline.XXXXXX")
out_dir=${CI_PROJECT_DIR:-$work}
trap 'rm -rf "$work"' EXIT
mkdir -p "$out_dir"
report="$work/report.txt"
: >"$report"

say() { printf '%s\n' "$*" | tee -a "$report"; }
fail() {
    printf 'FAIL: %s\n' "$*" >&2
    for log in "$work"/*.log; do
        [ -s "$log" ] || continue
        printf -- '--- %s (tail) ---\n' "$log" >&2
        tail -40 "$log" >&2
    done
    exit 1
}

# 1. The committed fixture lock must mirror rust/Cargo.lock exactly, so the
#    vendored run uses the same sources as the application build.
mkdir -p "$work/crate"
cp "$here/Cargo.toml" "$here/Cargo.lock" "$work/crate/"
cp "$test_src" "$work/crate/automerge_contract.rs"
python3 - "$main_lock" "$work/crate/Cargo.lock" <<'PY' | tee -a "$report"
import sys, tomllib
main = tomllib.load(open(sys.argv[1], "rb"))["package"]
fixture = tomllib.load(open(sys.argv[2], "rb"))["package"]
pinned = {(p["name"], p["version"]): p.get("checksum")
          for p in main if p.get("source", "").startswith("registry+")}
for p in fixture:
    if not p.get("source", "").startswith("registry+"):
        continue
    key = (p["name"], p["version"])
    assert key in pinned, f"{key} is not pinned in rust/Cargo.lock"
    assert pinned[key] == p["checksum"], f"{key} checksum differs from rust/Cargo.lock"
print(f"fixture mirrors rust/Cargo.lock: {sum(1 for p in fixture if p.get('source'))} packages")
PY

# 2. Vendor the fixture from the real cache, then run it with a fresh Cargo
#    home that can only see the vendored directory.
mkdir -p "$work/vendor"
CARGO_HOME="$main_home" cargo vendor --offline --locked \
    --manifest-path "$work/crate/Cargo.toml" "$work/vendor" \
    >"$work/vendor-config.toml" 2>"$work/vendor.log" ||
    fail "cargo vendor --offline --locked"
grep -q '^directory = ' "$work/vendor-config.toml" ||
    fail "cargo vendor printed no source replacement"

run_vendored() { # vendor home target log
    local vendor=$1 home=$2 target=$3 log=$4
    rm -rf "$home" "$target"
    mkdir -p "$home"
    sed "s#^directory = .*#directory = \"$vendor\"#" \
        "$work/vendor-config.toml" >"$home/config.toml"
    CARGO_HOME="$home" CARGO_TARGET_DIR="$target" CARGO_NET_OFFLINE=true \
        cargo test --offline --locked --manifest-path "$work/crate/Cargo.toml" \
        --test automerge_contract -- --test-threads=1 >"$log" 2>&1
}

run_vendored "$work/vendor" "$work/home" "$work/target" "$work/smoke.log" ||
    fail "vendored offline smoke"
grep -q 'test result: ok\. 3 passed' "$work/smoke.log" ||
    fail "expected 3 passing smoke cases"
for case in automerge_contract_utf16_indices_and_cursors \
            automerge_contract_two_replica_merge_and_named_heads \
            automerge_contract_change_transport_roundtrip; do
    grep -q "^test $case \.\.\. ok" "$work/smoke.log" ||
        fail "smoke case $case did not pass"
done
say "offline smoke: 3 passed with vendored sources, fresh CARGO_HOME, --offline --locked"

# 3. Negative controls: Cargo, not the fixture network, must reject the source.
cp -a "$work/vendor" "$work/vendor-missing"
rm -rf "$work/vendor-missing/automerge-0.12.0"
if run_vendored "$work/vendor-missing" "$work/home-missing" \
    "$work/target-missing" "$work/missing.log"; then
    fail "cargo accepted a vendor tree without the Automerge source"
fi
grep -qi 'automerge' "$work/missing.log" ||
    fail "missing-source failure does not name automerge"
say "negative: removing the Automerge source makes Cargo fail"

cp -a "$work/vendor" "$work/vendor-bad"
python3 - "$work/vendor-bad/automerge-0.12.0/.cargo-checksum.json" <<'PY'
import json, sys
path = sys.argv[1]
data = json.load(open(path))
data["package"] = "0" * 64
json.dump(data, open(path, "w"))
PY
if run_vendored "$work/vendor-bad" "$work/home-bad" \
    "$work/target-bad" "$work/bad-checksum.log"; then
    fail "cargo accepted a vendor tree with a changed Automerge checksum"
fi
grep -qi 'checksum' "$work/bad-checksum.log" ||
    fail "checksum failure does not report a checksum problem"
say "negative: changing the Automerge checksum makes Cargo fail"

# 4. Exact feature unification behind the gzip/deflate consumers: every
#    flate2 dependent in the resolved graph, and both requested backends.
CARGO_HOME="$main_home" cargo tree --offline --locked -i flate2 \
    --manifest-path "$repo/rust/Cargo.toml" \
    >"$work/flate2-dependents.txt" 2>"$work/flate2-tree.log" ||
    fail "cargo tree -i flate2"
for needle in automerge compression-codecs reqwest deep_filter tract-nnef; do
    grep -q "$needle" "$work/flate2-dependents.txt" ||
        fail "flate2 dependent tree is missing $needle"
done
python3 - "$main_lock" <<'PY' | tee -a "$report"
import sys, tomllib
packages = {(p["name"], p["version"]): p
            for p in tomllib.load(open(sys.argv[1], "rb"))["package"]}
flate2 = packages[("flate2", "1.1.9")]
deps = set(flate2["dependencies"])
assert "zlib-rs" in deps, "automerge's zlib-rs feature is not active"
assert "miniz_oxide" in deps, "rust_backend is not active"
print("flate2 1.1.9: zlib-rs (automerge) + rust_backend/miniz_oxide "
      "(compression-codecs/reqwest, deep_filter, tract-nnef) are all active")
PY
say "flate2 dependents: automerge, compression-codecs/reqwest, deep_filter, tract-nnef"

# 5. Baseline (miniz_oxide) versus unified (zlib-rs) artifact/package sizes.
size_of() { stat -c %s "$1"; }
build_size_fixture() { # name
    local name=$1
    local dir="$work/sizes-$name"
    cp -a "$here/sizes/$name" "$dir"
    CARGO_HOME="$main_home" cargo vendor --offline --locked \
        --manifest-path "$dir/Cargo.toml" "$dir/vendor" \
        >"$dir/vendor-config.toml" 2>"$work/sizes-$name-vendor.log" ||
        fail "cargo vendor for sizes/$name"
    rm -rf "$dir/home" "$dir/target"
    mkdir -p "$dir/home"
    sed "s#^directory = .*#directory = \"$dir/vendor\"#" \
        "$dir/vendor-config.toml" >"$dir/home/config.toml"
    CARGO_HOME="$dir/home" CARGO_TARGET_DIR="$dir/target" CARGO_NET_OFFLINE=true \
        cargo build --release --offline --locked --manifest-path "$dir/Cargo.toml" \
        >"$work/sizes-$name-build.log" 2>&1 ||
        fail "offline build for sizes/$name"
    "$dir/target/release/lightning-flate2-$name" >"$work/sizes-$name-run.log" 2>&1 ||
        fail "gzip fixture for sizes/$name"
    grep -q 'gzip ok' "$work/sizes-$name-run.log" ||
        fail "gzip fixture for sizes/$name did not round-trip"
    local binary packages bytes
    binary=$(size_of "$dir/target/release/lightning-flate2-$name")
    packages=$(find "$dir/vendor" -mindepth 1 -maxdepth 1 -type d | wc -l)
    bytes=$(du -sb "$dir/vendor" | cut -f1)
    say "size $name: binary=$binary bytes vendor_packages=$packages vendor_bytes=$bytes"
}
build_size_fixture baseline
build_size_fixture unified

test_binary=$(find "$work/target/debug/deps" -maxdepth 1 -name 'automerge_contract-*' -type f \
    -exec stat -c '%s %n' {} + | sort -nr | head -1 | cut -d' ' -f1)
automerge_rlib=$(find "$work/target/debug/deps" -maxdepth 1 -name 'libautomerge-*.rlib' -type f \
    -exec stat -c '%s %n' {} + | sort -nr | head -1 | cut -d' ' -f1)
registry=$(grep -c '^source = "registry' "$main_lock")
say "artifacts: automerge_contract test binary=${test_binary:-unknown} bytes libautomerge rlib=${automerge_rlib:-unknown} bytes"
say "main lock: $registry registry packages (was 528 before this change)"

cp "$report" "$out_dir/automerge-offline-contract.txt"
cat "$report"
