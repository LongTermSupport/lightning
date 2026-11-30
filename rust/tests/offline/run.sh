#!/usr/bin/env bash
# Offline proof for the pinned Automerge source (rust/tests/automerge_contract.rs).
#
# Builds a fixture crate from the versions already pinned in rust/Cargo.lock
# using only a vendored source directory and a fresh CARGO_HOME, runs the three
# smoke cases, then proves Cargo itself refuses a missing source or checksum.
# It also records the shipping feature trees, the active flate2 backend in each
# shipping configuration, and a production staticlib/package baseline-versus-
# final comparison.
#
# Requires: cargo, bash and a CARGO_HOME whose cache was populated by
# `cargo fetch --locked` for rust/Cargo.lock (the CI test jobs do that), plus a
# Rust test build tree with libmatrix_client_rust.a.
set -Eeuo pipefail

here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
repo=$(cd -- "$here/../../.." && pwd)
main_lock="$repo/rust/Cargo.lock"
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

size_of() { stat -c %s "$1"; }

# Print "name<TAB>version<TAB>checksum" for every package in a Cargo.lock.
triples() {
    awk '
        function emit() { if (n != "") print n "\t" v "\t" c }
        /^\[\[package\]\]/ { emit(); n = ""; v = ""; c = "" }
        /^name = "/ { n = $0; sub(/^name = "/, "", n); sub(/"$/, "", n) }
        /^version = "/ { v = $0; sub(/^version = "/, "", v); sub(/"$/, "", v) }
        /^checksum = "/ { c = $0; sub(/^checksum = "/, "", c); sub(/"$/, "", c) }
        END { emit() }
    ' "$1" | sort
}

# 1. The committed fixture lock must mirror rust/Cargo.lock exactly, so the
#    vendored run uses the same sources as the application build.
mkdir -p "$work/crate"
cp "$here/Cargo.toml" "$here/Cargo.lock" "$work/crate/"
cp "$repo/rust/tests/automerge_contract.rs" "$work/crate/automerge_contract.rs"
triples "$main_lock" >"$work/main.triples"
triples "$work/crate/Cargo.lock" >"$work/fixture.triples"
awk -F '\t' '
    NR == FNR { pinned[$1 "\t" $2] = $3; next }
    {
        if (pinned[$1 "\t" $2] != $3) {
            print "fixture package differs from rust/Cargo.lock: " $1 " " $2
            bad = 1
        }
    }
    END { if (bad) exit 1; print "fixture mirrors rust/Cargo.lock" }
' "$work/main.triples" "$work/fixture.triples" >"$work/mirror.txt" ||
    fail "fixture lock does not mirror rust/Cargo.lock"
cat "$work/mirror.txt" | tee -a "$report"
awk -F '\t' '$1 == "automerge" && $2 == "0.12.0" { found = 1 } END { exit !found }' \
    "$work/main.triples" || fail "rust/Cargo.lock does not pin automerge 0.12.0"
say "rust/Cargo.lock pins automerge 0.12.0; fixture uses the same checksum"

# 2. Vendor the fixture from the real cache, then run it with a fresh Cargo
#    home that can only see the vendored directory.
mkdir -p "$work/vendor"
CARGO_HOME="$main_home" cargo vendor --offline --locked \
    --manifest-path "$work/crate/Cargo.toml" "$work/vendor" \
    >"$work/vendor-config.toml" 2>"$work/vendor.log" ||
    fail "cargo vendor --offline --locked"
grep -q '^directory = ' "$work/vendor-config.toml" ||
    fail "cargo vendor printed no source replacement"
automerge_vendor=$(find "$work/vendor" -mindepth 1 -maxdepth 1 -type d -name 'automerge' -print -quit)
[ -n "$automerge_vendor" ] ||
    automerge_vendor=$(find "$work/vendor" -mindepth 1 -maxdepth 1 -type d -name 'automerge-*' -print -quit)
[ -n "$automerge_vendor" ] || fail "cargo vendor produced no automerge source"
automerge_dir=$(basename "$automerge_vendor")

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
rm -rf "$work/vendor-missing/$automerge_dir"
if run_vendored "$work/vendor-missing" "$work/home-missing" \
    "$work/target-missing" "$work/missing.log"; then
    fail "cargo accepted a vendor tree without the Automerge source"
fi
grep -qi 'automerge' "$work/missing.log" ||
    fail "missing-source failure does not name automerge"
say "negative: removing the Automerge source makes Cargo fail"

cp -a "$work/vendor" "$work/vendor-bad"
checksum_file="$work/vendor-bad/$automerge_dir/.cargo-checksum.json"
sed -E -i 's/"package": ?"[0-9a-f]{64}"/"package":"0000000000000000000000000000000000000000000000000000000000000000"/' \
    "$checksum_file"
grep -q '0000000000000000' "$checksum_file" ||
    fail "could not rewrite the vendored Automerge checksum"
if run_vendored "$work/vendor-bad" "$work/home-bad" \
    "$work/target-bad" "$work/bad-checksum.log"; then
    fail "cargo accepted a vendor tree with a changed Automerge checksum"
fi
grep -qi 'checksum' "$work/bad-checksum.log" ||
    fail "checksum failure does not report a checksum problem"
say "negative: changing the Automerge checksum makes Cargo fail"

# 4. Shipping feature trees, dev-dependency activation excluded. The two
#    production configurations are the CMake default (deepfilternet on) and
#    -DLIGHTNING_ENABLE_DEEPFILTERNET=OFF (--no-default-features).
for cfg in default no-default-features; do
    flags=()
    [ "$cfg" = no-default-features ] && flags=(--no-default-features)
    tree="$work/flate2-$cfg.txt"
    CARGO_HOME="$main_home" cargo tree --offline --locked \
        --edges normal,build,features -i flate2 "${flags[@]}" \
        --manifest-path "$repo/rust/Cargo.toml" >"$tree" 2>"$tree.err" ||
        fail "cargo tree -i flate2 for $cfg"
    grep -q 'flate2 feature "zlib-rs"' "$tree" ||
        fail "$cfg: automerge's zlib-rs feature is not active"
    grep -q 'flate2 feature "rust_backend"' "$tree" ||
        fail "$cfg: the default rust_backend is not active"
    grep -q 'automerge v0.12.0' "$tree" ||
        fail "$cfg: automerge is missing from the shipping tree"
    grep -q 'compression-codecs' "$tree" ||
        fail "$cfg: reqwest's compression-codecs path is missing"
    if grep -q '\[dev-dependencies\]' "$tree"; then
        fail "$cfg: dev dependencies leaked into the shipping tree"
    fi
    if [ "$cfg" = no-default-features ]; then
        if grep -q 'deep_filter' "$tree"; then
            fail "$cfg: DeepFilterNet is present with --no-default-features"
        fi
    else
        grep -q 'deep_filter' "$tree" ||
            fail "$cfg: DeepFilterNet is missing from the default tree"
    fi
    features=$(grep -o 'flate2 feature "[^"]*"' "$tree" | sort -u | tr '\n' ' ')
    say "shipping $cfg: $features"
done

# 5. Production artifact and package: the real debug staticlib built with the
#    shipping default features, final versus the same manifest without the
#    Automerge dependency (generated baseline lock). Same profile both sides.
final_staticlib=""
for dir in "$repo/build-test/rust/debug" "$repo/build-remote/rust/debug" "$repo/build-rust/rust/debug"; do
    [ -f "$dir/libmatrix_client_rust.a" ] && final_staticlib="$dir/libmatrix_client_rust.a" && break
done
[ -n "$final_staticlib" ] ||
    final_staticlib=$(find "$repo" -maxdepth 6 -path '*/rust/debug/libmatrix_client_rust.a' -print -quit)
[ -n "$final_staticlib" ] ||
    fail "no production staticlib found; build the Rust backend before this test"
final_bytes=$(size_of "$final_staticlib")

base="$work/production-baseline"
mkdir -p "$base"
cp -a "$repo/rust/src" "$base/src"
cp "$repo/rust/Cargo.toml" "$base/Cargo.toml"
cp "$repo/rust/Cargo.lock" "$base/Cargo.lock"
ln -s "$repo/rust/patched" "$base/patched"
ln -s "$repo/third_party" "$work/third_party"
sed -i '/^# Collaborative documents (D19):/,/^automerge = /d' "$base/Cargo.toml"
sed -i '/^\[dev-dependencies\]$/,/^$/d' "$base/Cargo.toml"
if grep -q '^automerge' "$base/Cargo.toml"; then
    fail "could not remove the Automerge dependency from the baseline manifest"
fi
CARGO_HOME="$main_home" cargo metadata --offline \
    --manifest-path "$base/Cargo.toml" --format-version 1 \
    >"$work/baseline-lock.log" 2>&1 ||
    fail "offline baseline lock update"
CARGO_HOME="$main_home" cargo metadata --offline --locked \
    --manifest-path "$base/Cargo.toml" --format-version 1 \
    >>"$work/baseline-lock.log" 2>&1 ||
    fail "baseline lock is not reproducible"
CARGO_HOME="$main_home" CARGO_TARGET_DIR="$work/production-baseline-target" \
    cargo build --offline --locked --lib --manifest-path "$base/Cargo.toml" \
    >"$work/production-baseline-build.log" 2>&1 ||
    fail "production baseline build"
baseline_bytes=$(size_of "$work/production-baseline-target/debug/libmatrix_client_rust.a")
delta=$((final_bytes - baseline_bytes))
rustc_version=$(rustc --version)
say "production staticlib: profile=debug features=default (deepfilternet) rustc=\"$rustc_version\""
say "production staticlib: baseline=$baseline_bytes bytes final=$final_bytes bytes delta=$delta bytes"
say "production staticlib paths: baseline=$work/production-baseline-target/debug/libmatrix_client_rust.a final=$final_staticlib"

final_packages=$(grep -c '^source = "registry' "$main_lock")
baseline_packages=$(grep -c '^source = "registry' "$base/Cargo.lock")
say "production package: registry crates baseline=$baseline_packages final=$final_packages"

added_bytes=0
for name in automerge hex hexane itertools leb128 sha2 digest block-buffer \
            crypto-common const-oid hybrid-array smol_str zlib-rs borsh; do
    dir="$work/vendor/$name"
    [ -d "$dir" ] || fail "vendored Automerge lane is missing $name"
    added_bytes=$((added_bytes + $(du -sb "$dir" | cut -f1)))
done
say "production package lane: 14 vendored crates, $added_bytes bytes"

test_binary=$(find "$work/target/debug/deps" -maxdepth 1 -name 'automerge_contract-*' -type f \
    -exec stat -c '%s %n' {} + | sort -nr | head -1 | cut -d' ' -f1)
automerge_rlib=$(find "$work/target/debug/deps" -maxdepth 1 -name 'libautomerge-*.rlib' -type f \
    -exec stat -c '%s %n' {} + | sort -nr | head -1 | cut -d' ' -f1)
say "proof artifacts: automerge_contract test binary=${test_binary:-unknown} bytes libautomerge rlib=${automerge_rlib:-unknown} bytes"

cp "$report" "$out_dir/automerge-offline-contract.txt"
cat "$report"
