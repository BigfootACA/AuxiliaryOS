#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Exercise shrink guard rejection paths with a disposable QEMU disk."""

import argparse
from concurrent.futures import ThreadPoolExecutor
import errno
import hashlib
import importlib.util
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import threading

BLOCK = 4096
UUID = "3a725871-8540-4b39-aec7-2f487d2ab444"


def read_at(path, offset, size):
    with path.open("rb") as stream:
        stream.seek(offset)
        return stream.read(size)


def run(*args):
    subprocess.run(args, check=True, timeout=120)


def seed(work):
    original = work / "original.img"
    tree = work / "tree"
    tree.mkdir()
    (tree / "probe").write_bytes(bytes(range(256)) * 32)
    with original.open("wb") as stream:
        stream.truncate(128 * 1024 * 1024)
    run("mkfs.f2fs", "-q", "-f", "-U", UUID, original)
    run("sload.f2fs", "-f", tree, original)
    return original


def boot(build, disk, case, extra="", key=None):
    accel = os.environ.get("QEMU_ACCEL", "tcg")
    cmd = [os.environ.get("QEMU", "qemu-system-aarch64"),
           "-machine", "virt,virtualization=off", "-accel", accel,
           "-cpu", "host" if accel == "kvm" else "cortex-a72",
           "-smp", "2", "-m", "768", "-nographic", "-monitor", "none",
           "-no-reboot", "-nic", "none", "-kernel", build / "kernel.kern",
           "-initrd", build / "test-initramfs.cpio",
           "-drive", f"if=none,id=fixture,file={disk},format=raw,cache=directsync",
           "-device", "virtio-blk-pci,drive=fixture",
           "-append", "loglevel=6 usb_gadget_functions=adb kernel_only_test "
           f"driver_selftest={case} {extra}"]
    if key:
        cmd += ["-drive", f"if=none,id=keys,file={key},format=raw,readonly=on",
                "-device", "virtio-blk-pci,drive=keys"]
    return cmd


def guest(case, build, image, log, extra="", marker=None, key=None):
    with log.open("w") as stream, subprocess.Popen(
            boot(build, image, case, extra, key), stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT, text=True, errors="replace") as proc:
        timeout = int(os.environ.get("WP3B_TIMEOUT", "300"))
        timer = threading.Timer(timeout, proc.kill)
        timer.start()
        hit = False
        try:
            for line in proc.stdout:
                stream.write(line)
                if marker and marker in line:
                    hit = True
                    proc.kill()
                    break
            status = proc.wait()
        finally:
            timer.cancel()
        if marker and not hit:
            raise RuntimeError(f"cut not reached, see {log}")
        if not marker and status:
            raise RuntimeError(f"QEMU exited {status}, see {log}")
    return log.read_text(errors="replace")


def legacy_restore(build, work, original, disk):
    # Legacy redo only fixes geometry; bytes in the inactive pack stay changed.
    main, per = (struct.unpack("<I", read_at(original, 1024 + offset, 4))[0]
                 for offset in (92, 24))
    sections = (20480 - main) // (512 * per)
    shutil.copyfile(original, disk)
    spec = importlib.util.spec_from_file_location("legacy", Path(__file__).with_name("f2fs-shrink.py"))
    legacy = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(legacy)
    legacy.prepare_default_key_image(disk, None)
    guest("f2fs-shrink-image", build, disk, work / "legacy-cut.log",
          f"f2fs_shrink_sections={sections} f2fs_shrink_cut=6", "F2FS shrink cut 6")
    result = guest("f2fs-shrink-image", build, disk, work / "legacy-recover.log",
                   "f2fs_shrink_sections=0")
    if "F2FS shrink result" not in result:
        raise RuntimeError("legacy recovery did not complete")
    same = read_at(disk, 0, main * BLOCK) == read_at(original, 0, main * BLOCK)
    print(f"WP3b interrupted metadata rollback {'PASS' if same else 'FAIL'}: "
          f"metadata bytes restored={same}")
    return same


def copy_image(source, target):
    run("cp", "--reflink=auto", "--sparse=always", source, target)


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def transaction(build, image, log, action, identity, target=20480, cut=0, trace=False,
                key=None, recover_oracle=False):
    extra = f"wp3b_action={action} wp3b_target={target} wp3b_sha={identity} wp3b_cut={cut}"
    if trace:
        extra += " wp3b_trace=1"
    if key or recover_oracle:
        extra += " wp3b_oracle=1"
    result = guest("f2fs-shrink-guard-transaction", build, image, log, extra,
                   f"WP3b cut {cut}\n" if cut else None, key)
    if cut:
        return result, None, None
    match = re.search(rf"WP3b transaction {action} result=(\d+) steps=(\d+)", result)
    if not match:
        raise RuntimeError(f"transaction did not finish, see {log}")
    return result, int(match[1]), int(match[2])


def protected_regions(trace):
    metadata = re.search(r"WP3b metadata blocks (\d+)", trace)
    live = [(int(start), int(count)) for start, count in re.findall(r"WP3b live (\d+) (\d+)", trace)]
    if not metadata or not live:
        raise RuntimeError("missing original protected-region enumeration")
    return [(0, int(metadata[1]))] + live


def check_protected(original, image, protected):
    for start, count in protected:
        if read_at(original, start * BLOCK, count * BLOCK) != read_at(image, start * BLOCK, count * BLOCK):
            raise RuntimeError(f"block bytes changed in protected region {start}+{count}")


def journal_layout(image, new_blocks, old_blocks):
    best = None
    for block in range(new_blocks, old_blocks, 512):
        page = read_at(image, block * BLOCK, BLOCK)
        if page[:8] != b"F2FSJNL1":
            continue
        generation = struct.unpack_from("<Q", page, 16)[0]
        if best is None or generation > best[0]:
            best = generation, block, page
    if best is None:
        raise RuntimeError("shrink journal not found in tail")
    generation, block, page = best
    u32 = lambda offset: struct.unpack_from("<I", page, offset)[0]
    u64 = lambda offset: struct.unpack_from("<Q", page, offset)[0]
    backup = u32(124)
    logs = u32(128)
    copy = u32(156)
    segments = [u32(160 + 4 * index) for index in range(backup + 2 * logs)]
    return {
        "block": block,
        "generation": generation,
        "backup": backup,
        "logs": logs,
        "records": u32(136),
        "copy": copy,
        "segments": segments,
    }


def journal_records(image, new_blocks, old_blocks):
    layout = journal_layout(image, new_blocks, old_blocks)
    records = []
    for index in range(layout["records"]):
        page_index = 1 + index // 84
        slot = index % 84
        segment = layout["segments"][layout["backup"] + layout["copy"] * layout["logs"] +
                                      page_index // 512]
        page = read_at(image, (segment + page_index % 512) * BLOCK, BLOCK)
        sequence, block, length, kind = struct.unpack_from("<QIHH", page, 24 + slot * 48)
        records.append((sequence, block, length, kind))
    return layout, records


def recovery_tests(build, work, original, shrunk, protected, identity, target, args):
    failures = 0
    old_blocks = struct.unpack_from("<Q", read_at(original, 1024 + 36, 8))[0]

    def report(name, ok, detail=""):
        nonlocal failures
        if not ok:
            failures += 1
        print(f"WP3b recovery {name} {'PASS' if ok else 'FAIL'}{detail}", flush=True)

    three = work / "recover-three.img"
    copy_image(shrunk, three)
    recover_steps = 0
    try:
        for index in range(1, 4):
            _, status, steps = transaction(build, three, work / f"recover-three-{index}.log",
                                           "recover", identity, target=target)
            if index == 1:
                recover_steps = steps
            if status:
                raise RuntimeError(f"recover {index} returned {status}")
            check_protected(original, three, protected)
        report("three-times", True, f" steps={recover_steps}")
    except Exception as error:
        report("three-times", False, f" {error}")
    three.unlink()

    corrupt = work / "recover-corrupt.img"
    copy_image(shrunk, corrupt)
    try:
        layout = journal_layout(corrupt, target, old_blocks)
        backup_segment = layout["segments"][0]
        with corrupt.open("r+b") as stream:
            stream.seek((backup_segment + 1) * BLOCK + 37)
            byte = stream.read(1)
            stream.seek((backup_segment + 1) * BLOCK + 37)
            stream.write(bytes([byte[0] ^ 0xff]))
        before = digest(corrupt)
        _, status, _ = transaction(build, corrupt, work / "recover-corrupt.log",
                                   "recover", identity, target=target)
        if status not in (errno.EUCLEAN, errno.ESTALE):
            raise RuntimeError(f"corrupt backup returned {status}")
        if digest(corrupt) != before:
            raise RuntimeError("corrupt backup recovery wrote bytes")
        report("corrupt-backup", True, f" status={status}, zero writes")
    except Exception as error:
        report("corrupt-backup", False, f" {error}")
    corrupt.unlink()

    if args.recover_double_cuts:
        twice = work / "recover-twice.img"
        copy_image(shrunk, twice)
        cuts = args.recover_double_cuts
        try:
            for index, cut in enumerate(cuts, 1):
                transaction(build, twice, work / f"recover-twice-cut-{index}.log",
                            "recover", identity, target=target, cut=cut)
            _, status, _ = transaction(build, twice, work / "recover-twice-final.log",
                                       "recover", identity, target=target)
            if status:
                raise RuntimeError(f"final recover returned {status}")
            check_protected(original, twice, protected)
            report("double-cut", True, f" cuts={cuts}, final recover=0")
        except Exception as error:
            report("double-cut", False, f" {error}")
        twice.unlink()

    if args.recover_cut_all or args.recover_cuts:
        if not recover_steps:
            report("cut-matrix", False, " recovery probe did not run")
        else:
            cuts = list(range(1, recover_steps + 1)) if args.recover_cut_all else args.recover_cuts
            jobs = int(os.environ.get("WP3B_JOBS", "4"))

            def check(cut):
                image = work / f"recover-cut-{cut}.img"
                cut_log = work / f"recover-cut-{cut}.log"
                final_log = work / f"recover-cut-{cut}-final.log"
                copy_image(shrunk, image)
                transaction(build, image, cut_log, "recover", identity, target=target, cut=cut)
                _, state, _ = transaction(build, image, final_log, "recover", identity, target=target)
                if state:
                    raise RuntimeError(f"final recover returned {state}, see {final_log}")
                check_protected(original, image, protected)
                image.unlink()
                if cut not in (cuts[0], cuts[-1]):
                    cut_log.unlink()
                    final_log.unlink()
                return cut

            try:
                with ThreadPoolExecutor(max_workers=jobs) as pool:
                    for cut in pool.map(check, cuts):
                        if cut == 1 or cut == cuts[-1] or cut % 100 == 0:
                            print(f"WP3b recovery cut {cut}/{recover_steps} PASS", flush=True)
                report("cut-matrix", True, f" {len(cuts)} cuts")
            except Exception as error:
                report("cut-matrix", False, f" {error}")

    if args.mark_distinction:
        marked = work / "mark-distinction.img"
        copy_image(shrunk, marked)
        try:
            _, status, _ = transaction(build, marked, work / "mark-recover.log",
                                       "recover", identity, target=target)
            if status:
                raise RuntimeError(f"recover returned {status}")
            _, status, _ = transaction(build, marked, work / "mark-rollback.log",
                                       "mark", identity, target=target)
            if status:
                raise RuntimeError(f"mark after rollback returned {status}")
            layout, records = journal_records(marked, target, old_blocks)
            kinds = {record[3] for record in records}
            if 4 not in kinds or 5 not in kinds:
                raise RuntimeError(f"journal kinds do not distinguish verification: {sorted(kinds)}")
            _, status, _ = transaction(build, marked, work / "mark-again.log",
                                       "mark", identity, target=target)
            if status != errno.EALREADY:
                raise RuntimeError(f"second rollback mark returned {status}")
            report("mark-distinction", True, f" kinds={sorted(kinds)}")
        except Exception as error:
            report("mark-distinction", False, f" {error}")
        marked.unlink()

    return failures


def cut_matrix(build, work, original, requested, only_normal, args=None):
    ident = hashlib.sha256(read_at(original, 0, BLOCK)).hexdigest()
    complete = work / "complete.img"
    shrunk = work / "shrunk.img"
    copy_image(original, complete)
    trace, status, steps = transaction(build, complete, work / "complete.log", "run", ident, trace=True)
    if status or not steps:
        raise RuntimeError(f"guarded shrink failed, see {work / 'complete.log'}")
    protected = protected_regions(trace)
    copy_image(complete, shrunk)
    print(f"WP3b guarded normal PASS: {steps} writes/flushes; "
          f"{protected[0][1]} metadata and {sum(n for _, n in protected[1:])} original SIT-live blocks", flush=True)

    if not (args and args.skip_baseline_recovery):
        outside = work / "outside.img"
        copy_image(complete, outside)
        with outside.open("r+b") as stream:
            stream.seek(2 * BLOCK)
            stream.write(b"foreign metadata")
        before = digest(outside)
        _, status, _ = transaction(build, outside, work / "outside.log", "recover", ident)
        if status != errno.ESTALE or digest(outside) != before:
            raise RuntimeError("recovery accepted an unproven metadata write")
        outside.unlink()
        print("WP3b outsider write PASS: ESTALE and zero recovery writes", flush=True)
        _, status, _ = transaction(build, complete, work / "recovered-complete.log", "recover", ident)
        if status:
            raise RuntimeError("keyless rollback of completed shrink failed")
        check_protected(original, complete, protected)
        _, status, _ = transaction(build, complete, work / "recovered-again.log", "recover", ident)
        if status:
            raise RuntimeError("keyless rollback was not idempotent")
        check_protected(original, complete, protected)
    complete.unlink()
    recovery_failures = recovery_tests(build, work, original, shrunk, protected, ident, 20480,
                                        args) if args and (args.only_recovery or args.recover_cut_all or
                                                           args.recover_cuts or args.recover_double_cuts or
                                                           args.mark_distinction) else 0
    shrunk.unlink()
    if recovery_failures:
        raise RuntimeError(f"{recovery_failures} recovery tests failed")
    if only_normal or (args and args.only_recovery):
        return
    cuts = requested or list(range(1, steps + 1))
    if any(cut < 1 or cut > steps for cut in cuts):
        raise RuntimeError("requested cut outside the transaction")

    def check(cut):
        image = work / f"cut-{cut}.img"
        cut_log = work / f"cut-{cut}.log"
        recover_log = work / f"recover-{cut}.log"
        copy_image(original, image)
        transaction(build, image, cut_log, "run", ident, cut=cut)
        _, state, writes = transaction(build, image, recover_log, "recover", ident)
        if state not in (0, errno.ENOENT) or (state == errno.ENOENT and writes):
            raise RuntimeError(f"keyless rollback failed at cut {cut}: {state}, see {recover_log}")
        check_protected(original, image, protected)
        image.unlink()
        if cut not in (cuts[0], cuts[-1]):
            cut_log.unlink()
            recover_log.unlink()
        return cut, state

    with ThreadPoolExecutor(max_workers=2) as pool:
        for cut, state in pool.map(check, cuts):
            print(f"WP3b cut {cut}/{steps} PASS: keyless recover={state}, protected bytes identical", flush=True)


def oracle_run(build, work, artifacts, oracle_script):
    key = work / "test-key.img"
    key.write_bytes(bytes.fromhex((artifacts / "dm-key.hex").read_text().strip()).ljust(BLOCK, b"\0"))
    key.chmod(0o400)
    sample = work / "android.img"
    pinned = work / "android-pinned.img"
    for image in (sample, pinned):
        copy_image(artifacts / image.name, image)
    ident = hashlib.sha256(read_at(sample, 0, BLOCK)).hexdigest()
    before = digest(sample)
    _, status, _ = transaction(build, sample, work / "below-minimum.log", "run", ident, target=16384, key=key)
    if status != errno.ENOSPC or digest(sample) != before:
        raise RuntimeError("below-minimum target did not fail without writing")
    print("WP3b oracle below S6 bound PASS: 16384 returned ENOSPC; bytes unchanged", flush=True)
    before = digest(pinned)
    pinned_id = hashlib.sha256(read_at(pinned, 0, BLOCK)).hexdigest()
    _, status, _ = transaction(build, pinned, work / "pinned.log", "run", pinned_id, target=16896, key=key)
    if status != errno.EBUSY or digest(pinned) != before:
        raise RuntimeError(f"pinned-tail image did not fail without writing, status={status}")
    print("WP3b oracle pinned tail PASS: EBUSY; bytes unchanged", flush=True)
    trace, status, _ = transaction(build, sample, work / "oracle-shrink.log", "run", ident, target=16896, trace=True, key=key)
    if status:
        raise RuntimeError(f"guarded oracle shrink failed: {status}, see {work / 'oracle-shrink.log'}")
    ack_path = work / "ack/arch/arm64/boot"
    ack_path.mkdir(parents=True)
    (ack_path / "Image").symlink_to(artifacts / "ack/arch/arm64/boot/Image")
    (work / "oracle.cpio.gz").symlink_to(artifacts / "oracle.cpio.gz")
    run("bash", oracle_script, work, "verify", sample)
    _, status, _ = transaction(build, sample, work / "oracle-recover.log", "recover", ident,
                               target=16896, recover_oracle=True)
    if status:
        raise RuntimeError(f"keyless oracle rollback failed: {status}")
    check_protected(artifacts / sample.name, sample, protected_regions(trace))
    run("bash", oracle_script, work, "verify", sample)
    print("WP3b oracle PASS: ACK verified both the shrunk and keylessly restored image", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path)
    parser.add_argument("work", type=Path)
    parser.add_argument("--legacy-restore", action="store_true")
    parser.add_argument("--only-negative", action="store_true")
    parser.add_argument("--only-normal", action="store_true")
    parser.add_argument("--only-recovery", action="store_true")
    parser.add_argument("--skip-baseline-recovery", action="store_true")
    parser.add_argument("--cuts", type=int, nargs="+")
    parser.add_argument("--recover-cuts", type=int, nargs="+")
    parser.add_argument("--recover-cut-all", action="store_true")
    parser.add_argument("--recover-double-cuts", type=int, nargs=2)
    parser.add_argument("--mark-distinction", action="store_true")
    parser.add_argument("--oracle", type=Path)
    parser.add_argument("--ack-script", type=Path)
    args = parser.parse_args()
    args.work.mkdir(parents=True, exist_ok=False)
    if args.oracle:
        if not args.ack_script:
            parser.error("--oracle requires --ack-script")
        oracle_run(args.build, args.work, args.oracle, args.ack_script)
        return 0
    original = seed(args.work)
    disk = args.work / "test.img"
    shutil.copyfile(original, disk)
    result = guest("f2fs-shrink-guard-negative", args.build, disk, args.work / "negative.log")
    checks = re.findall(r"WP3b ([^\n]+)", result)
    for line in checks:
        print(f"WP3b {line}")
    if len(checks) != 6:
        raise RuntimeError("rejection cases did not all run")
    ok = not any(" FAIL " in line for line in checks)
    if args.legacy_restore:
        ok = legacy_restore(args.build, args.work, original, disk) and ok
    elif ok and not args.only_negative:
        cut_matrix(args.build, args.work, original, args.cuts, args.only_normal, args)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
