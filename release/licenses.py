"""Collects the licences of everything built into LightEMU into one text file.
   licenses.py <work folder of build-engine.sh> <NOTICE.txt of the SDK's emulator, for ANGLE> <result>"""
import json, os, subprocess, sys
work, notice, result = sys.argv[1:4]
root = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
read = lambda p: open(p, encoding="utf8", errors="replace").read().strip()
parts = []
def part(name, licence, where, text=""): parts.append((name, licence, where, text))

w = lambda *p: read(os.path.join(work, *p))
part("QEMU 11.2.0", "GPL-2.0 as a whole; parts under other licences", "https://www.qemu.org",
     w("qemu-11.2.0", "LICENSE") + "\n\n" + w("qemu-11.2.0", "COPYING") + "\n\n" + w("qemu-11.2.0", "COPYING.LIB"))
part("GLib 2.86.5", "LGPL-2.1-or-later", "https://gitlab.gnome.org/GNOME/glib", w("glib-2.86.5", "COPYING"))
part("libslirp 4.9.1", "BSD-3-Clause", "https://gitlab.freedesktop.org/slirp/libslirp", w("libslirp-v4.9.1", "COPYRIGHT"))
part("libffi 3.4.8", "MIT", "https://github.com/libffi/libffi", w("libffi-3.4.8", "LICENSE"))
part("PCRE2 10.45", "BSD-3-Clause", "https://github.com/PCRE2Project/pcre2", w("pcre2-10.45", "LICENCE.md"))
part("libfdt", "GPL-2.0-or-later OR BSD-2-Clause", "https://git.kernel.org/pub/scm/utils/dtc/dtc.git")
part("zlib 1.3.1", "Zlib", "https://zlib.net", read(os.path.join(root, "windows/zlib/LICENSE")))
part("Android emulator's OpenGL ES decoders (android-emugl)", "Apache-2.0", "https://android.googlesource.com/platform/external/qemu")
part("mingw-w64 runtime (Windows)", "see text", "https://www.mingw-w64.org",
     w("mingw", "x86_64-w64-mingw32", "share", "mingw32", "COPYING.MinGW-w64-runtime.txt"))
part("LLVM compiler-rt, libc++, libunwind", "Apache-2.0 WITH LLVM-exception", "https://llvm.org", w("glib-2.86.5", "LICENSES", "LLVM-exception.txt"))
angle = read(notice)
i = angle.find("The ANGLE Project Authors")
assert i > 0, "no ANGLE licence in " + notice
part("ANGLE (Windows: libEGL.dll, libGLESv2.dll)", "BSD-3-Clause", "https://chromium.googlesource.com/angle/angle",
     "Copyright 2018 " + angle[i:angle.index("POSSIBILITY OF SUCH DAMAGE.", i) + 27])
part("Apache License 2.0, for all parts that name it", "Apache-2.0", "https://www.apache.org/licenses/LICENSE-2.0", w("glib-2.86.5", "LICENSES", "Apache-2.0.txt"))

crates = {}
for target in ("x86_64-pc-windows-msvc", "aarch64-linux-android"):
    m = json.loads(subprocess.run(["cargo", "metadata", "--offline", "--format-version", "1", "--filter-platform", target],
                                  cwd=root, stdout=subprocess.PIPE, check=True).stdout)
    used = {n["id"] for n in m["resolve"]["nodes"]}
    for p in m["packages"]:
        if p["id"] in used and p["source"]: crates[p["name"], p["version"]] = p
seen = {}
for (name, version), p in sorted(crates.items()):
    folder, text = os.path.dirname(p["manifest_path"]), []
    for f in sorted(os.listdir(folder)):
        path = os.path.join(folder, f)
        if f.upper().startswith(("LICEN", "COPYING", "UNLICENSE", "NOTICE")) and os.path.isfile(path):
            t = read(path)
            if "Version 2.0, January 2004" in t and len(t) > 9000: continue  # it is above, once
            if t in seen: text.append(f"({f}: the same text as for {seen[t]})")
            else: seen[t] = f"{name} {version}"; text.append(t)
    if name == "epaint_default_fonts":
        for f in sorted(os.listdir(os.path.join(folder, "fonts"))):
            if f.endswith(".txt"): text.append(f"{f}:\n" + read(os.path.join(folder, "fonts", f)))
    part(f"{name} {version} (Rust)", p["license"], p["repository"] or "https://crates.io/crates/" + name, "\n\n".join(text))

line = "=" * 100
with open(result, "w", encoding="utf8", newline="\n") as o:
    o.write("LightEMU's own code is under the MIT License, except files that name another licence (see README.md).\n"
            "These are the parts by others that are built into it.\n\n")
    for name, licence, where, text in parts:
        o.write(f"{line}\n{name}\nLicence: {licence}\n{where}\n{line}\n\n" + (text + "\n\n" if text else ""))
print(len(parts), "parts")
