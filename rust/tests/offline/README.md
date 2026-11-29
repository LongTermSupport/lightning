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
--offline --locked --test automerge_contract` there. Isolated copies with the Automerge directory removed
or its checksum changed must make Cargo itself fail. The script also records the
flate2 baseline (`miniz_oxide`) versus unified (`zlib-rs`) binary sizes and
package counts, and checks the resolved flate2 dependents.

CI registers it as the `automerge-offline-contract` CTest test when the Rust
backend is enabled; the report is written to
`out/automerge-offline-contract.txt`.
