#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Offline ACPI contract checker for EFI and Windows observations.

The command has three deliberately separate outcomes: ``pass`` proves a
QEMU/EFI/Windows case, ``static-pass`` proves only DT producer bytes, and
``incomplete`` records missing evidence without turning it into a pass.
"""

from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import re
import struct
import sys
from typing import Any

try:
    from acpi_graph import (
        AcpiError,
        Graph,
        MissingEvidence,
        compare_graphs,
        compare_windows_proof,
        MAX_MANIFEST,
        parse_features,
        parse_windows_proof,
        read_bounded,
        sha256,
        validate_bgrt_image_status,
        validate_bgrt_status,
        validate_namespace,
    )
except ImportError:  # pragma: no cover - direct invocation from another cwd
    from utils.efi_windows.acpi_graph import (  # type: ignore
        AcpiError,
        Graph,
        MissingEvidence,
        compare_graphs,
        compare_windows_proof,
        MAX_MANIFEST,
        parse_features,
        parse_windows_proof,
        read_bounded,
        sha256,
        validate_bgrt_image_status,
        validate_bgrt_status,
        validate_namespace,
    )


KNOWN_RESOURCE_FIELDS = {
    "cpu.uid",
    "cpu.mpidr",
    "cpu.pair",
    "gic.version",
    "gic.distributor",
    "gic.cpu_interface",
    "timer.physical_ppi",
    "timer.virtual_ppi",
    "pcie.segment",
    "pcie.ecam",
    "pcie.bus_first",
    "pcie.bus_last",
    "iommu.stream_id",
    "device.mmio",
    "device.irq",
    "device.dma",
    "device.gpio",
    "device.clock",
    "device.reset",
    "device.power",
    "aml.hid",
    "aml.cid",
    "aml.uid",
    "aml.crs",
    "csrt.group_id",
}
MAX_INPUT_BYTES = 2 * 1024 * 1024
MAX_RESOURCE_ROWS = 256
MAX_RESULT_BYTES = 64 * 1024
MAX_STATIC_TABLES = 72
MAX_STATIC_BYTES = 2 * 1024 * 1024


def _obj(path: Path) -> dict:
    try:
        value = json.loads(read_bounded(path, MAX_MANIFEST).decode("utf-8"))
    except AcpiError as error:
        raise AcpiError(f"{path.name} exceeds the JSON size limit") from error
    except (OSError, UnicodeError, json.JSONDecodeError) as error:
        raise MissingEvidence(f"cannot read {path.name}: {error}") from error
    if not isinstance(value, dict):
        raise AcpiError(f"{path.name} is not a JSON object")
    return value


def _int(value: Any, name: str, maximum: int = (1 << 64) - 1) -> int:
    if isinstance(value, bool) or not isinstance(value, int) or value < 0 or value > maximum:
        raise AcpiError(f"{name} must be a non-negative integer")
    return value


def _add(checks: list[dict], layer: str, code: str, **values: Any) -> None:
    row = {"layer": layer, "code": code}
    row.update(values)
    checks.append(row)


HEADER_REVISION_FIELDS = ("oem_revision", "creator_revision")


def _header_revisions(data: bytes) -> dict[str, int]:
    return {
        "oem_revision": int.from_bytes(data[24:28], "little"),
        "creator_revision": int.from_bytes(data[32:36], "little"),
    }


def _header_revisions_from_nodes(nodes) -> dict[str, int] | None:
    for node in nodes:
        if getattr(node, "kind", "sdt") == "sdt" and len(node.data) >= 36:
            return _header_revisions(node.data)
    return None


def _header_revisions_from_contract(value: Any) -> dict[str, int] | None:
    if value is None:
        return None
    if not isinstance(value, dict):
        return {}
    result = {}
    for field in HEADER_REVISION_FIELDS:
        item = value.get(field)
        if isinstance(item, bool) or not isinstance(item, int) or not 0 <= item <= 0xFFFFFFFF:
            return {}
        result[field] = item
    return result


def _printable_identity(value: bytes) -> bool:
    return bool(value) and all(0x20 <= item <= 0x7e for item in value)


def _check_header_contract(nodes, checks: list[dict], rsdp: bytes | None = None,
                           source: str | None = None,
                           expected_revisions: Any = None) -> None:
    generated_revisions = None
    if source == "generated":
        generated_revisions = _header_revisions_from_contract(expected_revisions)
        if expected_revisions is not None and generated_revisions == {}:
            _add(checks, "acpi", "generated-header-contract-invalid")
            generated_revisions = None
        elif generated_revisions is None:
            generated_revisions = _header_revisions_from_nodes(nodes)
    if rsdp is not None:
        if len(rsdp) < 15 or not _printable_identity(rsdp[9:15]):
            _add(checks, "acpi", "rsdp-oem-identity-invalid", table="RSDP", instance=1)
    for node in nodes:
        if getattr(node, "kind", "sdt") != "sdt" or len(node.data) < 36:
            continue
        if node.data[8] == 0:
            _add(checks, "acpi", "table-revision-invalid", table=node.signature,
                 instance=getattr(node, "instance", 1), expected="nonzero",
                 actual=node.data[8])
        oem_id = node.data[10:16]
        table_id = node.data[16:24]
        oem_revision = int.from_bytes(node.data[24:28], "little")
        creator_id = node.data[28:32]
        creator_revision = int.from_bytes(node.data[32:36], "little")
        if (not _printable_identity(oem_id) or not _printable_identity(table_id)
                or not _printable_identity(creator_id)):
            _add(checks, "acpi", "oem-identity-invalid", table=node.signature,
                 instance=getattr(node, "instance", 1))
        if generated_revisions is not None and oem_revision != generated_revisions["oem_revision"]:
            _add(checks, "acpi", "oem-revision-invalid", table=node.signature,
                 instance=getattr(node, "instance", 1),
                 expected=generated_revisions["oem_revision"], actual=oem_revision)
        if generated_revisions is not None and creator_revision != generated_revisions["creator_revision"]:
            _add(checks, "acpi", "creator-revision-invalid", table=node.signature,
                 instance=getattr(node, "instance", 1),
                 expected=generated_revisions["creator_revision"], actual=creator_revision)


def _madt_records(data: bytes, checks: list[dict], layer: str) -> list[tuple[int, bytes]]:
    records = []
    offset = 36
    while offset < len(data):
        if offset + 2 > len(data):
            _add(checks, layer, "madt-record-truncated", table="APIC", instance=1)
            break
        length = data[offset + 1]
        if length < 2 or offset + length > len(data):
            _add(checks, layer, "madt-record-invalid", table="APIC", instance=1,
                 offset=offset)
            break
        records.append((data[offset], data[offset:offset + length]))
        offset += length
    return records


def _check_madt(data: bytes, checks: list[dict], layer: str) -> None:
    gicc = gicd = False
    uids = set()
    mpidrs = set()
    for record_type, record in _madt_records(data, checks, layer):
        if record_type == 0x0b:
            if len(record) < 80:
                _add(checks, layer, "madt-gicc-invalid", table="APIC", instance=1)
                continue
            gicc = True
            uid = int.from_bytes(record[8:12], "little")
            flags = int.from_bytes(record[12:16], "little")
            mpidr = int.from_bytes(record[68:76], "little")
            if uid in uids:
                _add(checks, layer, "madt-gicc-uid-duplicate", table="APIC", instance=1,
                     actual=uid)
            if mpidr in mpidrs:
                _add(checks, layer, "madt-gicc-mpidr-duplicate", table="APIC", instance=1,
                     actual=mpidr)
            if mpidr >= 1 << 40 or flags & ~0xF:
                _add(checks, layer, "madt-gicc-fields-invalid", table="APIC", instance=1,
                     uid=uid, mpidr=mpidr, flags=flags)
            uids.add(uid)
            mpidrs.add(mpidr)
        elif record_type == 0x0c:
            if len(record) < 24:
                _add(checks, layer, "madt-gicd-invalid", table="APIC", instance=1)
                continue
            gicd = True
            base = int.from_bytes(record[8:16], "little")
            version = record[20]
            if not base or base & 0xFFF or version > 3:
                _add(checks, layer, "madt-gicd-fields-invalid", table="APIC", instance=1,
                     base=base, version=version)
    if not gicc:
        _add(checks, layer, "madt-gicc-missing", table="APIC", instance=1)
    if not gicd:
        _add(checks, layer, "madt-gicd-missing", table="APIC", instance=1)


def _check_gtdt(data: bytes, checks: list[dict], layer: str) -> None:
    if len(data) < 104:
        _add(checks, layer, "gtdt-too-short", table="GTDT", instance=1)
        return
    for offset, name in ((48, "secure-el1"), (56, "non-secure-el1"),
                         (64, "virtual"), (72, "non-secure-el2"),
                         (100, "virtual-el2")):
        if offset + 8 > len(data):
            continue
        gsiv = int.from_bytes(data[offset:offset + 4], "little")
        flags = int.from_bytes(data[offset + 4:offset + 8], "little")
        if flags & ~0x7:
            _add(checks, layer, "gtdt-timer-flags-invalid", table="GTDT", instance=1,
                 timer=name, flags=flags)
        if name in ("non-secure-el1", "virtual") and not gsiv:
            _add(checks, layer, "gtdt-timer-gsiv-missing", table="GTDT", instance=1,
                 timer=name)
    count = int.from_bytes(data[92:96], "little")
    offset = int.from_bytes(data[96:100], "little")
    if count and (offset < 104 or offset > len(data) or offset + count * 4 > len(data)):
        _add(checks, layer, "gtdt-platform-timers-invalid", table="GTDT", instance=1,
             count=count, offset=offset)


def _check_iort(data: bytes, checks: list[dict], layer: str) -> None:
    if len(data) < 44:
        _add(checks, layer, "iort-too-short", table="IORT", instance=1)
        return
    count = int.from_bytes(data[36:40], "little")
    offset = int.from_bytes(data[40:44], "little")
    if not count:
        _add(checks, layer, "iort-node-count-zero", table="IORT", instance=1)
        return
    if offset < 44 or offset >= len(data):
        _add(checks, layer, "iort-node-offset-invalid", table="IORT", instance=1,
             offset=offset)
        return
    node_offsets = set()
    nodes = []
    cursor = offset
    for _ in range(count):
        if cursor + 16 > len(data):
            _add(checks, layer, "iort-node-truncated", table="IORT", instance=1,
                 offset=cursor)
            return
        node_type = data[cursor]
        length = int.from_bytes(data[cursor + 1:cursor + 3], "little")
        mappings = int.from_bytes(data[cursor + 8:cursor + 12], "little")
        mapping_offset = int.from_bytes(data[cursor + 12:cursor + 16], "little")
        if node_type > 6 or length < 16 or cursor + length > len(data):
            _add(checks, layer, "iort-node-invalid", table="IORT", instance=1,
                 offset=cursor)
            return
        node_offsets.add(cursor)
        nodes.append((cursor, length, mappings, mapping_offset))
        cursor += length
    for node_offset, length, mappings, mapping_offset in nodes:
        if not mappings:
            if mapping_offset:
                _add(checks, layer, "iort-mapping-offset-invalid", table="IORT", instance=1,
                     offset=node_offset)
            continue
        if mapping_offset < 16 or mapping_offset + mappings * 20 > length:
            _add(checks, layer, "iort-mapping-range-invalid", table="IORT", instance=1,
                 offset=node_offset)
            continue
        for index in range(mappings):
            item = node_offset + mapping_offset + index * 20
            output_node = int.from_bytes(data[item + 12:item + 16], "little")
            if output_node not in node_offsets:
                _add(checks, layer, "iort-mapping-target-invalid", table="IORT", instance=1,
                     offset=item, actual=output_node)


def _check_mcfg(data: bytes, checks: list[dict], layer: str) -> None:
    if len(data) < 60 or (len(data) - 44) % 16:
        _add(checks, layer, "mcfg-allocation-missing", table="MCFG", instance=1)
        return
    for offset in range(44, len(data), 16):
        base = int.from_bytes(data[offset:offset + 8], "little")
        first = data[offset + 10]
        last = data[offset + 11]
        reserved = int.from_bytes(data[offset + 12:offset + 16], "little")
        if base & 0xFFFFF or first > last or reserved:
            _add(checks, layer, "mcfg-allocation-invalid", table="MCFG", instance=1,
                 offset=offset)


def _check_aml_tables(nodes, checks: list[dict], layer: str) -> None:
    for node in nodes:
        if node.signature not in ("DSDT", "SSDT"):
            continue
        if len(node.data) <= 36:
            _add(checks, layer, "aml-body-missing", table=node.signature,
                 instance=getattr(node, "instance", 1))


def _check_input_hashes(directory: Path, case: dict, checks: list[dict]) -> None:
    hashes = case.get("input_sha256", {})
    if not isinstance(hashes, dict):
        raise AcpiError("input_sha256 must be an object")
    if len(hashes) > MAX_RESOURCE_ROWS:
        raise AcpiError("input_sha256 has too many entries")
    for name, expected in hashes.items():
        if not isinstance(name, str) or Path(name).name != name or not re.fullmatch(r"[0-9a-f]{64}", expected or ""):
            raise AcpiError("input_sha256 contains an invalid entry")
        path = directory / name
        try:
            data = read_bounded(path, MAX_INPUT_BYTES)
        except MissingEvidence:
            raise MissingEvidence(f"missing hashed input {name}")
        actual = hashlib.sha256(data).hexdigest()
        if actual != expected:
            _add(checks, "inputs", "sha256-mismatch", table=name, expected=expected, actual=actual)


def _check_table_semantics(graph: Graph, features: dict[str, bool], checks: list[dict]) -> None:
    tables = graph.all_tables()
    by_name = {signature: [node for node in tables if node.signature == signature] for signature in {node.signature for node in tables}}
    _check_header_contract(graph.nodes, checks, graph.root_node.data, graph.source,
                           graph.metadata.get("header_contract"))
    _check_aml_tables(tables, checks, "acpi")
    for required in ("FACP", "DSDT", "APIC", "GTDT"):
        if not by_name.get(required):
            _add(checks, "acpi", "required-table-missing", table=required, instance=1)
    feature_tables = {
        "kd": "DBG2", "spcr": "SPCR", "pptt": "PPTT", "bgrt": "BGRT",
    }
    for feature, signature in feature_tables.items():
        if features[feature] and not by_name.get(signature):
            _add(checks, "acpi", "required-table-missing", table=signature, instance=1)
    if features["pci_ecam"] and not by_name.get("MCFG"):
        _add(checks, "acpi", "required-table-missing", table="MCFG", instance=1)
    if features["iort_dma"] and not by_name.get("IORT"):
        _add(checks, "acpi", "required-table-missing", table="IORT", instance=1)
    if features["csrt_hal"] and not by_name.get("CSRT"):
        _add(checks, "acpi", "required-table-missing", table="CSRT", instance=1)
    fadt = by_name.get("FACP", [])
    if len(fadt) != 1:
        _add(checks, "acpi", "fadt-instance-count", expected=1, actual=len(fadt))
    if fadt:
        data = fadt[0].data
        if len(data) < 140:
            _add(checks, "acpi", "fadt-too-short", table="FACP", instance=1)
        else:
            flags = int.from_bytes(data[112:116], "little")
            if not flags & (1 << 20):
                _add(checks, "acpi", "hardware-reduced-flag", table="FACP", instance=1, expected=True, actual=False)
            if len(data) >= 148 and int.from_bytes(data[140:148], "little") == 0:
                _add(checks, "acpi", "missing-x-dsdt", table="FACP", instance=1)
            extended_facs = int.from_bytes(data[132:140], "little") if len(data) >= 140 else 0
            facs_address = extended_facs or int.from_bytes(data[36:40], "little")
            if flags & (1 << 21) and (not facs_address or not any(
                    node.kind == "facs" and node.address == facs_address for node in graph.nodes)):
                _add(checks, "acpi", "low-power-s0-missing-facs", table="FACP", instance=1)
            if len(data) < 131 or not int.from_bytes(data[129:131], "little") & 1:
                _add(checks, "acpi", "psci-not-compliant", table="FACP", instance=1)
    madt = by_name.get("APIC", [])
    if madt:
        _check_madt(madt[0].data, checks, "acpi")
    gtdt = by_name.get("GTDT", [])
    if gtdt:
        _check_gtdt(gtdt[0].data, checks, "acpi")
    iort = by_name.get("IORT", [])
    if iort:
        _check_iort(iort[0].data, checks, "acpi")
    mcfg = by_name.get("MCFG", [])
    if mcfg:
        _check_mcfg(mcfg[0].data, checks, "acpi")
    # A root list must not contain duplicates for the singleton tables.
    for signature in ("FACP", "APIC", "GTDT", "MCFG"):
        if len(by_name.get(signature, [])) > 1:
            _add(checks, "acpi", "singleton-duplicate", table=signature, instance=2)
    # The graph parser has already checked byte identity, lengths and sums.  This
    # pass only checks fields whose expected values are supplied by resources.


def _check_table_shapes(nodes, features: dict[str, bool], checks: list[dict]) -> None:
    by_name = {}
    for node in nodes:
        by_name.setdefault(node.signature, []).append(node)
    for required in ("FACP", "DSDT", "APIC", "GTDT"):
        if not by_name.get(required):
            _add(checks, "static", "required-table-missing", table=required, instance=1)
    for feature, signature in (("kd", "DBG2"), ("spcr", "SPCR"), ("pptt", "PPTT"), ("bgrt", "BGRT")):
        if features[feature] and not by_name.get(signature):
            _add(checks, "static", "required-table-missing", table=signature, instance=1)
    if features["pci_ecam"]:
        mcfg = by_name.get("MCFG", [])
        if not mcfg:
            _add(checks, "static", "required-table-missing", table="MCFG", instance=1)
        elif len(mcfg[0].data) < 60 or (len(mcfg[0].data) - 44) % 16:
            _add(checks, "static", "mcfg-allocation-missing", table="MCFG", instance=1)
    if features["iort_dma"] and not by_name.get("IORT"):
        _add(checks, "static", "required-table-missing", table="IORT", instance=1)
    if features["csrt_hal"] and not by_name.get("CSRT"):
        _add(checks, "static", "required-table-missing", table="CSRT", instance=1)


def _check_static_table_semantics(nodes, features: dict[str, bool], checks: list[dict],
                                  source: str | None = None,
                                  expected_revisions: Any = None) -> None:
    """Apply the graph-independent ACPI rules to a DT producer snapshot."""
    by_name = {}
    for node in nodes:
        by_name.setdefault(node.signature, []).append(node)
    _check_header_contract(nodes, checks, source=source,
                           expected_revisions=expected_revisions)
    _check_aml_tables(nodes, checks, "static")
    fadt = by_name.get("FACP", [])
    if len(fadt) == 1:
        data = fadt[0].data
        if len(data) < 140:
            _add(checks, "static", "fadt-too-short", table="FACP", instance=1)
            return
        flags = int.from_bytes(data[112:116], "little")
        if not flags & (1 << 20):
            _add(checks, "static", "hardware-reduced-flag", table="FACP", instance=1, expected=True, actual=False)
        if 140 <= len(data) < 148:
            _add(checks, "static", "fadt-x-dsdt-truncated", table="FACP", instance=1)
        elif len(data) >= 148:
            legacy = int.from_bytes(data[40:44], "little")
            extended = int.from_bytes(data[140:148], "little")
            if not extended:
                _add(checks, "static", "missing-x-dsdt", table="FACP", instance=1)
            elif extended > 0xffffffff and legacy:
                _add(checks, "static", "high-dsdt-legacy-mirror", table="FACP", instance=1)
            elif extended <= 0xffffffff and legacy and legacy != extended:
                _add(checks, "static", "dsdt-mirror-mismatch", table="FACP", instance=1)
            facs = int.from_bytes(data[132:140], "little") or int.from_bytes(data[36:40], "little")
            if flags & (1 << 21) and not facs:
                _add(checks, "static", "low-power-s0-missing-facs", table="FACP", instance=1)
    if by_name.get("APIC"):
        _check_madt(by_name["APIC"][0].data, checks, "static")
    if by_name.get("GTDT"):
        _check_gtdt(by_name["GTDT"][0].data, checks, "static")
    if by_name.get("IORT"):
        _check_iort(by_name["IORT"][0].data, checks, "static")
    if by_name.get("MCFG"):
        _check_mcfg(by_name["MCFG"][0].data, checks, "static")
    if features["bgrt"]:
        for instance, node in enumerate(by_name.get("BGRT", []), 1):
            data = node.data
            if len(data) < 56:
                _add(checks, "static", "bgrt-too-short", table="BGRT", instance=instance)
                continue
            if int.from_bytes(data[36:38], "little") != 1:
                _add(checks, "static", "bgrt-version-invalid", table="BGRT", instance=instance)
            try:
                validate_bgrt_status(data[38], data[39])
            except AcpiError as error:
                _add(checks, "static", "bgrt-status-invalid", table="BGRT", instance=instance,
                     actual=str(error))
            try:
                validate_bgrt_image_status(data[38], int.from_bytes(data[40:48], "little"))
            except AcpiError as error:
                _add(checks, "static", "bgrt-image-missing", table="BGRT", instance=instance,
                     actual=str(error))


def _check_resources(directory: Path, checks: list[dict]) -> bool:
    path = directory / "acpi-resources.json"
    if not path.is_file():
        raise MissingEvidence("acpi-resources.json is required")
    resources = _obj(path)
    if resources.get("schema_version") != 1 or not isinstance(resources.get("checks"), list):
        raise AcpiError("invalid acpi-resources schema")
    if resources.get("error"):
        _add(checks, "resources", "resource-contract-unavailable",
             actual=resources["error"])
        return False
    if not resources["checks"]:
        _add(checks, "resources", "resource-contract-empty",
             actual="no captured resource checks")
        return False
    if len(resources["checks"]) > MAX_RESOURCE_ROWS:
        raise AcpiError("resource checks exceed the limit")
    complete = True
    for row in resources["checks"]:
        if not isinstance(row, dict) or not isinstance(row.get("kind"), str) or not isinstance(row.get("node"), str):
            raise AcpiError("invalid resource check")
        field = row.get("field")
        if field not in KNOWN_RESOURCE_FIELDS:
            _add(checks, "resources", "unknown-field", expected=field)
            complete = False
            continue
        if "expected" not in row or not isinstance(row["expected"], (bool, int, str, list, dict)):
            raise AcpiError("resource expected value is invalid")
    return complete


def _table_values_from_nodes(nodes) -> dict[str, list[int]]:
    values: dict[str, list[int]] = {}
    for node in nodes:
        data = node.data
        if node.signature == "MCFG" and len(data) >= 60:
            if (len(data) - 44) % 16:
                continue
            for offset in range(44, len(data), 16):
                values.setdefault("pcie.ecam", []).append(int.from_bytes(data[offset:offset + 8], "little"))
                values.setdefault("pcie.segment", []).append(int.from_bytes(data[offset + 8:offset + 10], "little"))
                values.setdefault("pcie.bus_first", []).append(data[offset + 10])
                values.setdefault("pcie.bus_last", []).append(data[offset + 11])
        elif node.signature == "GTDT" and len(data) >= 68:
            values.setdefault("timer.physical_ppi", []).append(int.from_bytes(data[56:60], "little"))
            values.setdefault("timer.virtual_ppi", []).append(int.from_bytes(data[64:68], "little"))
        elif node.signature == "APIC":
            offset = 36
            while offset + 2 <= len(data):
                length = data[offset + 1]
                if length < 2 or offset + length > len(data):
                    break
                if data[offset] == 0x0B and length >= 80:
                    uid = int.from_bytes(data[offset + 8:offset + 12], "little")
                    mpidr = int.from_bytes(data[offset + 68:offset + 76], "little")
                    values.setdefault("cpu.uid", []).append(uid)
                    values.setdefault("cpu.mpidr", []).append(mpidr)
                    values.setdefault("cpu.pair", []).append((uid, mpidr))
                    values.setdefault("gic.cpu_interface", []).append(int.from_bytes(data[offset + 32:offset + 40], "little"))
                elif data[offset] == 0x0C and length >= 24:
                    values.setdefault("gic.distributor", []).append(int.from_bytes(data[offset + 8:offset + 16], "little"))
                    values.setdefault("gic.version", []).append(data[offset + 20])
                offset += length
        elif node.signature == "IORT" and len(data) >= 44:
            values["iommu.stream_id"] = []
            count = int.from_bytes(data[36:40], "little")
            offset = int.from_bytes(data[40:44], "little")
            nodes = []
            cursor = offset
            for _ in range(min(count, 64)):
                if cursor + 16 > len(data):
                    break
                length = int.from_bytes(data[cursor + 1:cursor + 3], "little")
                if length < 16 or cursor + length > len(data):
                    break
                mappings = int.from_bytes(data[cursor + 8:cursor + 12], "little")
                mapping_offset = int.from_bytes(data[cursor + 12:cursor + 16], "little")
                nodes.append((cursor, length, mappings, mapping_offset))
                cursor += length
            node_offsets = {item[0] for item in nodes}
            for node_offset, length, mappings, mapping_offset in nodes:
                if mappings and (mapping_offset < 16 or mapping_offset + mappings * 20 > length):
                    values["iommu.stream_id"].clear()
                    break
                for item in range(min(mappings, 64)):
                    pos = node_offset + mapping_offset + item * 20
                    if pos + 20 <= len(data):
                        base = int.from_bytes(data[pos:pos + 4], "little")
                        id_count = int.from_bytes(data[pos + 4:pos + 8], "little")
                        output_reference = int.from_bytes(data[pos + 12:pos + 16], "little")
                        if output_reference not in node_offsets:
                            values["iommu.stream_id"].clear()
                            break
                        for stream_id in range(min(id_count + 1, 64)):
                            values["iommu.stream_id"].append(base + stream_id)
        elif node.signature == "CSRT" and len(data) >= 56:
            offset = 36
            while offset + 20 <= len(data):
                length = int.from_bytes(data[offset:offset + 4], "little")
                shared = int.from_bytes(data[offset + 20:offset + 24], "little")
                if length < 24 or offset + length > len(data) or offset + 24 + shared > len(data):
                    break
                descriptor = offset + 24 + shared
                group_end = offset + length
                while descriptor + 12 <= group_end:
                    descriptor_length = int.from_bytes(data[descriptor:descriptor + 4], "little")
                    if descriptor_length < 12 or descriptor + descriptor_length > group_end:
                        break
                    values.setdefault("csrt.group_id", []).append(int.from_bytes(data[descriptor + 8:descriptor + 12], "little"))
                    descriptor += descriptor_length
                offset += length
    return values


def _table_values(graph: Graph) -> dict[str, list[int]]:
    return _table_values_from_nodes(graph.all_tables())


def _check_resource_values(graph, directory: Path, checks: list[dict]) -> bool:
    path = directory / "acpi-resources.json"
    if not path.is_file():
        raise MissingEvidence("acpi-resources.json is required")
    resources = _obj(path)
    if resources.get("schema_version") != 1 or not isinstance(resources.get("checks"), list):
        raise AcpiError("invalid acpi-resources schema")
    if resources.get("error"):
        _add(checks, "resources", "resource-contract-unavailable",
             actual=resources["error"])
        return False
    if not resources["checks"]:
        _add(checks, "resources", "resource-contract-empty",
             actual="no captured resource checks")
        return False
    if len(resources["checks"]) > MAX_RESOURCE_ROWS:
        raise AcpiError("resource checks exceed the limit")
    values = _table_values(graph) if isinstance(graph, Graph) else _table_values_from_nodes(graph)
    namespace = {}
    namespace_path = directory / "aml-namespace.json"
    if isinstance(graph, Graph):
        namespace_checks = validate_namespace(directory, graph)
        checks.extend(namespace_checks)
    if namespace_path.is_file():
        namespace_data = _obj(namespace_path)
        namespace = {row.get("path"): row for row in namespace_data.get("devices", []) if isinstance(row, dict)}
    complete = True
    for row in resources["checks"]:
        if not isinstance(row, dict) or not isinstance(row.get("field"), str) or "expected" not in row:
            raise AcpiError("invalid resource check")
        field = row["field"]
        if field not in KNOWN_RESOURCE_FIELDS:
            _add(checks, "resources", "unknown-field", expected=field)
            complete = False
            continue
        actuals = values.get(field)
        if field.startswith("aml.") or field.startswith("device."):
            device = namespace.get(row.get("node"), {})
            resource_name = field[4:]
            source = device.get(resource_name) if field.startswith("aml.") else device.get("resources", {}).get(resource_name) if isinstance(device, dict) and isinstance(device.get("resources"), dict) else None
            actual = source
            actuals = actual if isinstance(actual, list) else [actual] if actual is not None else None
        expected = row["expected"]
        if actuals is None:
            _add(checks, "resources", "field-evidence-missing", expected=field, actual=row.get("node"))
            complete = False
            continue
        if field == "cpu.pair":
            if isinstance(expected, dict):
                expected_pair = (expected.get("uid"), expected.get("mpidr"))
            elif isinstance(expected, list) and len(expected) == 2:
                expected_pair = tuple(expected)
            else:
                raise AcpiError("cpu.pair expected value must contain uid and mpidr")
            actuals = values.get("cpu.pair", [])
            if expected_pair not in actuals:
                _add(checks, "resources", "value-mismatch", expected=list(expected_pair), actual=[list(item) for item in actuals], table=field)
            continue
        if field in ("cpu.uid", "cpu.mpidr") and "pair" not in row:
            _add(checks, "resources", "cpu-pair-evidence-missing", expected=field, actual=row.get("node"))
            complete = False
            continue
        if field in ("cpu.uid", "cpu.mpidr") and not isinstance(row.get("pair"), dict):
            raise AcpiError("cpu pair must contain uid and mpidr")
        if field in ("cpu.uid", "cpu.mpidr") and isinstance(row.get("pair"), dict):
            pair = row["pair"]
            if set(pair) != {"uid", "mpidr"}:
                raise AcpiError("cpu pair must contain uid and mpidr")
            expected_pair = (expected, pair.get("mpidr")) if field == "cpu.uid" else (pair.get("uid"), expected)
            actuals = values.get("cpu.pair", [])
            if expected_pair not in actuals:
                _add(checks, "resources", "value-mismatch", expected=list(expected_pair), actual=[list(item) for item in actuals], table=field)
            continue
        if expected not in actuals:
            _add(checks, "resources", "value-mismatch", expected=expected, actual=actuals, table=field)
    return complete


def _static_case(directory: Path, case: dict) -> tuple[str, list[dict], list[dict]]:
    checks: list[dict] = []
    coverage: list[dict] = []
    features = parse_features(case.get("features"))
    _check_input_hashes(directory, case, checks)
    if not _check_resources(directory, checks):
        return "incomplete", checks, coverage
    manifest = _obj(directory / "acpi-static.json")
    if manifest.get("schema_version") != 1 or not isinstance(manifest.get("tables"), list):
        raise AcpiError("invalid acpi-static schema")
    if len(manifest["tables"]) > MAX_STATIC_TABLES:
        raise AcpiError("static table list exceeds the count limit")
    instances: dict[str, int] = {}
    aggregate_bytes = 0
    static_nodes = []
    for row in manifest["tables"]:
        if not isinstance(row, dict):
            raise AcpiError("invalid static table row")
        signature = row.get("signature")
        if not isinstance(signature, str) or not re.fullmatch(r"[A-Z0-9_]{4}", signature):
            raise AcpiError("invalid static table signature")
        instance = _int(row.get("instance"), "static instance", 0xFFFF)
        instances[signature] = instances.get(signature, 0) + 1
        if instance != instances[signature]:
            raise AcpiError("static table instances must be ordered from one")
        file = row.get("file")
        if not isinstance(file, str) or Path(file).name != file or not re.fullmatch(r"acpi-static-[0-9]{2}\.bin", file):
            raise AcpiError("invalid static table filename")
        path = directory / file
        data = read_bounded(path, MAX_STATIC_BYTES)
        size = len(data)
        aggregate_bytes += size
        if aggregate_bytes > MAX_STATIC_BYTES:
            raise AcpiError("static table aggregate exceeds the size limit")
        static_nodes.append(type("StaticNode", (), {"signature": signature, "data": data})())
        if len(data) < 36 or data[:4] != signature.encode("ascii") or int.from_bytes(data[4:8], "little") != len(data) or sum(data) & 0xFF:
            _add(checks, "static", "invalid-table", table=signature, instance=instance)
        coverage.append({"signature": signature, "instance": instance, "windows": "not-run"})
    _check_table_shapes(static_nodes, features, checks)
    _check_static_table_semantics(static_nodes, features, checks,
                                  case.get("source_expected"),
                                  case.get("header_contract"))
    if not _check_resource_values(static_nodes, directory, checks):
        return "incomplete", checks, coverage
    return ("static-pass" if not checks else "fail"), checks, coverage


def _qemu_case(directory: Path, case: dict) -> tuple[str, list[dict], list[dict]]:
    checks: list[dict] = []
    coverage: list[dict] = []
    features = parse_features(case.get("features"))
    _check_input_hashes(directory, case, checks)
    kernel = Graph.from_manifest(directory, "acpi-kernel.json")
    efi = Graph.from_manifest(directory, "acpi-efi.json")
    if case.get("case") != kernel.case or kernel.case != efi.case:
        _add(checks, "efi", "case-identity-mismatch", expected=case.get("case"), actual=kernel.case)
    if case.get("source_expected") != kernel.source or kernel.source != efi.source:
        _add(checks, "efi", "source-provenance-mismatch", expected=case.get("source_expected"), actual=kernel.source)
    checks.extend(compare_graphs(kernel, efi))
    try:
        efi.validate_efi_bytes(directory)
    except MissingEvidence as error:
        raise
    except AcpiError as error:
        _add(checks, "efi", "raw-efi-rewalk", actual=str(error))
    _check_resource_values(kernel, directory, checks)
    _check_table_semantics(kernel, features, checks)
    proof_path = directory / "ACPIWIN.BIN"
    if not proof_path.is_file():
        raise MissingEvidence("ACPIWIN.BIN is required")
    proof_data = read_bounded(proof_path, 2 * 1024 * 1024)
    invocation = case.get("invocation")
    if not isinstance(invocation, str) or not re.fullmatch(r"[0-9a-f]{32}", invocation):
        raise MissingEvidence("ACPI invocation token is required in acpi-case.json")
    result_path = directory / "EFIRESULT.TXT"
    result_data = read_bounded(result_path, MAX_RESULT_BYTES)
    try:
        result_text = result_data.decode("ascii")
    except UnicodeDecodeError as error:
        raise AcpiError("EFIRESULT.TXT is not ASCII") from error
    matches = []
    for line in result_text.splitlines():
        match = re.fullmatch(r"EFI-COMMAND-RUN-([0-9a-f]{32})", line)
        if match:
            matches.append(match.group(1))
    if len(matches) != 1 or matches[0] != invocation:
        raise AcpiError("EFIRESULT.TXT invocation is stale or does not match the case")
    proof = parse_windows_proof(proof_data, kernel.case, invocation)
    windows_checks, coverage = compare_windows_proof(efi, proof, features)
    checks.extend(windows_checks)
    # Required EFI metadata is part of the graph evidence, not optional JSON.
    for key in ("system_pa", "config_pa", "ebs_key", "memory_map"):
        if getattr(efi, key) is None:
            _add(checks, "efi", "missing-efi-metadata", expected=key)
    incomplete_codes = {
        "namespace-evidence-missing", "namespace-parser-incomplete",
        "namespace-device-missing-sidecar", "field-evidence-missing",
        "cpu-pair-evidence-missing", "resource-contract-empty",
        "resource-contract-unavailable",
    }
    verdict = "incomplete" if any(row.get("code") in incomplete_codes for row in checks) else ("pass" if not checks else "fail")
    return verdict, checks, coverage


def check(directory: Path) -> dict:
    case = _obj(directory / "acpi-case.json")
    if case.get("schema_version") != 1:
        raise AcpiError("unsupported acpi-case schema")
    profile = case.get("profile")
    if profile not in ("qemu-winpe", "dt-static"):
        raise AcpiError("unsupported ACPI profile")
    if not isinstance(case.get("case"), str) or not case["case"]:
        raise AcpiError("invalid case identifier")
    if case.get("source_expected") not in ("generated", "incoming"):
        raise AcpiError("invalid source_expected")
    if profile == "dt-static":
        verdict, checks, coverage = _static_case(directory, case)
    else:
        verdict, checks, coverage = _qemu_case(directory, case)
    return {"schema_version": 1, "case": case["case"], "profile": profile, "verdict": verdict, "checks": checks, "coverage": coverage}


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--input", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args(argv)
    try:
        report = check(args.input.resolve())
    except MissingEvidence as error:
        report = {"schema_version": 1, "case": "unknown", "profile": "unknown", "verdict": "incomplete", "checks": [{"layer": "inputs", "code": "missing-evidence", "actual": str(error)}], "coverage": []}
    except (AcpiError, OSError, ValueError) as error:
        report = {"schema_version": 1, "case": "unknown", "profile": "unknown", "verdict": "fail", "checks": [{"layer": "checker", "code": "invalid-input", "actual": str(error)}], "coverage": []}
    args.output.write_text(json.dumps(report, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    if report["verdict"] in ("pass", "static-pass"):
        return 0
    if report["verdict"] == "incomplete":
        return 2
    return 1


if __name__ == "__main__":
    sys.exit(main())
