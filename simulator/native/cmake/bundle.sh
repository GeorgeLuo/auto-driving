#!/bin/bash
# Relocate the two non-system libraries used by the desktop executable.
set -euo pipefail
bundle=$1
executable=$2
shift 2
frameworks="$bundle/Contents/Frameworks"
mkdir -p "$frameworks"

for source in "$@"; do
    case "$source" in
        *.a) continue ;;
    esac
    id=$(otool -D "$source" | sed -n '2p')
    test -n "$id"
    name=${id##*/}
    library="$frameworks/$name"
    cp -L "$source" "$library"
    chmod u+w "$library"
    install_name_tool -id "@rpath/$name" "$library"
    install_name_tool -change "$id" "@executable_path/../Frameworks/$name" "$executable"
    codesign --force --sign - "$library"
done

# Refuse a bundle that still depends on a package manager or build tree.
for binary in "$executable" "$frameworks"/*.dylib; do
    [[ -f "$binary" ]] || continue
    dependencies=$(otool -L "$binary")
    echo "$dependencies"
    while IFS= read -r dependency; do
        case "$dependency" in
            /System/Library/*|/usr/lib/*) ;;
            @executable_path/../Frameworks/*) test -f "$frameworks/${dependency##*/}" ;;
            "@rpath/${binary##*/}") ;; # a copied library's own install name
            *) echo "Unbundled dependency: $dependency" >&2; exit 1 ;;
        esac
    done < <(printf '%s\n' "$dependencies" | sed -E '1d; s/^[[:space:]]+//; s/ \(compatibility version.*//')
done

# Local ad-hoc signature only. No identity, entitlements or network access.
codesign --force --sign - "$bundle"
codesign --verify --strict --deep "$bundle"
