#!/bin/bash
# Package the Android PAL smoke application. Invoke with --device to run it on
# the selected adb device. Native libraries must match the selected Android ABI.
set -eu
root=$(cd "$(dirname "$0")/.." && pwd)
: "${ANDROID_NDK_HOME:?Set ANDROID_NDK_HOME to the Android NDK}"
: "${ANDROID_HOME:?Set ANDROID_HOME to the Android SDK}"
: "${SWIFT_ANDROID_RUNTIME:?Set SWIFT_ANDROID_RUNTIME to the Swift Android target shared runtime directory}"
: "${TKP_ANDROID_LIBRARY:?Set TKP_ANDROID_LIBRARY to the CMake libTunkiPlatform.so}"
abi=${ANDROID_ABI:-arm64-v8a}
case "$abi" in arm64-v8a) triple=aarch64-linux-android ;; x86_64) triple=x86_64-linux-android ;; *) exit 2 ;; esac
build_tools=${ANDROID_BUILD_TOOLS:-$ANDROID_HOME/build-tools/36.0.0}
android_jar=${ANDROID_JAR:-$ANDROID_HOME/platforms/android-35/android.jar}
java_home=${JAVA_HOME:?Set JAVA_HOME to the JDK}
ndk_bins=("$ANDROID_NDK_HOME"/toolchains/llvm/prebuilt/*/bin)
ndk_bin=${ndk_bins[0]}
work=${TKP_ANDROID_SMOKE_DIR:-$root/.build/android-smoke-$abi}
rm -rf "$work/classes" "$work/dex" "$work/staging"
mkdir -p "$work/classes" "$work/dex" "$work/staging/lib/$abi"
find "$root/Android/Host/src/main/java" "$root/Android/Tests/java" -name '*.java' > "$work/sources.txt"
# javac's argument file uses quotes for paths that contain spaces.
sed 's/.*/"&"/' "$work/sources.txt" > "$work/sources-quoted.txt"
"$java_home/bin/javac" -source 8 -target 8 -classpath "$android_jar" -d "$work/classes" @"$work/sources-quoted.txt"
# What needs nothing of Android is tested here.
"$java_home/bin/java" -cp "$work/classes" org.tunki.platform.ServiceRecordTests
"$java_home/bin/java" -cp "$work/classes" org.tunki.platform.PreparedWritesTests
"$java_home/bin/jar" cf "$work/classes.jar" -C "$work/classes" .
"$build_tools/d8" --min-api 31 --lib "$android_jar" --output "$work/dex" "$work/classes.jar"
"$ndk_bin/${triple}31-clang" -shared -fPIC -Wall -Wextra -I"$root/include" \
    "$root/Android/Tests/smoke.c" "$TKP_ANDROID_LIBRARY" -llog -o "$work/staging/lib/$abi/libmain.so"
cp "$TKP_ANDROID_LIBRARY" "$work/staging/lib/$abi/libTunkiPlatform.so"
cp "$SWIFT_ANDROID_RUNTIME/"*.so "$work/staging/lib/$abi/"
cp "$ndk_bin/../sysroot/usr/lib/$triple/libc++_shared.so" "$work/staging/lib/$abi/"
cp "$work/dex/classes.dex" "$work/staging/classes.dex"
# The test activity can start on a locked test device. Production hosts do not
# use these attributes.
sed -e 's/android:name="org.tunki.platform.PALActivity"/android:name="org.tunki.platform.SmokeActivity" android:showWhenLocked="true" android:turnScreenOn="true"/' \
    -e 's|</application>|<provider android:name="org.tunki.platform.SmokeDocuments" android:authorities="org.tunki.platform.smoke.documents" android:exported="true" android:grantUriPermissions="true" android:permission="android.permission.MANAGE_DOCUMENTS"><intent-filter><action android:name="android.content.action.DOCUMENTS_PROVIDER" /></intent-filter></provider></application>|'  \
    "$root/Android/Host/src/main/AndroidManifest.xml" > "$work/AndroidManifest.xml"
"$build_tools/aapt2" link --manifest "$work/AndroidManifest.xml" \
    --rename-manifest-package org.tunki.platform.smoke --min-sdk-version 31 --target-sdk-version 35 \
    -I "$android_jar" -o "$work/unsigned.apk"
(cd "$work/staging" && zip -q -0 -r "$work/unsigned.apk" classes.dex lib)
"$build_tools/zipalign" -P 16 -f 4 "$work/unsigned.apk" "$work/aligned.apk"
if [ ! -f "$work/debug.keystore" ]; then
    "$java_home/bin/keytool" -genkeypair -keystore "$work/debug.keystore" -storepass android -keypass android \
        -alias androiddebugkey -dname CN=AndroidDebug -keyalg RSA -validity 3650 >/dev/null 2>&1
fi
"$build_tools/apksigner" sign --ks "$work/debug.keystore" --ks-pass pass:android --out "$work/smoke.apk" "$work/aligned.apk"
if "$ndk_bin/llvm-readelf" -d "$TKP_ANDROID_LIBRARY" | grep -qi 'NEEDED.*SDL'; then
    echo "Android PAL imports SDL" >&2; exit 1
fi
if unzip -l "$work/smoke.apk" | grep -qi 'libSDL'; then
    echo "Android package contains SDL" >&2; exit 1
fi
echo "$work/smoke.apk"
if [ "${1:-}" = --device ]; then
    adb install --no-incremental -r "$work/smoke.apk"
    since=$(adb shell 'date "+%m-%d %H:%M:%S.000"' | tr -d '\r')
    adb shell am start -W -n org.tunki.platform.smoke/org.tunki.platform.SmokeActivity
    for attempt in $(seq 1 90); do
        result=$(adb logcat -d -T "$since" -s TKPSmoke)
        if printf '%s\n' "$result" | grep -q 'TKPSmoke: FAIL'; then printf '%s\n' "$result"; exit 1; fi
        if printf '%s\n' "$result" | grep -q 'TKPSmoke: PASS'; then printf '%s\n' "$result"; exit 0; fi
        sleep 1
    done
    echo "Timed out waiting for the Android PAL smoke result" >&2
    exit 1
fi
