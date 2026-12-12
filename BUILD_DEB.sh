#!/bin/bash
set -euo pipefail

source_dir=$(cd -- "$(dirname -- "$0")" && pwd)
build_dir=$(cd -- "${1:-$source_dir/build-Cameron}" && pwd)
version=${VERSION:-$(sed -n 's/.*const QString VERSION ="\([^"]*\)";.*/\1/p' "$source_dir/appcore.h")}
architecture=$(dpkg --print-architecture)

stage=$(mktemp -d "$build_dir/deb-stage.XXXXXX")
trap 'rm -rf -- "$stage"' EXIT
chmod 755 "$stage"
mkdir -p "$stage/DEBIAN"

install -Dm755 "$build_dir/Cameron" "$stage/usr/lib/cameron/Cameron"
install -Dm755 "$build_dir/Plugins/libCameronRecorder.so.1.0.0" "$stage/usr/lib/cameron/Plugins/libCameronRecorder.so"
install -m644 "$build_dir/libQt6Core.so.6" "$build_dir/libQt6Network.so.6" \
  "$build_dir/libcrypto.so.3" "$build_dir/libssl.so.3" \
  "$build_dir/libstdc++.so.6" "$build_dir/libgcc_s.so.1" "$stage/usr/lib/cameron/"
install -Dm755 "$source_dir/deb/cameron" "$stage/usr/bin/cameron"
install -Dm644 "$source_dir/deb/cameron.xml" "$stage/etc/cameron/cameron.xml"
install -Dm644 "$source_dir/deb/cameron.service" "$stage/lib/systemd/system/cameron.service"
install -Dm644 "$source_dir/README.md" "$stage/usr/share/doc/cameron/README.md"
install -m644 "$source_dir/deb/conffiles" "$stage/DEBIAN/conffiles"

dependencies='libc6 (>= 2.31)'
awk -v version="$version" -v architecture="$architecture" -v dependencies="$dependencies" '
  { sub(/\r$/, "") }
  $0=="Version: @VERSION@" { $0="Version: " version }
  $0=="Architecture: @ARCHITECTURE@" { $0="Architecture: " architecture }
  $0=="Depends: @DEPENDS@" { $0="Depends: " dependencies }
  { print }
' "$source_dir/deb/control" > "$stage/DEBIAN/control"

dpkg-deb --root-owner-group --build "$stage" "$build_dir/cameron_${version}_${architecture}.deb"
