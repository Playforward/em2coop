#!/usr/bin/env bash
# Installs (or removes) em2coop on Linux / Steam Deck, the way PlayForward does:
# checks the game is the supported build, keeps the game's binkw32.dll as
# binkw32_real.dll, copies the proxy and em2coop.ini in, and patches
# InputMappings.xml and packfiles/UIhud.pak, checking each one's SHA-256
# before and after. The stock copies are kept in em2coop_originals/.
#
#   ./install.sh [game folder]               install / update
#   ./install.sh --uninstall [game folder]   put every game file back
#
# Without a folder it looks for "Disney Epic Mickey 2" in your Steam
# libraries. Run it from the extracted ZIP, not from inside the game folder. Needs python3 (SteamOS has it).
set -euo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
backup_dir=em2coop_originals
mode=install
game=""

die() { echo "error: $*" >&2; exit 1; }
usage() { sed -n '2,13p' "$0" | sed 's/^# \{0,1\}//'; exit "${1:-0}"; }

for arg in "$@"; do
    case "$arg" in
        -u|--uninstall) mode=uninstall ;;
        -h|--help) usage ;;
        -*) usage 1 ;;
        *) game="$arg" ;;
    esac
done

command -v python3 > /dev/null || die "python3 is required"
manifest="$here/playforward-mod.json"
[[ -f "$manifest" ]] || die "playforward-mod.json is missing next to this script"

find_game() {
    local root lib
    for root in "$HOME/.local/share/Steam" "$HOME/.steam/steam" "$HOME/.steam/root" \
                "$HOME/.var/app/com.valvesoftware.Steam/.local/share/Steam"; do
        [[ -d "$root/steamapps" ]] || continue
        {
            echo "$root"
            grep -oP '"path"\s+"\K[^"]+' "$root/steamapps/libraryfolders.vdf" 2> /dev/null || true
        } | while IFS= read -r lib; do
            [[ -f "$lib/steamapps/common/Disney Epic Mickey 2/DEM2.exe" ]] &&
                echo "$lib/steamapps/common/Disney Epic Mickey 2"
        done
    done | head -n 1
}

if [[ -z "$game" ]]; then
    game="$(find_game)"
    [[ -n "$game" ]] || die "could not find the game; pass its folder: $0 \"/path/to/Disney Epic Mickey 2\""
fi
game="$(cd "$game" && pwd)"
[[ -f "$game/DEM2.exe" ]] || die "$game has no DEM2.exe"
[[ "$game" != "$here" ]] || die "extract the ZIP to its own folder, not into the game folder"
echo "game folder: $game"

sha() { [[ -f "$1" ]] && sha256sum "$1" | cut -d' ' -f1 || echo none; }

# R <file> <sha256> | K <file> <as> | P <file> <delta> <from_sha256> <to_sha256>
mapfile -t lines < <(python3 -I - "$manifest" <<'PY'
import json, sys
m = json.load(open(sys.argv[1]))
for r in m.get("requires", []):
    print("R", r["file"], r["sha256"], sep="\t")
for k in m.get("keep_originals", []):
    print("K", k["file"], k["as"], sep="\t")
for p in m.get("patch_files", []):
    print("P", p["file"], p["delta"], p["from_sha256"], p["to_sha256"], sep="\t")
PY
)

declare -A kept_as=()
for line in "${lines[@]}"; do
    IFS=$'\t' read -r kind a b _ <<< "$line"
    [[ "$kind" == K ]] && kept_as["$a"]="$b"
done

# A required original is either still in place or already kept under its new name.
original_of() {   # <file> -> path holding the game's own copy
    local f="$1"
    if [[ -n "${kept_as[$f]:-}" && -f "$game/${kept_as[$f]}" ]]; then
        echo "$game/${kept_as[$f]}"
    else
        echo "$game/$f"
    fi
}

uninstall() {
    local kind a b c d from_sha
    for line in "${lines[@]}"; do
        IFS=$'\t' read -r kind a b c d <<< "$line"
        [[ "$kind" == P ]] || continue
        local target="$game/$a" saved="$game/$backup_dir/$(basename "$a")"
        if [[ "$(sha "$target")" == "$c" ]]; then
            echo "  $a: already the game's own"
        elif [[ "$(sha "$saved")" == "$c" ]]; then
            cp -f "$saved" "$target"
            echo "  $a: restored"
        else
            echo "  $a: no stock copy to restore; use Steam's 'Verify integrity of game files'" >&2
        fi
    done
    for file in "${!kept_as[@]}"; do
        if [[ -f "$game/${kept_as[$file]}" ]]; then
            mv -f "$game/${kept_as[$file]}" "$game/$file"
            echo "  $file: restored"
        fi
    done
    rm -f "$game/em2coop.ini"
    rm -rf "${game:?}/$backup_dir"
    echo "em2coop removed."
}

install() {
    local kind a b c d failed=0
    # Check everything before writing anything.
    for line in "${lines[@]}"; do
        IFS=$'\t' read -r kind a b c d <<< "$line"
        case "$kind" in
            R)
                local have; have="$(sha "$(original_of "$a")")"
                if [[ "$have" != "$b" ]]; then
                    echo "  $a is not the supported Steam build ($have)" >&2
                    failed=1
                fi ;;
            P)
                local cur saved
                cur="$(sha "$game/$a")"
                saved="$(sha "$game/$backup_dir/$(basename "$a")")"
                if [[ "$cur" != "$c" && "$cur" != "$d" && "$saved" != "$c" ]]; then
                    echo "  $a has been changed by something else; verify the game files in Steam first" >&2
                    failed=1
                fi
                [[ -f "$here/$b" ]] || { echo "  $b is missing" >&2; failed=1; } ;;
        esac
    done
    [[ "$failed" == 0 ]] || die "nothing was changed"

    for file in "${!kept_as[@]}"; do
        if [[ ! -f "$game/${kept_as[$file]}" ]]; then
            cp -f "$game/$file" "$game/${kept_as[$file]}"
            echo "  kept the game's $file as ${kept_as[$file]}"
        fi
    done
    cp -f "$here/binkw32.dll" "$game/binkw32.dll"
    echo "  binkw32.dll: em2coop proxy installed"
    if [[ -f "$game/em2coop.ini" ]]; then
        echo "  em2coop.ini: kept your settings"
    else
        cp "$here/em2coop.ini" "$game/em2coop.ini"
        echo "  em2coop.ini: defaults installed"
    fi

    mkdir -p "$game/$backup_dir"
    for line in "${lines[@]}"; do
        IFS=$'\t' read -r kind a b c d <<< "$line"
        [[ "$kind" == P ]] || continue
        local target="$game/$a" saved="$game/$backup_dir/$(basename "$a")"
        if [[ "$(sha "$saved")" != "$c" ]]; then
            if [[ "$(sha "$target")" == "$c" ]]; then
                cp -f "$target" "$saved"
            else
                # Patched by an earlier install that kept no stock copy.
                echo "  $a: already patched"
                continue
            fi
        fi
        local tmp="$target.em2coop-tmp"
        python3 -I "$here/tools/apply_vcdiff.py" "$saved" "$here/$b" "$tmp" > /dev/null
        if [[ "$(sha "$tmp")" != "$d" ]]; then
            rm -f "$tmp"
            die "$a: patched file has the wrong SHA-256"
        fi
        mv -f "$tmp" "$target"
        echo "  $a: patched"
    done
    echo "em2coop installed. Player 2: press Start on the second controller once Oswald is in the level."
}

"$mode"
