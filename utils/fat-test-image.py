#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Create and verify the FAT regression disk used by the QEMU suite."""

from pathlib import Path
import argparse
import errno
import os
import shutil
import struct
import subprocess
import tempfile


PARTITIONS = (
    {
        "name": "fat12",
        "start": 2048,
        "sectors": 4096,
        "mkfs": ("-F", "12", "-S", "512", "-s", "1", "-r", "224"),
        "kind": 12,
        "bps": 512,
        "cluster": 512,
    },
    {
        "name": "fat16",
        "start": 8192,
        "sectors": 32768,
        "mkfs": ("-F", "16", "-S", "512", "-s", "8"),
        "kind": 16,
        "bps": 512,
        "cluster": 4096,
    },
    {
        "name": "fat32",
        "start": 40960,
        "sectors": 81920,
        "mkfs": ("-F", "32", "-S", "512", "-s", "1"),
        "kind": 32,
        "bps": 512,
        "cluster": 512,
        "stale_fsinfo": True,
    },
    {
        "name": "fat16-4kn",
        "start": 122880,
        "sectors": 40960,
        "mkfs": ("-F", "16", "-S", "4096", "-s", "1"),
        "kind": 16,
        "bps": 4096,
        "cluster": 4096,
    },
    {
        "name": "native-fat16",
        "start": 163840,
        "sectors": 40960,
        "kind": 16,
        "bps": 4096,
        "cluster": 4096,
    },
    {
        "name": "native-fat32",
        "start": 204800,
        "sectors": 81920,
        "kind": 32,
        "bps": 512,
        "cluster": 512,
    },
    {
        "name": "native-fat16-1kn",
        "start": 286720,
        "sectors": 20480,
        "kind": 16,
        "bps": 1024,
        "cluster": 1024,
    },
    {
        "name": "native-fat16-2kn",
        "start": 307200,
        "sectors": 24576,
        "kind": 16,
        "bps": 2048,
        "cluster": 2048,
    },
    {
        "name": "fat32-stale",
        "start": 331776,
        "sectors": 81920,
        "mkfs": ("-F", "32", "-S", "512", "-s", "1"),
        "kind": 32,
        "bps": 512,
        "cluster": 512,
        "plausible_fsinfo": True,
        "stale_only": True,
    },
)

HOST_PATTERN_SIZE = 65537
GUEST_PATTERN_SIZE = 131073
FRAGMENT_SIZE = 262144

CRASH_COMMITTED_SIZE = 512
CRASH_GROW_SIZE = 512
CRASH_GROW_APPEND = 512
CRASH_TRUNC_SIZE = 9 * 512
CRASH_TRUNC_NEW = 2 * 512
CRASH_RENAME_SIZE = 1024
CRASH_CREATE_SIZE = 700
CRASH_UNLINK_SIZE = 1024
CRASH_GROW_NAME = "GROW.BIN"
CRASH_TRUNC_NAME = "TRUNC.BIN"
CRASH_COMMITTED_NAME = "COMMITTED.BIN"
CRASH_CREATE_NAME = "CREATED.BIN"
CRASH_UNLINK_NAME = "UNLINK.BIN"
CRASH_MKDIR_NAME = "NEWDIR"
CRASH_RENAME_SRC = "multi-slot-rename-source-file-one-with-extra-characters.dat"
CRASH_RENAME_DST = "multi-slot-rename-destination-file-two-with-extra-characters.dat"
CRASH_TYPES = {
    12: {
        # More than 4011 data clusters: FAT[682] spans bytes 1023 and
        # 1024, and cluster 4011 is in range to expose a torn link.
        "sectors": 4096,
        "mkfs": ("-F", "12", "-S", "512", "-s", "1", "-r", "224"),
    },
    16: {
        "sectors": 8192,
        "mkfs": ("-F", "16", "-S", "512", "-s", "1"),
    },
    32: {
        "sectors": 73728,
        "mkfs": ("-F", "32", "-S", "512", "-s", "1"),
    },
}
CRASH_OPS = ("g", "r", "t", "c", "u", "m")
CRASH_MODES = ("w", "f", "r")
CRASH_MAX_POINTS = {
    12: {"g": 8, "r": 21, "t": 23, "c": 13, "u": 5, "m": 7},
    16: {"g": 8, "r": 19, "t": 17, "c": 13, "u": 5, "m": 7},
    32: {"g": 8, "r": 19, "t": 17, "c": 13, "u": 5, "m": 7},
}
CRASH_DISKS = (
    {"suffix": "a", "types": (12,)},
    {"suffix": "b", "types": (16,)},
    {"suffix": "c", "types": (32,)},
)


def pattern(size, salt=0):
    return bytes((i * 37 + (i >> 8) * 11 + salt) & 255 for i in range(size))


def crash_pattern(size, multiplier, addend):
    return bytes((i * multiplier + addend) & 255 for i in range(size))


def run(command, **kwargs):
    # In another character set mcopy stores the wrong long names.
    environment = {**os.environ, "LC_ALL": "C.UTF-8"}
    subprocess.run(command, check=True, env=environment, **kwargs)


def require_tools():
    for tool in ("dd", "fsck.fat", "mcopy", "mkfs.fat", "sfdisk", "truncate"):
        if not shutil.which(tool):
            raise SystemExit(f"missing required tool: {tool}")


def partition_image(disk, item, output):
    run(
        [
            "dd",
            f"if={disk}",
            f"of={output}",
            "bs=512",
            f"skip={item['start']}",
            f"count={item['sectors']}",
            "status=none",
        ]
    )


def write_partition(disk, item, image):
    run(
        [
            "dd",
            f"if={image}",
            f"of={disk}",
            "bs=512",
            f"seek={item['start']}",
            "conv=notrunc",
            "status=none",
        ]
    )


def make_host_tree(root):
    deep = root / "deep"
    nested = deep / "nested" / "level1" / "level2"
    conflict = root / "conflict"
    nested.mkdir(parents=True)
    conflict.mkdir()
    (root / "readme.txt").write_text("host fat fixture\n")
    (root / "host-pattern.bin").write_bytes(pattern(HOST_PATTERN_SIZE))
    (deep / "Ünicode 檔案.txt").write_text("unicode host fixture\n")
    (nested / "leaf.txt").write_text("nested host fixture\n")
    (conflict / "first long filename.txt").write_text("first conflict\n")
    (conflict / "second long filename.bin").write_bytes(b"second conflict\n")
    (root / "UPPER.TXT").write_text("upper host fixture\n")
    (root / "lower.txt").write_text("lower host fixture\n")


def create(disk):
    disk = disk.resolve()
    disk.parent.mkdir(parents=True, exist_ok=True)
    with disk.open("wb") as stream:
        stream.truncate((PARTITIONS[-1]["start"] + PARTITIONS[-1]["sectors"] + 2048) * 512)
    table = ["label: gpt", "unit: sectors", ""]
    for item in PARTITIONS:
        table.append(f"{item['start']},{item['sectors']}")
    run(["sfdisk", "--quiet", str(disk)], input="\n".join(table) + "\n", text=True)
    with tempfile.TemporaryDirectory(prefix="fat-test-", dir=disk.parent) as temporary:
        work = Path(temporary)
        root = work / "root"
        root.mkdir()
        make_host_tree(root)
        for item in PARTITIONS:
            if "mkfs" not in item:
                continue
            image = work / f"{item['name']}.img"
            image.touch()
            run(["truncate", "-s", str(item["sectors"] * 512), str(image)])
            run(
                [
                    "mkfs.fat",
                    *item["mkfs"],
                    "-n",
                    item["name"].upper()[:11],
                    str(image),
                ],
                stdout=subprocess.DEVNULL,
            )
            sources = [str(path) for path in sorted(root.iterdir())]
            run(["mcopy", "-s", "-i", str(image), *sources, "::/"])
            if item.get("stale_fsinfo"):
                inject_stale_fsinfo(image)
            if item.get("plausible_fsinfo"):
                inject_plausible_fsinfo(image)
            write_partition(disk, item, image)
    print(
        f"created {disk}: {len(PARTITIONS)} partitions, "
        f"{disk.stat().st_size} bytes"
    )


def bpb(image):
    boot = image.read_bytes()[:512]
    bps = struct.unpack_from("<H", boot, 11)[0]
    spc = boot[13]
    reserved = struct.unpack_from("<H", boot, 14)[0]
    fats = boot[16]
    root_entries = struct.unpack_from("<H", boot, 17)[0]
    total = struct.unpack_from("<H", boot, 19)[0]
    if not total:
        total = struct.unpack_from("<I", boot, 32)[0]
    spf16 = struct.unpack_from("<H", boot, 22)[0]
    spf = spf16 or struct.unpack_from("<I", boot, 36)[0]
    root_sectors = (root_entries * 32 + bps - 1) // bps
    first_data = reserved + fats * spf + root_sectors
    clusters = (total - first_data) // spc
    return {
        "boot": boot,
        "bps": bps,
        "spc": spc,
        "reserved": reserved,
        "fats": fats,
        "root_entries": root_entries,
        "total": total,
        "spf": spf,
        "root_sectors": root_sectors,
        "first_data": first_data,
        "clusters": clusters,
    }


def inject_stale_fsinfo(image):
    data = image.read_bytes()
    layout = bpb(image)
    fat_offset = layout["reserved"] * layout["bps"]
    fat = data[fat_offset : fat_offset + layout["spf"] * layout["bps"]]
    actual = sum(
        1
        for cluster in range(2, layout["clusters"] + 2)
        if fat_entry(fat, 32, cluster) == 0
    )
    wrong = 0xFFFFFFFF
    fsinfo = struct.unpack_from("<H", layout["boot"], 48)[0]
    with image.open("r+b") as stream:
        stream.seek(fsinfo * layout["bps"] + 488)
        stream.write(struct.pack("<I", wrong))
    print(f"{image.name}: untrusted FSInfo free count {wrong:#x} (actual {actual})")


def inject_plausible_fsinfo(image):
    data = image.read_bytes()
    layout = bpb(image)
    fat_offset = layout["reserved"] * layout["bps"]
    fat = data[fat_offset : fat_offset + layout["spf"] * layout["bps"]]
    actual = sum(
        1
        for cluster in range(2, layout["clusters"] + 2)
        if fat_entry(fat, 32, cluster) == 0
    )
    wrong = max(actual - 37, 0)
    fsinfo = struct.unpack_from("<H", layout["boot"], 48)[0]
    with image.open("r+b") as stream:
        stream.seek(fsinfo * layout["bps"] + 488)
        stream.write(struct.pack("<I", wrong))
    print(f"{image.name}: plausible stale FSInfo free count {wrong:#x} (actual {actual})")


def fat_entry(fat, kind, cluster):
    if kind == 12:
        value = struct.unpack_from("<H", fat, cluster + cluster // 2)[0]
        return value >> 4 if cluster & 1 else value & 0xFFF
    if kind == 16:
        return struct.unpack_from("<H", fat, cluster * 2)[0]
    return struct.unpack_from("<I", fat, cluster * 4)[0] & 0x0FFFFFFF


def fat_chain(fat, kind, start):
    chain = []
    seen = set()
    end = 0xFF8 if kind == 12 else 0xFFF8 if kind == 16 else 0x0FFFFFF8
    while 2 <= start < end:
        if start in seen:
            raise AssertionError(f"FAT{kind} cluster chain loops at {start}")
        seen.add(start)
        chain.append(start)
        start = fat_entry(fat, kind, start)
    return chain


def directory_entries(image, layout, kind, fat, start):
    cluster_bytes = layout["bps"] * layout["spc"]
    if kind != 32 and start == 0:
        offset = (layout["first_data"] - layout["root_sectors"]) * layout["bps"]
        size = layout["root_sectors"] * layout["bps"]
        raw = image[offset : offset + size]
    else:
        raw = bytearray()
        for cluster in fat_chain(fat, kind, start):
            offset = (layout["first_data"] + (cluster - 2) * layout["spc"]) * layout["bps"]
            raw += image[offset : offset + cluster_bytes]
    entries = []
    for offset in range(0, len(raw) - 31, 32):
        entry = raw[offset : offset + 32]
        if entry[0] == 0:
            break
        if entry[0] == 0xE5 or entry[11] == 0x0F or entry[11] & 0x08:
            continue
        cluster = struct.unpack_from("<H", entry, 26)[0]
        if kind == 32:
            cluster |= struct.unpack_from("<H", entry, 20)[0] << 16
        entries.append(
            {
                "short": bytes(entry[:11]),
                "attr": entry[11],
                "cluster": cluster,
                "size": struct.unpack_from("<I", entry, 28)[0],
                "time": struct.unpack_from("<H", entry, 22)[0],
                "date": struct.unpack_from("<H", entry, 24)[0],
            }
        )
    return entries


def find_entry(entries, short):
    for entry in entries:
        if entry["short"] == short:
            return entry
    return None


def verify(disk, item, index, temporary):
    name = item["name"]
    image_path = temporary / f"{name}.{index}.img"
    partition_image(disk, item, image_path)
    result = subprocess.run(
        ["fsck.fat", "-n", str(image_path)],
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        env={**os.environ, "LC_ALL": "C.UTF-8"},
    )
    if result.returncode:
        raise AssertionError(f"{name}: fsck.fat failed:\n{result.stdout}")
    layout = bpb(image_path)
    if layout["bps"] != item["bps"]:
        raise AssertionError(f"{name}: bytes/sector {layout['bps']} != {item['bps']}")
    if layout["bps"] * layout["spc"] != item["cluster"]:
        raise AssertionError(
            f"{name}: cluster {layout['bps'] * layout['spc']} != {item['cluster']}"
        )
    data = image_path.read_bytes()
    if "mkfs" not in item:
        if data[layout["bps"] - 2 : layout["bps"]] != b"\x55\xaa":
            raise AssertionError(f"{name}: boot signature is not at sector end")
    elif data[510:512] != b"\x55\xaa":
        raise AssertionError(f"{name}: host boot signature is not at offset 510")
    fats = []
    for copy in range(layout["fats"]):
        offset = (layout["reserved"] + copy * layout["spf"]) * layout["bps"]
        fats.append(data[offset : offset + layout["spf"] * layout["bps"]])
    if any(fat != fats[0] for fat in fats[1:]):
        raise AssertionError(f"{name}: FAT copies differ")
    fat = fats[0]
    if item["kind"] == 12:
        if fat_entry(fat, 12, 1) != 0x0FFF:
            raise AssertionError(f"{name}: reserved FAT[1] changed from 0x0fff")
    else:
        clean = {16: 0x8000, 32: 0x08000000}[item["kind"]]
        if not fat_entry(fat, item["kind"], 1) & clean:
            raise AssertionError(f"{name}: dirty bit is still set")
    if item["kind"] == 32:
        fsinfo = struct.unpack_from("<H", layout["boot"], 48)[0]
        offset = fsinfo * layout["bps"]
        info = data[offset : offset + 512]
        if (
            struct.unpack_from("<I", info, 0)[0] != 0x41615252
            or struct.unpack_from("<I", info, 484)[0] != 0x61417272
            or struct.unpack_from("<I", info, 508)[0] != 0xAA550000
        ):
            raise AssertionError(f"{name}: invalid FSInfo signatures")
        declared = struct.unpack_from("<I", info, 488)[0]
        actual_free = sum(
            1
            for cluster in range(2, layout["clusters"] + 2)
            if fat_entry(fat, 32, cluster) == 0
        )
        if item.get("plausible_fsinfo"):
            if declared != 0xFFFFFFFF:
                raise AssertionError(
                    f"{name}: stale FSInfo count {declared:#x} was written back"
                )
        elif declared not in (actual_free, 0xFFFFFFFF):
            raise AssertionError(
                f"{name}: FSInfo free count {declared} != actual {actual_free}"
            )
        hint = struct.unpack_from("<I", info, 492)[0]
        if not 2 <= hint <= layout["clusters"] + 1:
            raise AssertionError(f"{name}: FSInfo next-free hint {hint} is invalid")
    extract = temporary / f"{name}.extract"
    extract.mkdir()

    def copy(path):
        target = extract / path.lstrip("/")
        target.parent.mkdir(parents=True, exist_ok=True)
        run(["mcopy", "-s", "-i", str(image_path), f"::{path}", str(target)])

    if "mkfs" in item and not item.get("stale_only"):
        root = directory_entries(
            data,
            layout,
            item["kind"],
            fat,
            0
            if item["kind"] != 32
            else struct.unpack_from("<I", layout["boot"], 44)[0],
        )
        guest = find_entry(root, b"GUEST      ")
        if item["kind"] == 12:
            if guest:
                raise AssertionError(f"{name}: FAT12 guest directory was written")
            copy("/readme.txt")
            if (extract / "readme.txt").read_text() != "host fat fixture\n":
                raise AssertionError(f"{name}: host readme changed")
            copy("/host-pattern.bin")
            if (extract / "host-pattern.bin").read_bytes() != pattern(HOST_PATTERN_SIZE):
                raise AssertionError(f"{name}: host pattern changed")
            copy("/deep/Ünicode 檔案.txt")
            if (extract / "deep/Ünicode 檔案.txt").read_text() != "unicode host fixture\n":
                raise AssertionError(f"{name}: host Unicode name/content changed")
            print(f"{name}: fsck clean, read-only host image preserved")
            return
        if not guest:
            raise AssertionError(f"{name}: guest directory is missing")
        guest_entries = directory_entries(
            data, layout, item["kind"], fat, guest["cluster"]
        )
        readonly = find_entry(guest_entries, b"READONLYTXT")
        stamped = find_entry(guest_entries, b"TIMESTMPTXT")
        if not readonly or readonly["attr"] & 0x01:
            raise AssertionError(f"{name}: chmod changed the FAT read-only attribute")
        if not stamped:
            raise AssertionError(f"{name}: timestamp file is missing")
        date, time = stamped["date"], stamped["time"]
        if date != ((2024 - 1980) << 9 | (2 << 5) | 29) or time != (12 << 11):
            raise AssertionError(f"{name}: FAT timestamp was not persisted")
        if item["name"] == "fat32":
            frag = find_entry(guest_entries, b"FRAG       ")
            if not frag:
                raise AssertionError(f"{name}: fragmentation directory is missing")
            target = find_entry(
                directory_entries(data, layout, item["kind"], fat, frag["cluster"]),
                b"TARGET  BIN",
            )
            if not target:
                raise AssertionError(f"{name}: fragmentation target is missing")
            chain = fat_chain(fat, item["kind"], target["cluster"])
            fragmented = sum(
                1
                for before, after in zip(chain, chain[1:])
                if after != before + 1
            )
            if fragmented == 0:
                raise AssertionError(f"{name}: fragmentation fixture did not fragment")
        for path in (
            "/readme.txt",
            "/host-pattern.bin",
            "/deep/Ünicode 檔案.txt",
            "/deep/nested/level1/level2/leaf.txt",
            "/conflict/first long filename.txt",
            "/conflict/second long filename.bin",
            "/UPPER.TXT",
            "/lower.txt",
        ):
            copy(path)
        if (extract / "readme.txt").read_text() != "host fat fixture\n":
            raise AssertionError(f"{name}: host readme changed")
        if (extract / "host-pattern.bin").read_bytes() != pattern(HOST_PATTERN_SIZE):
            raise AssertionError(f"{name}: host pattern changed")
        if (extract / "deep/Ünicode 檔案.txt").read_text() != "unicode host fixture\n":
            raise AssertionError(f"{name}: host Unicode name/content changed")
        copy("/GUEST")
        guest = extract / "GUEST"
        expected = {
            "pattern.bin": pattern(GUEST_PATTERN_SIZE, 7),
            "guest long filename 檔案.txt": b"guest long filename\n",
            "CONFLICT/guest long filename one.txt": b"guest conflict one\n",
            "CONFLICT/guest long filename two.bin": b"guest conflict two\n",
            "DEEP/1/2/3/4/5/6/leaf.bin": pattern(3333, 19),
            "rename-same.txt": b"rename same\n",
            "MOVED/target.txt": b"rename cross\n",
            "overwrite.txt": b"overwrite new\n",
            "grow.bin": pattern(1024, 3) + bytes(3976),
            "FRAG/TARGET.BIN": pattern(FRAGMENT_SIZE, 23),
            "new-dir/inside.txt": b"directory rename\n",
            "DEEP/crossdir-dst/inside.txt": b"directory cross rename\n",
        }
        for number in range(4):
            expected[f"concurrent{number}.bin"] = pattern(4096, number * 17 + 3) * 4
        for path, expected_data in expected.items():
            actual = (guest / path).read_bytes()
            if actual != expected_data:
                raise AssertionError(f"{name}: guest file differs: {path}")
        if (guest / "truncate.bin").read_bytes() != pattern(1234, 5):
            raise AssertionError(f"{name}: truncated guest file differs")
        many = sorted((guest / "MANY").iterdir())
        if len(many) != 256:
            raise AssertionError(f"{name}: many-file directory has {len(many)} files")
        for number, path in enumerate(many):
            if path.read_bytes() != f"many {number:03d}\n".encode():
                raise AssertionError(f"{name}: many-file content differs: {path.name}")
    elif "mkfs" not in item:
        copy("/formatted.txt")
        if (extract / "formatted.txt").read_bytes() != b"native formatter\n":
            raise AssertionError(f"{name}: native formatter marker changed")
    if item.get("stale_only"):
        copy("/stale.txt")
        if (extract / "stale.txt").read_text() != "stale fsinfo\n":
            raise AssertionError(f"{name}: stale FSInfo file changed")
    print(
        f"{name}: fsck clean, {layout['clusters']} clusters, "
        f"{len(fats)} mirrored FATs"
    )


def crash_partition(disk, temporary):
    item = PARTITIONS[2]
    image_path = temporary / "fat-crash.partition.img"
    partition_image(disk, item, image_path)
    return item, image_path


def verify_crash(disk):
    disk = disk.resolve()
    with tempfile.TemporaryDirectory(prefix="fat-crash-", dir=disk.parent) as temporary:
        temporary = Path(temporary)
        item, image_path = crash_partition(disk, temporary)
        result = subprocess.run(
            ["fsck.fat", "-n", str(image_path)],
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            env={**os.environ, "LC_ALL": "C.UTF-8"},
        )
        output = result.stdout
        if result.returncode not in (0, 1) or "Dirty bit is set" not in output:
            raise AssertionError(f"crash image fsck did not report only dirtiness:\n{output}")
        for marker in ("contains errors", "FATs differ", "Reclaimed", "Bad "):
            if marker in output:
                raise AssertionError(f"crash image fsck reported {marker}:\n{output}")
        data = image_path.read_bytes()
        layout = bpb(image_path)
        offset = (layout["reserved"]) * layout["bps"]
        fat = data[offset : offset + layout["spf"] * layout["bps"]]
        clean = 0x08000000
        if fat_entry(fat, 32, 1) & clean:
            raise AssertionError("crash image lost its dirty bit")
        root = directory_entries(
            data,
            layout,
            32,
            fat,
            struct.unpack_from("<I", layout["boot"], 44)[0],
        )
        crash = find_entry(root, b"CRASH   BIN")
        if not crash or crash["size"] == 0:
            raise AssertionError("crash image did not retain a partial file")
    print(f"crash image: dirty bit retained, fsck found no structural errors, file={crash['size']} bytes")


def verify_recovered(disk):
    disk = disk.resolve()
    with tempfile.TemporaryDirectory(prefix="fat-recovered-", dir=disk.parent) as temporary:
        temporary = Path(temporary)
        item, image_path = crash_partition(disk, temporary)
        result = subprocess.run(
            ["fsck.fat", "-n", str(image_path)],
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            env={**os.environ, "LC_ALL": "C.UTF-8"},
        )
        if result.returncode:
            raise AssertionError(f"recovered image fsck failed:\n{result.stdout}")
        data = image_path.read_bytes()
        layout = bpb(image_path)
        offset = layout["reserved"] * layout["bps"]
        fat = data[offset : offset + layout["spf"] * layout["bps"]]
        if not fat_entry(fat, 32, 1) & 0x08000000:
            raise AssertionError("recovered image is still marked dirty")
        root = directory_entries(
            data,
            layout,
            32,
            fat,
            struct.unpack_from("<I", layout["boot"], 44)[0],
        )
        if find_entry(root, b"CRASH   BIN"):
            raise AssertionError("recovered image still contains the interrupted file")
        fsinfo = struct.unpack_from("<H", layout["boot"], 48)[0]
        info = data[fsinfo * layout["bps"] : fsinfo * layout["bps"] + 512]
        declared = struct.unpack_from("<I", info, 488)[0]
        actual_free = sum(
            1
            for cluster in range(2, layout["clusters"] + 2)
            if fat_entry(fat, 32, cluster) == 0
        )
        if declared != actual_free:
            raise AssertionError(
                f"recovered FSInfo count {declared} != actual {actual_free}"
            )
    print("recovered image: fsck clean, dirty bit cleared, interrupted file removed")


def verify_disk(disk):
    disk = disk.resolve()
    with tempfile.TemporaryDirectory(prefix="fat-verify-", dir=disk.parent) as temporary:
        temporary = Path(temporary)
        for index, item in enumerate(PARTITIONS):
            verify(disk, item, index, temporary)
    print(f"verified {disk}: host fsck, FAT mirrors, FSInfo and content")


def sparse_copy_range(src_fd, src_start, src_end, dst_fd, dst_offset):
    pos = src_start
    while pos < src_end:
        try:
            data_start = os.lseek(src_fd, pos, os.SEEK_DATA)
        except OSError as error:
            if error.errno in (errno.EINVAL, errno.ENOTSUP, errno.EOPNOTSUPP):
                break
            if error.errno == errno.ENXIO:
                return
            raise
        if data_start >= src_end:
            return
        hole = os.lseek(src_fd, data_start, os.SEEK_HOLE)
        data_end = min(hole, src_end)
        data = os.pread(src_fd, data_end - data_start, data_start)
        if b"\0" * len(data) != data:
            os.pwrite(dst_fd, data, dst_offset + data_start - src_start)
        pos = hole
    if pos >= src_end:
        return
    while pos < src_end:
        chunk = os.pread(src_fd, min(1 << 20, src_end - pos), pos)
        if not chunk:
            break
        if chunk.strip(b"\0"):
            os.pwrite(dst_fd, chunk, dst_offset + pos - src_start)
        pos += len(chunk)


def copy_sparse_file(src, dst, offset, size):
    with src.open("rb") as source, dst.open("r+b") as target:
        sparse_copy_range(source.fileno(), 0, size, target.fileno(), offset)


def crash_base_image(work, kind):
    info = CRASH_TYPES[kind]
    root = work / f"root-{kind}"
    (root / "SRC").mkdir(parents=True)
    (root / "DST").mkdir()
    (root / CRASH_COMMITTED_NAME).write_bytes(
        crash_pattern(CRASH_COMMITTED_SIZE, 19, 5)
    )
    (root / CRASH_GROW_NAME).write_bytes(crash_pattern(CRASH_GROW_SIZE, 37, 11))
    (root / CRASH_TRUNC_NAME).write_bytes(crash_pattern(CRASH_TRUNC_SIZE, 17, 29))
    (root / CRASH_UNLINK_NAME).write_bytes(
        crash_pattern(CRASH_UNLINK_SIZE, 23, 9)
    )
    (root / "SRC" / CRASH_RENAME_SRC).write_bytes(
        crash_pattern(CRASH_RENAME_SIZE, 31, 3)
    )
    for number in range(14):
        (root / "DST" / f"F{number:02d}.TXT").write_text("fill\n")
    image = work / f"base-{kind}.img"
    image.touch()
    run(["truncate", "-s", str(info["sectors"] * 512), str(image)])
    run(
        [
            "mkfs.fat",
            *info["mkfs"],
            "-n",
            f"FC{kind}BASE",
            str(image),
        ],
        stdout=subprocess.DEVNULL,
    )
    sources = [str(path) for path in sorted(root.iterdir())]
    run(["mcopy", "-s", "-i", str(image), *sources, "::/"])
    if kind == 12:
        relocate_fat12_trunc(image)
    return image


def fat12_set_entry(fat, cluster, value):
    offset = cluster + cluster // 2
    packed = struct.unpack_from("<H", fat, offset)[0]
    if cluster & 1:
        packed = (packed & 0x000F) | ((value & 0x0FFF) << 4)
    else:
        packed = (packed & 0xF000) | (value & 0x0FFF)
    struct.pack_into("<H", fat, offset, packed)


def relocate_fat12_trunc(image):
    data = bytearray(image.read_bytes())
    layout = bpb(image)
    bps = layout["bps"]
    cluster_bytes = bps * layout["spc"]
    fat_size = layout["spf"] * bps
    fat_offset = layout["reserved"] * bps
    fat = bytearray(data[fat_offset : fat_offset + fat_size])
    new_chain = [340, 341, 342, 1365, 1366, 1367, 4011, 4012, 4013]
    if new_chain[-1] + 1 > layout["clusters"] + 2:
        raise AssertionError(
            f"FAT12 image has too few clusters for cross-sector fixture: "
            f"{layout['clusters']} clusters"
        )
    root_offset = (layout["first_data"] - layout["root_sectors"]) * bps
    root_size = layout["root_sectors"] * bps
    entries = {}
    for offset in range(root_offset, root_offset + root_size, 32):
        short = bytes(data[offset : offset + 11])
        if short in (b"DST        ", b"TRUNC   BIN"):
            entries[short] = offset
    if b"TRUNC   BIN" not in entries or b"DST        " not in entries:
        raise AssertionError("FAT12 base image is missing DST or TRUNC.BIN")
    entry_offset = entries[b"TRUNC   BIN"]
    dst_offset = entries[b"DST        "]
    dst_start = struct.unpack_from("<H", data, dst_offset + 26)[0]
    dst_chain = fat_chain(fat, 12, dst_start)
    if len(dst_chain) != 1:
        raise AssertionError(
            f"FAT12 DST directory has {len(dst_chain)} clusters"
        )
    if fat_entry(fat, 12, 682) != 0:
        raise AssertionError("FAT12 split-link directory cluster is not free")
    dst_data = data[
        (layout["first_data"] + (dst_start - 2) * layout["spc"]) * bps :
        (layout["first_data"] + (dst_start - 2) * layout["spc"]) * bps
        + cluster_bytes
    ]
    if dst_data[:11] != b".          " or dst_data[11] != 0x10:
        raise AssertionError("FAT12 DST directory lacks its dot entry")
    dst_data = bytearray(dst_data)
    struct.pack_into("<H", dst_data, 26, 682)
    fat12_set_entry(fat, dst_chain[0], 0)
    fat12_set_entry(fat, 682, 0x0FFF)
    struct.pack_into("<H", data, dst_offset + 20, 0)
    struct.pack_into("<H", data, dst_offset + 26, 682)
    dst_data_offset = (
        layout["first_data"] + (682 - 2) * layout["spc"]
    ) * bps
    data[dst_data_offset : dst_data_offset + cluster_bytes] = dst_data
    old_start = struct.unpack_from("<H", data, entry_offset + 26)[0]
    old_chain = fat_chain(fat, 12, old_start)
    if len(old_chain) != CRASH_TRUNC_SIZE // cluster_bytes:
        raise AssertionError(
            f"FAT12 TRUNC.BIN chain has {len(old_chain)} clusters"
        )
    if any(fat_entry(fat, 12, cluster) != 0 for cluster in new_chain):
        raise AssertionError("FAT12 cross-sector fixture clusters are not free")
    for cluster in old_chain:
        fat12_set_entry(fat, cluster, 0)
    for index, cluster in enumerate(new_chain):
        next_cluster = new_chain[index + 1] if index + 1 < len(new_chain) else 0x0FFF
        fat12_set_entry(fat, cluster, next_cluster)
    for copy in range(layout["fats"]):
        offset = fat_offset + copy * fat_size
        data[offset : offset + fat_size] = fat
    pattern = crash_pattern(CRASH_TRUNC_SIZE, 17, 29)
    for index, cluster in enumerate(new_chain):
        offset = (layout["first_data"] + (cluster - 2) * layout["spc"]) * bps
        chunk = pattern[index * cluster_bytes : (index + 1) * cluster_bytes]
        data[offset : offset + len(chunk)] = chunk
    struct.pack_into("<H", data, entry_offset + 20, 0)
    struct.pack_into("<H", data, entry_offset + 26, new_chain[0])
    image.write_bytes(data)


def crash_matrix_disks(prefix):
    disks = []
    for plan in CRASH_DISKS:
        partitions = []
        start = 2048
        for kind in plan["types"]:
            sectors = CRASH_TYPES[kind]["sectors"]
            for mode in CRASH_MODES:
                for op in CRASH_OPS:
                    if mode == "w":
                        points = range(CRASH_MAX_POINTS[kind][op] + 1)
                    elif mode == "f":
                        points = (0, 1, 99)
                    else:
                        points = (0, 91, 95, 99)
                    for point in points:
                        partition = {
                            "label": f"fc-{kind}-{mode}-{op}-{point:02d}",
                            "kind": kind,
                            "mode": mode,
                            "op": op,
                            "point": point,
                            "start": start,
                            "sectors": sectors,
                            "bps": 512,
                            "spc": 1,
                        }
                        partitions.append(partition)
                        start += sectors
        disks.append(
            {
                "path": prefix.with_name(f"{prefix.name}-{plan['suffix']}.img"),
                "partitions": partitions,
                "sectors": start + 2048,
            }
        )
    return disks


def create_crash_matrix(prefix):
    prefix = prefix.resolve()
    prefix.parent.mkdir(parents=True, exist_ok=True)
    disks = crash_matrix_disks(prefix)
    total = sum(len(disk["partitions"]) for disk in disks)
    with tempfile.TemporaryDirectory(prefix="fat-matrix-", dir=prefix.parent) as temporary:
        work = Path(temporary)
        bases = {kind: crash_base_image(work, kind) for kind in CRASH_TYPES}
        for disk in disks:
            path = disk["path"]
            with path.open("wb") as stream:
                stream.truncate(disk["sectors"] * 512)
            table = ["label: gpt", "unit: sectors", ""]
            for part in disk["partitions"]:
                table.append(
                    f"start={part['start']}, size={part['sectors']}, "
                    f'name="{part["label"]}"'
                )
            run(["sfdisk", "--quiet", str(path)], input="\n".join(table) + "\n", text=True)
            for part in disk["partitions"]:
                base = bases[part["kind"]]
                copy_sparse_file(base, path, part["start"] * 512, part["sectors"] * 512)
            print(f"created {path}: {len(disk['partitions'])} crash partitions")
    print(f"matrix partitions={total}")


def fsck_clean(image):
    result = subprocess.run(
        ["fsck.fat", "-n", str(image)],
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        env={**os.environ, "LC_ALL": "C.UTF-8"},
    )
    if result.returncode:
        raise AssertionError(f"{image.name}: fsck.fat failed:\n{result.stdout}")
    lower = result.stdout.lower()
    for marker in (
        "differ",
        "dirty bit",
        "wrong",
        "orphaned",
        "reclaimed",
        "truncat",
        "contains errors",
        "bad cluster",
    ):
        if marker in lower:
            raise AssertionError(f"{image.name}: fsck.fat reported {marker}:\n{result.stdout}")


def crash_expect(part):
    if part["mode"] == "f" and part["point"] == 1:
        # These flush the directory entry, their first write, before the table.
        return "new" if part["op"] in ("t", "u") else "old"
    if part["mode"] in ("w", "f") and part["point"] == 0:
        return "new"
    if part["mode"] == "f" and part["point"] == 99:
        return "new"
    return "either"


def check_state(part, state):
    expected = crash_expect(part)
    if expected == "either":
        return
    if state != expected:
        raise AssertionError(
            f"{part['label']}: expected {expected} state, got {state}"
        )


def image_root_entries(data, layout, kind, fat):
    if kind == 32:
        start = struct.unpack_from("<I", layout["boot"], 44)[0] & 0x0FFFFFFF
    else:
        start = 0
    return directory_entries(data, layout, kind, fat, start)


def check_crash_partition(image, part, work):
    fsck_clean(image)
    data = image.read_bytes()
    layout = bpb(image)
    bps = layout["bps"]
    kind = part["kind"]
    state_offset = 65 if kind == 32 else 37
    signature_offset = 66 if kind == 32 else 38
    if data[signature_offset] not in (0x28, 0x29):
        raise AssertionError(f"{part['label']}: missing extended boot signature")
    if data[state_offset] & 1:
        raise AssertionError(f"{part['label']}: dirty boot state is still set")
    if kind == 32:
        backup = struct.unpack_from("<H", data, 50)[0]
        if backup and backup < layout["reserved"]:
            start = backup * bps
            if data[start : start + bps] != data[:bps]:
                raise AssertionError(
                    f"{part['label']}: boot sector and backup boot sector differ"
                )
    fats = []
    for copy in range(layout["fats"]):
        offset = (layout["reserved"] + copy * layout["spf"]) * bps
        fats.append(data[offset : offset + layout["spf"] * bps])
    if any(fat != fats[0] for fat in fats[1:]):
        raise AssertionError(f"{part['label']}: FAT copies differ")
    fat = fats[0]
    if kind == 12:
        if fat_entry(fat, 12, 1) != 0x0FFF:
            raise AssertionError(f"{part['label']}: reserved FAT[1] changed")
    else:
        clean = {16: 0x8000, 32: 0x08000000}[kind]
        if not fat_entry(fat, kind, 1) & clean:
            raise AssertionError(f"{part['label']}: FAT[1] clean bit is clear")
    recovered = not (part["mode"] in ("w", "f") and part["point"] == 0)
    if kind == 32:
        fsinfo = struct.unpack_from("<H", layout["boot"], 48)[0]
        offset = fsinfo * bps
        info = data[offset : offset + 512]
        if (
            struct.unpack_from("<I", info, 0)[0] != 0x41615252
            or struct.unpack_from("<I", info, 484)[0] != 0x61417272
            or struct.unpack_from("<I", info, 508)[0] != 0xAA550000
        ):
            raise AssertionError(f"{part['label']}: invalid FSInfo signatures")
        declared = struct.unpack_from("<I", info, 488)[0]
        actual_free = sum(
            1
            for cluster in range(2, layout["clusters"] + 2)
            if fat_entry(fat, 32, cluster) == 0
        )
        if recovered:
            if declared != actual_free:
                raise AssertionError(
                    f"{part['label']}: recovered FSInfo free count {declared} "
                    f"!= {actual_free}"
                )
        elif declared not in (actual_free, 0xFFFFFFFF):
            raise AssertionError(
                f"{part['label']}: FSInfo free count {declared} != {actual_free}"
            )
        hint = struct.unpack_from("<I", info, 492)[0]
        if not 2 <= hint <= layout["clusters"] + 1:
            raise AssertionError(f"{part['label']}: invalid FSInfo hint {hint}")
    extract = work / part["label"]
    extract.mkdir()

    def take(remote, destination):
        result = subprocess.run(
            ["mcopy", "-i", str(image), f"::{remote}", str(destination)],
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
        )
        return result.returncode == 0

    committed = extract / CRASH_COMMITTED_NAME
    if not take(f"/{CRASH_COMMITTED_NAME}", committed):
        raise AssertionError(f"{part['label']}: COMMITTED.BIN is missing")
    if committed.read_bytes() != crash_pattern(CRASH_COMMITTED_SIZE, 19, 5):
        raise AssertionError(f"{part['label']}: fsync'd COMMITTED.BIN changed")
    op = part["op"]
    if op == "g":
        target = extract / CRASH_GROW_NAME
        if not take(f"/{CRASH_GROW_NAME}", target):
            raise AssertionError(f"{part['label']}: GROW.BIN is missing")
        actual = target.read_bytes()
        old = crash_pattern(CRASH_GROW_SIZE, 37, 11)
        new = old + crash_pattern(CRASH_GROW_APPEND, 53, 7)
        if actual not in (old, new):
            raise AssertionError(
                f"{part['label']}: GROW.BIN has partial data ({len(actual)} bytes)"
            )
        check_state(part, "new" if actual == new else "old")
    elif op == "t":
        target = extract / CRASH_TRUNC_NAME
        if not take(f"/{CRASH_TRUNC_NAME}", target):
            raise AssertionError(f"{part['label']}: TRUNC.BIN is missing")
        actual = target.read_bytes()
        old = crash_pattern(CRASH_TRUNC_SIZE, 17, 29)
        new = old[:CRASH_TRUNC_NEW]
        if actual not in (old, new):
            raise AssertionError(
                f"{part['label']}: TRUNC.BIN has unexpected data ({len(actual)} bytes)"
            )
        check_state(part, "old" if actual == old else "new")
    elif op == "r":
        for name in ("SRC", "DST"):
            destination = extract / name
            result = subprocess.run(
                ["mcopy", "-s", "-i", str(image), f"::/{name}", str(destination)],
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                text=True,
            )
            if result.returncode:
                raise AssertionError(
                    f"{part['label']}: cannot extract {name}:\n{result.stdout}"
                )
        old = extract / "SRC" / CRASH_RENAME_SRC
        new = extract / "DST" / CRASH_RENAME_DST
        if old.exists() == new.exists():
            raise AssertionError(
                f"{part['label']}: rename left "
                f"{int(old.exists()) + int(new.exists())} owners"
            )
        expected = crash_pattern(CRASH_RENAME_SIZE, 31, 3)
        actual = (new if new.exists() else old).read_bytes()
        if actual != expected:
            raise AssertionError(f"{part['label']}: renamed file data changed")
        check_state(part, "new" if new.exists() else "old")
        for number in range(14):
            if not (extract / "DST" / f"F{number:02d}.TXT").exists():
                raise AssertionError(
                    f"{part['label']}: destination filler was lost"
                )
        root = image_root_entries(data, layout, kind, fat)
        dst = find_entry(root, b"DST        ")
        if dst is None:
            raise AssertionError(f"{part['label']}: DST directory is missing")
        chain = fat_chain(fat, kind, dst["cluster"])
        if new.exists() and len(chain) < 2:
            raise AssertionError(
                f"{part['label']}: rename did not grow the full DST directory"
            )
        if kind == 12:
            if 4011 in chain:
                raise AssertionError(
                    f"{part['label']}: DST adopted TRUNC.BIN's 4011 cluster"
                )
            trunc = find_entry(root, b"TRUNC   BIN")
            if trunc is None or 4011 not in fat_chain(fat, 12, trunc["cluster"]):
                raise AssertionError(
                    f"{part['label']}: TRUNC.BIN lost its 4011 owner"
                )
    elif op == "c":
        target = extract / CRASH_CREATE_NAME
        if not take(f"/{CRASH_CREATE_NAME}", target):
            check_state(part, "old")
        else:
            actual = target.read_bytes()
            expected = crash_pattern(CRASH_CREATE_SIZE, 41, 13)
            if len(actual) == 0:
                check_state(part, "partial")
            elif actual == expected:
                check_state(part, "new")
            else:
                raise AssertionError(
                    f"{part['label']}: CREATED.BIN has unexpected data "
                    f"({len(actual)} bytes)"
                )
    elif op == "u":
        target = extract / CRASH_UNLINK_NAME
        if not take(f"/{CRASH_UNLINK_NAME}", target):
            check_state(part, "new")
        else:
            actual = target.read_bytes()
            if actual != crash_pattern(CRASH_UNLINK_SIZE, 23, 9):
                raise AssertionError(
                    f"{part['label']}: UNLINK.BIN changed ({len(actual)} bytes)"
                )
            check_state(part, "old")
    elif op == "m":
        entries = image_root_entries(data, layout, kind, fat)
        entry = find_entry(entries, b"NEWDIR" + b" " * 5)
        if entry is None:
            check_state(part, "old")
        else:
            if not entry["attr"] & 0x10:
                raise AssertionError(f"{part['label']}: NEWDIR is not a directory")
            check_state(part, "new")
    else:
        raise AssertionError(f"{part['label']}: unknown op {op}")
    print(f"{part['label']}: fsck clean and data verified")


def verify_crash_matrix(prefix):
    prefix = prefix.resolve()
    disks = crash_matrix_disks(prefix)
    verified = 0
    with tempfile.TemporaryDirectory(prefix="fat-matrix-verify-", dir=prefix.parent) as temporary:
        work = Path(temporary)
        for disk in disks:
            path = disk["path"]
            if not path.is_file():
                raise AssertionError(f"missing crash matrix disk: {path}")
            with path.open("rb") as source:
                src_fd = source.fileno()
                for index, part in enumerate(disk["partitions"]):
                    image = work / f"{index:03d}-{part['label']}.img"
                    size = part["sectors"] * 512
                    with image.open("wb") as target:
                        target.truncate(size)
                    with image.open("r+b") as target:
                        sparse_copy_range(
                            src_fd,
                            part["start"] * 512,
                            (part["start"] + part["sectors"]) * 512,
                            target.fileno(),
                            0,
                        )
                    check_crash_partition(image, part, work)
                    image.unlink()
                    extract = work / part["label"]
                    if extract.exists():
                        shutil.rmtree(extract)
                    verified += 1
    print(f"verified {verified} crash matrix partitions")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "action",
        choices=(
            "create",
            "verify",
            "verify-crash",
            "verify-recovered",
            "create-crash-matrix",
            "verify-crash-matrix",
        ),
    )
    parser.add_argument("disk", type=Path)
    arguments = parser.parse_args()
    require_tools()
    if arguments.action == "create":
        create(arguments.disk)
    elif arguments.action == "verify":
        verify_disk(arguments.disk)
    elif arguments.action == "verify-crash":
        verify_crash(arguments.disk)
    elif arguments.action == "verify-recovered":
        verify_recovered(arguments.disk)
    elif arguments.action == "create-crash-matrix":
        create_crash_matrix(arguments.disk)
    else:
        verify_crash_matrix(arguments.disk)


if __name__ == "__main__":
    main()
