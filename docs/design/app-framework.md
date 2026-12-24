# AuxiliaryOS Application Framework

AuxiliaryOS provides a two-tier application architecture built on top of `libgui`,
LVGL, Material 3 styling, IPCBUS, and `pkgd`:

1. **Built-in Native C Applications** (`aux_lv_app_host` + `aux_m3_*` + `aux_m3_nav`)
2. **Third-Party Sandboxed Applications** (`pkgd` + `apphost` + `lvgl-xml` + `lvgl-script-ui`, or signed `native` ELF packages)

---

## 1. Built-in Native Application Framework (`libgui`)

### Application Host & Lifecycle (`include/gui/lvgl-app-host.h`)
- `aux_lv_app_run(const struct aux_lv_app_host *host)` creates the window, loads DPI/i18n/theme-pack preferences, runs `build()`, enters the event loop, handles Back gestures, and rebuilds on theme or locale changes.
- **Activity lifecycle**: Set `host->activity_changed` to receive `WINDOW_ACTIVITY_CREATED`, `STARTED`, `RESUMED`, `PAUSED`, `STOPPED`, and `DESTROYED` transitions.
- **Durable saved state**: Set `host->state_schema > 0` with `save_state` and `restore_state` callbacks. The host automatically restores state from `gui_saved_state_restore()` before `build()` and persists checkpoints via `gui_saved_state_save()` on `PAUSED`, `STOPPED`, theme/locale rebuild, and clean exit.
- **Back dispatch order**:
  1. Open overlays (`aux_m3_handle_back`: overflow menu, modal bottom sheet, dropdown, modal dialog)
  2. Active page navigation stack (`aux_m3_nav_handle_back`)
  3. Custom `host->back()`
  4. On handheld form factors, minimizes the window to Recents

### Page Navigation Stack (`include/gui/lvgl-nav.h`)
- `aux_m3_nav_create(parent)` manages a stack of up to 32 pages (`push`, `pop`, `replace`, `pop_to_root`, `rebuild`).
- Lower pages remain alive (hidden) so scroll offsets and input state are preserved automatically when popping back.
- Animated slide/fade transitions are enabled by default (`aux_m3_nav_set_animated`).

### Material 3 Widgets (`include/gui/lvgl-material.h`)
- Core layout & chrome: `aux_m3_app_bar`, `aux_m3_page`, `aux_m3_card`, `aux_m3_list`, `aux_m3_list_item`, `aux_m3_vlist`, `aux_m3_nav_drawer`, `aux_m3_tabs`, `aux_m3_section`, `aux_m3_divider`.
- Controls & inputs: `aux_m3_button`, `aux_m3_chip`, `aux_m3_text_field`, `aux_m3_fab`, `aux_m3_progress_linear`, `aux_m3_progress_circular`, `aux_m3_pull_refresh_attach`.
- Overlays & feedback: `aux_m3_dialog`, `aux_m3_sheet_create` (modal bottom sheet), `aux_m3_snackbar_show` (transient toast/snackbar on `layer_top`), and automatic long-press Copy/Cut/Paste/Clear context sheet on every `lv_textarea` (`aux_m3_text_context_attach`).

### Multi-Touch Pinch Gesture (`include/gui/gesture.h`)
- `gui_pinch_init` / `gui_pinch_feed` / `gui_pinch_reset` provides a reusable two-finger scale and pan recognizer over `struct window_event`.

---

## 2. Third-Party Sandboxed Application Framework (`pkgd` + `apphost`)

### Package Isolation & Runtime
- Installed ZIP packages are verified with ECDSA P-256 (`utils/sign-package.py`), assigned a unique persistent runtime UID/GID in `100000..199999`, dropped to zero capabilities with `PR_SET_NO_NEW_PRIVS`, and bound to a private `confd` namespace (`app/<id>`) and private data directory (`/var/lib/auxiliaryos/app-data/<id>`).
- A package of the system image whose desktop file has `X-AuxiliaryOS-Identity=session` runs as the desktop session's app user instead, as the built-in applications do (`user/gui/app-principal.c`). It keeps its own `confd` namespace; see `user/pkgd/SECURITY.md`.
- **Script runtime** (`runtime.kind = "script"`): Supports both **JavaScript (QuickJS-ng, `engine = "js"`)** and **Lua 5.4 (`engine = "lua"`)** executed in restricted mode by `/bin/apphost`.
- **Signed Native ELF runtime** (`runtime.kind = "native"`): Requires a valid cryptographic signature (`signer` non-empty). Verified ELF binaries are extracted into an anonymous `memfd` and launched via `execveat(..., AT_EMPTY_PATH)` inside the same isolated UID/GID sandbox.

### Declarative XML & Dynamic Script UI (`lvgl-xml` + `lvgl-script-ui`)
- Supported LVGL tags: `lv_obj`, `lv_button`, `lv_label`, `lv_slider`, `lv_bar`, `lv_arc`, `lv_checkbox`, `lv_textarea`, `lv_switch`, `lv_dropdown`, `lv_roller`, `lv_spinner`.
- Supported Material 3 tags: `m3_app_bar`, `m3_page`, `m3_card`, `m3_list`, `m3_list_item`, `m3_button`, `m3_text_field`, `m3_chip`, `m3_section`, `m3_divider`, `m3_fab`, `m3_progress_linear`, `m3_progress_circular`.
- Script `ui.*` APIs: `ui.find`, `ui.create`, `ui.remove`, `ui.clear`, `ui.text`, `ui.placeholder`, `ui.options`, `ui.value`, `ui.checked`, `ui.visible`, `ui.enabled`, `ui.class`, `ui.focus`, `ui.on`, `ui.listen`, `ui.bind_property`, `ui.snackbar`, `ui.theme`, `ui.close`.

### Sandboxed Package System APIs (`user/pkgd/app-api.c`)
- `app.info()`, `app.has_permission(name)`
- `conf.get(key)`, `conf.set(key, val)`, `conf.delete(key)` (private namespace)
- `storage.read(name)`, `storage.write(name, data)`, `storage.delete(name)`, `storage.list()` (private app-data directory, bounded to 256 KiB/file)
- `timer.after(ms, cb)`, `timer.cancel(handle)` (bounded to 32 active timers)
- `notify.send(title, body?)`, `notify.dismiss(id)` (requires `aux.permission.notifications`)
- `clipboard.get(bytes?)`, `clipboard.set(text)` (requires `aux.permission.clipboard`, focus-gated); text that is not UTF-8 is read with `clipboard.get(true)` and set as bytes
- `state.save(map)`, `state.restore()`, `state.clear()` (session saved-state)
- `net.http(method, url, opts?)` (requires `aux.permission.network` + allowlist)

### Intents, Background Services & Broadcasts (`/system/pkgd`)
- `ResolveIntent {action, category?, mime?, scheme?, host?, path?}` (`pkg resolve`) matches manifest `activities[].filters` including wildcard MIME types.
- `StartService {id, service}` (`pkg start-service`) launches manifest `services[]` headlessly via `/bin/apphost --service` using `aux_lv_script_ui_load_apis` with bounded `idleMs` reaping.
- `Broadcast {action, category?, mime?, scheme?, host?, path?}` (`pkg broadcast`) dispatches matching `receivers[]` in descending priority order via `/bin/apphost --receiver`.

---

## 3. Developer SDK Workflow (`utils/aux-app.py`)

```sh
# 1. Scaffold a new JavaScript or Lua M3 app project
python3 utils/aux-app.py init org.example.notes --engine js

# 2. Validate manifest, paths, and XML offline
python3 utils/aux-app.py validate org.example.notes

# 3. Pack (and optionally sign with an ECDSA P-256 key)
python3 utils/aux-app.py pack org.example.notes notes.zip \
    --sign publisher.pem publisher
```

The system applications under `apps/` are packed by `make apps`. An image has the C applications; `make XML_APPS=1` installs the packages and leaves out the desktop entries of the C versions, whose programs stay in `/bin`.
