#!/usr/bin/env bash
# Builds everything a GitHub release needs into dist/. Tag the commit first: the firmware takes its
# version from git. The app is signed with the key described in ~/.config/r2-walkingpad/keystore.properties
# (storeFile, storePassword, keyAlias, keyPassword). Updates need the same key, so keep a backup of it.
set -euo pipefail
cd "$(dirname "$0")/.."

version=$(git describe --tags --exact-match)
[ -z "$(git status --porcelain)" ] || { echo "commit your changes first" >&2; exit 1; }
rm -rf dist && mkdir -p dist/licenses

./gradlew -q testDebugUnitTest assembleRelease & app=$!
cd firmware
uv run pio test -e native & tests=$!
# From scratch: an incremental build keeps the version it was first built with.
uv run pio run -t fullclean
uv run pio run
uv run pio run -d second-chip -t fullclean
uv run pio run -d second-chip
for f in .pio/build/knob second-chip/.pio/build/second-chip; do
    grep -qaF "$version" $f/firmware.bin || { echo "$f has the wrong version" >&2; exit 1; }
done
wait $tests
wait $app
cp ../app/build/outputs/apk/release/app-release.apk "../dist/walkingpad-android-$version.apk"
esptool() { uv run pio pkg exec -p tool-esptoolpy -- esptool.py "$@"; }
b=.pio/build/knob
esptool --chip esp32s3 merge_bin -o "../dist/walkingpad-knob-$version.bin" \
    0x0 $b/bootloader.bin 0x8000 $b/partitions.bin 0x9000 $b/ota_data_initial.bin 0x10000 $b/firmware.bin
b=second-chip/.pio/build/second-chip
esptool --chip esp32 merge_bin -o "../dist/walkingpad-knob-second-chip-$version.bin" \
    0x1000 $b/bootloader.bin 0x8000 $b/partitions.bin 0x10000 $b/firmware.bin

# The licenses of what is built into the files above.
l=../dist/licenses
cp ../LICENSE $l/r2-walkingpad.txt
cp ../licenses/* $l/
cp components/ui/fonts/LICENSE-Lato.txt $l/
cp ~/.platformio/packages/framework-espidf/LICENSE $l/esp-idf.txt
cp managed_components/lvgl__lvgl/LICENCE.txt $l/lvgl.txt
cp managed_components/lvgl__lvgl/COPYRIGHTS.md $l/lvgl-copyrights.md
for c in managed_components/espressif__*; do cp "$c/license.txt" "$l/$(basename "$c").txt"; done
cd ../dist
python3 -m zipfile -c "licenses-$version.zip" licenses
rm -r licenses
sha256sum ./*"$version"* > SHA256SUMS
ls -l
