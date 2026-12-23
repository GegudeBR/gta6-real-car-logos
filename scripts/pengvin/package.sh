#!/usr/bin/env bash
# Assemble a ready-to-copy PengVIn mod package:
#   dist/carswap/{mod.toml, carswap.so, README.md, carswap/*.carpatch}
#
# Usage:
#   scripts/pengvin/package.sh [patches_dir] [out_root]
# patches_dir is optional; when omitted the package has no patches and you can
# add them later under <package>/carswap/.
set -euo pipefail

repo_root=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
patches_dir=${1:-}
out_root=${2:-"$repo_root/dist"}

"$repo_root/scripts/pengvin/build.sh" "$out_root"
pkg="$out_root/carswap"
mkdir -p "$pkg/carswap"
cp "$repo_root/linux/mod.toml" "$pkg/mod.toml"
cp "$repo_root/linux/README.md" "$pkg/README.md"
if [[ -n "$patches_dir" ]]; then
    if [[ ! -d "$patches_dir" ]]; then
        echo "error: patches folder not found: $patches_dir" >&2
        exit 1
    fi
    shopt -s nullglob
    files=("$patches_dir"/*.carpatch)
    if [[ ${#files[@]} -eq 0 ]]; then
        echo "warning: no .carpatch files in $patches_dir" >&2
    fi
    cp "${files[@]}" "$pkg/carswap/" 2>/dev/null || true
fi
echo "package ready: $pkg"
echo "copy that folder into PengVIn's mods folder, enable it in the Launcher Mods tab, then launch."
