# Offline Automerge contract

`run.sh` proves that the pinned Automerge source builds and passes its smoke
cases with no network, using a vendored source tree and a fresh `CARGO_HOME`:

```sh
cargo fetch --locked --manifest-path rust/Cargo.toml   # once, online
bash rust/tests/offline/run.sh
```

The committed fixture lock mirrors `rust/Cargo.lock`; the script asserts every
fixture package matches that lock exactly. It vendors the fixture, writes a
`CARGO_HOME` whose only source is the vendored directory, and runs `cargo test
--offline --locked --test automerge_contract` there. Isolated copies with the
Automerge directory removed or its checksum changed must make Cargo itself fail.

It records the two shipping feature trees (default features and
`--no-default-features`, the CMake DeepFilterNet-off configuration) with normal
and build edges only, so dev-dependency activation cannot decide the flate2
backend. Every shipping configuration must show flate2's `zlib-rs` and
`rust_backend` features, and `--no-default-features` must drop DeepFilterNet.

The CTest registration passes the configured build's actual staticlib path,
cargo and rustc, profile, feature flags, source/build directories and report
directory. When that build is out-of-tree and its artifact is inside the build
directory, the script builds the same package minus Automerge with the same
profile, features and compiler and records both byte counts. Otherwise it
records `configured comparison unavailable: <reason>` and keeps the rest of the
proof.

A separate like-for-like release measurement builds the real package lane (the
repository manifest and lock) and its Automerge-free baseline in the shipping
release profile (`lto=thin`, `codegen-units=16`, default features), and records
both release archive sizes. The registry package count and the source-vendor
footprint are reported separately; the latter is not an artifact size.

CI registers it as the `automerge-offline-contract` CTest test when the Rust
backend, cargo, rustc, bash and the fixture files are all present. The report is
written to the report directory CTest was given (normally `out/` next to the
build directory).
