#!/bin/sh
# Builds QEMU with the ranchu board for Windows, from Git Bash or MSYS2.
#   windows/build-engine.sh <work folder without spaces>
# Shares its sources with android/build-engine.sh, which must have run in the same work folder, and needs llvm-mingw
# (see docs/windows.md) in android/src. Result: engine/lightemu/lightemu-engine.exe and the .dll files it needs.
set -e
H=$(cd "$(dirname "$0")" && pwd); A=$H/../android O=$H/../engine/lightemu
PY=${PY:-C:/Python315/python.exe}
MINGW=${MINGW:-$(cygpath -m "$(ls -d "$A"/src/llvm-mingw-*-x86_64 | tail -1)")}
W=$(cd "$1" && pwd); WW=$(cygpath -m "$W"); cd "$W"
QEMU=qemu-11.2.0 GLIB=glib-2.86.5 PCRE=pcre2-10.45 FFI=libffi-3.4.8 SLIRP=libslirp-v4.9.1
[ -f unpacked ] || { echo "run android/build-engine.sh $1 first: it unpacks the sources"; exit 1; }
# No spaces in the compiler's path: the build tools do not all quote it.
[ -d mingw ] || cp -r "$MINGW" mingw
B=$WW/mingw/bin T=x86_64-w64-mingw32 P=$W/out-win PW=$WW/out-win
export CC=$B/$T-clang.exe CXX=$B/$T-clang++.exe AR=$B/llvm-ar.exe RANLIB=$B/llvm-ranlib.exe NM=$B/llvm-nm.exe STRIP=$B/llvm-strip.exe
export MSYS2_ARG_CONV_EXCL='--prefix'
export PATH="$W/bin:$PATH" PYTHONPATH=$WW/py
mkdir -p $P/lib/pkgconfig $P/include
# Keeps the work folder's path out of the program.
MAP="'-ffile-prefix-map=$WW/=','-ffile-prefix-map=$(cygpath -w "$W" | sed 's/\\/\\\\/g')\\\\='"
sh "$A/qemu/apply.sh" $QEMU
cp "$A"/support/* "$H"/engine/*.h . 2>/dev/null || true

run() { n=$1; shift; "$@" > "log-win-$n.txt" 2>&1 || { echo "$n failed, see $W/log-win-$n.txt"; exit 1; }; }
setup() { d=$1; s=$2; shift 2; rm -rf "./$d"; mkdir -p "$d"
  [ "$s" = $QEMU ] && printf 'all:\nSRC_PATH=%s\nTARGET_DIRS=arm-softmmu\nSUBDIRS=\nPYTHON=%s\nMKVENV_ENSUREGROUP=true\nGENISOIMAGE=\nMESON=meson\nNINJA=%s/bin/ninja.exe\nEXESUF=.exe\n' $WW/$QEMU $PY $WW > $d/config-host.mak
  $PY meson.py setup $d $s --cross-file cross-win.txt --prefix=/usr --libdir=lib --default-library=static --buildtype=release "$@"; }
pc() { printf 'Name: %s\nDescription: %s\nVersion: %s\nRequires: %s\nLibs: -L%s/lib %s\nCflags: -I%s/include %s\n' $1 $1 $2 "$3" $PW "$4" $PW "$5" > $P/lib/pkgconfig/$1.pc; }

cat > cross-win.txt <<X
[binaries]
c = '$CC'
cpp = '$CXX'
ar = '$AR'
ranlib = '$RANLIB'
strip = '$STRIP'
nm = '$NM'
windres = '$B/$T-windres.exe'
pkg-config = ['$PY','$WW/pc.py','$P/lib/pkgconfig']
[built-in options]
c_args = ['-I$PW/include','-march=x86-64-v2',$MAP]
cpp_args = ['-I$PW/include','-march=x86-64-v2']
c_link_args = ['-L$PW/lib','-static']
cpp_link_args = ['-L$PW/lib','-static']
[properties]
needs_exe_wrapper = false
[host_machine]
system = 'windows'
cpu_family = 'x86_64'
cpu = 'x86_64'
endian = 'little'
X
if [ ! -f $P/libraries ]; then
  mkdir -p ffi-win pcre-win
  [ -f $P/lib/libffi.a ] ||
  (cd ffi-win && ../$FFI/configure --host=$T --prefix=$PW --disable-shared --disable-docs --disable-multi-os-directory CFLAGS=-O2 && make -j12 && make install) > log-win-ffi.txt 2>&1 || { echo "libffi failed"; exit 1; }
  [ -f $P/lib/libpcre2-8.a ] || (cd pcre-win && ../$PCRE/configure --host=$T --prefix=$PW --disable-shared --enable-unicode CFLAGS=-O2 && make -j12 libpcre2-8.la && make install-libLTLIBRARIES install-nodist_includeHEADERS install-pkgconfigDATA install-includeHEADERS) > log-win-pcre.txt 2>&1 || { echo "pcre2 failed"; exit 1; }
  for f in fdt/*.c; do $CC -O2 -Ifdt -c $f -o $P/$(basename $f .c).o; done
  $AR rcs $P/lib/libfdt.a $P/*.o; rm -f $P/*.o; cp fdt/fdt.h fdt/libfdt.h fdt/libfdt_env.h $P/include/
  rm -rf zlib-win; cp -r "$H/zlib" zlib-win
  for f in zlib-win/*.c; do $CC -O2 -Izlib-win -c $f -o $P/$(basename $f .c).o; done
  $AR rcs $P/lib/libz.a $P/*.o; rm -f $P/*.o; cp zlib-win/zlib.h zlib-win/zconf.h $P/include/
  $CC -O2 -c intl.c -o $P/intl.o; $AR rcs $P/lib/libintl.a $P/intl.o; cp libintl.h $P/include/
  pc zlib 1.3.1 '' -lz ''; pc intl 1 '' -lintl ''
  [ -f $P/lib/libgthread-2.0.a ] || { run glib-setup setup glib-win $GLIB -Dtests=false -Dintrospection=disabled -Dnls=disabled -Dman-pages=disabled -Dglib_debug=disabled
  run glib ninja -C glib-win glib/libglib-2.0.a gobject/libgobject-2.0.a gmodule/libgmodule-2.0.a gthread/libgthread-2.0.a
  cp glib-win/g*/libg*-2.0.a $P/lib/; }
  G=$P/include/glib-2.0; mkdir -p $G
  for d in $GLIB glib-win; do (cd $d && find glib gobject gmodule -name '*.h' ! -name config.h | tar cf - -T -) | tar xf - -C $G; done
  cp $GLIB/glib/glib.h $GLIB/glib/glib-unix.h $GLIB/glib/glib-object.h $GLIB/gmodule/gmodule.h $G/glib/glibconfig.h $G/
  I="-I$PW/include/glib-2.0 -DGLIB_STATIC_COMPILATION -DGOBJECT_STATIC_COMPILATION -DPCRE2_STATIC"
  pc glib-2.0 2.86.5 libpcre2-8 '-lglib-2.0 -lintl -lws2_32 -lole32 -lwinmm -lshlwapi -luuid -lshell32 -luser32 -ladvapi32 -lruntimeobject -lm' "$I"
  pc gobject-2.0 2.86.5 'glib-2.0 libffi' -lgobject-2.0 ''
  pc gthread-2.0 2.86.5 glib-2.0 -lgthread-2.0 ''
  for m in '' -export -no-export; do pc gmodule$m-2.0 2.86.5 glib-2.0 -lgmodule-2.0 ''; done
  # Our glib has its own iconv inside.
  sed -i "/dependency('iconv'/d" $SLIRP/meson.build
  run slirp-setup setup slirp-win $SLIRP
  run slirp ninja -C slirp-win libslirp.a
  cp slirp-win/libslirp.a $P/lib/; mkdir -p $P/include/slirp
  cp $SLIRP/src/libslirp.h $(find slirp-win -name libslirp-version.h) $P/include/slirp/
  pc slirp 4.9.1 glib-2.0 '-lslirp -lws2_32 -liphlpapi' "-I$PW/include/slirp -DLIBSLIRP_STATIC"
  touch $P/libraries
fi
# The renderer. ANGLE, which it draws with, comes from the Android SDK's emulator.
ANGLE=${ANGLE:-C:/Android/sdk/emulator/lib64/gles_angle}
KHR=${NDK:-C:/Android/sdk/ndk/29.0.14206865}/toolchains/llvm/prebuilt/windows-x86_64/sysroot/usr/include
for d in EGL GLES GLES2 GLES3 KHR; do [ -d $P/include/$d ] || cp -r "$KHR/$d" $P/include/; done
for l in EGL GLESv2; do [ -f $P/lib/lib$l.a ] || { $B/gendef.exe - "$ANGLE/lib$l.dll" > lib$l.def; $B/llvm-dlltool.exe -m i386:x86-64 -d lib$l.def -D lib$l.dll -l $P/lib/lib$l.a; }; done
rm -rf gl-win; mkdir -p gl-win/OpenglRender
cp -r "$A"/gl/. gl-win/
E=emugl/host/libs
cp $E/GLESv1_dec/GLESv1Decoder.* $E/GLESv1_dec/gles1_types.h $E/GLESv2_dec/GLESv2Decoder.* $E/GLESv2_dec/gles2_types.h \
  $E/renderControl_dec/renderControl_types.h emugl/shared/OpenglCodecCommon/glUtils.* emugl/shared/OpenglCodecCommon/ErrorLog.h \
  emugl/shared/OpenglCodecCommon/gl_base_types.h emugl/shared/OpenglCodecCommon/ProtocolUtils.h \
  emugl/shared/OpenglCodecCommon/GLDecoderContextData.h gl-win/
cp emugl/host/include/OpenglRender/IOStream.h gl-win/OpenglRender/
pids=
for f in render GLESv1Decoder GLESv2Decoder glUtils gen/gles1_dec gen/gles2_dec gen/renderControl_dec \
         gen/gles1_server_context gen/gles2_server_context gen/renderControl_server_context; do
  w=-w; [ $f = render ] && w=-Wall
  $CXX -std=c++17 -O2 -march=x86-64-v2 $GLFLAGS $w -Igl-win/shims -Igl-win -Igl-win/gen -I$PW/include -c gl-win/$f.cpp -o gl-win/$(basename $f).o & pids="$pids $!"
done
for p in $pids; do wait $p || { echo "the renderer failed"; exit 1; }; done
rm -f $P/lib/liblightemu-gl.a; $AR rcs $P/lib/liblightemu-gl.a gl-win/*.o

grep -q ^bindir $P/lib/pkgconfig/glib-2.0.pc || sed -i "1i bindir=$PW/bin" $P/lib/pkgconfig/glib-2.0.pc # QEMU looks there for a debugger's helper
mkdir -p $P/bin
[ -f qemu-win/build.ninja ] || run qemu-setup setup qemu-win $QEMU -Dauto_features=disabled -Dtcg=enabled -Dfdt=system -Dslirp=enabled -Ddefault_devices=false -Dtools=disabled -Dguest_agent=disabled -Ddocs=disabled -Dwerror=false -Dqom_cast_debug=false -Db_lto=true -Db_lto_mode=thin -Dwrap_mode=nodownload
run qemu ninja -C qemu-win qemu-system-arm.exe
mkdir -p "$O"
$STRIP qemu-win/qemu-system-arm.exe -o "$(cygpath -m "$O")/lightemu-engine.exe"
cp "$ANGLE"/libEGL.dll "$ANGLE"/libGLESv2.dll "$O/" # d3dcompiler_47.dll, which they need, is part of Windows
ls -l "$O"
