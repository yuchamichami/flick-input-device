#!/bin/sh
# Build an on-demand menu bar application without installing it.
set -eu
cd "$(dirname "$0")"
app="${FLICK_APP_PATH:-Flick Input.app}"
macos="$app/Contents/MacOS"
mkdir -p "$macos" "$app/Contents/Resources"
mkdir -p "$app/Contents/Resources/Fonts"
rm -f "$app/Contents/Resources/Fonts/ZenMaruGothic-Regular.ttf" "$app/Contents/Resources/Fonts/ZenMaruGothic-OFL.txt"
cp "${FLICK_FONT:-../../vendor/NotoSansJP-Regular.otf}" ../../vendor/NotoSansJP-OFL.txt "$app/Contents/Resources/Fonts/"
clang -O2 -std=gnu17 -Wall -Wextra -Werror -fobjc-arc live_app.m flick_memo.m editor_context.m editor_raster.m candidate_hid.c \
    -framework Cocoa -framework ApplicationServices -framework Carbon -framework CoreText \
    -framework IOKit -o "$macos/FlickInput"
cp Info.plist "$app/Contents/Info.plist"
# Use a consistent development identity for local upgrades when supplied.
codesign --force --timestamp=none --sign "${FLICK_SIGN_IDENTITY:--}" "$app"
"$macos/FlickInput" --self-test
