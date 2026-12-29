#!/bin/bash
# Relocate desktop libraries before signing the app.
set -euo pipefail
bundle=$1
executable=$2
sdl=$3
jpeg=$4
sdl3=${5:-}
frameworks="$bundle/Contents/Frameworks"
mkdir -p "$frameworks"

# sdl2-compat opens SDL 3 during library initialization, before main.
# A dlopen target need not appear in the output of otool -L. Native SDL 2
# needs no extra runtime, even on a system where both are installed.
sdl3_id=
set -- "$sdl" "$jpeg"
if LC_ALL=C grep -aEq 'libSDL3[.]|SDL3[.]framework' "$sdl"; then
    if [[ ! -f "$sdl3" || "$sdl3" != *.dylib ]]; then
        echo "SDL 2 requires the SDL 3 runtime. Set LAB_SDL3_LIBRARY to its dylib." >&2
        exit 1
    fi
    set -- "$sdl3" "$@"
fi

for source in "$@"; do
    case "$source" in
        *.a) continue ;;
    esac
    id=$(otool -D "$source" | sed -n '2p')
    test -n "$id"
    name=${id##*/}
    if [[ "$source" == "$sdl3" ]]; then
        if [[ ! "$name" =~ ^libSDL3([.][0-9]+)*[.]dylib$ ]]; then
            echo "Expected an SDL 3 install name, got $name" >&2
            exit 1
        fi
        sdl3_id=$id
    fi
    library="$frameworks/$name"
    cp -L "$source" "$library"
    chmod u+w "$library"
    install_name_tool -id "@rpath/$name" "$library"
    if [[ "$source" == "$sdl" && -n "$sdl3_id" ]]; then
        # Also handle builds with an explicit SDL 3 load command.
        install_name_tool -change "$sdl3_id" "@loader_path/${sdl3_id##*/}" "$library"
    fi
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
            /System/Library/*|/usr/lib/*) continue ;;
            "@executable_path/../Frameworks/${dependency##*/}")
                [[ -f "$frameworks/${dependency##*/}" ]] && continue ;;
            "@loader_path/${sdl3_id##*/}")
                [[ "$binary" != "$executable" && -f "$frameworks/${dependency##*/}" ]] && continue ;;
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
