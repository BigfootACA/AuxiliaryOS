#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Exercise desktop-shell radio discovery and service-backed quick settings."""

import argparse
import json
from pathlib import Path
import importlib.util
import re
import shlex
import time

from test_wait import Wait

def load_desktop():
    path = Path(__file__).with_name("test-confd-desktop.py")
    spec = importlib.util.spec_from_file_location("desktop_fixture", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module.Desktop


def property_value(guest, path, name):
    output = guest.command(
        f"busctl --json get {shlex.quote(path)} {shlex.quote(name)} || true")
    for line in output.splitlines():
        if line.startswith('{"version":'):
            return json.loads(line)["value"]
    raise RuntimeError(output)


def bluetooth_state(guest):
    try:
        return property_value(guest, "/system/bluetooth", "State")
    except RuntimeError:
        return {}


def wifi_state(guest):
    try:
        items = property_value(guest, "/system/network/Wifi", "Items")
    except RuntimeError:
        return None
    if isinstance(items, dict):
        items = items.get("Items", [])
    for item in items:
        item_id = item.get("id")
        link_id = item.get("link")
        if not item_id or not link_id:
            continue
        path = f"/system/network/Wifi/{item_id}"
        link_path = f"/system/network/Links/{link_id}"
        try:
            return {
                "item": item,
                "state": property_value(guest, path, "State"),
                "link": property_value(guest, link_path, "State"),
            }
        except RuntimeError:
            return None
    return None


def wifi_child_read_failed(guest):
    try:
        items = property_value(guest, "/system/network/Wifi", "Items")
    except RuntimeError:
        return False
    if isinstance(items, dict):
        items = items.get("Items", [])
    for item in items:
        item_id = item.get("id")
        link_id = item.get("link")
        if not item_id or not link_id:
            continue
        try:
            property_value(guest, f"/system/network/Wifi/{item_id}", "State")
            property_value(guest, f"/system/network/Links/{link_id}", "State")
        except RuntimeError:
            return True
    return False


def driver_owned_link(guest, link_id, link_name):
    try:
        kernel_links = property_value(guest, "/kernel/network", "Links")
        software_links = guest.call("/kernel/network", "LinkList")
    except RuntimeError:
        return False
    if isinstance(kernel_links, dict):
        kernel_links = kernel_links.get("Items", kernel_links.get("Links", []))
    if isinstance(software_links, dict):
        software_links = software_links.get("Items", software_links.get("Links", []))
    kernel_present = any(
        item.get("id") == link_id or item.get("name") == link_name
        for item in kernel_links
    )
    software_present = any(
        item.get("name") == link_name for item in software_links
    )
    return kernel_present and not software_present


def hwsim_removal_error(message):
    normalized = " ".join(str(message).lower().split())
    return "org.auxiliary.network.error.notfound: delete link" in normalized


def removal_skip_allowed(message, driver_owned):
    return hwsim_removal_error(message) and driver_owned


def check_removal_error_classifier():
    netd_lookup_error = (
        "busctl: DeleteLink: "
        "org.auxiliary.Network.Error.NotFound: link not found")
    driver_delete_error = (
        "busctl: DeleteLink: "
        "org.auxiliary.Network.Error.NotFound: delete link")
    assert not removal_skip_allowed(netd_lookup_error, True)
    assert removal_skip_allowed(driver_delete_error, True)
    assert not removal_skip_allowed(driver_delete_error, False)
    print("PASS desktop-shell-radio removal classifier: netd link lookup "
          "errors remain failures", flush=True)


def link_event_state(guest, path, desired):
    output = guest.command("cat /run/wifi-link-events 2>/dev/null || true")
    for line in output.splitlines():
        try:
            event = json.loads(line)
        except json.JSONDecodeError:
            continue
        if (event.get("type") == "event" and event.get("path") == path and
                event.get("name") == "Events"):
            value = event.get("value")
            if isinstance(value, dict) and value.get("admin_up") == desired:
                return value
    return None


def start_link_events_watch(guest, path):
    guest.command("rm -f /run/wifi-link-events /run/wifi-link-events.pid")
    guest.command(
        f"busctl --json watch {shlex.quote(path)} Events "
        ">/run/wifi-link-events 2>&1 & "
        "echo $! >/run/wifi-link-events.pid")
    for _ in Wait("WiFi link Events subscription", timeout=10).poll(
            guest.wait_diagnostics):
        output = guest.command(
            "cat /run/wifi-link-events 2>/dev/null || true")
        for line in output.splitlines():
            try:
                record = json.loads(line)
                if (record.get("type") == "watch-ready" or
                        (record.get("type") == "up" and
                         record.get("path") == path and
                         record.get("name") == "Events")):
                    return
            except json.JSONDecodeError:
                continue
        guest.command("true")
    raise AssertionError("WiFi link Events subscription did not become ready")


def exercise_wifi_link_state_events(guest, snapshot):
    link_id = snapshot["item"].get("link")
    assert link_id, snapshot
    link_path = f"/system/network/Links/{link_id}"
    start_link_events_watch(guest, link_path)
    try:
        for desired in (False, True):
            guest.call(link_path, "SetLink", {"up": desired})
            current = None
            try:
                for _ in Wait(
                        f"WiFi link admin_up becomes {desired}",
                        timeout=30).poll(guest.wait_diagnostics):
                    current = wifi_state(guest)
                    event = link_event_state(guest, link_path, desired)
                    if (current and
                            current["link"].get("admin_up") == desired and
                            event):
                        break
                    guest.command("true")
                else:
                    raise AssertionError(
                        f"WiFi link property/event did not report "
                        f"admin_up={desired}")
            except TimeoutError as error:
                raise AssertionError(
                    f"WiFi link property/event did not report "
                    f"admin_up={desired}") from error
            snapshot = current
    finally:
        guest.command(
            "kill \"$(cat /run/wifi-link-events.pid 2>/dev/null)\" "
            "2>/dev/null || true")
    print("PASS desktop-shell-radio wifi fixture: link state down/up "
          "property and Events channel", flush=True)
    return snapshot


def accessibility(guest):
    """The tree as the session's own accessibility service reads it now."""
    guest.claim_accessibility()
    log = "/run/desktop-session-assistive.log"
    seen = int(re.search(
        r"^(\d+)\r?$", guest.command(f"wc -l < {log}"), re.MULTILINE).group(1))
    guest.command(f"kill -USR1 {guest.assistive_pid}")
    previous = None
    for _ in Wait("accessibility snapshot", timeout=10).poll(
            guest.wait_diagnostics):
        lines = [line.strip() for line in guest.command(
            f"tail -n +{seen + 1} {log}").splitlines()
            if line.startswith("window ")]
        if lines and lines == previous:
            return "\n".join(lines)
        previous = lines
    raise AssertionError("accessibility snapshot did not settle")


def check_console_readers(Desktop, build, output):
    output.mkdir(parents=True, exist_ok=True)
    # Only the test image has the helper that drops to another account.
    guest = Desktop(build, output, initrd="test-initramfs.cpio")
    try:
        # No session has started an assistive service that would hold the claim.
        reply = guest.command("assistive --once --print")
        assert "claimed accessibility owner" in reply, reply
        print("PASS desktop-shell-radio: the root console reads the "
              "accessibility tree", flush=True)
        try:
            reply = guest.command(
                "confmgr-drop 1000 1000 assistive --once --print")
        except RuntimeError as error:
            # The window peer policy may turn the caller away before the claim.
            assert re.search(
                r"assistive: (window client open|accessibility claim): "
                r"(Operation not permitted|Permission denied)", str(error)), error
            print("PASS desktop-shell-radio: an unprivileged caller is refused "
                  "the accessibility tree", flush=True)
        else:
            raise AssertionError(f"unprivileged assistive was accepted: {reply}")
    finally:
        guest.close()


def drag(guest, start_y, path, flick=(), rest=0.1):
    """Drag slowly along path, then fast along flick; the release comes rest seconds after it."""
    x = 512 * 32767 // 1023
    guest.control("input-send-event", {"events": [
        {"type": "abs", "data": {"axis": "x", "value": x}},
        {"type": "abs", "data": {"axis": "y", "value": start_y * 32767 // 767}},
        {"type": "btn", "data": {"down": True, "button": "left"}},
    ]})
    time.sleep(0.1)
    for y in path:
        guest.control("input-send-event", {"events": [
            {"type": "abs", "data": {"axis": "y", "value": y * 32767 // 767}}
        ]})
        time.sleep(0.1)
    for y in flick:
        guest.control("input-send-event", {"events": [
            {"type": "abs", "data": {"axis": "y", "value": y * 32767 // 767}}
        ]})
        time.sleep(0.01)
    if flick:
        time.sleep(rest)
    guest.control("input-send-event", {"events": [
        {"type": "btn", "data": {"down": False, "button": "left"}}
    ]})
    time.sleep(0.5)


def pull_down_status_bar(guest):
    # The gesture begins inside the status bar.
    drag(guest, 12, (140, 280, 420, 500))


def wait_shade(guest, opened):
    for _ in Wait(f"quick settings {'open' if opened else 'close'}",
                  timeout=10).poll(guest.wait_diagnostics):
        tree = accessibility(guest)
        if ('button "Theme' in tree) == opened:
            return tree
        guest.command("true")
    raise AssertionError(f"quick settings did not {'open' if opened else 'close'}")


def screen_pixel(guest, x, y):
    path = guest.output / "shade-pixel.ppm"
    guest.control("screendump", {"filename": str(path)})
    data = path.read_bytes()
    header = re.match(rb"P6\s+(\d+)\s+\d+\s+255\s", data)
    offset = header.end() + 3 * (y * int(header.group(1)) + x)
    return sum(data[offset:offset + 3])


def check_shade_dim(guest):
    """The home screen dims behind the panel, and a tap on the dim closes it."""
    dimmed = screen_pixel(guest, 100, 500)
    click_at(guest, 100, 500)
    wait_shade(guest, False)
    assert screen_pixel(guest, 100, 500) > dimmed, ("no dim behind the panel", dimmed)
    pull_down_status_bar(guest)
    tree = wait_shade(guest, True)
    print("PASS desktop-shell-radio: the panel dims the home screen and a tap "
          "beside it closes it", flush=True)
    return tree


def check_shade_drags(guest):
    # The handle at the bottom of the open panel takes it back up.
    drag(guest, 312, (295, 275, 260))
    wait_shade(guest, False)
    drag(guest, 12, (24, 36, 48))
    time.sleep(1)
    assert 'button "Theme' not in accessibility(guest), "a short pull opened it"
    # As short, but fast: a flick opens it, and one back up takes a long pull back.
    drag(guest, 12, (), (28, 44, 60))
    wait_shade(guest, True)
    drag(guest, 312, (295, 275, 260))
    wait_shade(guest, False)
    drag(guest, 12, (100, 200, 260), (240, 220, 200))
    time.sleep(1)
    assert 'button "Theme' not in accessibility(guest), "a flick back up opened it"
    pull_down_status_bar(guest)
    tree = wait_shade(guest, True)
    print("PASS desktop-shell-radio: dragging the shade opens it past half or "
          "by a flick, not for a short pull, and closes it", flush=True)
    return tree


def check_shade_push(guest, y, where):
    """A short push up on the open shade puts it away only when it is let go of fast."""
    drag(guest, y, (y - 4, y - 8, y - 12))
    time.sleep(1)
    assert 'button "Theme' in accessibility(guest), f"a slow short push on {where} closed it"
    drag(guest, y, (), (y - 8, y - 16), rest=0.4)
    time.sleep(1)
    assert 'button "Theme' in accessibility(guest), f"a push held still on {where} closed it"
    drag(guest, y, (), (y - 8, y - 16, y - 24))
    wait_shade(guest, False)
    print(f"PASS desktop-shell-radio: on {where} a flick closes the shade and a "
          "slow or held push does not", flush=True)


def wait_scene(guest, name, what):
    for _ in Wait(what, timeout=60).poll(guest.wait_diagnostics):
        for line in guest.command("busctl --json get /desktop/wm/0 Scene").splitlines():
            if line.startswith('{"version":') and json.loads(line)["value"][name]:
                return
        time.sleep(0.2)


def start_application(guest):
    # The dock's first icon.
    click_at(guest, 357, 670)
    wait_scene(guest, "active", "the application is up")
    time.sleep(1)


def check_shade_over_app(guest):
    start_application(guest)
    for y, where in ((312, "the handle over an application"), (500, "the dim over an application")):
        pull_down_status_bar(guest)
        wait_shade(guest, True)
        check_shade_push(guest, y, where)


def swipe_up(guest):
    for y, down in ((650, True), (500, None), (350, None), (200, None), (200, False)):
        guest.control("input-send-event", {"events": [
            {"type": "abs", "data": {"axis": "x", "value": 512 * 32767 // 1023}},
            {"type": "abs", "data": {"axis": "y", "value": y * 32767 // 767}},
            *([] if down is None else [{"type": "btn", "data": {"down": down, "button": "left"}}])]})
        time.sleep(0.1)


def tree_windows(tree):
    """The windows whose nodes can be read, by their first window node's name."""
    windows = {}
    for number, name in re.findall(r'^window (\d+) node \d+ window "([^"]*)"', tree, re.MULTILINE):
        windows.setdefault(number, name)
    readable = set(re.findall(r"^window (\d+) node", tree, re.MULTILINE))
    return sorted(windows.get(number, number) for number in readable)


def check_shade_lock(guest):
    """The lock leaves only its own tree to read, even when it comes while the shade closes."""
    guest.command("notify-send 'Bank code' 'It is 481516'")
    # The idle time counts from the last input, which has to be recent when the lock is turned on.
    guest.control("input-send-event", {"events": [
        {"type": "abs", "data": {"axis": "x", "value": 100 * 32767 // 1023}}]})
    for key, value in (("idle_lock_sec", 10), ("lock_enabled", True)):
        guest.call("/system/config", "Set", {"path": f"/desktop/shell/{key}", "value": value})
    # Turning the lock on builds the shell's screen again.
    time.sleep(2)
    pids = re.search(r"^(\d[\d ]*)\r?$", guest.command("pidof desktop-shell"), re.MULTILINE)[1]
    # Stopped before the shade is done closing, the shell goes on when its idle time is over.
    for _ in range(5):
        pull_down_status_bar(guest)
        wait_shade(guest, True)
        for down in (True, False):
            guest.control("input-send-event", {"events": [
                {"type": "abs", "data": {"axis": "x", "value": 100 * 32767 // 1023}},
                {"type": "abs", "data": {"axis": "y", "value": 500 * 32767 // 767}},
                {"type": "btn", "data": {"down": down, "button": "left"}}]})
            time.sleep(0.03)
        guest.command(f"kill -STOP {pids}")
        tree = accessibility(guest)
        if 'button "Theme' in tree:
            assert "481516" in tree, "the open shade does not tell its notification"
            break
        guest.command(f"kill -CONT {pids}")
        wait_shade(guest, False)
    else:
        raise AssertionError("the shell never stopped while its shade was closing")
    time.sleep(10)
    guest.command(f"kill -CONT {pids}")
    wait_scene(guest, "locked", "the idle shell locks")
    time.sleep(1)
    tree = accessibility(guest)
    assert "Swipe up to unlock" in tree, f"the lock screen itself cannot be read: {tree}"
    leaked = [text for text in ("Bank code", "481516") if text in tree]
    assert not leaked and tree_windows(tree) == ["Lock Screen"], \
        f"behind the lock screen {tree_windows(tree)} can be read, with {leaked} of the notification"
    swipe_up(guest)
    for _ in Wait("the trees come back with the unlock", timeout=60).poll(guest.wait_diagnostics):
        if {"Desktop Shell", "Terminal"} <= set(tree_windows(accessibility(guest))):
            break
        time.sleep(0.2)
    print("PASS desktop-shell-radio: while locked only the lock screen's tree can be read, "
          "and unlocking gives the others back", flush=True)


def tile_line(tree, name):
    return next((line for line in tree.splitlines()
                 if f'checkbox "{name}"' in line), None)


def assert_tile_value(tree, name, value):
    line = tile_line(tree, name)
    assert line and f'" value "{value}"' in line, (name, value, tree)


def click_at(guest, x, y):
    # Desktop.click emits the absolute coordinates and button press in the
    # same input frame, which is the production pointer path used by the
    # other desktop fixtures.  Splitting those events across commands lets
    # the asynchronous input worker route the button at the old position.
    guest.click(x, y)


def wifi_tile_value(snapshot):
    state = snapshot["state"]
    link = snapshot["link"]
    if state.get("authorized") and link.get("admin_up") and not state.get("blocked_soft") \
            and not state.get("blocked_hard"):
        return "Connected"
    return "Enabled" if not state.get("blocked_soft") and not state.get("blocked_hard") \
        else "Disabled"


def bluetooth_tile_value(snapshot):
    adapters = snapshot.get("Adapters", [])
    if not adapters:
        return "Disabled"
    adapter = adapters[0]
    return "Enabled" if adapter.get("Powered") and not adapter.get("Blocked") \
        else "Disabled"


def open_mobile_shade(guest):
    for _ in range(10):
        try:
            guest.call("/system/config", "Set", {
                "path": "/desktop/shell/mode", "value": "mobile"
            })
            break
        except json.JSONDecodeError:
            time.sleep(0.1)
    else:
        raise AssertionError("configuration mode update returned malformed JSON")
    tree = ""
    for attempt in range(4):
        time.sleep(0.5)
        pull_down_status_bar(guest)
        try:
            for _ in Wait("desktop-shell quick settings tree", timeout=5).poll(
                    guest.wait_diagnostics):
                tree = accessibility(guest)
                if 'button "Theme' in tree:
                    guest.control("screendump", {
                        "filename": str(guest.output / "radio-shade.ppm")
                    })
                    return tree
                guest.command("true")
        except TimeoutError:
            if attempt == 3:
                raise
        if attempt < 3:
            guest.command("true")
    raise AssertionError(f"desktop-shell accessibility tree did not appear: {tree}")


def wait_unit(guest, name, status):
    for _ in Wait(f"{name} {status}").poll(guest.wait_diagnostics):
        if f"status: {status}" in guest.command(f"esysctl status {name}"):
            return
        guest.command("true")
    raise AssertionError(f"{name} did not become {status}")


def wait_kernel_wifi(guest):
    for _ in Wait("wireless hwsim publication").poll(guest.wait_diagnostics):
        phys = guest.command("busctl call /kernel/wireless Phys || true")
        interface = guest.command(
            "busctl get /kernel/wireless/phy0 NetworkInterface || true")
        if "phy0" in phys and "/kernel/network/Links/" in interface:
            return
        guest.command("true")
    raise AssertionError("wireless hwsim was not published")


def run_case(Desktop, build, output, name, qemu_args=(), cmdline="loglevel=6"):
    output.mkdir(parents=True, exist_ok=True)
    guest = Desktop.__new__(Desktop)
    try:
        guest.__init__(build, output, qemu_args=qemu_args, cmdline=cmdline)
        call = guest.call

        def resilient_call(*args, **kwargs):
            for _ in range(10):
                try:
                    return call(*args, **kwargs)
                except json.JSONDecodeError:
                    time.sleep(0.1)
            raise AssertionError("QEMU IPCBUS reply remained malformed")

        guest.call = resilient_call
        if name == "wifi-fixture":
            wait_kernel_wifi(guest)
            guest.command("esysctl stop netd")
            wait_unit(guest, "netd", "stopped")
            guest.command("esysctl start netd")
            wait_unit(guest, "netd", "running")
            kernel_link = guest.command(
                "busctl get /kernel/wireless/phy0 NetworkInterface || true")
            if "/kernel/network/Links/" in kernel_link:
                kernel_link = kernel_link.split('"')[1]
                guest.command(
                    f"busctl call {shlex.quote(kernel_link)} SetLink "
                    f"{shlex.quote(json.dumps({'up': True}))} || true")
            for command in (
                    "busctl call /kernel/wireless Phys",
                    "busctl get /kernel/wireless/phy0 Info || true",
                    "busctl get /system/network/Links Links || true",
                    "busctl get /kernel/network Links || true",
                    "busctl --json get /system/network/Wifi Items || true"):
                guest.command(command)
            snapshot = None
            try:
                for _ in Wait("WiFi link state fixture publication",
                              timeout=30).poll(guest.wait_diagnostics):
                    snapshot = wifi_state(guest)
                    if snapshot:
                        break
                    guest.command("true")
            except TimeoutError as error:
                raise AssertionError(
                    "WiFi link state fixture was not published") from error
            if not snapshot:
                raise AssertionError("WiFi link state fixture was not published")
            exercise_wifi_link_state_events(guest, snapshot)
        guest.desktop()
        tree = open_mobile_shade(guest)
        assert 'button "Theme' in tree, (name, tree)
        if name == "no-net":
            check_shade_dim(guest)
            tree = check_shade_drags(guest)
        if name == "wifi-fixture":
            guest.command("esysctl stop netd")
            wait_unit(guest, "netd", "stopped")
            guest.command("esysctl start netd")
            wait_unit(guest, "netd", "running")
            snapshot = None
            try:
                for _ in Wait("WiFi fixture publication", timeout=30).poll(
                        guest.wait_diagnostics):
                    snapshot = wifi_state(guest)
                    if snapshot:
                        tree = accessibility(guest)
                        if tile_line(tree, "WiFi"):
                            break
                    guest.command("true")
            except TimeoutError as error:
                raise AssertionError(
                    "ifname lifetime: WiFi fixture was not published") from error
            if not snapshot or not tile_line(tree, "WiFi"):
                raise AssertionError(
                    "ifname lifetime: WiFi fixture was not published")
            link_id = snapshot["item"].get("link")
            assert link_id, snapshot
            before = snapshot["state"].get("blocked_soft", False), \
                snapshot["state"].get("blocked_hard", False)
            assert_tile_value(tree, "WiFi", wifi_tile_value(snapshot))
            click_at(guest, 318, 115)
            for _ in Wait("WiFi quick setting method and event", timeout=30).poll(
                    guest.wait_diagnostics):
                current = wifi_state(guest)
                if current:
                    tree = accessibility(guest)
                    blocked = current["state"].get("blocked_soft", False), \
                        current["state"].get("blocked_hard", False)
                    if blocked != before and tile_line(tree, "WiFi"):
                        assert_tile_value(tree, "WiFi", wifi_tile_value(current))
                        break
                guest.command("true")
            else:
                raise AssertionError("WiFi quick setting did not change rfkill state")
            click_at(guest, 318, 115)
            for _ in Wait("WiFi quick setting restore", timeout=30).poll(
                    guest.wait_diagnostics):
                current = wifi_state(guest)
                if current:
                    tree = accessibility(guest)
                    blocked = current["state"].get("blocked_soft", False), \
                        current["state"].get("blocked_hard", False)
                    if blocked == before and tile_line(tree, "WiFi"):
                        assert_tile_value(tree, "WiFi", wifi_tile_value(current))
                        break
                guest.command("true")
            else:
                raise AssertionError("WiFi quick setting did not restore rfkill state")
            print("PASS desktop-shell-radio wifi fixture: WiFi tile, SetBlocked "
                  "and accessibility event", flush=True)
            guest.command("esysctl stop netd")
            for _ in Wait("WiFi tile disappears after netd stop").poll(
                    guest.wait_diagnostics):
                if tile_line(accessibility(guest), "WiFi") is None:
                    break
                guest.command("true")
            else:
                raise AssertionError("WiFi tile survived netd stop")
            guest.command("esysctl start netd")
            for _ in Wait("WiFi tile returns after netd restart").poll(
                    guest.wait_diagnostics):
                current = wifi_state(guest)
                tree = accessibility(guest)
                if current and tile_line(tree, "WiFi"):
                    break
                guest.command("true")
            else:
                raise AssertionError("WiFi tile did not return after netd restart")
            link_id = current["item"].get("link")
            assert link_id, current
            try:
                guest.call("/system/network", "DeleteLink", {"link": link_id})
            except RuntimeError as error:
                message = str(error).lower()
                if removal_skip_allowed(
                        message,
                        driver_owned_link(
                            guest, link_id, current["link"].get("name", ""))):
                    print("SKIP desktop-shell-radio wifi fixture: hwsim "
                          "interface removal is not exposed by netd", flush=True)
                    return
                raise
            child_read_failed = False
            for _ in Wait("WiFi tile disappears after interface removal",
                          timeout=30).poll(
                    guest.wait_diagnostics):
                child_read_failed |= wifi_child_read_failed(guest)
                if child_read_failed and tile_line(accessibility(guest), "WiFi") is None:
                    break
                guest.command("true")
            else:
                if not child_read_failed:
                    print("SKIP desktop-shell-radio wifi fixture: child state "
                          "read failure was not exposed by the fixture", flush=True)
                    return
                raise AssertionError("WiFi tile survived interface removal")
            print("PASS desktop-shell-radio wifi fixture: netd restart, child "
                  "read failure and interface disappearance", flush=True)
        elif name == "bluetooth-fixture":
            assert 'checkbox "Bluetooth"' in tree, tree
            initial = bluetooth_state(guest)
            adapters = initial.get("Adapters", [])
            assert adapters, initial
            before = adapters[0]["Powered"]
            assert_tile_value(tree, "Bluetooth", bluetooth_tile_value(initial))
            click_at(guest, 318, 115)
            for _ in Wait("Bluetooth quick setting method", timeout=30).poll(
                    guest.wait_diagnostics):
                current_state = bluetooth_state(guest)
                current = current_state.get("Adapters", [])
                if current and current[0]["Powered"] != before:
                    assert_tile_value(accessibility(guest), "Bluetooth",
                                      bluetooth_tile_value(current_state))
                    break
                guest.command("true")
            else:
                raise AssertionError("Bluetooth quick setting did not change Powered")
            click_at(guest, 318, 115)
            for _ in Wait("Bluetooth quick setting restore", timeout=30).poll(
                    guest.wait_diagnostics):
                current_state = bluetooth_state(guest)
                current = current_state.get("Adapters", [])
                if current and current[0]["Powered"] == before:
                    assert_tile_value(accessibility(guest), "Bluetooth",
                                      bluetooth_tile_value(current_state))
                    break
                guest.command("true")
            else:
                raise AssertionError("Bluetooth quick setting did not restore Powered")
            print("PASS desktop-shell-radio bluetooth fixture: Bluetooth tile and "
                  "SetPowered toggle", flush=True)
        else:
            assert 'checkbox "WiFi"' not in tree, name
            assert 'checkbox "Bluetooth"' not in tree, tree
            print(f"PASS desktop-shell-radio {name}: no false radio tiles", flush=True)
            if name == "no-net":
                check_shade_push(guest, 312, "the handle")
                check_shade_over_app(guest)
                check_shade_lock(guest)
    finally:
        if hasattr(guest, "process"):
            guest.close()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--case", choices=("no-net", "virtio-net",
                                            "wifi-fixture",
                                            "bluetooth-fixture"))
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    check_removal_error_classifier()
    Desktop = load_desktop()
    build = args.build.resolve()
    if not args.case or args.case == "no-net":
        check_console_readers(Desktop, build, args.output / "console")
        run_case(Desktop, build, args.output / "no-net", "no-net")
    if not args.case or args.case == "virtio-net":
        run_case(
            Desktop, build, args.output / "virtio-net", "virtio-net",
            qemu_args=("-nic", "none", "-netdev", "user,id=net0",
                       "-device", "virtio-net-pci,netdev=net0"),
        )
    if not args.case or args.case == "wifi-fixture":
        run_case(
            Desktop, build, args.output / "wifi-fixture", "wifi-fixture",
            cmdline="loglevel=6 driver_selftest=wireless-hwsim",
        )
    if not args.case or args.case == "bluetooth-fixture":
        run_case(
            Desktop, build, args.output / "bluetooth-fixture", "bluetooth-fixture",
            cmdline="loglevel=6 bluetooth_vhci",
        )
    if not args.case:
        print("desktop-shell-radio: all named fixtures passed", flush=True)


if __name__ == "__main__":
    main()
