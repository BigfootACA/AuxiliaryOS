#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Check scene sequencing and failure cleanup with the real guest shell."""

import argparse
import importlib.util
import os
from pathlib import Path
import re
import shutil
import subprocess


ROOT = Path(__file__).resolve().parent.parent
spec = importlib.util.spec_from_file_location("benchmark", ROOT / "utils/test-lvgl-benchmark.py")
benchmark = importlib.util.module_from_spec(spec)
spec.loader.exec_module(benchmark)


def prepare(build, output):
    fixture = output / "fixture"
    fixture.mkdir()
    (fixture / "kernel.kern").symlink_to(build / "kernel.kern")
    archive = fixture / "test-initramfs.cpio"
    shutil.copyfile(build / "test-initramfs.cpio", archive)
    files = fixture / "root"
    mocks = files / "scene-test"
    mocks.mkdir(parents=True)
    driver = files / "scene-test/driver.sh"
    source = (ROOT / "utils/test-lvgl-gfx2d-scenes.sh").read_text()
    functions = ['record(){\n'
                 ' while ! /bin/mkdir /scene-test/lock 2>/dev/null;do true;done\n'
                 ' printf "SCENE_EVENT %s\\t%s\\t%s\\n" "$1" "$AUX_LV_GFX2D" "$2" >> /scene-test/events\n'
                 ' /bin/rmdir /scene-test/lock\n}\n']
    for name in ("esysctl", "pidof", "sleep", "kill", "busctl", "screenshot",
                 "desktop-session", "settings", "file-manager", "touch-test", "lvgl-benchmark"):
        alias = name.replace("-", "_")
        source = source.replace(name, alias)
        text = f'{alias}(){{\nrecord {name} "$*"\n'
        if name == "pidof":
            text += "false\n"
        elif name == "screenshot":
            text += ('if [ "$SCENE_TEST_FAIL" = screenshot ] && '
                     '[ "$1" = /tmp/lvgl-gpu-run/gpu-files.png ];then false;else true;fi\n')
        elif name == "busctl":
            text += ('if [ "$*" = "--json get /desktop/session DesktopShown" ];then\n'
                     ' printf \'{"value":1}\\n\'\nfi\ntrue\n')
        elif name in ("settings", "file-manager", "touch-test", "lvgl-benchmark"):
            text += ('if [ "$SCENE_TEST_FAIL" != present ];then\n'
                     ' printf "lvgl-app: first present fixture\\n"\nfi\ntrue\n')
        else:
            text += "true\n"
        functions.append(text + "}\n")
    # The guest has no shebang dispatch or hyphens in function names.
    driver.write_text(source)
    (mocks / "mock.sh").write_text("\n".join(functions))
    names = sorted(str(path.relative_to(files)) for path in files.rglob("*"))
    subprocess.run(["cpio", "--quiet", "-o", "-H", "newc", "-A", "-F", str(archive)],
                   cwd=files, input=("\n".join(names) + "\n").encode(), check=True)
    return fixture


def run(guest, failure, args=""):
    result = guest.command(
        f"SCENE_TEST_FAIL={failure} sh -c 'set -- {args}; . /scene-test/mock.sh; "
        ". /scene-test/driver.sh' >/scene-test/driver.log 2>&1; "
        "echo SCENE_STATUS:$?; true", timeout=120,
    )
    status = re.search(r"SCENE_STATUS:(\d+)", result)
    assert status, result
    log = guest.command("cat /scene-test/driver.log").replace("\r", "")
    (guest.output / f"{failure}-driver.log").write_text(log)
    assert not re.search(r"(?:^|\n)sh: ", log), log
    text = guest.command("cat /scene-test/events").replace("\r", "")
    events = [line.removeprefix("SCENE_EVENT ").split("\t")
              for line in text.splitlines() if line.startswith("SCENE_EVENT ")]
    return int(status[1]), events


def check(guest, output):
    status, events = run(guest, "none")
    assert status == 0, guest.command("cat /scene-test/driver.log")
    ready = [entry for entry in events if entry[0] == "busctl" and
             entry[2] == "--json get /desktop/session DesktopShown"]
    assert len(ready) == 2, ready
    programs = [entry for entry in events if entry[0] == "lvgl-benchmark"]
    for mode in ("", "0"):
        scenes = [entry[2].split()[1] for entry in programs
                  if entry[1] == mode and entry[2].startswith("--scene ")]
        assert scenes == [str(index) for index in range(16)], (mode, scenes)
    repeats = [entry for entry in programs if entry[2].startswith("--repeat ")]
    assert len(repeats) == 1 and repeats[0][1] == "" and repeats[0][2].split()[1] == "9"
    shots = [entry[2] for entry in events if entry[0] == "screenshot"]
    assert len(shots) == 56, shots
    log = guest.command("cat /scene-test/driver.log").replace("\r", "")
    for mode in ("gpu", "cpu"):
        for name in ("settings", "files", "touch", "benchmark-0", "benchmark-15"):
            assert (f"LVGL_EVIDENCE_FILE /tmp/lvgl-gpu-run/{mode}-{name}.log\n"
                    "lvgl-app: first present fixture\n") in log, log
    for index in range(1, 11):
        assert shots.count(f"/tmp/lvgl-gpu-run/animation-{index}.png") == 1
    (output / "success-events.txt").write_text(repr(events) + "\n")
    print("PASS guest sh: scene ranges, automatic/software modes, streamed logs and soak samples", flush=True)
    guest.command("rm /scene-test/events")
    status, events = run(guest, "screenshot")
    assert status == 1, status
    assert any(entry[0] == "screenshot" and entry[2].endswith("gpu-files.png") for entry in events)
    assert not any(entry[0] in ("lvgl-benchmark", "touch-test") for entry in events)
    kills = [entry[2] for entry in events if entry[0] == "kill" and entry[2].startswith("-TERM ")]
    assert len(kills) == 3, kills
    (output / "failure-events.txt").write_text(repr(events) + "\n")
    print("PASS guest sh: failed capture stops later scenes and cleans owned children", flush=True)
    guest.command("rm /scene-test/events")
    status, events = run(guest, "present")
    assert status == 1, status
    shots = [entry[2] for entry in events if entry[0] == "screenshot"]
    assert shots == ["/tmp/lvgl-gpu-run/gpu-shell.png"], shots
    assert not any(entry[0] == "lvgl-benchmark" for entry in events)
    (output / "present-events.txt").write_text(repr(events) + "\n")
    print("PASS guest sh: missing first present is bounded and prevents stale captures", flush=True)
    for mode in ("gpu", "cpu"):
        guest.command("rm /scene-test/events")
        status, events = run(guest, "none", f"--{mode} --no-soak")
        assert status == 0, guest.command("cat /scene-test/driver.log")
        programs = [entry for entry in events if entry[0] == "lvgl-benchmark"]
        assert len(programs) == 16, programs
        assert all(entry[1] == ("" if mode == "gpu" else "0") for entry in programs)
        assert all(entry[2].startswith("--scene ") for entry in programs)
        assert not any(entry[0] == "sleep" and entry[2] == "60" for entry in events)
        print(f"PASS guest sh: {mode} scenes run alone without the long soak", flush=True)
    guest.command("rm /scene-test/events")
    status, events = run(guest, "none", "--still")
    assert status == 0, guest.command("cat /scene-test/driver.log")
    programs = [entry for entry in events if entry[0] == "lvgl-benchmark"]
    assert len(programs) == 32 and all(entry[2].endswith(" --still") for entry in programs)
    assert not any(entry[0] == "sleep" and entry[2] == "60" for entry in events)
    print("PASS guest sh: both still-image passes stop each owned scene after capture", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", default=os.environ.get("O", "build-codex"))
    parser.add_argument("--output", required=True)
    args = parser.parse_args()
    build, output = Path(args.build).resolve(), Path(args.output).resolve()
    output.mkdir(parents=True, exist_ok=True)
    fixture = prepare(build, output)
    guest = None
    try:
        guest = benchmark.Desktop.__new__(benchmark.Desktop)
        guest.__init__(fixture, output)
        check(guest, output)
        guest.poweroff()
    finally:
        if guest:
            guest.close()


if __name__ == "__main__":
    main()
