#!/usr/bin/env bash
# Runs INSIDE a fedora:44 container started by the lts workflows (docker run, not an action).
# Fedora 44 carries Qt 6.11, the family the Flatpak and the dev shell use; Debian 13's Qt 6.8 cannot compile
# upstream's qml (CallCaptions.qml uses `final` as a property name). Rust 1.93.0 via a checksum-verified rustup.
# Environment: CMAKE_ARGS (extra configure args), BUILD_TARGETS (empty = all), CTEST_ARGS (extra ctest args).
set -euo pipefail

[ -f /run/.containerenv ] || [ -f /.dockerenv ] || { echo "must run inside the CI container" >&2; exit 1; }
# Optional: LTS_DNF_MIRROR=<host> pins both repos to one mirror, for a network that admits only that host.
if [ -n "${LTS_DNF_MIRROR:-}" ]; then
    rm -f /etc/yum.repos.d/*.repo
    cat > /etc/yum.repos.d/lts-pinned.repo <<EOF
[fedora]
name=Fedora \$releasever - \$basearch
baseurl=https://${LTS_DNF_MIRROR}/pub/fedora/linux/releases/\$releasever/Everything/\$basearch/os/
enabled=1
gpgcheck=1
gpgkey=file:///etc/pki/rpm-gpg/RPM-GPG-KEY-fedora-\$releasever-\$basearch
skip_if_unavailable=False

[updates]
name=Fedora \$releasever - \$basearch - Updates
baseurl=https://${LTS_DNF_MIRROR}/pub/fedora/linux/updates/\$releasever/Everything/\$basearch/
enabled=1
gpgcheck=1
gpgkey=file:///etc/pki/rpm-gpg/RPM-GPG-KEY-fedora-\$releasever-\$basearch
skip_if_unavailable=False
EOF
fi

dnf -y install --setopt=install_weak_deps=False \
    gcc gcc-c++ make perl-core cmake ninja-build ccache git jq file patchelf pkgconf-pkg-config python3 curl tar xz \
    qt6-qtbase-devel qt6-qtbase-private-devel qt6-qtdeclarative-devel qt6-qtmultimedia-devel \
    qt6-qtsvg-devel qt6-qttools-devel qt6-qtimageformats \
    gstreamer1-devel gstreamer1-plugins-base-devel gstreamer1-plugins-bad-free-devel \
    libsecret-devel sqlite-devel openssl-devel \
    dbus-daemon dbus-x11 dejavu-sans-fonts \
    xorg-x11-server-Xvfb xorg-x11-xauth mesa-dri-drivers mesa-libEGL mesa-libGL xcb-util-cursor \
    gstreamer1-plugins-base gstreamer1-plugins-good gstreamer1-plugins-bad-free gstreamer1-plugins-ugly-free \
    gnome-keyring libsecret

RUSTUP_VERSION=1.29.1
case "$(uname -m)" in
    x86_64)  RUSTUP_TRIPLE=x86_64-unknown-linux-gnu
             RUSTUP_SHA256=dda7234360b7f578ca8b0ddcb80145646fa61a67c1720a5abc7051b35c9fcb71 ;;
    aarch64) RUSTUP_TRIPLE=aarch64-unknown-linux-gnu
             RUSTUP_SHA256=15f6e4ce9f583b929c996c91562bad6d4454f3281de858b02cdfdef615fac433 ;;
    *) echo "unsupported architecture $(uname -m)" >&2; exit 1 ;;
esac
curl --fail --show-error --silent --location --max-redirs 3 --proto '=https' --tlsv1.2 \
    "https://static.rust-lang.org/rustup/archive/${RUSTUP_VERSION}/${RUSTUP_TRIPLE}/rustup-init" \
    --output /tmp/rustup-init
printf '%s  /tmp/rustup-init\n' "$RUSTUP_SHA256" | sha256sum -c -
chmod +x /tmp/rustup-init
/tmp/rustup-init -y --profile minimal --default-toolchain 1.93.0 --no-modify-path
export PATH="/root/.cargo/bin:${PATH}"

git config --global --add safe.directory '*'
cmake --version
qmake6 -query QT_VERSION
rustc --version

# The Rust build runs cargo --offline --locked, so the locked crates must already be in CARGO_HOME.
case "${CMAKE_ARGS:-}" in
    *ENABLE_RUST_SDK_BACKEND=ON*) cargo fetch --locked --manifest-path rust/Cargo.toml ;;
esac

# shellcheck disable=SC2086
cmake -S . -B /build -G Ninja ${CMAKE_ARGS:-}
# shellcheck disable=SC2086
if [ -n "${BUILD_TARGETS:-}" ]; then
    cmake --build /build --target ${BUILD_TARGETS} -j"$(nproc)"
else
    cmake --build /build -j"$(nproc)"
fi

if [ -n "${WRITE_PATCH:-}" ]; then
    # Not a test run: hand back what the build changed in the tree (used for update-translations).
    git diff --binary > "${WRITE_PATCH}"
    wc -c "${WRITE_PATCH}"
    exit 0
fi

export QT_QPA_PLATFORM=offscreen
# shellcheck disable=SC2086
# A session bus with an unlocked, empty-password gnome-keyring (the Secret Service), so keyring code runs for real.
export CTEST_COMMAND_ARGS="--test-dir /build --output-on-failure --no-tests=error -j$(nproc) ${CTEST_ARGS:-}"
dbus-run-session -- bash -c '
    eval "$(printf "" | gnome-keyring-daemon --unlock --start --components=secrets 2>/dev/null)" || true
    if [ -n "${DEBUG_BIN:-}" ]; then
        # Run one test binary under gdb and print the backtrace of a crash (build with debug info for names).
        dnf -y install gdb >/dev/null
        exec gdb -batch -ex run -ex bt -ex "info registers rip" /build/${DEBUG_BIN}
    fi
    # The tests are mock-only: with a proxy set Qt reports "Proxy denied connection" for the mock.local image host
    # instead of the host-not-found the suites filter, so they run with no proxy (dnf above may need it).
    unset http_proxy https_proxy HTTP_PROXY HTTPS_PROXY no_proxy NO_PROXY
    exec ctest ${CTEST_COMMAND_ARGS}'
