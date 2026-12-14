# SPDX-License-Identifier: LGPL-3.0-or-later
"""Host tests for ACPI graph and Windows proof validation."""

from __future__ import annotations

import hashlib
import importlib.util
import io
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib

import acpi_graph as graph


GENERATOR_OEM_REVISION = 1
GENERATOR_CREATOR_REVISION = 1


def table(signature: str, payload: bytes = b"", *,
          oem_revision: int = GENERATOR_OEM_REVISION,
          creator_revision: int = GENERATOR_CREATOR_REVISION) -> bytes:
    revisions = {"XSDT": 1, "FACP": 6, "DSDT": 2, "SSDT": 2,
                 "APIC": 5, "GTDT": 3, "MCFG": 1, "IORT": 1}
    data = bytearray(signature.encode("ascii") + b"\0\0\0\0" +
                     bytes((revisions.get(signature, 2), 0)))
    data.extend(b"AUXOS ")
    data.extend(b"AUXOS   ")
    data.extend(struct.pack("<I", oem_revision))
    data.extend(b"AUX ")
    data.extend(struct.pack("<I", creator_revision))
    data.extend(payload)
    struct.pack_into("<I", data, 4, len(data))
    data[9] = (-sum(data)) & 0xFF
    return bytes(data)


def rsdp(xsdt: int, length: int = 36) -> bytes:
    data = bytearray(b"RSD PTR " + b"\0" * 28)
    data[8] = 0
    data[9:15] = b"AUXOS "
    data[15] = 2
    struct.pack_into("<I", data, 16, 0)
    struct.pack_into("<I", data, 20, length)
    struct.pack_into("<Q", data, 24, xsdt)
    data[8] = (-sum(data[:20])) & 0xFF
    data[32] = (-sum(data)) & 0xFF
    return bytes(data)


def fadt(dsdt: int, facs: int = 0) -> bytes:
    data = bytearray(table("FACP", b"\0" * 112))
    struct.pack_into("<I", data, 36, facs & 0xFFFFFFFF)
    struct.pack_into("<I", data, 40, dsdt & 0xFFFFFFFF)
    struct.pack_into("<I", data, 112, 1 << 20)
    struct.pack_into("<H", data, 129, 1)
    struct.pack_into("<Q", data, 132, facs)
    struct.pack_into("<Q", data, 140, dsdt)
    data[9] = 0
    data[9] = (-sum(data)) & 0xFF
    return bytes(data)


def aml_name(name: str, value: bytes) -> bytes:
    return b"\x08" + name.encode("ascii") + value


def aml_integer(value: int) -> bytes:
    if value == 0:
        return b"\x00"
    if value == 1:
        return b"\x01"
    if value == 0xff:
        return b"\x0a\xff"
    if value <= 0xff:
        return b"\x0a" + bytes((value,))
    if value <= 0xffff:
        return b"\x0b" + struct.pack("<H", value)
    if value <= 0xffffffff:
        return b"\x0c" + struct.pack("<I", value)
    return b"\x0e" + struct.pack("<Q", value)


def aml_string(value: str) -> bytes:
    return b"\x0d" + value.encode("ascii") + b"\0"


def aml_package_body(body: bytes) -> bytes:
    length = len(body) + 1
    if length <= 0x3f:
        return bytes((length,)) + body
    length += 1
    return bytes((0x40 | (length & 0x0f), length >> 4)) + body


def aml_package(values: list[bytes]) -> bytes:
    body = bytes((len(values),)) + b"".join(values)
    return b"\x12" + aml_package_body(body)


def aml_device(name: str, hid: str, uid: int, adr: int) -> bytes:
    body = b"\x5c\x2e_SB_" + name.encode("ascii")
    body += aml_name("_HID", b"\x0d" + hid.encode("ascii") + b"\0")
    body += aml_name("_UID", b"\x0a" + bytes((uid,)))
    body += aml_name("_ADR", b"\x0c" + struct.pack("<I", adr))
    body += aml_name("_STA", b"\x0a\x0f")
    body += aml_name("_CRS", b"\x11\x02\x00")
    body += aml_name("_PRT", aml_package([
        aml_package([
            b"\x0c" + struct.pack("<I", 0xffff),
            b"\x0c" + struct.pack("<I", 0),
            b"\x0c" + struct.pack("<I", 0),
            b"\x0c" + struct.pack("<I", 29),
        ]),
    ]))
    total = len(body) + 2
    pkg = bytes((0x40 | (total & 0x0F), total >> 4)) if total > 0x0F else bytes((total,))
    return b"\x5b\x82" + pkg + body


def aml_cpu_device(name: str, uid: int, hid: str | None = "ACPI0007") -> bytes:
    body = b"\x5c\x2e_SB_" + name.encode("ascii")
    if hid is not None:
        body += aml_name("_HID", b"\x0d" + hid.encode("ascii") + b"\0")
    body += aml_name("_UID", b"\x0a" + bytes((uid,)))
    body += aml_name("_STA", b"\x0a\x0f")
    total = len(body) + 2
    pkg = bytes((0x40 | (total & 0x0F), total >> 4)) if total > 0x0F else bytes((total,))
    return b"\x5b\x82" + pkg + body


def generated_pci_resources() -> bytes:
    descriptor = bytearray((0x88, 13, 0, 3, 0x0c, 0, 0, 0))
    descriptor.extend(struct.pack("<HHHH", 0, 0xff, 0, 0x100))
    return bytes(descriptor) + b"\x79\x00"


def generated_device(name: str, objects: list[bytes]) -> bytes:
    body = name.encode("ascii") + b"".join(objects)
    return b"\x5b\x82" + aml_package_body(body)


def generated_dsdt() -> bytes:
    cpu = generated_device("CPU0", [
        aml_name("_HID", aml_string("ACPI0007")),
        aml_name("_UID", aml_integer(0)),
        aml_name("_STA", aml_integer(15)),
    ])
    route = aml_package([
        aml_integer(0xffff), aml_integer(0), aml_integer(0), aml_integer(29),
    ])
    pci = generated_device("PCI0", [
        aml_name("_HID", aml_string("PNP0A08")),
        aml_name("_CID", aml_string("PNP0A03")),
        aml_name("_UID", aml_integer(0)),
        aml_name("_SEG", aml_integer(0)),
        aml_name("_BBN", aml_integer(0)),
        aml_name("_CCA", aml_integer(1)),
        aml_name("_CRS", b"\x11" + aml_package_body(
            aml_integer(len(generated_pci_resources())) + generated_pci_resources()
        )),
        aml_name("_PRT", aml_package([route])),
    ])
    scope_body = b"\x5c_SB_" + cpu + pci
    return b"\x10" + aml_package_body(scope_body)


def generated_mcfg() -> bytes:
    data = bytearray(table("MCFG", b"\0" * 24))
    struct.pack_into("<Q", data, 44, 0x10000000)
    struct.pack_into("<H", data, 52, 0)
    data[54:56] = bytes((0, 0xff))
    data[9] = 0
    data[9] = (-sum(data)) & 0xff
    return bytes(data)


def semantic_table(signature: str) -> bytes:
    if signature == "APIC":
        data = bytearray(table(signature, b"\0" * 104))
        data[36] = 0x0B
        data[37] = 80
        struct.pack_into("<Q", data, 104, 0x1000)
        data[116] = 0x0C
        data[117] = 24
        struct.pack_into("<Q", data, 124, 0x2F000000)
        data[136] = 3
        data[9] = 0
        data[9] = (-sum(data)) & 0xFF
        return bytes(data)
    if signature == "GTDT":
        data = bytearray(table(signature, b"\0" * 68))
        struct.pack_into("<I", data, 56, 29)
        struct.pack_into("<I", data, 64, 27)
        data[9] = 0
        data[9] = (-sum(data)) & 0xFF
        return bytes(data)
    return table(signature, b"\0")


def bgrt_table(version: int = 1, status: int = 0, image: int = 0, image_type: int = 0) -> bytes:
    data = bytearray(table("BGRT", b"\0" * 20))
    struct.pack_into("<H", data, 36, version)
    data[38] = status
    data[39] = image_type
    struct.pack_into("<Q", data, 40, image)
    data[9] = 0
    data[9] = (-sum(data)) & 0xFF
    return bytes(data)


def acpi_ebs_record(directory: Path, graph: graph.Graph, memory: bytes) -> None:
    (directory / "acpi-efi-ebs.json").write_text(json.dumps({
        "schema_version": 1,
        "domain_id": graph.domain_id,
        "phase": "ExitBootServices",
        "get_memory_map_key": graph.ebs_key,
        "last_memory_map_key": graph.ebs_key,
        "exit_boot_services_key": graph.ebs_key,
        "map_cache_key": graph.ebs_key,
        "inventory_version": 1,
        "descriptor_count": len(memory) // 40,
        "memory_map_sha256": hashlib.sha256(memory).hexdigest(),
    }), encoding="utf-8")


def manifest(directory: Path, prefix: str, case: str, nodes: list[dict], root: int = 0, source: str = "generated") -> None:
    payload = {"schema_version": 1, "case": case, "domain_id": 4, "generation": 7, "source": source, "root": root, "nodes": nodes}
    if source == "generated":
        for node in nodes:
            if node["kind"] == "sdt":
                data = (directory / node["file"]).read_bytes()
                payload["header_contract"] = {
                    "oem_revision": int.from_bytes(data[24:28], "little"),
                    "creator_revision": int.from_bytes(data[32:36], "little"),
                }
                break
    if prefix == "efi":
        payload.update({"system_pa": 0x1000, "config_pa": 0x2000, "ebs_key": 9, "memory_map": []})
    (directory / f"acpi-{prefix}.json").write_text(json.dumps(payload), encoding="utf-8")


def write_nodes(directory: Path, prefix: str, values: list[tuple[str, str, int, bytes, list[dict]]]) -> list[dict]:
    result = []
    for index, (kind, signature, address, data, edges) in enumerate(values):
        name = f"acpi-{prefix}-{index:02d}.bin"
        (directory / name).write_bytes(data)
        result.append({"index": index, "kind": kind, "signature": signature, "instance": 0 if kind in ("rsdp", "asset") else 1, "address": address, "length": len(data), "sha256": hashlib.sha256(data).hexdigest(), "file": name, "edges": edges})
    return result


class GraphTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.directory = Path(self.tmp.name)
        self.case = "EFI-TEST-CASE-acpi-graph"

    def tearDown(self):
        self.tmp.cleanup()

    def make_graph(self, prefix="kernel", relocate=False):
        dsdt_address = 0x3000 if not relocate else 0x13000
        xsdt_address = 0x2000 if not relocate else 0x12000
        fadt_address = 0x4000 if not relocate else 0x14000
        dsdt = table("DSDT", b"\0")
        fadt_data = fadt(dsdt_address)
        xsdt_data = table("XSDT", struct.pack("<Q", fadt_address))
        root_data = rsdp(xsdt_address)
        nodes = write_nodes(self.directory, prefix, [
            ("rsdp", "RSDP", 0x1000 if not relocate else 0x11000, root_data, [{"link": "xsdt", "to": 1}]),
            ("sdt", "XSDT", xsdt_address, xsdt_data, [{"link": "entry", "to": 2}]),
            ("sdt", "FACP", fadt_address, fadt_data, [{"link": "dsdt", "to": 3}]),
            ("sdt", "DSDT", dsdt_address, dsdt, []),
        ])
        manifest(self.directory, prefix, self.case, nodes)
        return graph.Graph.from_manifest(self.directory, f"acpi-{prefix}.json")

    def make_qemu_case(self):
        """Create a complete checker input, including raw EFI and proof bytes."""
        self.make_graph()
        self.make_graph("efi", True)
        dsdt = table("DSDT", generated_dsdt())
        for prefix in ("kernel", "efi"):
            dsdt_path = self.directory / f"acpi-{prefix}-03.bin"
            dsdt_path.write_bytes(dsdt)
            manifest_path = self.directory / f"acpi-{prefix}.json"
            raw = json.loads(manifest_path.read_text())
            raw["nodes"][3].update({"length": len(dsdt), "sha256": hashlib.sha256(dsdt).hexdigest()})
            manifest_path.write_text(json.dumps(raw))
        for prefix, addresses in (
                ("kernel", (0x5000, 0x6000, 0x7000)),
                ("efi", (0x15000, 0x16000, 0x17000))):
            manifest_path = self.directory / f"acpi-{prefix}.json"
            raw = json.loads(manifest_path.read_text())
            xsdt_path = self.directory / f"acpi-{prefix}-01.bin"
            xsdt = bytearray(xsdt_path.read_bytes())
            xsdt.extend(struct.pack("<QQQ", *addresses))
            struct.pack_into("<I", xsdt, 4, len(xsdt))
            xsdt[9] = 0
            xsdt[9] = (-sum(xsdt)) & 0xFF
            xsdt_path.write_bytes(xsdt)
            raw["nodes"][1].update({"length": len(xsdt), "sha256": hashlib.sha256(xsdt).hexdigest()})
            raw["nodes"][1]["edges"].extend([
                {"link": "entry", "to": 4}, {"link": "entry", "to": 5},
                {"link": "entry", "to": 6},
            ])
            for index, (signature, address) in enumerate(zip(("APIC", "GTDT", "MCFG"), addresses), 4):
                if signature == "APIC":
                    data = bytearray(table(signature, b"\0" * 104))
                    data[36] = 0x0B
                    data[37] = 80
                    struct.pack_into("<I", data, 44, 0)
                    struct.pack_into("<Q", data, 104, 0x1000)
                    data[116] = 0x0C
                    data[117] = 24
                    struct.pack_into("<Q", data, 124, 0x2F000000)
                    data[136] = 3
                    data[9] = 0
                    data[9] = (-sum(data)) & 0xFF
                    data = bytes(data)
                elif signature == "GTDT":
                    data = semantic_table(signature)
                elif signature == "MCFG":
                    data = generated_mcfg()
                else:
                    data = table(signature, b"\0")
                name = f"acpi-{prefix}-{index:02d}.bin"
                (self.directory / name).write_bytes(data)
                raw["nodes"].append({"index": index, "kind": "sdt", "signature": signature,
                                     "instance": 1, "address": address, "length": len(data),
                                     "sha256": hashlib.sha256(data).hexdigest(), "file": name, "edges": []})
            manifest_path.write_text(json.dumps(raw))
        efi = graph.Graph.from_manifest(self.directory, "acpi-efi.json")
        system = bytearray(120)
        system[:8] = b"IBI SYST"
        struct.pack_into("<I", system, 12, 24)
        struct.pack_into("<Q", system, 104, 1)
        struct.pack_into("<Q", system, 112, 0x2000)
        struct.pack_into("<I", system, 16, zlib.crc32(system[:24]) & 0xFFFFFFFF)
        (self.directory / "acpi-efi-system.bin").write_bytes(system)
        config = graph.ACPI_GUID + struct.pack("<Q", efi.root_node.address)
        (self.directory / "acpi-efi-config.bin").write_bytes(config)
        descriptors = [(6, 0x1000, 4, 0), (9, 0x11000, 0x40, 0)]
        memory = b"".join(struct.pack("<I4xQQQQ", t, pa, 0, pages, attr)
                           for t, pa, pages, attr in descriptors)
        (self.directory / "acpi-efi-memory.bin").write_bytes(memory)
        (self.directory / "acpi-efi-memory-key.bin").write_bytes(struct.pack("<Q", efi.ebs_key))
        acpi_ebs_record(self.directory, efi, memory)
        raw = json.loads((self.directory / "acpi-efi.json").read_text())
        raw.update({"memory_map": [{"type": t, "pa": pa, "pages": pages, "attributes": attr}
                                    for t, pa, pages, attr in descriptors],
                    "memory_map_file": "acpi-efi-memory.bin", "memory_map_key": raw["ebs_key"],
                    "ebs_record_file": "acpi-efi-ebs.json"})
        (self.directory / "acpi-efi.json").write_text(json.dumps(raw))
        invocation = "0123456789abcdef0123456789abcdef"
        records = {node.signature: node.data for node in efi.all_tables()
                   if node.signature in ("FACP", "DSDT", "APIC", "GTDT", "MCFG")}
        (self.directory / "ACPIWIN.BIN").write_bytes(graph.write_windows_proof(self.case, invocation,
                                                                                   [name.encode("ascii") for name in records], records))
        (self.directory / "EFIRESULT.TXT").write_bytes(
            f"EFI-COMMAND-RUN-{invocation}\r\n".encode("ascii"))
        sidecar = graph.build_namespace_sidecar([generated_dsdt()])
        (self.directory / "aml-namespace.json").write_text(json.dumps(sidecar), encoding="utf-8")
        namespace = {row["path"]: row for row in sidecar["devices"]}
        features, resource_checks = graph.build_capture_contract(efi.all_tables(), namespace)
        (self.directory / "acpi-resources.json").write_text(
            json.dumps({"schema_version": 1, "source": "captured", "checks": resource_checks}),
            encoding="utf-8")
        (self.directory / "acpi-case.json").write_text(json.dumps({
            "schema_version": 1, "profile": "qemu-winpe", "case": self.case,
            "source_expected": "generated", "features": features, "input_sha256": {},
            "invocation": invocation,
        }), encoding="utf-8")

    def make_static_bgrt_case(self, payload: bytes):
        rows = []
        static_nodes = []
        tables = ("FACP", "DSDT", "APIC", "GTDT", "BGRT")
        for index, signature in enumerate(tables, 1):
            name = f"acpi-static-{index:02d}.bin"
            data = payload if signature == "BGRT" else (
                fadt(0x3000) if signature == "FACP" else semantic_table(signature))
            (self.directory / name).write_bytes(data)
            rows.append({"signature": signature, "instance": 1, "file": name})
            static_nodes.append(type("StaticNode", (), {"signature": signature, "data": data})())
        (self.directory / "acpi-static.json").write_text(
            json.dumps({"schema_version": 1, "tables": rows}), encoding="utf-8")
        features, resource_checks = graph.build_capture_contract(static_nodes, {})
        (self.directory / "acpi-resources.json").write_text(
            json.dumps({"schema_version": 1, "source": "captured", "checks": resource_checks}),
            encoding="utf-8")
        (self.directory / "acpi-case.json").write_text(json.dumps({
            "schema_version": 1, "profile": "dt-static", "case": self.case,
            "source_expected": "generated", "features": features, "input_sha256": {},
        }), encoding="utf-8")

    def add_graph_bgrt(self, status: int, version: int = 1, image: int = 0):
        self.make_graph()
        manifest_path = self.directory / "acpi-kernel.json"
        raw = json.loads(manifest_path.read_text())
        xsdt_path = self.directory / "acpi-kernel-01.bin"
        xsdt = bytearray(xsdt_path.read_bytes())
        address = 0x5000
        xsdt.extend(struct.pack("<Q", address))
        struct.pack_into("<I", xsdt, 4, len(xsdt))
        xsdt[9] = 0
        xsdt[9] = (-sum(xsdt)) & 0xFF
        xsdt_path.write_bytes(xsdt)
        raw["nodes"][1].update({"length": len(xsdt), "sha256": hashlib.sha256(xsdt).hexdigest()})
        raw["nodes"][1]["edges"].append({"link": "entry", "to": 4})
        data = bgrt_table(version, status, image)
        name = "acpi-kernel-04.bin"
        (self.directory / name).write_bytes(data)
        raw["nodes"].append({
            "index": 4, "kind": "sdt", "signature": "BGRT", "instance": 1,
            "address": address, "length": len(data),
            "sha256": hashlib.sha256(data).hexdigest(), "file": name, "edges": [],
        })
        manifest_path.write_text(json.dumps(raw))
        return graph.Graph.from_manifest(self.directory, "acpi-kernel.json")

    def test_relocated_graph_preserves_payload(self):
        left = self.make_graph()
        right = self.make_graph("efi", True)
        self.assertEqual(graph.compare_graphs(left, right), [])

    def test_bad_rsdp_checksum_is_rejected(self):
        self.make_graph()
        path = self.directory / "acpi-kernel-00.bin"
        data = bytearray(path.read_bytes())
        data[8] ^= 1
        path.write_bytes(data)
        with self.assertRaises(graph.AcpiError):
            graph.Graph.from_manifest(self.directory, "acpi-kernel.json")

    def test_bad_xsdt_pointer_is_rejected(self):
        self.make_graph()
        path = self.directory / "acpi-kernel-00.bin"
        data = bytearray(path.read_bytes())
        struct.pack_into("<Q", data, 24, 0x9999)
        data[8] = (-sum(data[:20])) & 0xFF
        data[32] = (-sum(data)) & 0xFF
        path.write_bytes(data)
        with self.assertRaises(graph.AcpiError):
            graph.Graph.from_manifest(self.directory, "acpi-kernel.json")

    def test_fadt_mirror_disagreement_is_rejected(self):
        self.make_graph()
        path = self.directory / "acpi-kernel-02.bin"
        data = bytearray(path.read_bytes())
        struct.pack_into("<Q", data, 140, 0x4001)
        data[9] = 0
        data[9] = (-sum(data)) & 0xFF
        path.write_bytes(data)
        manifest_path = self.directory / "acpi-kernel.json"
        raw = json.loads(manifest_path.read_text())
        raw["nodes"][2]["sha256"] = hashlib.sha256(data).hexdigest()
        manifest_path.write_text(json.dumps(raw))
        with self.assertRaisesRegex(graph.AcpiError, "mirrors disagree"):
            graph.Graph.from_manifest(self.directory, "acpi-kernel.json")

    def test_high_address_legacy_truncation_and_missing_x_dsdt_fail(self):
        self.make_graph()
        path = self.directory / "acpi-kernel-02.bin"
        original = bytearray(path.read_bytes())
        for legacy, extended, message in ((0x3000, 0x100000000, "high DSDT"), (0, 0, "X_DSDT")):
            data = bytearray(original)
            struct.pack_into("<I", data, 40, legacy)
            struct.pack_into("<Q", data, 140, extended)
            data[9] = 0
            data[9] = (-sum(data)) & 0xFF
            path.write_bytes(data)
            manifest_path = self.directory / "acpi-kernel.json"
            raw = json.loads(manifest_path.read_text())
            raw["nodes"][2]["sha256"] = hashlib.sha256(data).hexdigest()
            manifest_path.write_text(json.dumps(raw))
            with self.assertRaisesRegex(graph.AcpiError, message):
                graph.Graph.from_manifest(self.directory, "acpi-kernel.json")

    def test_system_table_signature_is_required(self):
        efi = self.make_graph("efi", True)
        system = bytearray(120)
        struct.pack_into("<I", system, 12, 24)
        struct.pack_into("<Q", system, 104, 1)
        struct.pack_into("<Q", system, 112, 0x2000)
        system[:8] = b"NOTSYST!"
        crc = zlib.crc32(system[:24]) & 0xffffffff
        struct.pack_into("<I", system, 16, crc)
        (self.directory / "acpi-efi-system.bin").write_bytes(system)
        (self.directory / "acpi-efi-config.bin").write_bytes(graph.ACPI_GUID + struct.pack("<Q", efi.root_node.address))
        descriptors = [(6, 0x1000, 0x40, 0), (9, 0x11000, 0x40, 0)]
        memory = b"".join(struct.pack("<I4xQQQQ", row[0], row[1], 0, row[2], row[3]) for row in descriptors)
        (self.directory / "acpi-efi-memory.bin").write_bytes(memory)
        (self.directory / "acpi-efi-memory-key.bin").write_bytes(struct.pack("<Q", efi.ebs_key))
        acpi_ebs_record(self.directory, efi, memory)
        raw = json.loads((self.directory / "acpi-efi.json").read_text())
        raw.update({"memory_map": [{"type": t, "pa": pa, "pages": pages, "attributes": attr}
                                    for t, pa, pages, attr in descriptors],
                    "memory_map_file": "acpi-efi-memory.bin", "memory_map_key": raw["ebs_key"],
                    "ebs_record_file": "acpi-efi-ebs.json"})
        (self.directory / "acpi-efi.json").write_text(json.dumps(raw))
        with self.assertRaisesRegex(graph.AcpiError, "signature"):
            graph.Graph.from_manifest(self.directory, "acpi-efi.json").validate_efi_bytes(self.directory)

    def test_xsdt_root_list_shrink_is_accepted_in_order(self):
        self.make_graph()
        optional = table("FPDT", b"\0")
        (self.directory / "acpi-kernel-04.bin").write_bytes(optional)
        xsdt_path = self.directory / "acpi-kernel-01.bin"
        xsdt = bytearray(xsdt_path.read_bytes())
        xsdt.extend(struct.pack("<Q", 0x5000))
        struct.pack_into("<I", xsdt, 4, len(xsdt))
        xsdt[9] = 0
        xsdt[9] = (-sum(xsdt)) & 0xff
        xsdt_path.write_bytes(xsdt)
        manifest_path = self.directory / "acpi-kernel.json"
        raw = json.loads(manifest_path.read_text())
        raw["nodes"][1].update({"length": len(xsdt), "sha256": hashlib.sha256(xsdt).hexdigest()})
        raw["nodes"][1]["edges"].append({"link": "entry", "to": 4})
        raw["nodes"].append({"index": 4, "kind": "sdt", "signature": "FPDT", "instance": 1,
                              "address": 0x5000, "length": len(optional),
                              "sha256": hashlib.sha256(optional).hexdigest(),
                              "file": "acpi-kernel-04.bin", "edges": []})
        manifest_path.write_text(json.dumps(raw))
        left = graph.Graph.from_manifest(self.directory, "acpi-kernel.json")
        efi = self.make_graph("efi", True)
        self.assertEqual(graph.compare_graphs(left, efi), [])

    def test_namespace_missing_dependency_and_cycle_are_rejected(self):
        current = self.make_graph()
        aml = b"".join(node.data for node in current.all_tables() if node.signature in ("DSDT", "SSDT"))
        (self.directory / "aml-namespace.json").write_text(json.dumps({"schema_version": 1, "aml_sha256": hashlib.sha256(aml).hexdigest(), "devices": [
            {"path": "\\_SB.A", "hid": "ACME0001", "uid": 0, "crs": [], "depends": ["\\_SB.MISSING"]},
            {"path": "\\_SB.B", "hid": "ACME0001", "uid": 0, "crs": [], "depends": ["\\_SB.C"]},
            {"path": "\\_SB.C", "hid": "ACME0002", "uid": 1, "crs": [], "depends": ["\\_SB.B"]},
        ]}), encoding="utf-8")
        errors = graph.validate_namespace(self.directory, current)
        codes = {row["code"] for row in errors}
        self.assertIn("missing-dependency", codes)
        self.assertIn("dependency-cycle", codes)
        self.assertIn("duplicate-hid-uid", codes)

    def test_namespace_sidecar_claims_must_match_aml_bytes(self):
        current = self.make_graph()
        aml_nodes = list(current.root_tables)
        for parent in current.root_tables:
            for edge in parent.edges:
                if edge.link == "dsdt":
                    aml_nodes.append(current.nodes[edge.to])
        aml = b"".join(node.data for node in aml_nodes if node.signature in ("DSDT", "SSDT"))
        (self.directory / "aml-namespace.json").write_text(json.dumps({
            "schema_version": 1, "aml_sha256": hashlib.sha256(aml).hexdigest(), "devices": [{
                "path": "\\_SB0.DEV0", "hid": "FAKE0001", "uid": 9, "crs": [], "depends": [],
            }],
        }), encoding="utf-8")
        errors = graph.validate_namespace(self.directory, current)
        codes = {row["code"] for row in errors}
        self.assertIn("namespace-device-not-in-aml", codes)
        self.assertIn("namespace-value-not-in-aml", codes)
        self.assertIn("namespace-object-not-in-aml", codes)

    def test_namespace_claims_are_bound_to_the_declared_device(self):
        current = self.make_graph()
        aml = aml_device("DEV0", "ACME0001", 0, 0x100) + aml_device("DEV1", "ACME0002", 1, 0x200)
        dsdt_path = self.directory / "acpi-kernel-03.bin"
        dsdt = table("DSDT", aml)
        dsdt_path.write_bytes(dsdt)
        manifest_path = self.directory / "acpi-kernel.json"
        raw = json.loads(manifest_path.read_text())
        raw["nodes"][3].update({"length": len(dsdt), "sha256": hashlib.sha256(dsdt).hexdigest()})
        manifest_path.write_text(json.dumps(raw))
        current = graph.Graph.from_manifest(self.directory, "acpi-kernel.json")
        (self.directory / "aml-namespace.json").write_text(json.dumps({
            "schema_version": 1,
            "aml_sha256": hashlib.sha256(aml).hexdigest(),
            "devices": [
                {"path": "\\_SB.DEV0", "hid": "ACME0002", "uid": 1, "adr": 0x200,
                 "sta": 15, "crs": [], "prt": [0], "depends": []},
                {"path": "\\_SB.DEV1", "hid": "ACME0001", "uid": 0, "adr": 0x100,
                 "sta": 15, "crs": [], "prt": [0], "depends": []},
            ],
        }), encoding="utf-8")
        errors = graph.validate_namespace(self.directory, current)
        self.assertIn("namespace-value-mismatch", {row["code"] for row in errors})

    def test_generated_dsdt_sidecar_captures_device_objects(self):
        aml = aml_device("DEV0", "ACME0001", 0, 0x100)
        sidecar = graph.build_namespace_sidecar([aml])
        self.assertEqual(sidecar["schema_version"], 1)
        self.assertEqual(sidecar["devices"][0]["path"], "\\_SB.DEV0")
        self.assertEqual(sidecar["devices"][0]["hid"], "ACME0001")
        self.assertEqual(sidecar["devices"][0]["uid"], 0)
        self.assertEqual(sidecar["devices"][0]["crs"], [])
        (self.directory / "aml-namespace.json").write_text(json.dumps(sidecar), encoding="utf-8")
        current = self.make_graph()
        dsdt = table("DSDT", aml)
        (self.directory / "acpi-kernel-03.bin").write_bytes(dsdt)
        manifest_path = self.directory / "acpi-kernel.json"
        raw = json.loads(manifest_path.read_text())
        raw["nodes"][3].update({"length": len(dsdt), "sha256": hashlib.sha256(dsdt).hexdigest()})
        manifest_path.write_text(json.dumps(raw))
        current = graph.Graph.from_manifest(self.directory, "acpi-kernel.json")
        self.assertEqual(graph.validate_namespace(self.directory, current), [])

    def test_generated_cpu_sidecar_uses_processor_identity_without_crs(self):
        for hid in ("ACPI0007", None):
            with self.subTest(hid=hid):
                aml = aml_cpu_device("CPU0", 0, hid)
                sidecar = graph.build_namespace_sidecar([aml])
                self.assertNotIn("crs", sidecar["devices"][0])
                (self.directory / "aml-namespace.json").write_text(
                    json.dumps(sidecar), encoding="utf-8")
                current = self.make_graph()
                dsdt = table("DSDT", aml)
                (self.directory / "acpi-kernel-03.bin").write_bytes(dsdt)
                manifest_path = self.directory / "acpi-kernel.json"
                raw = json.loads(manifest_path.read_text())
                raw["nodes"][3].update({
                    "length": len(dsdt),
                    "sha256": hashlib.sha256(dsdt).hexdigest(),
                })
                manifest_path.write_text(json.dumps(raw))
                current = graph.Graph.from_manifest(
                    self.directory, "acpi-kernel.json")
                self.assertEqual(
                    graph.validate_namespace(self.directory, current), [])

    def test_generated_prt_package_skips_element_count(self):
        aml = aml_device("PC00", "PNP0A08", 0, 0)
        sidecar = graph.build_namespace_sidecar([aml])
        self.assertEqual(
            sidecar["devices"][0]["prt"], [[0xffff, 0, 0, 29]])

    def test_generated_prt_package_rejects_payload_overrun(self):
        aml = bytearray(aml_device("PC00", "PNP0A08", 0, 0))
        package = aml.index(b"\x08_PRT") + 5
        inner = aml.index(b"\x12", package + 1)
        self.assertEqual(aml[inner], 0x12)
        aml[inner + 1] -= 1
        with self.assertRaisesRegex(graph.AcpiError, "truncated u32"):
            graph.build_namespace_sidecar([bytes(aml)])

    def test_unrecorded_rsdt_alias_is_not_required(self):
        self.make_graph()
        path = self.directory / "acpi-kernel-00.bin"
        data = bytearray(path.read_bytes())
        struct.pack_into("<I", data, 16, 0x7000)
        data[8] = 0
        data[8] = (-sum(data[:20])) & 0xFF
        data[32] = 0
        data[32] = (-sum(data)) & 0xFF
        path.write_bytes(data)
        manifest_path = self.directory / "acpi-kernel.json"
        raw = json.loads(manifest_path.read_text())
        raw["nodes"][0]["sha256"] = hashlib.sha256(data).hexdigest()
        manifest_path.write_text(json.dumps(raw))
        graph.Graph.from_manifest(self.directory, "acpi-kernel.json")

    def test_bgrt_rejects_short_and_out_of_bounds_bitmaps(self):
        with self.assertRaisesRegex(graph.AcpiError, "image header"):
            graph._validate_bmp(b"BM" + struct.pack("<I", 14) + b"\0" * 8)
        bmp = bytearray(54)
        bmp[:2] = b"BM"
        struct.pack_into("<I", bmp, 2, len(bmp))
        struct.pack_into("<I", bmp, 10, 54)
        struct.pack_into("<I", bmp, 14, 40)
        struct.pack_into("<i", bmp, 18, 1)
        struct.pack_into("<i", bmp, 22, 1)
        struct.pack_into("<H", bmp, 26, 1)
        struct.pack_into("<H", bmp, 28, 32)
        with self.assertRaisesRegex(graph.AcpiError, "pixels"):
            graph._validate_bmp(bytes(bmp))

    def test_low_power_s0_without_facs_fails_semantics(self):
        current = self.make_graph()
        checker_path = Path(__file__).with_name("acpi-check.py")
        spec = importlib.util.spec_from_file_location("acpi_checker_facs", checker_path)
        checker = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(checker)
        path = self.directory / "acpi-kernel-02.bin"
        data = bytearray(path.read_bytes())
        struct.pack_into("<I", data, 112, (1 << 20) | (1 << 21))
        data[9] = 0
        data[9] = (-sum(data)) & 0xFF
        path.write_bytes(data)
        raw = json.loads((self.directory / "acpi-kernel.json").read_text())
        raw["nodes"][2]["sha256"] = hashlib.sha256(data).hexdigest()
        (self.directory / "acpi-kernel.json").write_text(json.dumps(raw))
        current = graph.Graph.from_manifest(self.directory, "acpi-kernel.json")
        checks = []
        checker._check_table_semantics(current, {name: False for name in ("pci_ecam", "iort_dma", "csrt_hal", "kd", "spcr", "pptt", "bgrt")}, checks)
        self.assertIn("low-power-s0-missing-facs", {row["code"] for row in checks})

    def test_manifest_size_limit_is_checked_before_parse(self):
        path = self.directory / "acpi-kernel.json"
        path.write_text("{" + "x" * (graph.MAX_MANIFEST + 1) + "}")
        with self.assertRaisesRegex(graph.AcpiError, "manifest size"):
            graph.Graph.from_manifest(self.directory, "acpi-kernel.json")

    def test_resource_expectation_without_table_evidence_fails_closed(self):
        current = self.make_graph()
        (self.directory / "acpi-resources.json").write_text(json.dumps({
            "schema_version": 1,
            "checks": [{"kind": "cpu", "node": "cpu0", "field": "cpu.uid", "expected": 7}],
        }), encoding="utf-8")
        checker_path = Path(__file__).with_name("acpi-check.py")
        spec = importlib.util.spec_from_file_location("acpi_checker_resources", checker_path)
        checker = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(checker)
        checks = []
        self.assertFalse(checker._check_resource_values(current, self.directory, checks))
        self.assertEqual(checks[0]["code"], "field-evidence-missing")

    def test_resource_readers_use_spec_offsets(self):
        class Node:
            def __init__(self, signature, data):
                self.signature, self.data = signature, data
        mcfg = bytearray(table("MCFG", b"\0" * 24))
        struct.pack_into("<Q", mcfg, 44, 0x40000000)
        struct.pack_into("<H", mcfg, 52, 3)
        mcfg[54:56] = bytes((2, 0xff))
        gtdt = bytearray(table("GTDT", b"\0" * 60))
        struct.pack_into("<I", gtdt, 56, 29)
        struct.pack_into("<I", gtdt, 64, 27)
        iort = bytearray(table("IORT", b"\0" * 48))
        struct.pack_into("<I", iort, 36, 1)
        struct.pack_into("<I", iort, 40, 44)
        iort[44] = 4
        struct.pack_into("<H", iort, 45, 40)
        struct.pack_into("<I", iort, 52, 1)
        struct.pack_into("<I", iort, 56, 20)
        struct.pack_into("<I", iort, 64, 7)
        struct.pack_into("<I", iort, 68, 2)
        struct.pack_into("<I", iort, 76, 44)
        csrt = bytearray(table("CSRT", b"\0" * 60))
        struct.pack_into("<I", csrt, 36, 60)
        struct.pack_into("<I", csrt, 56, 24)
        struct.pack_into("<I", csrt, 84, 12)
        struct.pack_into("<I", csrt, 92, 99)
        checker_path = Path(__file__).with_name("acpi-check.py")
        spec = importlib.util.spec_from_file_location("acpi_checker_offsets", checker_path)
        checker = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(checker)
        actual = checker._table_values_from_nodes([
            Node("MCFG", bytes(mcfg)), Node("GTDT", bytes(gtdt)),
            Node("IORT", bytes(iort)), Node("CSRT", bytes(csrt)),
        ])
        self.assertEqual(actual["pcie.ecam"], [0x40000000])
        self.assertEqual(actual["pcie.segment"], [3])
        self.assertEqual(actual["pcie.bus_first"], [2])
        self.assertEqual(actual["timer.physical_ppi"], [29])
        self.assertEqual(actual["timer.virtual_ppi"], [27])
        self.assertEqual(actual["iommu.stream_id"], [7, 8, 9])
        self.assertEqual(actual["csrt.group_id"], [99])

    def test_resource_actual_value_mismatch_fails(self):
        class Node:
            def __init__(self, signature, data):
                self.signature, self.data = signature, data
        mcfg = bytearray(table("MCFG", b"\0" * 24))
        struct.pack_into("<Q", mcfg, 44, 0x40000000)
        struct.pack_into("<H", mcfg, 52, 3)
        mcfg[54:56] = bytes((2, 0xff))
        (self.directory / "acpi-resources.json").write_text(json.dumps({
            "schema_version": 1,
            "checks": [{"kind": "pcie", "node": "pcie0", "field": "pcie.segment", "expected": 0}],
        }), encoding="utf-8")
        checker_path = Path(__file__).with_name("acpi-check.py")
        spec = importlib.util.spec_from_file_location("acpi_checker_resource_mismatch", checker_path)
        checker = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(checker)
        checks = []
        self.assertTrue(checker._check_resource_values([Node("MCFG", bytes(mcfg))], self.directory, checks))
        self.assertEqual(checks[0]["code"], "value-mismatch")

    def test_captured_contract_contains_features_and_live_values(self):
        self.make_qemu_case()
        current = graph.Graph.from_manifest(self.directory, "acpi-efi.json")
        sidecar = json.loads((self.directory / "aml-namespace.json").read_text())
        namespace = {row["path"]: row for row in sidecar["devices"]}
        features, checks = graph.build_capture_contract(current.all_tables(), namespace)
        self.assertTrue(features["pci_ecam"])
        self.assertIn({"kind": "table", "node": "pcie", "field": "pcie.ecam",
                       "expected": 0x10000000}, checks)
        self.assertIn({"kind": "table", "node": "cpu", "field": "cpu.pair",
                       "expected": {"uid": 0, "mpidr": 0x1000}}, checks)
        self.assertTrue(any(row["field"] == "aml.hid" for row in checks))
        self.assertTrue(checks)

    def test_empty_captured_contract_is_incomplete(self):
        self.make_qemu_case()
        (self.directory / "acpi-resources.json").write_text(json.dumps({
            "schema_version": 1, "source": "captured", "checks": [],
        }), encoding="utf-8")
        checker_path = Path(__file__).with_name("acpi-check.py")
        spec = importlib.util.spec_from_file_location("acpi_checker_empty_contract", checker_path)
        checker = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(checker)
        report = checker.check(self.directory)
        self.assertEqual(report["verdict"], "incomplete")
        self.assertIn("resource-contract-empty", {row["code"] for row in report["checks"]})

    def test_incoming_header_identity_and_revision_are_data_driven(self):
        class Node:
            kind = "sdt"
            signature = "FACP"
            instance = 1

            def __init__(self):
                self.data = bytearray(table("FACP", b"\0" * 112,
                                            oem_revision=0x8750,
                                            creator_revision=0x20180810))
                self.data[8] = 7
                self.data[10:16] = b"OTHER!"
                self.data[16:24] = b"INCOMING"
                self.data[28:32] = b"TEST"
                self.data[9] = 0
                self.data[9] = (-sum(self.data)) & 0xff
                self.data = bytes(self.data)

        checks = []
        checker_path = Path(__file__).with_name("acpi-check.py")
        spec = importlib.util.spec_from_file_location("acpi_checker_headers", checker_path)
        checker = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(checker)
        checker._check_header_contract([Node()], checks, rsdp(0x2000), "incoming")
        self.assertEqual(checks, [])

    def test_zero_table_revision_is_invalid(self):
        class Node:
            kind = "sdt"
            signature = "FACP"
            instance = 1
            data = table("FACP", b"\0" * 112)

        checks = []
        checker_path = Path(__file__).with_name("acpi-check.py")
        spec = importlib.util.spec_from_file_location("acpi_checker_revision", checker_path)
        checker = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(checker)
        data = bytearray(Node.data)
        data[8] = 0
        data[9] = 0
        data[9] = (-sum(data)) & 0xff
        Node.data = bytes(data)
        checker._check_header_contract([Node()], checks)
        self.assertIn("table-revision-invalid", {row["code"] for row in checks})

    def test_gic_version_and_distributor_are_read_from_gicd(self):
        class Node:
            def __init__(self, signature, data):
                self.signature, self.data = signature, data
        apic = bytearray(table("APIC", b"\0" * 104))
        apic[36] = 0x0B
        apic[37] = 80
        struct.pack_into("<I", apic, 44, 7)
        struct.pack_into("<Q", apic, 68, 0x1234)
        apic[116] = 0x0C
        apic[117] = 24
        struct.pack_into("<Q", apic, 124, 0x2F000000)
        apic[136] = 3
        checker_path = Path(__file__).with_name("acpi-check.py")
        spec = importlib.util.spec_from_file_location("acpi_checker_gic", checker_path)
        checker = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(checker)
        values = checker._table_values_from_nodes([Node("APIC", bytes(apic))])
        self.assertEqual(values["gic.distributor"], [0x2F000000])
        self.assertEqual(values["gic.version"], [3])
        self.assertEqual(values["gic.cpu_interface"], [0x1234])

    def test_cpu_uid_expectation_requires_uid_mpidr_pair(self):
        class Node:
            def __init__(self, signature, data):
                self.signature, self.data = signature, data
        apic = bytearray(table("APIC", b"\0" * 80))
        apic[36] = 0x0B
        apic[37] = 80
        struct.pack_into("<I", apic, 44, 7)
        struct.pack_into("<Q", apic, 104, 0x1234)
        (self.directory / "acpi-resources.json").write_text(json.dumps({
            "schema_version": 1,
            "checks": [{"kind": "cpu", "node": "cpu0", "field": "cpu.uid", "expected": 7}],
        }), encoding="utf-8")
        checker_path = Path(__file__).with_name("acpi-check.py")
        spec = importlib.util.spec_from_file_location("acpi_checker_cpu_pair", checker_path)
        checker = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(checker)
        checks = []
        self.assertFalse(checker._check_resource_values([Node("APIC", bytes(apic))], self.directory, checks))
        self.assertEqual(checks[0]["code"], "cpu-pair-evidence-missing")

    def test_csrt_descriptor_uses_spec_group_header_offset(self):
        class Node:
            def __init__(self, signature, data):
                self.signature, self.data = signature, data
        csrt = bytearray(table("CSRT", b"\0" * 60))
        struct.pack_into("<I", csrt, 36, 60)
        struct.pack_into("<I", csrt, 56, 24)
        struct.pack_into("<I", csrt, 84, 12)
        struct.pack_into("<I", csrt, 92, 101)
        checker_path = Path(__file__).with_name("acpi-check.py")
        spec = importlib.util.spec_from_file_location("acpi_checker_csrt_negative", checker_path)
        checker = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(checker)
        values = checker._table_values_from_nodes([Node("CSRT", bytes(csrt))])
        self.assertEqual(values["csrt.group_id"], [101])

    def test_static_table_manifest_has_count_and_aggregate_limits(self):
        checker_path = Path(__file__).with_name("acpi-check.py")
        spec = importlib.util.spec_from_file_location("acpi_checker_static_limits", checker_path)
        checker = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(checker)
        rows = [{"signature": "DSDT", "instance": 1, "file": "acpi-static-00.bin"} for _ in range(73)]
        (self.directory / "acpi-resources.json").write_text(json.dumps({
            "schema_version": 1, "checks": [{"kind": "cpu", "node": "cpu0",
                                                "field": "cpu.pair", "expected": [0, 0]}],
        }), encoding="utf-8")
        (self.directory / "acpi-static.json").write_text(json.dumps({"schema_version": 1, "tables": rows}), encoding="utf-8")
        with self.assertRaisesRegex(checker.AcpiError, "count limit"):
            checker._static_case(self.directory, {"features": {name: False for name in ("pci_ecam", "iort_dma", "csrt_hal", "kd", "spcr", "pptt", "bgrt")}, "input_sha256": {}})

    def test_generated_package_length_uses_aml_six_bit_form(self):
        devices = graph.build_namespace_sidecar([generated_dsdt()])["devices"]
        self.assertEqual({row["path"] for row in devices}, {"\\_SB.CPU0", "\\_SB.PCI0"})

    def test_generated_qemu_contract_contains_mcfg_and_dsdt(self):
        self.make_qemu_case()
        current = graph.Graph.from_manifest(self.directory, "acpi-efi.json")
        sidecar = json.loads((self.directory / "aml-namespace.json").read_text())
        namespace = {row["path"]: row for row in sidecar["devices"]}
        features, checks = graph.build_capture_contract(current.all_tables(), namespace)
        self.assertTrue(features["pci_ecam"])
        self.assertIn({"kind": "table", "node": "pcie", "field": "pcie.ecam",
                       "expected": 0x10000000}, checks)
        self.assertTrue(any(row["field"] == "aml.hid" for row in checks))

    def test_generated_header_revisions_follow_captured_identity(self):
        class Node:
            kind = "sdt"
            signature = "FACP"
            instance = 1

            def __init__(self, oem_revision=0x8750, creator_revision=0x20180810):
                self.data = table("FACP", b"\0" * 112,
                                  oem_revision=oem_revision,
                                  creator_revision=creator_revision)

        checker_path = Path(__file__).with_name("acpi-check.py")
        spec = importlib.util.spec_from_file_location("acpi_checker_generated_headers", checker_path)
        checker = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(checker)
        expected = {"oem_revision": 0x8750, "creator_revision": 0x20180810}
        checks = []
        checker._check_header_contract([Node(), Node()], checks, source="generated",
                                       expected_revisions=expected)
        self.assertEqual(checks, [])
        for offset, code in ((24, "oem-revision-invalid"), (32, "creator-revision-invalid")):
            node = Node()
            data = bytearray(node.data)
            struct.pack_into("<I", data, offset, 2)
            data[9] = 0
            data[9] = (-sum(data)) & 0xff
            node.data = bytes(data)
            checks = []
            checker._check_header_contract([Node(), node], checks, source="generated",
                                           expected_revisions=expected)
            self.assertEqual({row["code"] for row in checks}, {code})

    def test_malformed_generated_header_contract_fails_closed(self):
        class Node:
            kind = "sdt"
            signature = "FACP"
            instance = 1
            data = table("FACP", b"\0" * 112)

        checker_path = Path(__file__).with_name("acpi-check.py")
        spec = importlib.util.spec_from_file_location("acpi_checker_bad_header_contract", checker_path)
        checker = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(checker)
        checks = []
        checker._check_header_contract(
            [Node()], checks, source="generated",
            expected_revisions={"oem_revision": 0x8750})
        self.assertEqual({row["code"] for row in checks},
                         {"generated-header-contract-invalid"})

    def test_generated_qemu_contract_requires_mcfg(self):
        self.make_qemu_case()
        resources_path = self.directory / "acpi-resources.json"
        resources = json.loads(resources_path.read_text())
        resources["checks"] = [
            row for row in resources["checks"]
            if not row["field"].startswith("pcie.")
        ]
        resources_path.write_text(json.dumps(resources))
        for prefix in ("kernel", "efi"):
            path = self.directory / f"acpi-{prefix}-01.bin"
            data = bytearray(path.read_bytes())
            del data[-8:]
            struct.pack_into("<I", data, 4, len(data))
            data[9] = 0
            data[9] = (-sum(data)) & 0xff
            path.write_bytes(data)
            manifest_path = self.directory / f"acpi-{prefix}.json"
            manifest = json.loads(manifest_path.read_text())
            manifest["nodes"][1].update({
                "length": len(data), "sha256": hashlib.sha256(data).hexdigest(),
            })
            manifest["nodes"][1]["edges"].pop()
            manifest_path.write_text(json.dumps(manifest))
        checker_path = Path(__file__).with_name("acpi-check.py")
        spec = importlib.util.spec_from_file_location("acpi_checker_mcfg", checker_path)
        checker = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(checker)
        report = checker.check(self.directory)
        self.assertEqual(report["verdict"], "fail", report)
        self.assertIn(("required-table-missing", "MCFG"), {
            (row["code"], row.get("table")) for row in report["checks"]
        })

    def test_full_qemu_case_fixture_passes_checker(self):
        self.make_qemu_case()
        checker_path = Path(__file__).with_name("acpi-check.py")
        spec = importlib.util.spec_from_file_location("acpi_checker_qemu_fixture", checker_path)
        checker = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(checker)
        report = checker.check(self.directory)
        self.assertEqual(report["verdict"], "pass", report)

    def test_qemu_case_rejects_malformed_acpi_contract_fields(self):
        self.make_qemu_case()
        path = self.directory / "acpi-kernel-04.bin"
        data = bytearray(path.read_bytes())
        struct.pack_into("<Q", data, 124, 0)
        data[9] = 0
        data[9] = (-sum(data)) & 0xFF
        path.write_bytes(data)
        manifest_path = self.directory / "acpi-kernel.json"
        manifest = json.loads(manifest_path.read_text())
        manifest["nodes"][4]["sha256"] = hashlib.sha256(data).hexdigest()
        manifest_path.write_text(json.dumps(manifest))
        checker_path = Path(__file__).with_name("acpi-check.py")
        spec = importlib.util.spec_from_file_location("acpi_checker_contract_negative", checker_path)
        checker = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(checker)
        report = checker.check(self.directory)
        self.assertEqual(report["verdict"], "fail")
        self.assertTrue(any(row["code"] == "madt-gicd-fields-invalid" for row in report["checks"]))

    def test_qemu_case_accepts_windows_crlf_invocation(self):
        self.make_qemu_case()
        result = (self.directory / "EFIRESULT.TXT").read_bytes()
        self.assertEqual(result, b"EFI-COMMAND-RUN-0123456789abcdef0123456789abcdef\r\n")
        checker_path = Path(__file__).with_name("acpi-check.py")
        spec = importlib.util.spec_from_file_location("acpi_checker_crlf", checker_path)
        checker = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(checker)
        self.assertEqual(checker.check(self.directory)["verdict"], "pass")

    def test_run_iso_production_checker_accepts_complete_case(self):
        self.make_qemu_case()
        path = Path(__file__).with_name("run-iso.py")
        spec = importlib.util.spec_from_file_location("run_iso_checker", path)
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        module.check_acpi_case(self.directory)

    def test_qemu_case_rejects_stale_invocation_and_memory_type(self):
        self.make_qemu_case()
        checker_path = Path(__file__).with_name("acpi-check.py")
        spec = importlib.util.spec_from_file_location("acpi_checker_qemu_negative", checker_path)
        checker = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(checker)
        (self.directory / "EFIRESULT.TXT").write_text("EFI-COMMAND-RUN-fedcba9876543210fedcba9876543210\n", encoding="ascii")
        with self.assertRaises(checker.AcpiError):
            checker.check(self.directory)
        (self.directory / "EFIRESULT.TXT").write_text("EFI-COMMAND-RUN-0123456789abcdef0123456789abcdef\n", encoding="ascii")
        memory_path = self.directory / "acpi-efi-memory.bin"
        memory = bytearray(memory_path.read_bytes())
        struct.pack_into("<I", memory, 0, 7)
        memory_path.write_bytes(memory)
        report = checker.check(self.directory)
        self.assertEqual(report["verdict"], "fail")
        self.assertTrue(any(row["code"] == "raw-efi-rewalk" for row in report["checks"]))

    def test_qemu_case_rejects_stale_proof_pair(self):
        self.make_qemu_case()
        proof_path = self.directory / "ACPIWIN.BIN"
        stale = "fedcba9876543210fedcba9876543210"
        proof_path.write_bytes(proof_path.read_bytes().replace(
            b"0123456789abcdef0123456789abcdef", stale.encode("ascii")))
        (self.directory / "EFIRESULT.TXT").write_text(f"EFI-COMMAND-RUN-{stale}\n", encoding="ascii")
        checker_path = Path(__file__).with_name("acpi-check.py")
        spec = importlib.util.spec_from_file_location("acpi_checker_stale_pair", checker_path)
        checker = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(checker)
        with self.assertRaisesRegex(checker.AcpiError, "stale|case"):
            checker.check(self.directory)

    def test_incoming_source_fallback_is_rejected(self):
        self.make_qemu_case()
        case_path = self.directory / "acpi-case.json"
        case = json.loads(case_path.read_text())
        case["source_expected"] = "incoming"
        case_path.write_text(json.dumps(case))
        checker_path = Path(__file__).with_name("acpi-check.py")
        spec = importlib.util.spec_from_file_location("acpi_checker_source_fallback", checker_path)
        checker = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(checker)
        report = checker.check(self.directory)
        self.assertEqual(report["verdict"], "fail")
        self.assertTrue(any(row["code"] == "source-provenance-mismatch" for row in report["checks"]))

    def test_bgrt_orientation_status_bits_are_valid(self):
        graph.validate_bgrt_status(0x2, 0)
        graph.validate_bgrt_status(0x3, 0)
        with self.assertRaises(graph.AcpiError):
            graph.validate_bgrt_status(0x8, 0)
        with self.assertRaises(graph.AcpiError):
            graph.validate_bgrt_image_status(0x3, 0)

    def test_graph_bgrt_status_rules_are_applied_to_manifest(self):
        self.add_graph_bgrt(status=2)
        with self.assertRaisesRegex(graph.AcpiError, "displayed status"):
            self.add_graph_bgrt(status=3)

    def test_static_bgrt_semantics_fail_closed(self):
        cases = (
            ("short", table("BGRT", b"\0"), "bgrt-too-short"),
            ("version", bgrt_table(version=2), "bgrt-version-invalid"),
            ("status", bgrt_table(status=8), "bgrt-status-invalid"),
            ("image-type", bgrt_table(image_type=1), "bgrt-status-invalid"),
            ("image", bgrt_table(status=1), "bgrt-image-missing"),
        )
        checker_path = Path(__file__).with_name("acpi-check.py")
        spec = importlib.util.spec_from_file_location("acpi_checker_static_bgrt", checker_path)
        checker = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(checker)
        for name, payload, expected in cases:
            with self.subTest(name=name):
                self.make_static_bgrt_case(payload)
                report = checker.check(self.directory)
                self.assertEqual(report["verdict"], "fail", report)
                self.assertIn(expected, {row["code"] for row in report["checks"]})

    def test_required_table_shapes_and_feature_gates_fail_closed(self):
        current = self.make_graph()
        checker_path = Path(__file__).with_name("acpi-check.py")
        spec = importlib.util.spec_from_file_location("acpi_checker_shapes", checker_path)
        checker = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(checker)
        features = {name: False for name in ("pci_ecam", "iort_dma", "csrt_hal", "kd", "spcr", "pptt", "bgrt")}
        checks = []
        checker._check_table_semantics(current, features, checks)
        self.assertIn("required-table-missing", {row["code"] for row in checks})
        features["bgrt"] = True
        checks = []
        checker._check_table_semantics(current, features, checks)
        self.assertIn("required-table-missing", {row["code"] for row in checks})

    def test_input_reader_rejects_symlink(self):
        self.make_graph()
        path = self.directory / "acpi-kernel-03.bin"
        path.unlink()
        path.symlink_to("/dev/zero")
        with self.assertRaises((graph.AcpiError, graph.MissingEvidence)):
            graph.Graph.from_manifest(self.directory, "acpi-kernel.json")

    def test_handoff_capture_limits_fail_closed(self):
        graph.validate_capture_limits(36 + 64 * 8, 256, 72)
        with self.assertRaises(graph.AcpiError):
            graph.validate_capture_limits(36 + 65 * 8, 0, 0)
        with self.assertRaises(graph.AcpiError):
            graph.validate_capture_limits(36, 257, 0)
        with self.assertRaises(graph.AcpiError):
            graph.validate_capture_limits(36, 0, 73)

    def test_checker_json_input_limit_is_checked_before_read(self):
        checker_path = Path(__file__).with_name("acpi-check.py")
        spec = importlib.util.spec_from_file_location("acpi_checker_json_limit", checker_path)
        checker = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(checker)
        (self.directory / "large.json").write_text(json.dumps({"payload": "x" * (1024 * 1024 + 1)}), encoding="utf-8")
        with self.assertRaisesRegex(checker.AcpiError, "JSON size"):
            checker._obj(self.directory / "large.json")

    def test_aml_log_size_limit_rejects_untrusted_input(self):
        log = self.directory / "aml.log"
        log.write_bytes(b"x" * (8 * 1024 * 1024 + 1))
        output = self.directory / "aml-out"
        script = Path(__file__).parents[1] / "check-acpi-aml.py"
        result = subprocess.run([
            "python3", str(script), "--log", str(log), "--output", str(output),
            "--iasl", "/bin/true", "--acpiexec", "/bin/true",
        ], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("too large", result.stderr)

    def test_aml_tool_timeout_reaps_external_process(self):
        script = Path(__file__).parents[1] / "check-acpi-aml.py"
        spec = importlib.util.spec_from_file_location("acpi_aml_timeout", script)
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        log = io.BytesIO()
        with self.assertRaisesRegex(RuntimeError, "timed out"):
            module.run_tool([sys.executable, "-c", "import time; time.sleep(10)"], log, 0.02)

    def test_graph_aml_binding_includes_fadt_dsdt_child(self):
        current = self.make_graph()
        dsdt = current.nodes[3].data
        log = self.directory / "aml.log"
        log.write_bytes(
            f"AML export begin: {len(dsdt)}\nAML export data: {dsdt.hex()}\n"
            f"AML export end: {zlib.crc32(dsdt) & 0xffffffff:08x}\n".encode()
        )
        fake = self.directory / "fake-acpica"
        fake.write_text("""#!/bin/sh
prefix=
prev=
for arg in "$@"; do
    if [ "$prev" = -p ]; then prefix=$arg; fi
    prev=$arg
done
case "$1" in
    -d) : > "$prefix.dsl";;
    -tc) : > "$prefix.aml";;
esac
exit 0
""", encoding="utf-8")
        fake.chmod(0o755)
        output = self.directory / "aml-out"
        script = Path(__file__).parents[1] / "check-acpi-aml.py"
        result = subprocess.run([
            "python3", str(script), "--log", str(log), "--output", str(output),
            "--iasl", str(fake), "--acpiexec", str(fake), "--graph", str(self.directory),
        ], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_efi_raw_configuration_bytes_are_rewalked(self):
        efi = self.make_graph("efi", True)
        system = bytearray(120)
        system[:8] = b"IBI SYST"
        struct.pack_into("<I", system, 12, 24)
        struct.pack_into("<Q", system, 104, 1)
        struct.pack_into("<Q", system, 112, 0x2000)
        crc = zlib.crc32(system[:24]) & 0xffffffff
        struct.pack_into("<I", system, 16, crc)
        (self.directory / "acpi-efi-system.bin").write_bytes(system)
        config = bytearray(graph.ACPI_GUID + struct.pack("<Q", efi.root_node.address))
        (self.directory / "acpi-efi-config.bin").write_bytes(config)
        descriptors = [(6, 0x1000, 4, 0), (9, 0x11000, 0x40, 0)]
        memory = b"".join(struct.pack("<I4xQQQQ", row[0], row[1], 0, row[2], row[3]) for row in descriptors)
        (self.directory / "acpi-efi-memory.bin").write_bytes(memory)
        (self.directory / "acpi-efi-memory-key.bin").write_bytes(struct.pack("<Q", efi.ebs_key))
        acpi_ebs_record(self.directory, efi, memory)
        manifest_path = self.directory / "acpi-efi.json"
        raw = json.loads(manifest_path.read_text())
        raw["memory_map"] = [{"type": t, "pa": pa, "pages": pages, "attributes": attr} for t, pa, pages, attr in descriptors]
        raw["memory_map_file"] = "acpi-efi-memory.bin"
        raw["memory_map_key"] = raw["ebs_key"]
        raw["ebs_record_file"] = "acpi-efi-ebs.json"
        manifest_path.write_text(json.dumps(raw))
        efi = graph.Graph.from_manifest(self.directory, "acpi-efi.json")
        efi.validate_efi_bytes(self.directory)
        record_path = self.directory / "acpi-efi-ebs.json"
        record = json.loads(record_path.read_text())
        record["get_memory_map_key"] = efi.ebs_key - 1
        record_path.write_text(json.dumps(record))
        with self.assertRaisesRegex(graph.AcpiError, "GetMemoryMap key"):
            efi.validate_efi_bytes(self.directory)
        record["get_memory_map_key"] = efi.ebs_key
        record_path.write_text(json.dumps(record))
        config[16:24] = struct.pack("<Q", 0x9999)
        (self.directory / "acpi-efi-config.bin").write_bytes(config)
        with self.assertRaisesRegex(graph.AcpiError, "ACPI GUID"):
            efi.validate_efi_bytes(self.directory)

    def test_windows_proof_rejects_trailing_bytes_and_duplicates(self):
        dsdt = table("DSDT", b"\0")
        proof = graph.write_windows_proof(self.case, "0123456789abcdef0123456789abcdef", [b"DSDT"], {"DSDT": dsdt})
        with self.assertRaises(graph.AcpiError):
            graph.parse_windows_proof(proof + b"\0", self.case)
        duplicate = bytearray(proof)
        struct.pack_into("<I", duplicate, 16, 2)
        duplicate.extend(b"DSDT" + struct.pack("<I", len(dsdt)) + dsdt)
        with self.assertRaises(graph.AcpiError):
            graph.parse_windows_proof(bytes(duplicate), self.case)

    def test_windows_proof_round_trip(self):
        dsdt = table("DSDT", b"\0")
        proof = graph.write_windows_proof(self.case, "0123456789abcdef0123456789abcdef", [b"DSDT"], {"DSDT": dsdt})
        parsed = graph.parse_windows_proof(proof, self.case, "0123456789abcdef0123456789abcdef")
        self.assertEqual(parsed.records_for("DSDT"), [dsdt])

    def test_dt_static_case_reports_static_pass(self):
        rows = []
        static_nodes = []
        for index, signature in enumerate(("FACP", "DSDT", "APIC", "GTDT"), 1):
            name = f"acpi-static-{index:02d}.bin"
            payload = fadt(0x3000) if signature == "FACP" else semantic_table(signature)
            (self.directory / name).write_bytes(payload)
            rows.append({"signature": signature, "instance": 1, "file": name})
            static_nodes.append(type("StaticNode", (), {"signature": signature, "data": payload})())
        (self.directory / "acpi-static.json").write_text(json.dumps({"schema_version": 1, "tables": rows}), encoding="utf-8")
        features, resource_checks = graph.build_capture_contract(static_nodes, {})
        (self.directory / "acpi-case.json").write_text(json.dumps({
            "schema_version": 1, "profile": "dt-static", "case": self.case,
            "source_expected": "generated", "features": features, "input_sha256": {},
        }), encoding="utf-8")
        (self.directory / "acpi-resources.json").write_text(
            json.dumps({"schema_version": 1, "checks": resource_checks}), encoding="utf-8")
        checker_path = Path(__file__).with_name("acpi-check.py")
        spec = importlib.util.spec_from_file_location("acpi_checker_static", checker_path)
        checker = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(checker)
        self.assertEqual(checker.check(self.directory)["verdict"], "static-pass")

    def test_dt_static_resource_mismatch_is_not_a_pass(self):
        case = {
            "schema_version": 1, "profile": "dt-static", "case": self.case,
            "source_expected": "generated",
            "features": {name: False for name in ("pci_ecam", "iort_dma", "csrt_hal", "kd", "spcr", "pptt", "bgrt")},
            "input_sha256": {},
        }
        (self.directory / "acpi-case.json").write_text(json.dumps(case), encoding="utf-8")
        (self.directory / "acpi-resources.json").write_text(json.dumps({"schema_version": 1, "checks": [{"kind": "cpu", "node": "cpu0", "field": "cpu.uid", "expected": 9}]}), encoding="utf-8")
        rows = []
        for index, signature in enumerate(("FACP", "DSDT", "APIC", "GTDT"), 1):
            name = f"acpi-static-{index:02d}.bin"
            (self.directory / name).write_bytes(table(signature, b"\0"))
            rows.append({"signature": signature, "instance": 1, "file": name})
        (self.directory / "acpi-static.json").write_text(json.dumps({"schema_version": 1, "tables": rows}), encoding="utf-8")
        checker_path = Path(__file__).with_name("acpi-check.py")
        spec = importlib.util.spec_from_file_location("acpi_checker_resource_mismatch", checker_path)
        checker = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(checker)
        report = checker.check(self.directory)
        self.assertEqual(report["verdict"], "incomplete")
        self.assertTrue(any(row["code"] == "field-evidence-missing" for row in report["checks"]))


class AcpiCheckImportTest(unittest.TestCase):
    def test_checker_module_is_importable_as_a_script(self):
        path = Path(__file__).with_name("acpi-check.py")
        spec = importlib.util.spec_from_file_location("acpi_checker", path)
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        self.assertTrue(callable(module.check))


if __name__ == "__main__":
    unittest.main()
