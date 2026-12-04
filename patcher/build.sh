#!/usr/bin/env bash
set -euo pipefail
if [ "$#" -ne 6 ]; then
    echo 'Usage: build.sh JAVA_HOME SDK_DIR APKEDITOR.jar PATCHER.jks KEY_ALIAS OUTPUT.apk' >&2
    exit 1
fi
jdk=$1/bin
sdk=$2
apkeditor=$3
keystore=$4
alias=$5
output=$6
here=$(cd "$(dirname "$0")" && pwd)
tools=$sdk/build-tools/35.0.0
platform=$sdk/platforms/android-35/android.jar
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir "$work/classes" "$work/dex"
"$jdk/javac" --release 11 -classpath "$platform:$apkeditor:$tools/lib/apksigner.jar" \
    -d "$work/classes" "$here/"*.java
"$jdk/jar" cf "$work/patcher.jar" -C "$work/classes" .
"$jdk/java" -Xmx2g -cp "$tools/lib/d8.jar" com.android.tools.r8.D8 --min-api 30 \
    --lib "$platform" --output "$work/dex" "$work/patcher.jar" "$apkeditor" "$tools/lib/apksigner.jar"
app_resources=()
if [ -d "$here/res" ]; then
    "$tools/aapt2" compile --dir "$here/res" -o "$work/resources.zip"
    app_resources+=("$work/resources.zip")
fi
"$tools/aapt2" link -I "$platform" --manifest "$here/AndroidManifest.xml" \
    -o "$work/unsigned.apk" "${app_resources[@]}"
(
    cd "$work/dex"
    zip -q -j "$work/unsigned.apk" ./*.dex
)
"$tools/zipalign" -P 16 -f 4 "$work/unsigned.apk" "$work/aligned.apk"
export JAVA_HOME=$1
"$tools/apksigner" sign --ks "$keystore" --ks-key-alias "$alias" \
    --v2-signing-enabled true --v3-signing-enabled true --v4-signing-enabled false \
    --out "$output" "$work/aligned.apk"
"$tools/apksigner" verify "$output"
