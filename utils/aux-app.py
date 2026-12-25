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
import shutil
import xml.etree.ElementTree as ET
import zipfile


ID_RE = re.compile(r"^[a-zA-Z0-9][a-zA-Z0-9_.-]{0,126}$")
LOCALE_RE = re.compile(r"[a-z]{2,3}(_[A-Z]{2})?(@[a-z]+)?")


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
                "noKeyboardFocus", "fullscreen",
            }
            bad_keys = set(win.keys()) - allowed_win
            if bad_keys:
                errors.append(f"activity {aid!r} invalid window keys: {sorted(bad_keys)}")
            for key in ("noKeyboardFocus", "fullscreen"):
                if not isinstance(win.get(key, False), bool):
                    errors.append(f"activity {aid!r} window.{key} must be a boolean")
        options = act.get("launchArguments", {})
        if not isinstance(options, dict) or len(options) > 8:
            errors.append(f"activity {aid!r} launchArguments must be an object of up to 8 options")
        else:
            for option, kind in options.items():
                if not re.fullmatch(r"-[a-z0-9]|--[a-z0-9][a-z0-9-]{0,28}", option) or \
                        kind not in ("none", "text", "path", "display"):
                    errors.append(f"activity {aid!r} invalid launch argument: {option!r}: {kind!r}")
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


# Names accepted by sys.call.  Keep this registry separate from the names
# exported by the JavaScript and Lua framework preludes below: a native API
# may be callable through sys.call without becoming a global method.
FRAMEWORK_SYS_APIS = {
    "echo", "print", "buffer", "text", "file.open", "file.read",
    "file.write", "shm.create", "shm.read", "shm.write", "close",
    "process.spawn", "process.wait", "timer", "log", "bus.call",
    "bus.call_async", "bus.get", "bus.set", "bus.list", "bus.timeout",
    "bus.subscribe", "bus.watch", "conf.get", "conf.set", "conf.delete",
    "tr", "ui.find", "ui.on", "ui.off", "ui.input", "ui.selection", "ui.dialog", "ui.sheet", "ui.progress",
    "ui.progress.update", "ui.overlay.close", "ui.vlist", "ui.vlist.refresh",
    "ui.vlist.setCount", "ui.vlist.updateRow", "ui.vlist.selection",
    "ui.vlist.cell", "ui.vlist.page", "ui.vlist.metrics", "ui.vlist.setColumns",
    "ui.vlist.setFontSize", "ui.vlist.setRowHeight",
    "ui.vlist.scrollTo", "ui.keys", "ui.shortcut", "ui.menu", "ui.image",
    "ui.canvas", "ui.a11y", "ui.text", "ui.value", "ui.checked", "ui.visible",
    "ui.enabled", "ui.create", "ui.remove", "ui.clear", "ui.snackbar",
    "ui.bind_property", "ui.class", "ui.focus", "ui.close", "ui.theme",
    "ui.placeholder", "ui.options", "ui.listen", "nav.push", "nav.pop",
    "nav.replace", "nav.on", "app.args",
    "app.on", "app.launch", "app.info", "app.has_permission", "conf.get",
    "conf.set", "conf.delete", "net.http", "timer.after", "timer.cancel",
    "storage.read", "storage.write", "storage.delete", "storage.list",
    "notify.send", "notify.dismiss", "state.save", "state.restore", "state.clear",
    "clipboard.get", "clipboard.set",
}

# These are the properties assigned by js_framework_prelude and
# lua_framework_prelude.  Do not derive this from FRAMEWORK_SYS_APIS: methods
# such as app.info are sys.call APIs, but are not exported as app.info globals.
# test-aux-app.py holds both tables against the sources.
PRELUDE_GLOBAL_APIS = {
    "ui": {
        "find", "on", "off", "close", "focus", "class", "placeholder",
        "options", "listen", "theme", "bind_property", "dialog", "sheet",
        "progress", "vlist", "menu", "shortcut", "keys", "image", "canvas",
        "a11y", "text", "value", "checked", "visible", "enabled", "create",
        "remove", "clear", "snackbar", "selection",
    },
    "nav": {"push", "pop", "replace", "on"},
    "app": {"args", "on", "launch", "saveState", "restoreState", "clearState"},
}
SCRIPT_GLOBAL_APIS = {
    "sys": {"call", "import", "null"},
    **PRELUDE_GLOBAL_APIS,
}
GLOBAL_API_RE = re.compile(
    r"\b(ui|nav|app)\.([A-Za-z_][A-Za-z0-9_]*(?:\.[A-Za-z_][A-Za-z0-9_]*)*)"
)
SCRIPT_GLOBAL_RE = re.compile(
    r"\b(sys)\.([A-Za-z_][A-Za-z0-9_]*)"
)
SCRIPT_STRING_RE = re.compile(r"'(?:\\.|[^'\\])*'|\"(?:\\.|[^\"\\])*\"", re.S)


def _script_path(value):
    if not isinstance(value, str) or not value:
        return None
    return value.lstrip("/")


def _manifest_script_entries(manifest):
    entries = []
    for activity in manifest.get("activities", []):
        entry = activity.get("entry", {})
        if isinstance(entry, dict):
            script = _script_path(entry.get("script"))
            if script:
                entries.append(script)
    for group in ("services", "receivers"):
        for item in manifest.get(group, []) or []:
            if not isinstance(item, dict):
                continue
            entry = item.get("entry") or item.get("script")
            script = _script_path(entry)
            if script:
                entries.append(script)
    return sorted(set(entries))


def _native_api_names(source):
    names = set(re.findall(
        r'\{\s*["\']([A-Za-z_][A-Za-z0-9_.-]*)["\']\s*,', source
    ))
    names.update(re.findall(
        r'\.name\s*=\s*["\']([A-Za-z_][A-Za-z0-9_.-]*)["\']', source
    ))
    return names


# Comments and strings are found together: an apostrophe in a comment would pair
# with the next real quote, and a string may hold what opens a comment.
def _blank(path, text, strings):
    if path.endswith(".lua"):
        comment = r"--\[(?P<level>=*)\[.*?\](?P=level)\]|--[^\n]*"
        string = SCRIPT_STRING_RE.pattern + r"|\[(?P<long>=*)\[.*?\](?P=long)\]"
    else:
        comment = r"//[^\n]*|/\*.*?\*/"
        string = SCRIPT_STRING_RE.pattern

    def blank(match):
        if match.group("string") and not strings:
            return match.group(0)
        return " " + "\n" * match.group(0).count("\n")

    return re.sub(
        f"(?P<comment>{comment})|(?P<string>{string})", blank, text, flags=re.S
    )


def _without_comments(path, text):
    return _blank(path, text, False)


def _without_strings(path, text):
    return _blank(path, text, True)


# A name is known only when the string is the whole argument, not when the
# script appends to it.
def _literal_arguments(call, text, end=r"[,)]"):
    return [match.group(2) for match in re.finditer(
        call + r"\s*(['\"])([^'\"]+)\1\s*" + end, text
    )]


def _record_api_errors(path, text, native_names, errors):
    for name in _literal_arguments(r"sys\.call\(", text):
        if name not in FRAMEWORK_SYS_APIS and name not in native_names:
            errors.append(f"{path}: unknown API {name!r}")
    source = _without_strings(path, text)
    for match in GLOBAL_API_RE.finditer(source):
        namespace, name = match.groups()
        if name not in PRELUDE_GLOBAL_APIS[namespace]:
            errors.append(f"{path}: unknown {namespace} API {name!r}")
    for match in SCRIPT_GLOBAL_RE.finditer(source):
        namespace, name = match.groups()
        if name not in SCRIPT_GLOBAL_APIS[namespace]:
            errors.append(f"{path}: unknown {namespace} member {name!r}")


def _record_find_errors(path, text, view_names, errors):
    calls = (r"sys\.call\(\s*['\"]ui\.find['\"]\s*,", r"\bui\.find\(")
    for call in calls:
        for name in _literal_arguments(call, text):
            if name not in view_names:
                errors.append(
                    f"{path}: ui.find name {name!r} is absent from its view"
                )


PASSWORD_FIELD_RE = re.compile(
    r"\bpassword['\"]?\s*[:=]\s*true\b|\btype['\"]?\s*[:=]\s*['\"]password['\"]"
)
SAVE_STATE_RE = re.compile(r"\bapp\.saveState\b|['\"]state\.save['\"]")


def saved_password_warning(scripts, password_view):
    """A reminder only: whether a password gets into the state cannot be told here."""
    if not any(SAVE_STATE_RE.search(text) for text in scripts):
        return None
    if not password_view and not any(PASSWORD_FIELD_RE.search(text) for text in scripts):
        return None
    return ("the package has a password field and saves its state: the state is stored"
            " as plain text, so keep passwords, PINs and tokens out of it. This is an"
            " incomplete static scan: imported scripts, native libraries and fields made"
            " at run time are not seen, and no warning does not mean it is safe")


def validate_script_apis(manifest, read_file, has_file):
    """Check framework calls and static XML callback/name references."""
    errors = []
    password_view = False
    native_names = set()
    for candidate in ("native.c", f"apps/{manifest.get('id', '')}/native.c"):
        if has_file(candidate):
            try:
                source = read_file(candidate)
            except (OSError, UnicodeDecodeError):
                continue
            native_names.update(_native_api_names(source))

    view_names = set()
    view_callbacks = set()
    script_text = []
    for activity in manifest.get("activities", []):
        entry = activity.get("entry", {})
        view = entry.get("view") if isinstance(entry, dict) else None
        if view and has_file(view.lstrip("/")):
            try:
                root = ET.fromstring(read_file(view.lstrip("/")))
                for node in root.iter():
                    if node.attrib.get("password_mode") == "true":
                        password_view = True
                    name = node.attrib.get("name")
                    if name:
                        view_names.add(name)
                    callback = node.attrib.get("callback")
                    if callback:
                        view_callbacks.add(callback)
            except (ET.ParseError, OSError, UnicodeDecodeError) as exc:
                errors.append(f"cannot inspect view {view}: {exc}")
        script = entry.get("script") if isinstance(entry, dict) else None
        script = _script_path(script)
        if script and has_file(script):
            try:
                text = read_file(script)
                script_text.append((script, text))
            except (OSError, UnicodeDecodeError) as exc:
                errors.append(f"cannot inspect script {script}: {exc}")

    for script in _manifest_script_entries(manifest):
        if not has_file(script) or any(path == script for path, _ in script_text):
            continue
        try:
            script_text.append((script, read_file(script)))
        except (OSError, UnicodeDecodeError) as exc:
            errors.append(f"cannot inspect script {script}: {exc}")

    # What a script imports registers handlers too; the list grows as it is read.
    for path, text in script_text:
        for name in _literal_arguments(r"sys\.import\(", _without_comments(path, text)):
            script = name.lstrip("/")
            if not has_file(script) or any(path == script for path, _ in script_text):
                continue
            try:
                script_text.append((script, read_file(script)))
            except (OSError, UnicodeDecodeError) as exc:
                errors.append(f"cannot inspect script {script}: {exc}")

    callback_names = set()
    callback_prefixes = set()
    for path, text in script_text:
        code = _without_comments(path, text)
        _record_api_errors(path, code, native_names, errors)
        for call in (r"sys\.call\(\s*['\"]ui\.on['\"]\s*,", r"\bui\.on\("):
            callback_names.update(_literal_arguments(call, code))
            callback_prefixes.update(_literal_arguments(call, code, r"(?:\+|\.\.)"))
        if path.endswith(".js"):
            qjs = shutil.which("qjs") or shutil.which("quickjs")
            if qjs:
                probe = "new Function(%s);" % json.dumps(text)
                result = subprocess.run([qjs, "-e", probe], capture_output=True, text=True)
                if result.returncode:
                    errors.append(f"{path}: JavaScript syntax error: {result.stderr.strip()}")
        _record_find_errors(path, code, view_names, errors)
    for callback in sorted(view_callbacks - callback_names):
        if callback.startswith(tuple(callback_prefixes)):
            continue
        errors.append(f"view callback {callback!r} has no ui.on handler")
    warning = saved_password_warning([text for _, text in script_text], password_view)
    if warning:
        print(f"WARNING: {manifest.get('id', '')}: {warning}", file=sys.stderr)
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
        errors.extend(
            validate_script_apis(
                manifest,
                lambda p: (target / p).read_text(encoding="utf-8"),
                lambda p: (target / p).is_file(),
            )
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
            errors.extend(
                validate_script_apis(
                    manifest,
                    lambda p: zf.read(p).decode("utf-8"),
                    lambda p: p in names,
                )
            )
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


def desktop_privileges(text):
    """The groups and capabilities a desktop file asks for."""
    found = {"X-AuxiliaryOS-Groups": set(), "X-AuxiliaryOS-Capabilities": set()}
    entry = False
    for line in text.splitlines():
        line = line.strip()
        if line.startswith("["):
            entry = line == "[Desktop Entry]"
        key, separator, value = line.partition("=")
        if entry and separator and key.strip() in found:
            found[key.strip()].update(filter(None, value.strip().split(";")))
    return found


def compare_desktop_privileges(text, reference):
    """How the first desktop file differs from the second in what it asks for."""
    errors = []
    wanted = desktop_privileges(reference)
    for key, names in desktop_privileges(text).items():
        for sign, differing in (
            ("missing", wanted[key] - names), ("extra", names - wanted[key]),
        ):
            if differing:
                errors.append(f"{key}: {sign} {';'.join(sorted(differing))}")
    return errors


def check_desktop_identity(text, reference):
    """Only an app whose C version is given, and so compared, runs as the session's user."""
    values = []
    entry = False
    for line in text.splitlines():
        line = line.strip()
        if line.startswith("["):
            entry = line == "[Desktop Entry]"
        key, separator, value = line.partition("=")
        if entry and separator and key.strip() == "X-AuxiliaryOS-Identity":
            values.append(value.strip())
    if not values:
        return []
    if values != ["session"]:
        return [f"X-AuxiliaryOS-Identity: {';'.join(values)} is not session"]
    if not reference:
        return ["X-AuxiliaryOS-Identity: no C version to compare with"]
    return []


def compile_catalogs(src):
    """The package's po/LANG.po files as locale/LANG.mo, where apphost finds them."""
    catalogs = {}
    for path in sorted((src / "po").glob("*.po")):
        rel = f"locale/{path.stem}.mo"
        if not LOCALE_RE.fullmatch(path.stem):
            sys.exit(f"error: {path}: not named after a locale such as zh_TW")
        if (src / rel).exists():
            sys.exit(f"error: {src / rel} is there already")
        try:
            result = subprocess.run(
                ["msgfmt", "--check", "-o", "-", str(path)], capture_output=True)
        except FileNotFoundError:
            sys.exit("error: msgfmt (gettext) is needed for the po directory")
        if result.returncode:
            sys.exit(f"error: {path}: {result.stderr.decode(errors='replace').strip()}")
        catalogs[rel] = result.stdout
    return catalogs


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
    errors.extend(
        validate_script_apis(
            manifest,
            lambda p: extra_files.get(p, src / p).read_text(encoding="utf-8"),
            lambda p: (src / p).is_file() or p in extra_files,
        )
    )
    # Without a desktop file the package asks for nothing.
    desktop = src / str(manifest.get("desktopEntry", "")).lstrip("/")
    text = desktop.read_text(encoding="utf-8") if desktop.is_file() else ""
    errors.extend(
        f"{desktop}: {error}"
        for error in check_desktop_identity(text, args.match_desktop)
    )
    if args.match_desktop:
        reference = pathlib.Path(args.match_desktop)
        errors.extend(
            f"{desktop} against {reference}: {error}"
            for error in compare_desktop_privileges(
                text, reference.read_text(encoding="utf-8"))
        )
    if errors:
        for err in errors:
            print(f"FAIL: {err}", file=sys.stderr)
        sys.exit(1)

    catalogs = compile_catalogs(src)
    out.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(out, "w", compression=zipfile.ZIP_DEFLATED) as zf:
        written = set()
        for rel in sorted(catalogs):
            info = zipfile.ZipInfo(rel, date_time=(2026, 1, 1, 0, 0, 0))
            info.create_system = 3
            info.external_attr = 0o100644 << 16
            zf.writestr(info, catalogs[rel])
        for path in sorted(src.rglob("*")):
            if not path.is_file():
                continue
            if path.suffix in (".c", ".h", ".po"):
                continue
            rel = path.relative_to(src).as_posix()
            if rel in extra_files or (rel.startswith("tests/") and not args.tests):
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
    p_pack.add_argument(
        "--match-desktop", metavar="PATH",
        help="Fail unless the package asks for the groups and capabilities of this desktop file",
    )
    p_pack.add_argument(
        "--tests", action="store_true",
        help="Keep the tests directory, for app-selftest; it is left out otherwise",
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
