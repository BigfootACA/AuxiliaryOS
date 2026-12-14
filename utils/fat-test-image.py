#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Create and verify the FAT regression disk used by the QEMU suite."""

from pathlib import Path
import argparse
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


def pattern(size, salt=0):
    return bytes((i * 37 + (i >> 8) * 11 + salt) & 255 for i in range(size))


def run(command, **kwargs):
    environment = dict(os.environ)
    environment.setdefault("LC_ALL", "C.UTF-8")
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


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "action", choices=("create", "verify", "verify-crash", "verify-recovered")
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
    else:
        verify_recovered(arguments.disk)


if __name__ == "__main__":
    main()
