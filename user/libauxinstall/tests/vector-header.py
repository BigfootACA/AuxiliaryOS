#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Translate the compact test vectors into arrays for the C tests."""
import json
import pathlib
import sys

vectors = json.loads(pathlib.Path(sys.argv[1]).read_text())
crypto = vectors["crypto"]
arrays = {name: value for name, value in vectors["provider_frames"].items()}
arrays.update(serial=crypto["board_serial_utf8"], release_key=crypto["release_key"],
              install_id=crypto["hkdf"]["salt"], stage_key=crypto["hkdf"]["stage2"]["okm"],
              wrap_key=crypto["hkdf"]["cek_wrap"]["okm"],
              binding_public=crypto["test_keys"]["binding"]["public"],
              binding_seed=crypto["test_keys"]["binding"]["seed"],
              manifest_public=crypto["test_keys"]["manifest"]["public"],
              manifest_seed=crypto["test_keys"]["manifest"]["seed"],
              bind_record=crypto["binding"]["record"],
              persistent_record=crypto["binding"]["persistent_record"],
              persistent_low_record=crypto["binding"]["persistent_low_record"],
              manifest=crypto["manifest"]["envelope"],
              partition_image=crypto["manifest"]["partition_image"],
              orphan_tree=crypto["manifest"]["orphan_tree"],
              overlapping_tree=crypto["manifest"]["overlapping_tree"],
              missing_partition_fields=crypto["manifest"]["missing_partition_fields"],
              wrong_partition_field_order=crypto["manifest"]["wrong_partition_field_order"],
              partition_bytes_too_small=crypto["manifest"]["partition_bytes_too_small"],
              nonraw_partition_metadata=crypto["manifest"]["nonraw_partition_metadata"],
              windows_target_partition=crypto["manifest"]["windows_target_partition"],
              nonraw_target_partition=crypto["manifest"]["nonraw_target_partition"],
              raw_same_size_digest=crypto["manifest"]["raw_same_size_digest"],
              ram_image_role=crypto["manifest"]["ram_image_role"],
              large_plain_without_tree=crypto["manifest"]["large_plain_without_tree"],
              hashtree_16m_under=crypto["manifest"]["hashtree_16m_under"],
              hashtree_16m_over=crypto["manifest"]["hashtree_16m_over"],
              plain_over_1m_without_tree=crypto["manifest"]["plain_over_1m_without_tree"],
              chunked_over_16m=crypto["manifest"]["chunked_over_16m"],
              manifest_limit_under=crypto["manifest"]["manifest_limit_under"],
              manifest_limit_over=crypto["manifest"]["manifest_limit_over"],
              floor_record=crypto["manifest"]["version_policy"]["floor_record"],
              cipher_sha256=crypto["chunked"]["cipher_sha256"],
              empty=crypto["chunked"]["empty_chunk"]["cipher"])
for i, chunk in enumerate(crypto["chunked"]["chunk_sha256"]):
    arrays[f"chunk_hash_{i}"] = chunk
for i, item in enumerate(crypto["cek_wrap"]):
    for key, value in item.items():
        arrays[f"wrap_{i}_{key}"] = value
for i, item in enumerate(crypto["seals"], 1):
    for key in ("artifact_id", "plain", "sealed"):
        arrays[f"seal_{i}_{key}"] = item[key]
for name, item in crypto["hashtrees"].items():
    arrays[f"{name}_tree"] = item["tree"]
    arrays[f"{name}_root"] = item["root"]

print("/* Test fixtures only. Generated from vectors.json. */")
for name, value in arrays.items():
    data = bytes.fromhex(value)
    print(f"static const uint8_t v_{name}[] = {{")
    for i in range(0, len(data), 12):
        print("\t" + ", ".join(f"0x{x:02x}" for x in data[i:i + 12]) + ",")
    print("};")
print(f"#define VECTOR_EXPIRES UINT64_C({crypto['binding']['expires']})")
print(f"#define VECTOR_VERSION UINT64_C({crypto['manifest']['version']})")
