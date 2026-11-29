#!/usr/bin/env bash
# Copies the shared libraries fafan needs into an AppDir's usr/lib folder.
#
# Usage: scripts/bundle-appimage-libs.sh <appdir>
#
# Only libraries that are not part of the base system are copied. glibc and the
# graphics/driver stack are left out on purpose: those have to match the host
# kernel, compositor and GPU drivers.
set -euo pipefail

appdir=${1:?usage: bundle-appimage-libs.sh <appdir>}
libdir="$appdir/usr/lib"
mkdir -p "$libdir"

# Never bundle glibc itself, or libraries that talk to the kernel, the display
# server or the GPU. These are tied to the running system.
host_re='^(ld-linux[^/]*|libc|libm|libmvec|libdl|libpthread|librt|libresolv|libutil|libnsl|libanl|libthread_db|libBrokenLocale|libX11|libX11-xcb|libxcb.*|libXau|libXdmcp|libwayland-.*|libEGL|libGL|libGLES.*|libGLX|libGLdispatch|libOpenGL|libdrm|libgbm|libvulkan|libnvidia.*|libcuda.*)\.so(\..*)?$'

declare -A seen=()
deps=()

scan() {
    local file=$1 name arrow path rest
    while read -r name arrow path rest; do
        [[ $arrow == "=>" && $path == /* ]] || continue
        [[ -n ${seen[$path]:-} ]] && continue
        seen[$path]=1
        [[ $name =~ $host_re ]] && continue
        deps+=("$path")
    done < <(ldd "$file" 2>/dev/null || true)
}

mapfile -t binaries < <(find "$appdir/usr/bin" -type f -executable)
for bin in "${binaries[@]}"; do
    scan "$bin"
done

# ldd reports the dependencies of each dependency too, so keep scanning the
# list while it grows.
for ((i = 0; i < ${#deps[@]}; i++)); do
    scan "${deps[i]}"
done

for dep in "${deps[@]}"; do
    cp -L "$dep" "$libdir/"
done

echo "fafan: bundled ${#deps[@]} shared libraries into $libdir"
