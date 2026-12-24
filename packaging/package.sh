#!/usr/bin/env bash
# Packs the built plug-ins with their licences into dist/ShizukuTune-<version>-<platform>.zip.
# Usage: packaging/package.sh <build directory> <platform name>
set -euo pipefail
cd "$(dirname "$0")/.."
build="$1"
version=$(sed -nE 's/^project\(ShizukuTune VERSION ([0-9.]+).*/\1/p' CMakeLists.txt)
name="ShizukuTune-$version-$2"
stage="dist/$name"
rm -rf "$stage" "$stage.zip"
mkdir -p "$stage/licences"
release="$build/ShizukuTune_artefacts/Release"

if [ "$(uname)" = Darwin ]; then
    ditto "$release/AU/Shizuku Tune.component" "$stage/Shizuku Tune.component"
    ditto "$release/VST3/Shizuku Tune.vst3" "$stage/Shizuku Tune.vst3"
    # The build leaves the bundles unsigned / changed after signing: seal them (ad hoc, not notarised).
    for bundle in "$stage/Shizuku Tune.component" "$stage/Shizuku Tune.vst3"; do
        codesign --force --sign - "$bundle"
        codesign --verify --strict "$bundle"
    done
else
    cp -R "$release/VST3/Shizuku Tune.vst3" "$stage/"
fi

cp packaging/INSTALL.txt "$stage/"
cp LICENSE "$stage/LICENSE.txt"
cp external/JUCE/LICENSE.md "$stage/licences/JUCE.md"
cp external/ARA_SDK/ARA_API/LICENSE.txt "$stage/licences/ARA_API.txt"
cp external/ARA_SDK/ARA_Library/LICENSE.txt "$stage/licences/ARA_Library.txt"

if [ "$(uname)" = Darwin ]; then
    ditto -c -k --norsrc --keepParent "$stage" "$stage.zip"
else
    (cd dist && 7z a -tzip "$name.zip" "$name" > /dev/null)
fi
rm -rf "$stage"
echo "$stage.zip"
