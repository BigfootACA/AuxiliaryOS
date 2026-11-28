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
        parse_features,
        parse_windows_proof,
        sha256,
        validate_namespace,
    )
except ImportError:  # pragma: no cover - direct invocation from another cwd
    from utils.efi_windows.acpi_graph import (  # type: ignore
        AcpiError,
        Graph,
        MissingEvidence,
        compare_graphs,
        compare_windows_proof,
        parse_features,
        parse_windows_proof,
        sha256,
        validate_namespace,
    )


KNOWN_RESOURCE_FIELDS = {
    "cpu.uid",
    "cpu.mpidr",
    "gic.version",
    "gic.distributor",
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
}


def _obj(path: Path) -> dict:
    try:
        value = json.loads(path.read_text(encoding="utf-8"))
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


def _check_input_hashes(directory: Path, case: dict, checks: list[dict]) -> None:
    hashes = case.get("input_sha256", {})
    if not isinstance(hashes, dict):
        raise AcpiError("input_sha256 must be an object")
    for name, expected in hashes.items():
        if not isinstance(name, str) or Path(name).name != name or not re.fullmatch(r"[0-9a-f]{64}", expected or ""):
            raise AcpiError("input_sha256 contains an invalid entry")
        path = directory / name
        if not path.is_file():
            raise MissingEvidence(f"missing hashed input {name}")
        actual = hashlib.sha256(path.read_bytes()).hexdigest()
        if actual != expected:
            _add(checks, "inputs", "sha256-mismatch", table=name, expected=expected, actual=actual)


def _check_table_semantics(graph: Graph, features: dict[str, bool], checks: list[dict]) -> None:
    tables = graph.table_order()
    by_name = {signature: [node for node in tables if node.signature == signature] for signature in {node.signature for node in tables}}
    for required in ("FACP", "DSDT", "APIC", "GTDT"):
        if not by_name.get(required):
            _add(checks, "acpi", "required-table-missing", table=required, instance=1)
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
    # A root list must not contain duplicates for the singleton tables.
    for signature in ("FACP", "APIC", "GTDT", "MCFG"):
        if len(by_name.get(signature, [])) > 1:
            _add(checks, "acpi", "singleton-duplicate", table=signature, instance=2)
    # The graph parser has already checked byte identity, lengths and sums.  This
    # pass only checks fields whose expected values are supplied by resources.


def _check_resources(directory: Path, checks: list[dict]) -> bool:
    path = directory / "acpi-resources.json"
    if not path.is_file():
        raise MissingEvidence("acpi-resources.json is required")
    resources = _obj(path)
    if resources.get("schema_version") != 1 or not isinstance(resources.get("checks"), list):
        raise AcpiError("invalid acpi-resources schema")
    complete = True
    for row in resources["checks"]:
        if not isinstance(row, dict) or not isinstance(row.get("kind"), str) or not isinstance(row.get("node"), str):
            raise AcpiError("invalid resource check")
        field = row.get("field")
        if field not in KNOWN_RESOURCE_FIELDS:
            _add(checks, "resources", "unknown-field", expected=field)
            complete = False
            continue
        if "expected" not in row or not isinstance(row["expected"], (bool, int, str)):
            raise AcpiError("resource expected value is invalid")
    return complete


def _table_values_from_nodes(nodes) -> dict[str, list[int]]:
    values: dict[str, list[int]] = {}
    for node in nodes:
        data = node.data
        if node.signature == "MCFG" and len(data) >= 52:
            values.update({
                "pcie.ecam": [int.from_bytes(data[36:44], "little")],
                "pcie.segment": [int.from_bytes(data[44:46], "little")],
                "pcie.bus_first": [data[46]], "pcie.bus_last": [data[47]],
            })
        elif node.signature == "GTDT" and len(data) >= 92:
            values.update({
                "timer.physical_ppi": [int.from_bytes(data[76:80], "little")],
                "timer.virtual_ppi": [int.from_bytes(data[84:88], "little")],
            })
        elif node.signature == "APIC":
            for offset in range(36, len(data) - 2):
                if data[offset] == 0x0B and data[offset + 1] >= 80 and offset + data[offset + 1] <= len(data):
                    values.setdefault("cpu.uid", []).append(int.from_bytes(data[offset + 8:offset + 12], "little"))
                    values.setdefault("cpu.mpidr", []).append(int.from_bytes(data[offset + 56:offset + 64], "little"))
                    values.setdefault("gic.version", []).append(3)
                    offset += data[offset + 1] - 1
        elif node.signature == "IORT" and len(data) >= 48:
            values["iommu.stream_id"] = []
            for offset in range(36, len(data) - 8, 4):
                candidate = int.from_bytes(data[offset:offset + 4], "little")
                if candidate and candidate < 0x10000:
                    values["iommu.stream_id"].append(candidate)
    return values


def _table_values(graph: Graph) -> dict[str, list[int]]:
    return _table_values_from_nodes(graph.table_order())


def _check_resource_values(graph, directory: Path, checks: list[dict]) -> bool:
    path = directory / "acpi-resources.json"
    if not path.is_file():
        raise MissingEvidence("acpi-resources.json is required")
    resources = _obj(path)
    if resources.get("schema_version") != 1 or not isinstance(resources.get("checks"), list):
        raise AcpiError("invalid acpi-resources schema")
    values = _table_values(graph) if isinstance(graph, Graph) else _table_values_from_nodes(graph)
    namespace = {}
    namespace_path = directory / "aml-namespace.json"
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
        if field.startswith("aml."):
            device = namespace.get(row.get("node"), {})
            actual = device.get(field[4:]) if isinstance(device, dict) else None
            actuals = actual if isinstance(actual, list) else [actual] if actual is not None else None
        expected = row["expected"]
        if actuals is None:
            _add(checks, "resources", "field-evidence-missing", expected=field, actual=row.get("node"))
            complete = False
        elif expected not in actuals:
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
    instances: dict[str, int] = {}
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
        if not path.is_file():
            raise MissingEvidence(f"missing static table {file}")
        data = path.read_bytes()
        static_nodes.append(type("StaticNode", (), {"signature": signature, "data": data})())
        if len(data) < 36 or data[:4] != signature.encode("ascii") or int.from_bytes(data[4:8], "little") != len(data) or sum(data) & 0xFF:
            _add(checks, "static", "invalid-table", table=signature, instance=instance)
        coverage.append({"signature": signature, "instance": instance, "windows": "not-run"})
    required = {"FACP", "DSDT", "APIC", "GTDT"}
    if features["pci_ecam"]:
        required.add("MCFG")
    if features["iort_dma"]:
        required.add("IORT")
    if features["csrt_hal"]:
        required.add("CSRT")
    for signature in sorted(required):
        if signature not in instances:
            _add(checks, "static", "required-table-missing", table=signature, instance=1)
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
    if case.get("source_expected") != kernel.source or kernel.source != efi.source:
        _add(checks, "efi", "source-provenance-mismatch", expected=case.get("source_expected"), actual=kernel.source)
    checks.extend(compare_graphs(kernel, efi))
    try:
        efi.validate_efi_bytes(directory)
    except (AcpiError, MissingEvidence) as error:
        _add(checks, "efi", "raw-efi-rewalk", actual=str(error))
    checks.extend(validate_namespace(directory, kernel))
    _check_resource_values(kernel, directory, checks)
    _check_table_semantics(kernel, features, checks)
    proof_path = directory / "ACPIWIN.BIN"
    if not proof_path.is_file():
        raise MissingEvidence("ACPIWIN.BIN is required")
    if proof_path.stat().st_size > 2 * 1024 * 1024:
        raise AcpiError("ACPIWIN.BIN exceeds the size limit")
    proof = parse_windows_proof(proof_path.read_bytes(), kernel.case)
    windows_checks, coverage = compare_windows_proof(efi, proof, features)
    checks.extend(windows_checks)
    # Required EFI metadata is part of the graph evidence, not optional JSON.
    for key in ("system_pa", "config_pa", "ebs_key", "memory_map"):
        if getattr(efi, key) is None:
            _add(checks, "efi", "missing-efi-metadata", expected=key)
    return ("pass" if not checks else "fail"), checks, coverage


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
