#!/usr/bin/env bash
# Tests the extension in a real editor, with a profile of its own: AXON_EDITOR, or the first of
# grok-build, cursor and code that there is. With `sway` no window is seen.
set -euo pipefail
cd "$(dirname "$0")/.."
editor=${AXON_EDITOR:-$(command -v grok-build cursor code | head -1)}
tmp=$(mktemp -d)
sway=
trap '[ -z "$sway" ] || kill "$sway"; rm -rf "$tmp"' EXIT

cp -r test/files "$tmp/files"
mkdir -p "$tmp/profile/User" "$tmp/run"
chmod 700 "$tmp/run"
cat >"$tmp/profile/User/settings.json" <<END
{ "axon.path": "$(realpath ../../build/xo)", "telemetry.telemetryLevel": "off",
  "security.workspace.trust.enabled": false, "update.mode": "none",
  "workbench.secondarySideBar.defaultVisibility": "hidden", "chat.disableAIFeatures": true }
END
export AXON_TEST_LOG=$tmp/log
: >"$AXON_TEST_LOG"
screen=()
if command -v sway >/dev/null; then
    # A Wayland socket has a short path, so this one has its own folder.
    printf 'output HEADLESS-1 resolution 1400x900\ndefault_border none\n' >"$tmp/sway"
    export XDG_RUNTIME_DIR=$tmp/run
    unset WAYLAND_DISPLAY DISPLAY SWAYSOCK HYPRLAND_INSTANCE_SIGNATURE
    WLR_BACKENDS=headless WLR_LIBINPUT_NO_DEVICES=1 WLR_RENDERER=pixman \
        sway -c "$tmp/sway" >"$tmp/sway.log" 2>&1 &
    sway=$!
    for _ in $(seq 100); do
        WAYLAND_DISPLAY=$(cd "$tmp/run" && ls -d wayland-? 2>/dev/null | head -1) && [ -n "$WAYLAND_DISPLAY" ] && break
        sleep 0.05
    done
    export WAYLAND_DISPLAY
    screen=(--ozone-platform=wayland --disable-gpu)
fi
if [ -n "${AXON_TEST_PICTURE:-}" ]; then
    export AXON_TEST_WAIT=8
    (until grep -q wrong "$AXON_TEST_LOG"; do sleep 0.2; done; sleep 5; grim "$AXON_TEST_PICTURE") &
fi
status=0
timeout 180 "$editor" --wait --new-window "${screen[@]}" --user-data-dir="$tmp/profile" \
    --extensions-dir="$tmp/extensions" --disable-extensions --skip-welcome --skip-release-notes \
    --disable-workspace-trust --extensionDevelopmentPath="$PWD" \
    --extensionTestsPath="$PWD/test/index.js" "$tmp/files" >"$tmp/out" 2>&1 || status=$?
cat "$AXON_TEST_LOG"
if [ "$status" -ne 0 ] || ! grep -q ok "$AXON_TEST_LOG" || grep -q FAIL "$AXON_TEST_LOG"; then
    tail -20 "$tmp/out"
    echo "the extension's tests failed ($status)"
    exit 1
fi
echo "the extension's tests passed in $editor"
