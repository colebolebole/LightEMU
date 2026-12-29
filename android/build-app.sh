#!/bin/sh
# Builds the Android app from Git Bash or MSYS2 on Windows, with the SDK's own tools instead of Gradle.
#   android/build-app.sh <work folder> [arm64|x86_64] [debug|test]
# "test" is a debug build that installs as an app of its own, org.lightemu.test, with its own T399.
# Needs android/out/<abi> from build-engine.sh and build-gl.sh, and for arm64 Rust's aarch64-linux-android target.
# Result: android/out/LightEMU-<abi>[-debug].apk, signed with android/app/key.jks, which is made if there is none.
# Keep that key: Android updates an app only if the new version has the same.
set -e
H=$(cd "$(dirname "$0")" && pwd); P=$(cygpath -m "$H"); mkdir -p "$1"; W=$(cygpath -m "$(cd "$1" && pwd)")/app
ABI=${2:-arm64}; D=
[ -n "$3" ] && D=-$3
N=; [ "$3" = test ] && N="--rename-manifest-package org.lightemu.test"
SDK=${SDK:-C:/Android/sdk} JDK=${JDK:-C:/Android/jdk21} NDK=${NDK:-C:/Android/sdk/ndk/29.0.14206865}
T=$SDK/build-tools/36.0.0 J=$SDK/platforms/android-34/android.jar; BIN=$NDK/toolchains/llvm/prebuilt/windows-x86_64/bin
export JAVA_HOME=$JDK MSYS2_ARG_CONV_EXCL='*'
case $ABI in arm64) CPU=aarch64 DIR=arm64-v8a;; x86_64) CPU=x86_64 DIR=x86_64;; *) echo "unknown ABI $ABI"; exit 1;; esac
rm -rf "$W"; mkdir -p "$W/gen" "$W/classes" "$W/dex" "$W/apk/lib/$DIR"
cd "$W"
$T/aapt2.exe compile --dir "$P/app/res" -o res.zip
# The test app stays in front of a locked screen, so that it can be measured without anyone there.
sed "${N:+s/<activity /&android:showWhenLocked=\"true\" android:turnScreenOn=\"true\" /}" "$P/app/AndroidManifest.xml" > AndroidManifest.xml
mkdir assets; [ ! -f "$P/../dist/LightEMU/THIRD-PARTY.txt" ] || cp "$P/../dist/LightEMU/THIRD-PARTY.txt" "$P/../LICENSE" assets/
(cd "$H/.." && ${CARGO:-cargo} run -q --release --offline -p lightemu-core --example update "$W/assets/ramdisk")
$T/aapt2.exe link ${D:+--debug-mode} $N -A assets -I $J --manifest AndroidManifest.xml --java gen -o base.apk res.zip
# This tool wants exactly this spelling on Windows.
(cd "$H/app/java" && $T/aidl.exe -p$SDK/platforms/android-34/framework.aidl '-I.\' -o"$W/gen" '.\org\lightemu\IEngine.aidl')
$JDK/bin/javac.exe -nowarn --release 11 -cp $J -d classes $(cd gen && find . -name '*.java' | sed 's#^\./#gen/#') "$P"/app/java/org/lightemu/*.java
$JDK/bin/jar.exe cf classes.jar -C classes .
$JDK/bin/java.exe -cp $T/lib/d8.jar com.android.tools.r8.D8 --release --min-api 29 --lib $J --output dex classes.jar
cp dex/classes.dex apk/
for l in liblightemu-qemu.so liblightemu-gl.so; do cp "$H/out/$ABI/$l" apk/lib/$DIR/; done
if [ $ABI = arm64 ]; then
  (cd "$H/.." && ${CARGO:-cargo} build -q --release --offline -p lightemu-importer --target $CPU-linux-android)
  $BIN/clang.exe --target=$CPU-linux-android29 -O2 -s -shared -fPIC -Wl,--no-undefined -Wl,--gc-sections -Wl,-soname,libimporter.so -Wl,-z,max-page-size=16384 \
    "$P/importer/importer.c" "$P/../target/$CPU-linux-android/release/libimporter.a" -o apk/lib/$DIR/libimporter.so -lm
fi
cp base.apk all.apk
(cd apk && $JDK/bin/jar.exe uf0M ../all.apk classes.dex lib)
$T/zipalign.exe -P 16 -f 4 all.apk aligned.apk
[ -f "$H/app/key.jks" ] || $JDK/bin/keytool.exe -genkeypair -keystore "$P/app/key.jks" -storepass lightemu -keypass lightemu -alias lightemu \
  -keyalg RSA -keysize 3072 -validity 12000 -dname CN=LightEMU 2>/dev/null
$JDK/bin/java.exe -jar $T/lib/apksigner.jar sign --ks "$P/app/key.jks" --ks-pass pass:lightemu --out "$P/out/LightEMU-$ABI$D.apk" aligned.apk
rm -f "$P/out/LightEMU-$ABI$D.apk.idsig"
echo "android/out/LightEMU-$ABI$D.apk: built"
