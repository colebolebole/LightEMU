#!/bin/sh
# Builds QEMU with the ranchu board for Android on Windows, from Git Bash or MSYS2.
#   android/build-engine.sh <work folder without spaces> [arm64|x86_64 ...]
# android/qemu/engine.profdata tells the compiler which parts of QEMU are used most (docs/android.md, "Profile").
# PROFILE=make builds a QEMU that measures this, in build folders of its own; PROFILE=none does without.
# Sources are taken from android/dl (see docs/android.md). Results go to android/out/<abi>/.
set -e
H=$(cd "$(dirname "$0")" && pwd)
NDK=${NDK:-C:/Android/sdk/ndk/29.0.14206865}
PY=${PY:-C:/Python315/python.exe}
API=29 # the first with fast thread-local variables, which QEMU uses all the time
PROFILE=${PROFILE:-use}
mkdir -p "$1"; W=$(cd "$1" && pwd); shift
case "$W" in *' '*) echo "QEMU cannot be built in a folder with spaces"; exit 1;; esac
WW=$(cygpath -m "$W")
BIN=$NDK/toolchains/llvm/prebuilt/windows-x86_64/bin
QEMU=qemu-11.2.0 GLIB=glib-2.86.5 PCRE=pcre2-10.45 FFI=libffi-3.4.8 SLIRP=libslirp-v4.9.1
export MSYS2_ARG_CONV_EXCL='--prefix'
cd "$W"

unpack() {
  # Windows without developer mode cannot make the few symlinks these hold; none is needed.
  for f in $GLIB.tar.xz $PCRE.tar.bz2 $FFI.tar.gz $SLIRP.tar.gz; do tar xf "$H/dl/$f" 2>/dev/null || true; done
  tar xf "$H/dl/$QEMU.tar.xz" --exclude='*/roms/*' --exclude='*/tests/tcg/*' 2>/dev/null || true
  mkdir -p fdt py bin
  tar xf "$H/dl/$QEMU.tar.xz" -C fdt --strip-components=5 --wildcards '*/roms/vbootrom/lib/libfdt/*'
  cp $GLIB/LICENSES/LGPL-2.1-or-later.txt $GLIB/COPYING
  # QEMU does not use gio, and its build files do not suit this setup.
  sed -i -E "/^subdir\('(gio|girepository|fuzzing|docs\/reference)'\)/d" $GLIB/meson.build
  $PY -m zipfile -e "$(cygpath -m "$H")"/dl/meson-1.13.1-py3-none-any.whl py
  $PY -m zipfile -e "$(cygpath -m "$H")"/dl/ninja-1.13.2-py3-none-win_amd64.whl ninja
  cp ninja/ninja-1.13.2.data/scripts/ninja.exe bin/
  cp -r "$(cygpath -u "$($PY -c 'import pip,os;print(os.path.dirname(pip.__file__))' | tr -d '\r')")/_vendor/packaging" py/
  cp "$H"/support/* .
  sh "$H/qemu/apply.sh" $QEMU
  cp "$H/qemu/android-compat.h" .
  touch unpacked
}
[ -f unpacked ] || unpack
sh "$H/qemu/apply.sh" $QEMU
V= OPT= GEN=
case $PROFILE in
make) V=-profile; GEN=-fprofile-generate; OPT="'-fprofile-generate','-fprofile-update=atomic',";;
use) if [ -f "$H/qemu/engine.profdata" ]; then
    # Its name changes with its contents, so that everything is built again then.
    N=$(md5sum < "$H/qemu/engine.profdata" | cut -c1-8); V=-$N; cp "$H/qemu/engine.profdata" $N.profdata
    # Functions that differ between processors are built as if there were no profile.
    OPT="'-fprofile-use=$WW/$N.profdata','-Wno-profile-instr-out-of-date','-Wno-profile-instr-unprofiled','-Wno-backend-plugin',"
  fi;;
esac
[ -f $SLIRP/patched ] || { (cd $SLIRP && GIT_CEILING_DIRECTORIES="$W" git apply "$H/support/slirp.patch"); touch $SLIRP/patched; }
cp "$H/qemu/exports.txt" "$H/qemu/launcher.c" .
export PATH="$W/bin:$PATH" PYTHONPATH=$WW/py

run() { n=$1; shift; "$@" > "log-$A-$n.txt" 2>&1 || { echo "$A: $n failed, see $W/log-$A-$n.txt"; exit 1; }; }
setup() { d=$1; s=$2; c=$3; shift 3; rm -rf "./$d"; mkdir -p "$d"
  [ "$s" = $QEMU ] && printf 'all:\nSRC_PATH=%s\nTARGET_DIRS=arm-softmmu\nSUBDIRS=\nPYTHON=%s\nMKVENV_ENSUREGROUP=true\nGENISOIMAGE=\nMESON=meson\nNINJA=%s/bin/ninja.exe\nEXESUF=\n' $WW/$QEMU $PY $WW > $d/config-host.mak
  $PY meson.py setup $d $s --cross-file $c --prefix=/usr --libdir=lib --default-library=static --buildtype=release "$@"; }
pc() { printf 'Name: %s\nDescription: %s\nVersion: %s\nRequires: %s\nLibs: -L%s/lib %s\nCflags: -I%s/include %s\n' $1 $1 $2 "$3" $PW "$4" $PW "$5" > $P/lib/pkgconfig/$1.pc; }

for A in ${@:-arm64 x86_64}; do (
  case $A in arm64) CPU=aarch64;; x86_64) CPU=x86_64;; *) echo "unknown CPU $A"; exit 1;; esac
  T=$CPU-linux-android P=$W/out-$A PW=$WW/out-$A
  mkdir -p $P/lib/pkgconfig $P/include
  export CC="$BIN/clang.exe --target=$T$API" CXX="$BIN/clang++.exe --target=$T$API"
  export AR=$BIN/llvm-ar.exe RANLIB=$BIN/llvm-ranlib.exe NM=$BIN/llvm-nm.exe STRIP=$BIN/llvm-strip.exe
  if [ ! -f $P/libraries ]; then
    mkdir -p ffi-$A pcre-$A
    (cd ffi-$A && ../$FFI/configure --host=$T --prefix=$PW --disable-shared --disable-docs --disable-multi-os-directory CFLAGS='-O2 -fPIC' && make -j6 && make install) > log-$A-ffi.txt 2>&1 || { echo "$A: libffi failed"; exit 1; }
    (cd pcre-$A && ../$PCRE/configure --host=$T --prefix=$PW --disable-shared --enable-unicode CFLAGS='-O2 -fPIC' && make -j6 && make install) > log-$A-pcre.txt 2>&1 || { echo "$A: pcre2 failed"; exit 1; }
    for f in fdt/*.c; do $CC -O2 -fPIC -Ifdt -c $f -o $P/$(basename $f .c).o; done
    $AR rcs $P/lib/libfdt.a $P/*.o; rm -f "$P"/fdt*.o; cp fdt/fdt.h fdt/libfdt.h fdt/libfdt_env.h $P/include/
    $CC -O2 -fPIC -c intl.c -o $P/intl.o; $AR rcs $P/lib/libintl.a $P/intl.o; cp libintl.h $P/include/
    for l in rt util pthread; do $AR rcs $P/lib/lib$l.a; done # part of Android's C library
    pc zlib 1.2.13 '' -lz ''; pc intl 1 '' -lintl ''
    for q in '' q; do
      [ -z "$q" ] && os=android extra= || { os=linux; extra="'-include','$WW/android-compat.h','-fzero-call-used-regs=skip','-ftrivial-auto-var-init=uninitialized',"; }
      cat > cross$q-$A.txt <<X
[binaries]
c = ['$BIN/clang.exe','--target=$T$API']
cpp = ['$BIN/clang++.exe','--target=$T$API']
ar = '$AR'
ranlib = '$RANLIB'
strip = '$STRIP'
nm = '$NM'
pkg-config = ['$PY','$WW/pc.py','$P/lib/pkgconfig']
[built-in options]
c_args = [$extra'-fPIC','-I$PW/include','-ffile-prefix-map=$WW/=']
cpp_args = ['-fPIC','-I$PW/include']
c_link_args = ['-L$PW/lib']
cpp_link_args = ['-L$PW/lib']
[properties]
needs_exe_wrapper = true
[host_machine]
system = '$os'
cpu_family = '$CPU'
cpu = '$CPU'
endian = 'little'
X
    done
    run glib-setup setup glib-$A $GLIB cross-$A.txt -Dtests=false -Dintrospection=disabled -Dnls=disabled -Dselinux=disabled -Dlibmount=disabled -Dman-pages=disabled -Dglib_debug=disabled -Dxattr=false
    run glib ninja -C glib-$A glib/libglib-2.0.a gobject/libgobject-2.0.a gmodule/libgmodule-2.0.a gthread/libgthread-2.0.a
    cp glib-$A/g*/libg*-2.0.a $P/lib/
    G=$P/include/glib-2.0; mkdir -p $G
    for d in $GLIB glib-$A; do (cd $d && find glib gobject gmodule -name '*.h' ! -name config.h | tar cf - -T -) | tar xf - -C $G; done
    cp $GLIB/glib/glib.h $GLIB/glib/glib-unix.h $GLIB/glib/glib-object.h $GLIB/gmodule/gmodule.h $G/glib/glibconfig.h $G/
    I="-I$PW/include/glib-2.0 -DGLIB_STATIC_COMPILATION -DGOBJECT_STATIC_COMPILATION -DPCRE2_STATIC"
    pc glib-2.0 2.86.5 libpcre2-8 '-lglib-2.0 -lintl -lm -llog' "$I"; pc gobject-2.0 2.86.5 'glib-2.0 libffi' -lgobject-2.0 ''
    pc gthread-2.0 2.86.5 glib-2.0 -lgthread-2.0 ''
    for m in '' -export -no-export; do pc gmodule$m-2.0 2.86.5 glib-2.0 '-lgmodule-2.0 -ldl' ''; done
    run slirp-setup setup slirp-$A $SLIRP cross-$A.txt
    run slirp ninja -C slirp-$A libslirp.a
    cp slirp-$A/libslirp.a $P/lib/; mkdir -p $P/include/slirp
    cp $SLIRP/src/libslirp.h $(find slirp-$A -name libslirp-version.h) $P/include/slirp/
    pc slirp 4.9.1 glib-2.0 -lslirp "-I$PW/include/slirp"
    touch $P/libraries
  fi
  # Again, for changes to our patch.
  run slirp ninja -C slirp-$A libslirp.a; cmp -s slirp-$A/libslirp.a $P/lib/libslirp.a || cp slirp-$A/libslirp.a $P/lib/
  sed "s|^c_args = \[|&$OPT|; s|^c_link_args = \[|&${GEN:+'$GEN',}|" crossq-$A.txt > crossq-$A$V.txt
  Q=qemu-$A$V
  [ -f $Q/build.ninja ] || run qemu-setup setup $Q $QEMU crossq-$A$V.txt -Dauto_features=disabled -Dtcg=enabled -Dfdt=system -Dslirp=enabled -Ddefault_devices=false -Dtools=disabled -Dguest_agent=disabled -Ddocs=disabled -Dwerror=false -Dqom_cast_debug=false -Db_pie=false -Db_lto=true -Db_lto_mode=thin -Dwrap_mode=nodownload
  run qemu-refresh ninja -C $Q build.ninja
  # Meson writes an empty -rpath here, which would swallow the option after it.
  sed -i -E 's/"?-Wl,-rpath,"? / /g' $Q/build.ninja
  run qemu ninja -d keeprsp -C $Q qemu-system-arm
  # The app loads QEMU as a library, so link the same objects again as one. qemu-system-arm only starts that from a shell.
  (cd $Q && sed -E 's/"?-(no-)?pie"?( |$)/ /g; s/"?-o"? "?qemu-system-arm"?//' qemu-system-arm.rsp > lib.rsp &&
    $CC @lib.rsp -shared -o liblightemu-qemu.so -Wl,-soname,liblightemu-qemu.so -Wl,--version-script,"$WW/exports.txt" -Wl,-z,max-page-size=16384 -Wl,--no-undefined -llog $GEN) > log-$A-lib.txt 2>&1 || { echo "$A: linking failed, see $W/log-$A-lib.txt"; exit 1; }
  $CC -O2 -s launcher.c -o $Q/launcher -Wl,-rpath,'$ORIGIN' -Wl,-z,max-page-size=16384
  mkdir -p "$H/out/$A${GEN:+-profile}"; $STRIP $Q/liblightemu-qemu.so -o $P/liblightemu-qemu.so; cp $P/liblightemu-qemu.so "$H/out/$A${GEN:+-profile}/"; cp $Q/launcher "$H/out/$A${GEN:+-profile}/qemu-system-arm"
  echo "$A: built"
) || exit 1; done
