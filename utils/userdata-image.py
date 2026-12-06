#!/usr/bin/env python3
"""Create Linux-backed fscrypt and two-layer userdata test images."""

import argparse
import fcntl
import hashlib
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

import userdata_crypto as crypto


BLOCK_SIZE = 4096
SECTOR_SIZE = 4096
SECTORS_PER_BLOCK = BLOCK_SIZE // 512
IV_OFFSET = 0x1000
DUN_START = 7
POLICY_FLAGS = crypto.FSCRYPT_POLICY_FLAG_IV_INO_LBLK_64
MASTER_KEY = hashlib.sha256(b"AuxiliaryOS userdata fixture master key v1").digest()
METADATA_KEY = hashlib.sha512(b"AuxiliaryOS userdata fixture metadata key v1").digest()
FILESYSTEM_UUIDS = {
    "ext4": "a24b3bc1-2585-4a29-9d50-7cde6ad72d10",
    "f2fs": "a24b3bc1-2585-4a29-9d50-7cde6ad72d11",
}
ANDROID_EXT4_PROFILES = {
    "android-stock": {
        "uuid": "a24b3bc1-2585-4a29-9d50-7cde6ad72d12",
        "features": (
            "^metadata_csum_seed,^orphan_file,^64bit,^flex_bg,"
            "^metadata_csum,^resize_inode,sparse_super,large_file,filetype,"
            "dir_index,ext_attr,has_journal,extent,huge_file,dir_nlink,"
            "extra_isize,uninit_bg,quota"
        ),
        "required": (
            "has_journal", "dir_index", "filetype", "extent", "ext_attr",
            "sparse_super", "large_file", "huge_file", "dir_nlink",
            "extra_isize", "uninit_bg", "quota",
        ),
        "forbidden": ("metadata_csum", "64bit", "flex_bg", "resize_inode"),
    },
    "android-metadata-csum": {
        "uuid": "a24b3bc1-2585-4a29-9d50-7cde6ad72d13",
        "features": (
            "^metadata_csum_seed,^orphan_file,^flex_bg,^resize_inode,"
            "^uninit_bg,metadata_csum,64bit,sparse_super,large_file,filetype,"
            "dir_index,ext_attr,has_journal,extent,huge_file,dir_nlink,"
            "extra_isize,quota"
        ),
        "required": (
            "has_journal", "dir_index", "filetype", "extent", "ext_attr",
            "sparse_super", "large_file", "huge_file", "dir_nlink",
            "extra_isize", "metadata_csum", "64bit", "quota",
        ),
        "forbidden": (
            "metadata_csum_seed", "orphan_file", "flex_bg", "resize_inode",
            "uninit_bg",
        ),
    },
}
FS_IOC_SET_ENCRYPTION_POLICY = (2 << 30) | (12 << 16) | (ord("f") << 8) | 19
FS_IOC_ADD_ENCRYPTION_KEY = (3 << 30) | (80 << 16) | (ord("f") << 8) | 23
FS_IOC_GET_ENCRYPTION_NONCE = (2 << 30) | (16 << 16) | (ord("f") << 8) | 27
FS_IOC_FIEMAP = (3 << 30) | (32 << 16) | (ord("f") << 8) | 11
FIEMAP_FLAG_SYNC = 0x00000001
FIEMAP_EXTENT_UNKNOWN = 0x00000002
FIEMAP_EXTENT_DELALLOC = 0x00000004
FIEMAP_EXTENT_ENCODED = 0x00000008
FIEMAP_EXTENT_DATA_ENCRYPTED = 0x00000080
FIEMAP_EXTENT_DATA_INLINE = 0x00000200
FIEMAP_EXTENT_UNWRITTEN = 0x00000800
FIEMAP_EXTENT_SHARED = 0x00002000
FSCRYPT_V2_BASE = (2, crypto.FSCRYPT_MODE_AES_256_XTS,
                   crypto.FSCRYPT_MODE_AES_256_CTS)
FIXED_EPOCH = 1577836800


def run(command):
    subprocess.run(command, check=True)


def root(command):
    run(["sudo", "-n", *command])


def file_sha256(path):
    digest = hashlib.sha256()
    with open(path, "rb") as image:
        for chunk in iter(lambda: image.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def add_fscrypt_key(mountpoint, master_key=None):
    master_key = MASTER_KEY if master_key is None else bytes(master_key)
    if not 16 <= len(master_key) <= 64:
        raise ValueError("fscrypt master key length must be 16..64 bytes")
    key_specifier = struct.pack("<II32s", 2, 0, bytes(32))
    header = struct.pack("<III7I", len(master_key), 0, 0, *([0] * 7))
    argument = bytearray(key_specifier + header + master_key)
    if len(argument) != 80 + len(master_key):
        raise RuntimeError("fscrypt add-key structure size mismatch")
    mount_fd = os.open(mountpoint, os.O_RDONLY | os.O_DIRECTORY)
    try:
        try:
            fcntl.ioctl(mount_fd, FS_IOC_ADD_ENCRYPTION_KEY, argument, True)
        except OSError as error:
            raise RuntimeError(f"FS_IOC_ADD_ENCRYPTION_KEY failed: {error}") from error
    finally:
        os.close(mount_fd)
    identifier = bytes(argument[8:24])
    if len(identifier) != 16 or not any(identifier):
        raise RuntimeError("kernel returned an invalid fscrypt key identifier")
    return identifier


def set_policy(directory, identifier, flags, log2_data_unit_size):
    policy_fields = (*FSCRYPT_V2_BASE, flags, log2_data_unit_size)
    policy = struct.pack("<BBBBB3s16s", *policy_fields, bytes(3), identifier)
    if len(policy) != 24:
        raise RuntimeError("fscrypt v2 policy structure size mismatch")
    fd = os.open(directory, os.O_RDONLY | os.O_DIRECTORY)
    try:
        try:
            fcntl.ioctl(fd, FS_IOC_SET_ENCRYPTION_POLICY, policy)
        except OSError as error:
            raise RuntimeError(f"FS_IOC_SET_ENCRYPTION_POLICY failed: {error}") from error
    finally:
        os.close(fd)


def inode_nonce(path):
    nonce = bytearray(16)
    fd = os.open(path, os.O_RDONLY | getattr(os, "O_NOFOLLOW", 0))
    try:
        try:
            fcntl.ioctl(fd, FS_IOC_GET_ENCRYPTION_NONCE, nonce, True)
        except OSError as error:
            raise RuntimeError(f"FS_IOC_GET_ENCRYPTION_NONCE failed for {path}: {error}") from error
    finally:
        os.close(fd)
    return bytes(nonce)


def fiemap_extents(path, image_size):
    extent_count = 256
    header_size = 32
    extent_size = 56
    request = bytearray(header_size + extent_count * extent_size)
    struct.pack_into("<QQIIII", request, 0, 0, (1 << 64) - 1,
                     FIEMAP_FLAG_SYNC, 0, extent_count, 0)
    fd = os.open(path, os.O_RDONLY | getattr(os, "O_NOFOLLOW", 0))
    try:
        try:
            fcntl.ioctl(fd, FS_IOC_FIEMAP, request, True)
        except OSError as error:
            raise RuntimeError(f"FIEMAP failed for {path}: {error}") from error
    finally:
        os.close(fd)
    mapped = struct.unpack_from("<I", request, 20)[0]
    if mapped > extent_count:
        raise RuntimeError(f"FIEMAP returned too many extents for {path}")
    extents = []
    inline = False
    for index in range(mapped):
        logical, physical, length = struct.unpack_from(
            "<QQQ", request, header_size + index * extent_size)
        flags = struct.unpack_from(
            "<I", request, header_size + index * extent_size + 40)[0]
        if flags & FIEMAP_EXTENT_DATA_INLINE:
            inline = True
            continue
        if flags & (FIEMAP_EXTENT_UNKNOWN | FIEMAP_EXTENT_DELALLOC |
                    FIEMAP_EXTENT_UNWRITTEN |
                    FIEMAP_EXTENT_SHARED):
            raise RuntimeError(f"FIEMAP returned unsupported extent flags 0x{flags:x} for {path}")
        if flags & FIEMAP_EXTENT_ENCODED and not flags & FIEMAP_EXTENT_DATA_ENCRYPTED:
            raise RuntimeError(f"FIEMAP returned encoded non-FBE extent flags 0x{flags:x} for {path}")
        if physical % BLOCK_SIZE or logical % BLOCK_SIZE:
            raise RuntimeError(
                f"unaligned encrypted extent for {path}: logical={logical} "
                f"physical={physical} length={length}")
        if physical + length > image_size:
            raise RuntimeError(f"FIEMAP extent exceeds image for {path}")
        extents.append({
            "logical_offset": logical,
            "physical_offset": physical,
            "length": length,
            "flags": flags,
        })
    return extents, inline


def populate_mounted_filesystem(mountpoint, image_size, collect_extents):
    records = []
    for path in sorted(mountpoint.rglob("*")):
        relative = path.relative_to(mountpoint).as_posix()
        if path.is_symlink():
            records.append({
                "path": relative,
                "kind": "symlink",
                "target": os.readlink(path),
                "fscrypt": relative.startswith("payload/"),
            })
            continue
        if not path.is_file():
            continue
        with open(path, "rb") as file_data:
            os.fsync(file_data.fileno())
        encrypted = relative.startswith("payload/")
        record = {
            "path": relative,
            "kind": "regular",
            "fscrypt": encrypted,
            "plaintext_sha256": hashlib.sha256(path.read_bytes()).hexdigest(),
            "size": path.stat().st_size,
        }
        if encrypted:
            record["inode"] = path.stat().st_ino
            record["nonce"] = inode_nonce(path).hex()
            if collect_extents:
                extents, inline = fiemap_extents(path, image_size)
                record["inline_data"] = inline
                record["physical_extents"] = extents
        records.append(record)
    return records


def create_filesystem_image(fs_type, image_path, mountpoint, size):
    image_path.parent.mkdir(parents=True, exist_ok=True)
    with open(image_path, "wb") as image:
        image.truncate(size)
    uid, gid = os.getuid(), os.getgid()
    uuid = FILESYSTEM_UUIDS[fs_type]
    if fs_type == "f2fs":
        run(["mkfs.f2fs", "-q", "-f", "-O", "extra_attr,encrypt", "-U",
             uuid, "-T", str(FIXED_EPOCH), "-R", f"{uid}:{gid}",
             str(image_path)])
    elif fs_type == "ext4":
        run(["mkfs.ext4", "-q", "-F", "-O", "encrypt,metadata_csum,64bit",
             "-U", uuid, "-E",
             f"root_owner={uid}:{gid},lazy_itable_init=0,lazy_journal_init=0",
             str(image_path)])
    else:
        raise ValueError("unsupported filesystem type")

    loop_device = subprocess.run(
        ["sudo", "-n", "losetup", "--find", "--show", str(image_path)],
        check=True, capture_output=True, text=True).stdout.strip()
    mounted = False
    try:
        mountpoint.mkdir(parents=True, exist_ok=True)
        root(["mount", "-t", fs_type, "-o", "rw", loop_device,
              str(mountpoint)])
        mounted = True
        identifier = add_fscrypt_key(mountpoint)
        policy_flags = POLICY_FLAGS if fs_type == "f2fs" else 0
        log2_data_unit_size = 12 if fs_type == "f2fs" else 0
        (mountpoint / "outside.txt").write_bytes(b"outside fscrypt policy\n")
        payload = mountpoint / "payload"
        payload.mkdir()
        set_policy(payload, identifier, policy_flags, log2_data_unit_size)
        (payload / "readme.txt").write_bytes(b"known fscrypt fixture\n")
        nested = payload / "nested"
        nested.mkdir()
        (nested / "secret.bin").write_bytes(
            bytes((index * 73 + 19) & 0xFF for index in range(8192)))
        (nested / "partial.bin").write_bytes(
            bytes((index * 41 + 5) & 0xFF for index in range(4097)))
        os.symlink("../readme.txt", nested / "readme-link")
        for path in sorted(mountpoint.rglob("*")):
            if path.name == "lost+found":
                continue
            os.utime(path, (FIXED_EPOCH, FIXED_EPOCH), follow_symlinks=False)
        os.utime(mountpoint, (FIXED_EPOCH, FIXED_EPOCH))
        root(["sync", "-f", str(mountpoint)])
        records = populate_mounted_filesystem(
            mountpoint, size, collect_extents=fs_type == "f2fs")
        root(["sync", "-f", str(mountpoint)])
        root(["umount", str(mountpoint)])
        mounted = False
        manifest = {
            "filesystem": fs_type,
            "filesystem_uuid": uuid,
            "image": image_path.name,
            "image_sha256": file_sha256(image_path),
            "image_size": size,
            "master_key_hex": MASTER_KEY.hex(),
            "policy": {
                "version": FSCRYPT_V2_BASE[0],
                "contents_mode": FSCRYPT_V2_BASE[1],
                "filenames_mode": FSCRYPT_V2_BASE[2],
                "flags": policy_flags,
                "log2_data_unit_size": log2_data_unit_size,
                "master_key_identifier": identifier.hex(),
            },
            "files": records,
        }
        return manifest
    finally:
        if mounted:
            root(["umount", str(mountpoint)])
        root(["losetup", "-d", loop_device])


def fbe_data_blocks(manifest):
    blocks = set()
    extents = []
    for item in manifest["files"]:
        if not item.get("fscrypt") or item["kind"] != "regular":
            continue
        for extent in item.get("physical_extents", []):
            first = extent["physical_offset"] // BLOCK_SIZE
            count = (extent["length"] + BLOCK_SIZE - 1) // BLOCK_SIZE
            blocks.update(range(first, first + count))
            extents.append({
                "path": item["path"],
                "first_block": first,
                "block_count": count,
                "logical_offset": extent["logical_offset"],
            })
    return blocks, extents


def encrypt_default_key_image(source_path, output_path, skip_blocks):
    shutil.copyfile(source_path, output_path)
    image_size = source_path.stat().st_size
    if image_size % BLOCK_SIZE:
        raise RuntimeError("filesystem image is not block aligned")
    with open(output_path, "r+b") as image:
        for block_index in range(image_size // BLOCK_SIZE):
            if block_index in skip_blocks:
                continue
            image.seek(block_index * BLOCK_SIZE)
            data = image.read(BLOCK_SIZE)
            dun = crypto.dm_default_key_dun(
                block_index * SECTORS_PER_BLOCK, IV_OFFSET, SECTOR_SIZE,
                DUN_START)
            encrypted = crypto.aes256_xts_crypt(METADATA_KEY, dun, data)
            image.seek(block_index * BLOCK_SIZE)
            image.write(encrypted)
        image.flush()
        os.fsync(image.fileno())


def verify_default_key_image(image_path, manifest):
    if file_sha256(image_path) != manifest["image_sha256"]:
        raise RuntimeError("metadata-encrypted image SHA-256 mismatch")
    skip_blocks = set(manifest["fbe_data_blocks"])
    metadata_key = bytes.fromhex(manifest["metadata_key_hex"])
    image_size = image_path.stat().st_size
    digest = hashlib.sha256()
    with open(image_path, "rb") as image:
        for block_index in range(image_size // BLOCK_SIZE):
            data = image.read(BLOCK_SIZE)
            if block_index not in skip_blocks:
                dun = crypto.dm_default_key_dun(
                    block_index * SECTORS_PER_BLOCK, manifest["dm"]["iv_offset"],
                    manifest["dm"]["sector_size"], manifest["dm"]["dun_start"])
                data = crypto.aes256_xts_crypt(metadata_key, dun, data,
                                               decrypt=True)
            digest.update(data)
    if digest.hexdigest() != manifest["fscrypt_image_sha256"]:
        raise RuntimeError("decrypted image does not match the fscrypt image")


def verify_plain_image(image_path, manifest):
    if file_sha256(image_path) != manifest["image_sha256"]:
        raise RuntimeError("fscrypt image SHA-256 mismatch")
    fs_type = manifest["filesystem"]
    if fs_type == "f2fs":
        run(["fsck.f2fs", "--dry-run", "-f", str(image_path)])
    elif fs_type == "ext4":
        run(["e2fsck", "-fn", str(image_path)])
    else:
        raise RuntimeError("unknown filesystem in manifest")


def create_android_ext4_profile_image(output_dir, profile_name, size):
    profile = ANDROID_EXT4_PROFILES[profile_name]
    image_name = f"userdata-ext4-{profile_name}.img"
    image_path = output_dir / image_name
    with open(image_path, "wb") as image:
        image.truncate(size)
    uid, gid = os.getuid(), os.getgid()
    run(["mkfs.ext4", "-q", "-F", "-b", "4096", "-I", "512",
         "-g", "256", "-N", "1024", "-O", profile["features"],
         "-U", profile["uuid"], "-E",
         f"root_owner={uid}:{gid},lazy_itable_init=0,lazy_journal_init=0",
         str(image_path)])
    root(["tune2fs", "-Q", "usrquota,grpquota", str(image_path)])
    manifest = {
        "filesystem": "ext4",
        "filesystem_uuid": profile["uuid"],
        "image": image_name,
        "image_sha256": file_sha256(image_path),
        "image_size": size,
        "android_profile": profile_name,
        "fscrypt": False,
        "master_key_hex": None,
        "policy": None,
        "required_features": list(profile["required"]),
        "forbidden_features": list(profile["forbidden"]),
        "files": [],
    }
    verify_android_ext4_profile(image_path, manifest)
    return manifest


def verify_android_ext4_profile(image_path, manifest):
    if file_sha256(image_path) != manifest["image_sha256"]:
        raise RuntimeError("Android ext4 profile image SHA-256 mismatch")
    run(["e2fsck", "-fn", str(image_path)])
    result = subprocess.run(["dumpe2fs", "-h", str(image_path)],
                            check=True, capture_output=True, text=True)
    line = next((item for item in result.stdout.splitlines()
                 if item.startswith("Filesystem features:")), None)
    if line is None:
        raise RuntimeError("cannot read Android ext4 profile features")
    features = set(line.partition(":")[2].split())
    missing = set(manifest["required_features"]) - features
    unexpected = set(manifest["forbidden_features"]) & features
    if missing or unexpected:
        raise RuntimeError(
            f"Android ext4 profile mismatch: missing={sorted(missing)}, "
            f"unexpected={sorted(unexpected)}")


def create_images(output_dir, requested, size):
    output_dir.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="userdata-image-",
                                     dir=output_dir) as work_name:
        workdir = Path(work_name)
        for fs_type in ("ext4", "f2fs"):
            if requested not in ("all", fs_type):
                continue
            image_name = f"userdata-{fs_type}-fscrypt.img"
            image_path = output_dir / image_name
            work_image = workdir / image_name
            mountpoint = workdir / f"mnt-{fs_type}"
            manifest = create_filesystem_image(fs_type, work_image,
                                               mountpoint, size)
            verify_plain_image(work_image, manifest)
            shutil.copyfile(work_image, image_path)
            manifest["image_sha256"] = file_sha256(image_path)
            manifest_path = output_dir / f"manifest-{fs_type}-fscrypt.json"
            manifest_path.write_text(json.dumps(manifest, indent=2) + "\n")

            if fs_type == "f2fs":
                skip_blocks, skipped_extents = fbe_data_blocks(manifest)
                metadata_name = "userdata-f2fs-default-key.img"
                metadata_path = output_dir / metadata_name
                encrypt_default_key_image(image_path, metadata_path, skip_blocks)
                metadata_manifest = dict(manifest)
                metadata_manifest.update({
                    "image": metadata_name,
                    "image_sha256": file_sha256(metadata_path),
                    "fscrypt_image": image_name,
                    "fscrypt_image_sha256": file_sha256(image_path),
                    "metadata_key_hex": METADATA_KEY.hex(),
                    "dm": {
                        "cipher": "aes-256-xts",
                        "iv_offset": IV_OFFSET,
                        "sector_size": SECTOR_SIZE,
                        "dun_start": DUN_START,
                        "wrappedkey": False,
                        "skip": True,
                    },
                    "fbe_data_blocks": sorted(skip_blocks),
                    "fbe_data_extents": skipped_extents,
                })
                metadata_path_json = output_dir / "manifest-f2fs-default-key.json"
                metadata_path_json.write_text(
                    json.dumps(metadata_manifest, indent=2) + "\n")
                verify_default_key_image(metadata_path, metadata_manifest)
                print(f"created {metadata_name} sha256={metadata_manifest['image_sha256']}")
            print(f"created {image_name} sha256={manifest['image_sha256']}")
        if requested in ("all", "ext4"):
            for profile_name in ANDROID_EXT4_PROFILES:
                manifest = create_android_ext4_profile_image(
                    output_dir, profile_name, size)
                manifest_path = output_dir / f"manifest-ext4-{profile_name}.json"
                manifest_path.write_text(json.dumps(manifest, indent=2) + "\n")
                print(f"created {manifest['image']} sha256={manifest['image_sha256']}")
    return 0


def verify_manifest(manifest_path):
    manifest_path = Path(manifest_path)
    manifest = json.loads(manifest_path.read_text())
    image_path = manifest_path.parent / manifest["image"]
    if "android_profile" in manifest:
        verify_android_ext4_profile(image_path, manifest)
    elif "metadata_key_hex" in manifest:
        verify_default_key_image(image_path, manifest)
        fs_type = manifest["filesystem"]
        plain_manifest_path = manifest_path.parent / f"manifest-{fs_type}-fscrypt.json"
        plain_manifest = json.loads(plain_manifest_path.read_text())
        verify_plain_image(plain_manifest_path.parent / plain_manifest["image"],
                           plain_manifest)
    else:
        verify_plain_image(image_path, manifest)
    print(f"verified {manifest_path.name}")
    return 0


def parse_size(value):
    try:
        size = int(value, 0)
    except ValueError as error:
        raise argparse.ArgumentTypeError("invalid byte size") from error
    if size < 32 * 1024 * 1024 or size > 1024 * 1024 * 1024:
        raise argparse.ArgumentTypeError("image size must be 32 MiB..1 GiB")
    if size % BLOCK_SIZE:
        raise argparse.ArgumentTypeError("image size must align to 4096 bytes")
    return size


def main(argv):
    parser = argparse.ArgumentParser()
    subparsers = parser.add_subparsers(dest="command", required=True)
    create = subparsers.add_parser("create")
    create.add_argument("output_dir", type=Path)
    create.add_argument("--format", choices=("all", "ext4", "f2fs"),
                        default="all")
    create.add_argument("--size", type=parse_size, default=128 * 1024 * 1024)
    verify = subparsers.add_parser("verify")
    verify.add_argument("manifest", type=Path)
    args = parser.parse_args(argv)
    if args.command == "create":
        return create_images(args.output_dir, args.format, args.size)
    return verify_manifest(args.manifest)


if __name__ == "__main__":
    try:
        raise SystemExit(main(sys.argv[1:]))
    except (OSError, RuntimeError, subprocess.CalledProcessError,
            ValueError) as error:
        print(f"userdata-image: {error}", file=sys.stderr)
        raise SystemExit(1)
