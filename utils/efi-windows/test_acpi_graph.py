# SPDX-License-Identifier: LGPL-3.0-or-later
"""Host tests for ACPI graph and Windows proof validation."""

from __future__ import annotations

import hashlib
import importlib.util
import json
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest
import zlib

import acpi_graph as graph


def table(signature: str, payload: bytes = b"") -> bytes:
    data = bytearray(signature.encode("ascii") + b"\0\0\0\0\2\0")
    data.extend(b"AUXOS ")
    data.extend(b"AUXOS   ")
    data.extend(struct.pack("<I", 1))
    data.extend(b"AUX ")
    data.extend(struct.pack("<I", 1))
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
    struct.pack_into("<Q", data, 132, facs)
    struct.pack_into("<Q", data, 140, dsdt)
    data[9] = 0
    data[9] = (-sum(data)) & 0xFF
    return bytes(data)


def manifest(directory: Path, prefix: str, case: str, nodes: list[dict], root: int = 0, source: str = "generated") -> None:
    payload = {"schema_version": 1, "case": case, "domain_id": 4, "generation": 7, "source": source, "root": root, "nodes": nodes}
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

    def test_namespace_missing_dependency_and_cycle_are_rejected(self):
        current = self.make_graph()
        (self.directory / "aml-namespace.json").write_text(json.dumps({"schema_version": 1, "devices": [
            {"path": "\\_SB.A", "hid": "ACME0001", "uid": 0, "crs": [], "depends": ["\\_SB.MISSING"]},
            {"path": "\\_SB.B", "hid": "ACME0001", "uid": 0, "crs": [], "depends": ["\\_SB.C"]},
            {"path": "\\_SB.C", "hid": "ACME0002", "uid": 1, "crs": [], "depends": ["\\_SB.B"]},
        ]}), encoding="utf-8")
        errors = graph.validate_namespace(self.directory, current)
        codes = {row["code"] for row in errors}
        self.assertIn("missing-dependency", codes)
        self.assertIn("dependency-cycle", codes)
        self.assertIn("duplicate-hid-uid", codes)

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

    def test_efi_raw_configuration_bytes_are_rewalked(self):
        efi = self.make_graph("efi", True)
        system = bytearray(120)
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
        manifest_path = self.directory / "acpi-efi.json"
        raw = json.loads(manifest_path.read_text())
        raw["memory_map"] = [{"type": t, "pa": pa, "pages": pages, "attributes": attr} for t, pa, pages, attr in descriptors]
        raw["memory_map_file"] = "acpi-efi-memory.bin"
        manifest_path.write_text(json.dumps(raw))
        efi = graph.Graph.from_manifest(self.directory, "acpi-efi.json")
        efi.validate_efi_bytes(self.directory)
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
        case = {
            "schema_version": 1,
            "profile": "dt-static",
            "case": self.case,
            "source_expected": "generated",
            "features": {name: False for name in ("pci_ecam", "iort_dma", "csrt_hal", "kd", "spcr", "pptt", "bgrt")},
            "input_sha256": {},
        }
        (self.directory / "acpi-case.json").write_text(json.dumps(case), encoding="utf-8")
        (self.directory / "acpi-resources.json").write_text(json.dumps({"schema_version": 1, "checks": []}), encoding="utf-8")
        rows = []
        for index, signature in enumerate(("FACP", "DSDT", "APIC", "GTDT"), 1):
            name = f"acpi-static-{index:02d}.bin"
            (self.directory / name).write_bytes(table(signature, b"\0"))
            rows.append({"signature": signature, "instance": 1, "file": name})
        (self.directory / "acpi-static.json").write_text(json.dumps({"schema_version": 1, "tables": rows}), encoding="utf-8")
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
