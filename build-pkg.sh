#!/usr/bin/env bash
# =============================================================================
#  Package builder for `maze-publish build`
#
#  maze-publish looks for ./build-pkg.sh and expects new, unsigned packages in
#  ./dist-pkg/; it signs them itself. The build is build.sh's — the version
#  check, the source tarball from the working tree, makepkg with the tests in
#  check() — so there is one way to build this package, not two.
#
#  x86_64 only: Maze packages are not built for ARM.
#
#  Usage:
#    ./build-pkg.sh            build into ./dist-pkg/
#    ./build-pkg.sh --clean    remove ./dist-pkg/ and exit
# =============================================================================
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
OUT="$ROOT/dist-pkg"

for arg in "$@"; do
  case "$arg" in
    --clean)   rm -rf "$OUT"; echo "Removed $OUT"; exit 0 ;;
    -h|--help) sed -n '2,15p' "${BASH_SOURCE[0]}" | sed 's/^#\s\?//'; exit 0 ;;
    *)         echo "Unknown option: $arg" >&2; exit 1 ;;
  esac
done

pkgname="$(sed -n 's/^pkgname=//p' "$ROOT/packaging/PKGBUILD")"
pkgver="$(sed -n 's/^pkgver=//p' "$ROOT/packaging/PKGBUILD")"
pkgrel="$(sed -n 's/^pkgrel=//p' "$ROOT/packaging/PKGBUILD")"
pkg="$pkgname-$pkgver-$pkgrel-x86_64.pkg.tar.zst"

MAZE_NO_AARCH64=1 "$ROOT/build.sh"

[[ -f "$ROOT/dist/$pkg" ]] || { echo "build.sh finished but dist/$pkg is missing" >&2; exit 1; }

# Only the package to publish: makepkg's -debug split stays in dist/.
mkdir -p "$OUT"
cp -f "$ROOT/dist/$pkg" "$OUT/"
echo "Ready for signing: $OUT/$pkg"
