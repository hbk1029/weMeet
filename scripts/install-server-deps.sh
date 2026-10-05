#!/usr/bin/env bash
set -euo pipefail

export QT_SELECT="${QT_SELECT:-qt5}"

script_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
repo_root="$(cd "$script_dir/.." && pwd)"

sudo apt-get update
sudo apt-get install -y \
    build-essential \
    ca-certificates \
    cmake \
    default-libmysqlclient-dev \
    git \
    libcrypt-dev \
    pkg-config \
    qt5-qmake

bcrypt_commit="d6523c370de6e724ce4ec703e2449b5b028ea3b1"
deps_root="${WEMEET_DEPS_DIR:-$HOME/.cache/wemeet-deps}"
bcrypt_vendor="$repo_root/third_party/libbcrypt"
bcrypt_clone="$deps_root/libbcrypt"
bcrypt_build="$deps_root/libbcrypt-build"
bcrypt_marker="/usr/local/share/wemeet/libbcrypt.commit"
bcrypt_vendor_commit=""
if [[ -f "$bcrypt_vendor/CMakeLists.txt" && -f "$bcrypt_vendor/LICENSE" ]]; then
    [[ -f "$bcrypt_vendor/UPSTREAM_COMMIT" ]] || {
        echo "Vendored libbcrypt is missing UPSTREAM_COMMIT" >&2
        exit 1
    }
    bcrypt_vendor_commit="$(tr -d '\r\n' < "$bcrypt_vendor/UPSTREAM_COMMIT")"
    [[ "$bcrypt_vendor_commit" == "$bcrypt_commit" ]] || {
        echo "Vendored libbcrypt commit mismatch: expected $bcrypt_commit, got $bcrypt_vendor_commit" >&2
        exit 1
    }
fi
installed_bcrypt_commit=""
if [[ -f "$bcrypt_marker" ]]; then
    installed_bcrypt_commit="$(cat "$bcrypt_marker")"
fi

if [[ ! -f /usr/local/include/bcrypt/BCrypt.hpp ||
      ! -f /usr/local/lib/libbcrypt.a ||
      "$installed_bcrypt_commit" != "$bcrypt_commit" ]]; then
    mkdir -p "$deps_root"
    if [[ "$bcrypt_vendor_commit" == "$bcrypt_commit" ]]; then
        bcrypt_src="$bcrypt_vendor"
    else
        bcrypt_src="$bcrypt_clone"
        if [[ ! -d "$bcrypt_src/.git" ]]; then
            git clone https://github.com/trusch/libbcrypt.git "$bcrypt_src"
        fi
        git -C "$bcrypt_src" fetch --tags origin
        git -C "$bcrypt_src" checkout --detach "$bcrypt_commit"
    fi
    cmake -S "$bcrypt_src" -B "$bcrypt_build" \
        -DCMAKE_BUILD_TYPE=Release \
        -DBUILD_SHARED_LIBS=OFF
    cmake --build "$bcrypt_build" --parallel
    sudo cmake --install "$bcrypt_build"
    sudo install -d -m 0755 "$(dirname "$bcrypt_marker")"
    printf '%s\n' "$bcrypt_commit" | sudo tee "$bcrypt_marker" >/dev/null
    sudo chmod 0644 "$bcrypt_marker"
    sudo ldconfig
fi

qmake --version
g++ --version | head -n 1
mysql_config --version
sha256sum /usr/local/lib/libbcrypt.a
