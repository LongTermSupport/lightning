# Offline Automerge contract

`run.sh` proves that the pinned Automerge source builds and passes its smoke
cases with no network, using a vendored source tree and a fresh `CARGO_HOME`:

```sh
cargo fetch --locked --manifest-path rust/Cargo.toml   # once, online
cmake --build build-test --target matrix-client-rust-build
bash rust/tests/offline/run.sh
```

The committed fixture lock mirrors `rust/Cargo.lock`; the script asserts every
fixture package matches that lock exactly. It vendors the fixture, writes a
`CARGO_HOME` whose only source is the vendored directory, and runs `cargo test
--offline --locked --test automerge_contract` there. Isolated copies with the
Automerge directory removed or its checksum changed must make Cargo itself fail.

It then records the two shipping feature trees (default features and
`--no-default-features`, the CMake DeepFilterNet-off configuration) with normal
and build edges only, so dev-dependency activation cannot decide the flate2
backend. Every shipping configuration must show flate2's `zlib-rs` and
`rust_backend` features, and `--no-default-features` must drop DeepFilterNet.

Finally it compares the production Rust staticlib (`libmatrix_client_rust.a`,
debug profile, default shipping features) built by the test tree against the
same manifest with the Automerge dependency removed and an offline-generated
baseline lock, and records the registry package counts and the vendored bytes of
the added package lane. The same text is written to
`out/automerge-offline-contract.txt` when `CI_PROJECT_DIR` is visible.

CI registers it as the `automerge-offline-contract` CTest test when the Rust
backend, cargo, bash and the fixture files are all present.
