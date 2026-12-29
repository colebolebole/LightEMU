#!/bin/sh
# Makes the files of a release in dist/, from Git Bash.
#   release/build.sh <work folder of build-engine.sh>
# The engines must be built: windows/build-engine.sh, android/build-engine.sh and android/build-gl.sh.
set -e
cd "$(dirname "$0")/.."; W=$(cd "$1" && pwd); PY=${PY:-C:/Python315/python.exe}
V=$(sed -n 's/^version = "\(.*\)"/\1/p' Cargo.toml | head -1); N=LightEMU-$V
# Keeps this PC's folders, and so its user's name, out of the programs.
C=$(cygpath -w "${CARGO_HOME:-$USERPROFILE/.cargo}") R=$(cygpath -w "$(rustc --print sysroot)")
# crt-static: a fresh Windows has no VCRUNTIME140.dll.
export RUSTFLAGS="--remap-path-prefix=$C=cargo --remap-path-prefix=$R=rust"
rm -rf dist; mkdir -p "dist/LightEMU/engine" dist/LightEMU/firmware
$PY release/licenses.py "$(cygpath -m "$W")" "${SDK:-C:/Android/sdk}/emulator/NOTICE.txt" dist/LightEMU/THIRD-PARTY.txt
RUSTFLAGS="$RUSTFLAGS -C target-feature=+crt-static" cargo build --release --offline
cp target/release/lightemu.exe LICENSE dist/LightEMU/
cp release/START.txt "dist/LightEMU/READ ME FIRST.txt"
cp -r engine/lightemu dist/LightEMU/engine/
echo "Put Samsung's firmware package (.zip or .tar.md5) here." > dist/LightEMU/firmware/README.txt
sh android/build-app.sh "$W" arm64
cp android/out/LightEMU-arm64.apk dist/$N-android.apk
(cd dist && $PY -c "import shutil; shutil.make_archive('$N-windows','zip','.','LightEMU')")
# The GPL and LGPL ask for the sources of what they cover. Our own part of the engine is in the repository.
mkdir dist/s; for f in qemu-11.2.0.tar.xz glib-2.86.5.tar.xz libslirp-v4.9.1.tar.gz libffi-3.4.8.tar.gz pcre2-10.45.tar.bz2 android-emugl.tar.gz; do cp android/dl/$f dist/s/; done
tar cf dist/$N-engine-sources.tar -C dist/s .; rm -r dist/s
# Nobody's folders may be in there.
U=$(basename "$(cygpath -u "$USERPROFILE")")
if grep -rlai "users.$U" dist/LightEMU "$W/app/apk"; then echo "these name a folder of this PC"; exit 1; fi
(cd dist && sha256sum $N-* > SHA256SUMS.txt; cat SHA256SUMS.txt)
