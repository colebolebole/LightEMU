#!/bin/sh
# Builds the OpenGL ES renderer (android/gl) for Android.
#   android/build-gl.sh <work folder without spaces> [arm64|x86_64 ...]
# Needs android/dl/android-emugl.tar.gz (see docs/android.md). Results go to android/out/<abi>/liblightemu-gl.so.
set -e
H=$(cd "$(dirname "$0")" && pwd)
NDK=${NDK:-C:/Android/sdk/ndk/29.0.14206865}
BIN=$NDK/toolchains/llvm/prebuilt/windows-x86_64/bin
mkdir -p "$1"; cd "$1"; shift
[ -d emugl ] || { mkdir emugl; tar xzf "$H/dl/android-emugl.tar.gz" -C emugl; }
rm -rf ./gl; mkdir -p gl/OpenglRender
cp -r "$H"/gl/. gl/
E=emugl/host/libs
# Only what is needed: next to these lie old copies of the system's OpenGL headers.
cp $E/GLESv1_dec/GLESv1Decoder.* $E/GLESv1_dec/gles1_types.h $E/GLESv2_dec/GLESv2Decoder.* $E/GLESv2_dec/gles2_types.h \
  $E/renderControl_dec/renderControl_types.h emugl/shared/OpenglCodecCommon/glUtils.* emugl/shared/OpenglCodecCommon/ErrorLog.h \
  emugl/shared/OpenglCodecCommon/gl_base_types.h emugl/shared/OpenglCodecCommon/ProtocolUtils.h \
  emugl/shared/OpenglCodecCommon/GLDecoderContextData.h gl/
cp emugl/host/include/OpenglRender/IOStream.h gl/OpenglRender/
for A in ${@:-arm64 x86_64}; do (
  case $A in arm64) CPU=aarch64;; x86_64) CPU=x86_64;; *) echo "unknown CPU $A"; exit 1;; esac
  mkdir -p gl/$A "$H/out/$A"
  for f in render GLESv1Decoder GLESv2Decoder glUtils gen/gles1_dec gen/gles2_dec gen/renderControl_dec \
           gen/gles1_server_context gen/gles2_server_context gen/renderControl_server_context; do
    w=-w; [ $f = render ] && w=-Wall
    $BIN/clang++.exe --target=$CPU-linux-android28 -std=c++17 -O2 $GLFLAGS -fPIC -fvisibility=hidden $w \
      -Igl/shims -Igl -Igl/gen -c gl/$f.cpp -o gl/$A/$(basename $f).o & pids="$pids $!"
  done
  for p in $pids; do wait $p || exit 1; done
  $BIN/clang++.exe --target=$CPU-linux-android28 -shared -static-libstdc++ -Wl,--no-undefined -Wl,-soname,liblightemu-gl.so -Wl,-z,max-page-size=16384 -s \
    gl/$A/*.o -o gl/$A/liblightemu-gl.so -lEGL -lGLESv2 -lGLESv1_CM -llog
  cp gl/$A/liblightemu-gl.so "$H/out/$A/"
  echo "$A: built"
) || exit 1; done
