#!/bin/bash
# Relocate desktop libraries before signing the app.
set -euo pipefail
bundle=$1
executable=$2
jpeg=$3
frameworks="$bundle/Contents/Frameworks"
mkdir -p "$frameworks"

if [[ "$jpeg" != *.a ]]; then
    id=$(otool -D "$jpeg" | sed -n '2p')
    test -n "$id"
    name=${id##*/}
    library="$frameworks/$name"
    cp -L "$jpeg" "$library"
    chmod u+w "$library"
    install_name_tool -id "@rpath/$name" "$library"
    install_name_tool -change "$id" "@executable_path/../Frameworks/$name" "$executable"
    codesign --force --sign - "$library"
fi

# Refuse a bundle that still depends on a package manager or build tree.
for binary in "$executable" "$frameworks"/*.dylib; do
    [[ -f "$binary" ]] || continue
    dependencies=$(otool -L "$binary")
    echo "$dependencies"
    while IFS= read -r dependency; do
        case "$dependency" in
            /System/Library/*|/usr/lib/*) continue ;;
            "@executable_path/../Frameworks/${dependency##*/}")
                [[ -f "$frameworks/${dependency##*/}" ]] && continue ;;
            "@rpath/${binary##*/}")
                [[ "$binary" != "$executable" ]] && continue ;; # the library's own ID
        esac
        echo "Unbundled dependency: $dependency" >&2
        exit 1
    done < <(printf '%s\n' "$dependencies" | sed -E '1d; s/^[[:space:]]+//; s/ \(compatibility version.*//')
done

# Local ad-hoc signature only. No identity, entitlements or network access.
codesign --force --sign - "$bundle"
codesign --verify --strict --deep "$bundle"
