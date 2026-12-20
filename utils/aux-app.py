#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""AuxiliaryOS Application SDK CLI.

Subcommands:
  init      Scaffold a new third-party AuxiliaryOS application package
  validate  Validate a package directory or ZIP archive offline
  pack      Build a pkgd-compliant ZIP package (with optional ECDSA P-256 signing)
"""

import argparse
import json
import pathlib
import re
import subprocess
import sys
import xml.etree.ElementTree as ET
import zipfile


ID_RE = re.compile(r"^[a-zA-Z0-9][a-zA-Z0-9_.-]{0,126}$")


def cmd_init(args):
    app_id = args.app_id
    if not ID_RE.fullmatch(app_id):
        sys.exit(f"error: invalid package id: {app_id}")
    engine = args.engine
    ext = "js" if engine == "js" else "lua"
    out_dir = pathlib.Path(args.dir or app_id)
    out_dir.mkdir(parents=True, exist_ok=True)
    for sub in ("views", "styles", "scripts"):
        (out_dir / sub).mkdir(exist_ok=True)

    app_name = args.name or app_id.rsplit(".", 1)[-1].replace("-", " ").title()
    manifest = {
        "schema": 1,
        "id": app_id,
        "version": {"name": "1.0.0", "code": 1},
        "minimumFramework": 1,
        "label": {"default": app_name},
        "runtime": {"kind": "script", "engine": engine},
        "permissions": {
            "uses": [
                "aux.permission.notifications",
                "aux.permission.clipboard",
            ]
        },
        "activities": [
            {
                "id": f"{app_id}.Main",
                "exported": True,
                "entry": {
                    "view": "/views/main.xml",
                    "css": "/styles/main.css",
                    "script": f"/scripts/main.{ext}",
                },
                "filters": [
                    {
                        "actions": ["org.auxiliaryos.intent.action.MAIN"],
                        "categories": [
                            "org.auxiliaryos.intent.category.LAUNCHER"
                        ],
                    }
                ],
            }
        ],
        "services": [
            {
                "id": f"{app_id}.Sync",
                "exported": False,
                "entry": f"/scripts/service.{ext}",
                "activation": "explicit",
                "idleMs": 5000,
            }
        ],
        "receivers": [
            {
                "name": f"{app_id}.OnEvent",
                "exported": True,
                "entry": f"/scripts/receiver.{ext}",
                "priority": 10,
                "filters": [
                    {
                        "actions": [f"{app_id}.action.PING"],
                    }
                ],
            }
        ],
    }

    (out_dir / "manifest.json").write_text(
        json.dumps(manifest, indent=2) + "\n", encoding="utf-8"
    )

    xml_body = f"""<?xml version="1.0" encoding="utf-8"?>
<component>
  <view extends="lv_obj" name="root" width="100%" height="100%" flex_flow="column">
    <m3_app_bar name="bar" title="{app_name}"/>
    <m3_page name="page">
      <m3_card name="card" kind="outlined" width="100%" flex_flow="column">
        <m3_section title="Notes"/>
        <m3_text_field name="input" label="Note" placeholder="Type a note..." one_line="true"/>
        <m3_button name="add_btn" kind="filled" label="Add Note">
          <lv_event-call_function trigger="clicked" callback="on_add"/>
        </m3_button>
      </m3_card>
      <m3_section title="Saved Items"/>
      <m3_list name="items"/>
    </m3_page>
  </view>
</component>
"""
    (out_dir / "views" / "main.xml").write_text(xml_body, encoding="utf-8")
    (out_dir / "styles" / "main.css").write_text(
        "/* Optional package stylesheet */\n", encoding="utf-8"
    )

    if engine == "js":
        main_script = """// Main UI script (QuickJS-ng)
const input = sys.call('ui.find', 'input');
const items = sys.call('ui.find', 'items');
let count = 0;

const onAddSub = sys.call('ui.on', 'on_add', function () {
  const text = sys.call('ui.text', input);
  if (!text) {
    sys.call('ui.snackbar', 'Enter some text first', 2000);
    return;
  }
  count += 1;
  const row = sys.call('ui.create', items, 'lv_label', 'note_' + count);
  sys.call('ui.text', row, text);
  sys.call('ui.text', input, '');
  sys.call('storage.write', 'last.txt', text);
  sys.call('ui.snackbar', 'Saved note #' + count, 2000);
});
"""
        service_script = """// Headless background service
const info = sys.call('app.info');
sys.call('storage.write', 'service.last', info.id);
"""
        receiver_script = """// Headless broadcast receiver
const info = sys.call('app.info');
sys.call('storage.write', 'receiver.last', info.action || 'unknown');
"""
    else:
        main_script = """-- Main UI script (Lua 5.4)
local input = sys.call('ui.find', 'input')
local items = sys.call('ui.find', 'items')
local count = 0

sys.call('ui.on', 'on_add', function()
  local text = sys.call('ui.text', input)
  if text == '' then
    sys.call('ui.snackbar', 'Enter some text first', 2000)
    return
  end
  count = count + 1
  local row = sys.call('ui.create', items, 'lv_label', 'note_' .. count)
  sys.call('ui.text', row, text)
  sys.call('ui.text', input, '')
  sys.call('storage.write', 'last.txt', text)
  sys.call('ui.snackbar', 'Saved note #' .. count, 2000)
end)
"""
        service_script = """-- Headless background service
local info = sys.call('app.info')
sys.call('storage.write', 'service.last', info.id)
"""
        receiver_script = """-- Headless broadcast receiver
local info = sys.call('app.info')
sys.call('storage.write', 'receiver.last', info.action or 'unknown')
"""

    (out_dir / "scripts" / f"main.{ext}").write_text(
        main_script, encoding="utf-8"
    )
    (out_dir / "scripts" / f"service.{ext}").write_text(
        service_script, encoding="utf-8"
    )
    (out_dir / "scripts" / f"receiver.{ext}").write_text(
        receiver_script, encoding="utf-8"
    )
    print(f"Created AuxiliaryOS app project at {out_dir} (engine={engine})")


def validate_manifest_dict(manifest, has_file):
    errors = []
    if manifest.get("schema") != 1:
        errors.append(f"manifest schema must be 1, got {manifest.get('schema')!r}")
    app_id = manifest.get("id", "")
    if not isinstance(app_id, str) or not ID_RE.fullmatch(app_id):
        errors.append(f"invalid manifest id: {app_id!r}")
    rt = manifest.get("runtime", {})
    kind = rt.get("kind")
    engine = rt.get("engine", "")
    native_libs = rt.get("nativeLibs", [])
    if kind == "script":
        if engine not in ("lua", "js", "javascript"):
            errors.append(f"unsupported script runtime engine: {engine!r}")
        if not isinstance(native_libs, list):
            errors.append("runtime.nativeLibs must be an array")
        else:
            seen_bases = set()
            for lib in native_libs:
                if (
                    not isinstance(lib, str)
                    or not lib.startswith("/lib/")
                    or not lib.endswith(".so")
                    or not lib.isascii()
                ):
                    errors.append(f"invalid runtime.nativeLibs entry: {lib!r}")
                    continue
                base = lib.rsplit("/", 1)[-1]
                if base in seen_bases:
                    errors.append(f"duplicate nativeLib basename: {base!r}")
                seen_bases.add(base)
                if not has_file(lib.lstrip("/")):
                    errors.append(f"missing nativeLib file: {lib}")
    elif kind == "native":
        if engine:
            errors.append("native runtime must not set engine")
        if native_libs:
            errors.append("native runtime must not set nativeLibs")
    else:
        errors.append(f"invalid runtime.kind: {kind!r}")

    prefix = app_id + "."
    for act in manifest.get("activities", []):
        aid = act.get("id", "")
        if not aid.startswith(prefix):
            errors.append(f"activity id must start with {prefix!r}: {aid!r}")
        entry = act.get("entry", {})
        if not isinstance(entry, dict) or not entry.get("view"):
            errors.append(f"activity {aid!r} missing entry.view")
            continue
        for key in ("view", "css", "script"):
            path = entry.get(key)
            if path:
                if not path.startswith("/") or not path.isascii():
                    errors.append(f"invalid activity entry.{key}: {path!r}")
                elif not has_file(path.lstrip("/")):
                    errors.append(f"missing activity {key} file: {path}")
        win = act.get("window")
        if win is not None:
            allowed_win = {
                "minimumDp", "preferredDp", "resizable",
                "supportedTypes", "compatibility",
            }
            bad_keys = set(win.keys()) - allowed_win
            if bad_keys:
                errors.append(f"activity {aid!r} invalid window keys: {sorted(bad_keys)}")
        for flt in act.get("filters", []):
            bad_f = set(flt.keys()) - {"actions", "categories", "data"}
            if bad_f:
                errors.append(f"activity {aid!r} invalid filter keys: {sorted(bad_f)}")
            for d in flt.get("data", []):
                bad_d = set(d.keys()) - {"mime", "scheme", "host", "port", "pathPrefix"}
                if bad_d:
                    errors.append(f"activity {aid!r} invalid filter data keys: {sorted(bad_d)}")
    for svc in manifest.get("services", []):
        sid = svc.get("id", "")
        if not sid.startswith(prefix):
            errors.append(f"service id must start with {prefix!r}: {sid!r}")
        if svc.get("activation") not in ("bound", "explicit"):
            errors.append(f"service activation must be bound/explicit: {sid!r}")
        entry = svc.get("entry", "")
        if not entry or not has_file(entry.lstrip("/")):
            errors.append(f"missing service entry file: {entry!r}")
    for rcv in manifest.get("receivers", []):
        rname = rcv.get("name", "")
        if not rname.startswith(prefix):
            errors.append(f"receiver name must start with {prefix!r}: {rname!r}")
        entry = rcv.get("entry") or rcv.get("script") or ""
        if not entry or not has_file(entry.lstrip("/")):
            errors.append(f"missing receiver entry file: {entry!r}")
    return errors


def cmd_validate(args):
    target = pathlib.Path(args.target)
    errors = []
    if target.is_dir():
        mpath = target / "manifest.json"
        if not mpath.is_file():
            sys.exit("error: missing manifest.json")
        manifest = json.loads(mpath.read_text(encoding="utf-8"))
        errors.extend(
            validate_manifest_dict(manifest, lambda p: (target / p).is_file())
        )
        for p in sorted(target.rglob("*")):
            rel = p.relative_to(target).as_posix()
            if not rel.isascii():
                errors.append(f"non-ASCII entry name: {rel!r}")
            if p.suffix == ".xml":
                try:
                    ET.fromstring(p.read_text(encoding="utf-8"))
                except ET.ParseError as exc:
                    errors.append(f"XML parse error in {rel}: {exc}")
    elif target.is_file():
        with zipfile.ZipFile(target) as zf:
            names = set(zf.namelist())
            for info in zf.infolist():
                if info.create_system != 3:
                    errors.append(f"non-Unix ZIP entry: {info.filename}")
                if not info.filename.isascii():
                    errors.append(f"non-ASCII ZIP entry: {info.filename}")
            if "manifest.json" not in names:
                sys.exit("error: missing manifest.json in archive")
            manifest = json.loads(zf.read("manifest.json").decode("utf-8"))
            errors.extend(validate_manifest_dict(manifest, lambda p: p in names))
            for name in sorted(names):
                if name.endswith(".xml"):
                    try:
                        ET.fromstring(zf.read(name).decode("utf-8"))
                    except ET.ParseError as exc:
                        errors.append(f"XML parse error in {name}: {exc}")
    else:
        sys.exit(f"error: target not found: {target}")

    if errors:
        for err in errors:
            print(f"FAIL: {err}", file=sys.stderr)
        sys.exit(1)
    print(f"OK: {target} passed validation ({manifest['id']})")


def cmd_pack(args):
    src = pathlib.Path(args.dir)
    out = pathlib.Path(args.output)
    if not (src / "manifest.json").is_file():
        sys.exit(f"error: {src}/manifest.json not found")
    extra_files = {}
    for spec in args.add_file or []:
        if "=" not in spec:
            sys.exit(f"error: --add-file expects ARCHIVE_PATH=HOST_PATH, got {spec!r}")
        arc_path, host_path = spec.split("=", 1)
        rel = arc_path.lstrip("/")
        hp = pathlib.Path(host_path)
        if not hp.is_file():
            sys.exit(f"error: extra file not found: {host_path}")
        if not rel or not rel.isascii():
            sys.exit(f"error: invalid archive path: {arc_path!r}")
        extra_files[rel] = hp

    manifest = json.loads((src / "manifest.json").read_text(encoding="utf-8"))
    errors = validate_manifest_dict(
        manifest, lambda p: (src / p).is_file() or p in extra_files
    )
    if errors:
        for err in errors:
            print(f"FAIL: {err}", file=sys.stderr)
        sys.exit(1)

    out.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(out, "w", compression=zipfile.ZIP_DEFLATED) as zf:
        written = set()
        for path in sorted(src.rglob("*")):
            if not path.is_file():
                continue
            if path.suffix in (".c", ".h"):
                continue
            rel = path.relative_to(src).as_posix()
            if rel in extra_files:
                continue
            if not rel.isascii():
                sys.exit(f"error: non-ASCII path: {rel}")
            info = zipfile.ZipInfo(rel, date_time=(2026, 1, 1, 0, 0, 0))
            info.create_system = 3
            mode = 0o100755 if (path.stat().st_mode & 0o111) else 0o100644
            info.external_attr = mode << 16
            zf.writestr(info, path.read_bytes())
            written.add(rel)
        for rel in sorted(extra_files):
            hp = extra_files[rel]
            info = zipfile.ZipInfo(rel, date_time=(2026, 1, 1, 0, 0, 0))
            info.create_system = 3
            mode = 0o100755 if (rel.endswith(".so") or (hp.stat().st_mode & 0o111)) else 0o100644
            info.external_attr = mode << 16
            zf.writestr(info, hp.read_bytes())

    if args.sign:
        key_path, key_id = args.sign
        signer = pathlib.Path(__file__).with_name("sign-package.py")
        subprocess.run(
            [sys.executable, str(signer), str(out), key_path, key_id],
            check=True,
        )
    if args.sha256_out:
        import hashlib
        digest = hashlib.sha256(out.read_bytes()).hexdigest()
        pathlib.Path(args.sha256_out).write_text(digest + "\n", encoding="utf-8")
    if not args.quiet:
        print(f"Packed {out} ({out.stat().st_size} bytes)")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="cmd", required=True)

    p_init = sub.add_parser("init", help="Scaffold a new app project")
    p_init.add_argument("app_id", help="Package identifier (e.g. org.example.notes)")
    p_init.add_argument("--name", help="Human-readable application label")
    p_init.add_argument("--engine", choices=("js", "lua"), default="js")
    p_init.add_argument("--dir", help="Target directory (defaults to app_id)")
    p_init.set_defaults(func=cmd_init)

    p_val = sub.add_parser("validate", help="Validate an app directory or ZIP")
    p_val.add_argument("target", help="Directory or .zip package path")
    p_val.set_defaults(func=cmd_validate)

    p_pack = sub.add_parser("pack", help="Pack a pkgd-compliant ZIP archive")
    p_pack.add_argument("dir", help="Source project directory")
    p_pack.add_argument("output", help="Output .zip path")
    p_pack.add_argument(
        "--add-file", action="append", metavar="ARCHIVE_PATH=HOST_PATH",
        help="Inject an extra file (e.g. /lib/libfoo.so=/path/to/libfoo.so)",
    )
    p_pack.add_argument(
        "--sha256-out", metavar="PATH",
        help="Write the archive SHA-256 hex digest to PATH",
    )
    p_pack.add_argument("--quiet", action="store_true")
    p_pack.add_argument(
        "--sign", nargs=2, metavar=("PRIVATE_PEM", "KEY_ID"),
        help="Sign archive with an ECDSA P-256 private key",
    )
    p_pack.set_defaults(func=cmd_pack)

    args = parser.parse_args()
    args.func(args)


if __name__ == "__main__":
    main()
