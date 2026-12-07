#!/usr/bin/env python3
"""Inventory of a VltEd/NFSMS mod (Track Expansion and the like) before anything is converted.

    python3 -I tools/nfsms_inventory.py <mod folder or .zip> [--json report.json]
    python3 -I tools/nfsms_inventory.py --self-test

Extract .7z/.rar first (7z x mod.7z -omod). Reads only; never runs a script. Reports, per .nfsms script and in total:
operations and how CarConverter.applyScript would treat each (applied / skipped / ignored), classes, nodes created
(copy_node destinations) and their parents, fields written, add_field/resize_field (unsupported: they change the
database's layout), unknown operations and malformed lines; and the mod's other files by folder and extension, so
that races, minimaps and textures can be counted against what the Xbox build holds (GLOBAL/GAMEPLAY.BIN).
"""
import argparse
import collections
import io
import json
import pathlib
import re
import sys
import zipfile

FIELD = re.compile(r"^(\w+)(?:\[(\d+)\])?$")
# what CarConverter.applyScript does with each operation today
APPLIED = {"copy_node", "update_field"}
SKIPPED = {"add_field", "resize_field"}
IGNORED_CLASSES = {"emitterdata", "emittergroup"}
KNOWN = APPLIED | SKIPPED | {"delete_node", "rename_node", "move_node", "change_vault", "add_node", "delete_field",
                             "version", "resolve"}


def analyse_script(text, name, out):
    s = out.setdefault("scripts", {}).setdefault(name, collections.Counter())
    for number, raw in enumerate(text.splitlines(), 1):
        line = raw.strip()
        if not line or line.startswith(("#", "//", ";")):
            continue
        w = line.split()
        op = w[0].lower()
        cls = w[1] if len(w) > 1 else ""
        s["lines"] += 1
        out["ops"][op] += 1
        out["classes"][cls] += 1
        if op not in KNOWN:
            out["unknown"][op] += 1
            s["unknown"] += 1
            continue
        if cls in IGNORED_CLASSES:
            out["treatment"]["ignored (emitter class)"] += 1
            continue
        if op == "copy_node":
            if len(w) < 5:
                out["malformed"].append(f"{name}:{number}")
                continue
            out["treatment"]["applied: copy_node"] += 1
            out["created"][cls] += 1
            out["parents"][f"{cls}/{w[3]}"] += 1
        elif op == "update_field":
            if len(w) < 5 or not FIELD.match(w[3]):
                out["malformed"].append(f"{name}:{number}")
                continue
            m = FIELD.match(w[3])
            out["treatment"]["applied: update_field"] += 1
            out["fields"][f"{cls}.{m.group(1)}"] += 1
            if m.group(2) is not None:
                out["indexed"][f"{cls}.{m.group(1)}"] = max(out["indexed"].get(f"{cls}.{m.group(1)}", 0), int(m.group(2)))
        elif op in SKIPPED:
            out["treatment"][f"skipped: {op}"] += 1
            out["layout_changes"][f"{op} {cls}.{w[3] if len(w) > 3 else '?'}"] += 1
        else:
            out["treatment"][f"not handled: {op}"] += 1


def walk(source):
    p = pathlib.Path(source)
    if p.is_dir():
        for f in sorted(p.rglob("*")):
            if f.is_file():
                yield f.relative_to(p).as_posix(), (lambda f=f: f.read_bytes()), f.stat().st_size
    elif zipfile.is_zipfile(p):
        z = zipfile.ZipFile(p)
        for i in z.infolist():
            if not i.is_dir():
                yield i.filename, (lambda i=i: z.read(i)), i.file_size
    else:
        raise SystemExit(f"{source}: give a folder or a .zip (extract .7z/.rar with 7z x first)")


def inventory(source):
    out = {k: collections.Counter() for k in ("ops", "classes", "treatment", "created", "parents", "fields",
                                              "layout_changes", "unknown", "extensions", "folders")}
    out.update(indexed={}, malformed=[], scripts={}, files=0, bytes=0)
    for name, read, size in walk(source):
        out["files"] += 1
        out["bytes"] += size
        ext = pathlib.PurePosixPath(name).suffix.lower() or "(none)"
        out["extensions"][ext] += 1
        parts = pathlib.PurePosixPath(name).parts
        out["folders"]["/".join(parts[:3]) if len(parts) > 1 else "."] += 1
        if ext == ".nfsms":
            data = read()
            text = data.decode("utf-8") if not data.startswith(b"\xff\xfe") else data.decode("utf-16")
            analyse_script(text, name, out)
    return out


def summary(out, top=25):
    lines = [f"files {out['files']} ({out['bytes'] / 1e6:.1f} MB), scripts {len(out['scripts'])}"]
    for key in ("treatment", "ops", "unknown", "layout_changes", "created", "classes", "extensions", "folders"):
        if out[key]:
            lines.append(f"{key}:")
            lines += [f"  {v:7d}  {k}" for k, v in out[key].most_common(top)]
    if out["malformed"]:
        lines.append(f"malformed lines: {len(out['malformed'])} (first: {', '.join(out['malformed'][:10])})")
    return "\n".join(lines)


def self_test():
    import tempfile
    script = ("copy_node gameplay race_template root race_new_1\n"
              "update_field gameplay race_new_1 EventID 99\n"
              "update_field gameplay race_new_1 Opponents[3] RIVAL\n"
              "add_field gameplay race_new_1 NewThing 4\n"
              "resize_field gameplay race_new_1 Opponents 8\n"
              "update_field emitterdata smoke Pos X 1\n"
              "frobnicate x y\n"
              "copy_node gameplay short\n")
    with tempfile.TemporaryDirectory() as d:
        root = pathlib.Path(d)
        (root / "Scripts").mkdir()
        (root / "Scripts" / "a.nfsms").write_text(script)
        (root / "TRACKS").mkdir()
        (root / "TRACKS" / "map.bin").write_bytes(b"\0" * 10)
        o = inventory(d)
        buf = io.BytesIO()
        with zipfile.ZipFile(buf, "w") as z:
            z.writestr("Scripts/a.nfsms", script)
        zp = root / "m.zip"
        zp.write_bytes(buf.getvalue())
        oz = inventory(zp)
    assert o["treatment"]["applied: copy_node"] == 1 and o["treatment"]["applied: update_field"] == 2, o["treatment"]
    assert o["treatment"]["skipped: add_field"] == 1 and o["treatment"]["skipped: resize_field"] == 1
    assert o["treatment"]["ignored (emitter class)"] == 1 and o["unknown"]["frobnicate"] == 1
    assert o["malformed"] == ["Scripts/a.nfsms:8"] and o["indexed"]["gameplay.Opponents"] == 3
    assert o["created"]["gameplay"] == 1 and o["extensions"][".bin"] == 1 and oz["ops"] == o["ops"]
    print("nfsms_inventory self-test passed")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("source", nargs="?")
    ap.add_argument("--json")
    ap.add_argument("--self-test", action="store_true")
    a = ap.parse_args()
    if a.self_test:
        return self_test()
    if not a.source:
        ap.error("source required")
    out = inventory(a.source)
    print(summary(out))
    if a.json:
        with open(a.json, "w", encoding="utf-8") as f:
            json.dump(out, f, indent=1, default=dict)


if __name__ == "__main__":
    sys.exit(main())
