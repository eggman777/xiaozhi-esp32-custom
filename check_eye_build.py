# -*- coding: utf-8 -*-
"""Syntax/type-check the new sources with the project's real compile flags.

idf.py cannot run here (no IDF python virtualenv), but the xtensa toolchain and
build/compile_commands.json are present, so a -fsyntax-only pass reproduces the
diagnostics the build would produce before codegen.

Arguments go through a GCC response file: the compile line carries quote-escaped
macros (-DBOARD_NAME=\\"...\\"), and re-quoting those for argv on Windows corrupts
them. The response file consumes the escaped form verbatim.
"""
import json
import os
import shlex
import subprocess
import sys

ROOT = os.path.dirname(os.path.abspath(__file__))
os.chdir(ROOT)

TARGETS = [
    ("main/display/lcd_display.cc", "main/display/lcd_display.cc"),
    ("main/display/eye_face.cc", "main/display/lcd_display.cc"),
    ("main/boards/waveshare/esp32-s3-touch-lcd-1.54/esp32-s3-touch-lcd-1.54.cc",
     "main/boards/waveshare/esp32-s3-touch-lcd-1.54/esp32-s3-touch-lcd-1.54.cc"),
]

DROP_WITH_VALUE = {"-o", "-MF", "-MT", "-MQ"}
DROP_ALONE = {"-c", "-MD", "-MMD", "-MP"}

db = json.load(open("build/compile_commands.json", encoding="utf-8"))
entries = [(e["file"].replace("\\", "/").lower(), e.get("command") or " ".join(e["arguments"]))
           for e in db]


def find(ref):
    ref = ref.replace("\\", "/").lower()
    for path, cmd in entries:
        if path.endswith(ref):
            return cmd
    return None


failures = 0
for src, ref in TARGETS:
    cmdline = find(ref)
    if cmdline is None:
        print("!! no compile entry for", ref)
        failures += 1
        continue

    tokens = shlex.split(cmdline, posix=False)
    exe = tokens[0]
    if not os.path.exists(exe):
        alt = os.path.join(os.path.dirname(exe), "xtensa-esp-elf-c++.exe")
        if os.path.exists(alt):
            exe = alt

    keep = []
    i = 1
    while i < len(tokens):
        t = tokens[i]
        if t in DROP_WITH_VALUE:
            i += 2
            continue
        if t in DROP_ALONE or t.startswith("-MD") or t.startswith("-MMD"):
            i += 1
            continue
        if t.replace("\\", "/").endswith(src.replace("\\", "/")):
            i += 1
            continue
        # bare backslashes in paths would be eaten by the response-file parser
        if "\\" in t and '\\"' not in t:
            t = t.replace("\\", "/")
        keep.append(t)
        i += 1

    rsp = os.path.join(ROOT, "build", "syntax_check.rsp")
    with open(rsp, "w", encoding="utf-8") as f:
        f.write("\n".join(keep) + "\n-fsyntax-only\n" + src + "\n")

    print("\n=== %s ===" % src)
    p = subprocess.run([exe, "@" + rsp.replace("\\", "/")],
                       capture_output=True, text=True, errors="replace")
    txt = (p.stdout or "") + (p.stderr or "")
    lines = [l for l in txt.splitlines() if " warning:" in l or "error:" in l]
    for l in lines[:40]:
        print(l.replace(ROOT + os.sep, "").replace(ROOT + "/", ""))
    print("exit %d | diagnostics %d" % (p.returncode, len(lines)))
    if p.returncode != 0 and not lines:
        print(txt[-1200:])
    failures += 1 if p.returncode != 0 else 0

sys.exit(1 if failures else 0)
