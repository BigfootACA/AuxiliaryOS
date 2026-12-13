#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Strict ACPI graph and Windows proof primitives.

The checker deliberately treats manifests as claims.  Every address, edge and
digest is rebuilt from the bytes saved beside the manifest before it is used.
"""

from __future__ import annotations

from dataclasses import dataclass, field
import hashlib
import json
import os
from pathlib import Path
import re
import struct
import stat
from typing import Iterable, Mapping, Sequence
import zlib


MAX_NODES = 72
MAX_ROOTS = 64
MAX_PROOF = 2 * 1024 * 1024
MAX_MANIFEST = 1 * 1024 * 1024
MAX_MEMORY_MAP = 256
MAX_PROOF_RECORDS = 72
MAX_NAMESPACE_DEVICES = 256
MAX_NAMESPACE_DEPTH = 256
MAX_CONFIG_ENTRIES = 16
MAX_NAMESPACE_VALUE = 4096
MAX_EBS_RECORD = 16 * 1024
ACPI_GUID = bytes.fromhex("71e86888f1e4d311bc220080c73c8881")
SIGNATURE_RE = re.compile(r"^[A-Z0-9_]{4}$")
PROOF_MAGIC = b"ACPIWIN1"
OPTIONAL_DISCARDED = {"FPDT", "UEFI", "BERT"}


def validate_capture_limits(xsdt_length: int, memory_count: int, node_count: int) -> None:
    if xsdt_length < 36 or (xsdt_length - 36) % 8 or (xsdt_length - 36) // 8 > 64:
        raise AcpiError("EFI XSDT exceeds the capture limit")
    if memory_count > MAX_MEMORY_MAP:
        raise AcpiError("EFI memory map exceeds the capture limit")
    if node_count > MAX_NODES:
        raise AcpiError("EFI ACPI graph exceeds the capture limit")


class AcpiError(ValueError):
    """A malformed or inconsistent ACPI artifact."""


class MissingEvidence(AcpiError):
    """An otherwise valid case did not provide a required observation."""


def _u16(data: bytes, offset: int, end: int | None = None) -> int:
    limit = len(data) if end is None else end
    if offset < 0 or offset + 2 > limit:
        raise AcpiError("truncated u16")
    return struct.unpack_from("<H", data, offset)[0]


def _u32(data: bytes, offset: int, end: int | None = None) -> int:
    limit = len(data) if end is None else end
    if offset < 0 or offset + 4 > limit:
        raise AcpiError("truncated u32")
    return struct.unpack_from("<I", data, offset)[0]


def _u64(data: bytes, offset: int, end: int | None = None) -> int:
    limit = len(data) if end is None else end
    if offset < 0 or offset + 8 > limit:
        raise AcpiError("truncated u64")
    return struct.unpack_from("<Q", data, offset)[0]


def _validate_bmp(data: bytes) -> None:
    """Validate the complete BMP payload referenced by a BGRT."""
    if len(data) < 54 or data[:2] != b"BM" or _u32(data, 2) != len(data):
        raise AcpiError("invalid BGRT image header")
    pixel_offset = _u32(data, 10)
    dib_size = _u32(data, 14)
    if dib_size < 40 or dib_size > len(data) - 14:
        raise AcpiError("invalid BGRT DIB header")
    width = struct.unpack_from("<i", data, 18)[0]
    height = struct.unpack_from("<i", data, 22)[0]
    planes = _u16(data, 26)
    bits = _u16(data, 28)
    compression = _u32(data, 30)
    image_size = _u32(data, 34)
    if width == 0 or height == 0 or planes != 1:
        raise AcpiError("invalid BGRT bitmap geometry")
    if bits not in (1, 4, 8, 16, 24, 32):
        raise AcpiError("unsupported BGRT bitmap depth")
    if compression not in (0, 3) or (compression == 3 and bits not in (16, 32)):
        raise AcpiError("unsupported BGRT bitmap compression")
    if pixel_offset < 14 + dib_size or pixel_offset > len(data):
        raise AcpiError("BGRT bitmap offset is outside the image")
    row_bytes = ((abs(width) * bits + 31) // 32) * 4
    required = row_bytes * abs(height)
    if required > len(data) - pixel_offset:
        raise AcpiError("BGRT bitmap pixels are truncated")
    if image_size and image_size < required:
        raise AcpiError("BGRT bitmap image size is too small")
    if image_size and pixel_offset + image_size > len(data):
        raise AcpiError("BGRT bitmap image size is outside the image")


def validate_bgrt_status(status: int, image_type: int) -> None:
    if status & ~0x7 or image_type != 0:
        raise AcpiError("BGRT status or image type is invalid")


def validate_bgrt_image_status(status: int, image: int) -> None:
    if status & 1 and not image:
        raise AcpiError("BGRT displayed status has no image")


def checksum(data: bytes) -> int:
    return sum(data) & 0xFF


def sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def read_bounded(path: Path, limit: int) -> bytes:
    """Read one regular, non-symlink file with an enforced byte limit."""
    try:
        fd = os.open(path, os.O_RDONLY | os.O_CLOEXEC | os.O_NOFOLLOW)
    except OSError as error:
        raise MissingEvidence(f"cannot open {path.name}: {error}") from error
    try:
        info = os.fstat(fd)
        if not stat.S_ISREG(info.st_mode):
            raise AcpiError(f"{path.name} is not a regular file")
        if info.st_size > limit:
            raise AcpiError(f"{path.name} exceeds the input size limit")
        chunks = []
        total = 0
        while True:
            chunk = os.read(fd, min(64 * 1024, limit - total + 1))
            if not chunk:
                break
            total += len(chunk)
            if total > limit:
                raise AcpiError(f"{path.name} exceeds the input size limit")
            chunks.append(chunk)
        return b"".join(chunks)
    except OSError as error:
        raise MissingEvidence(f"cannot read {path.name}: {error}") from error
    finally:
        os.close(fd)


def _json_object(path: Path) -> dict:
    try:
        value = json.loads(read_bounded(path, MAX_MANIFEST).decode("utf-8"))
    except AcpiError as error:
        raise AcpiError(f"{path.name} exceeds the manifest size limit") from error
    except (OSError, UnicodeError, json.JSONDecodeError) as error:
        raise MissingEvidence(f"cannot read {path.name}: {error}") from error
    if not isinstance(value, dict):
        raise AcpiError(f"{path.name} is not a JSON object")
    return value


def _integer(value, name: str, *, minimum=0, maximum=None) -> int:
    if isinstance(value, bool) or not isinstance(value, int):
        raise AcpiError(f"{name} must be an integer")
    if value < minimum or (maximum is not None and value > maximum):
        raise AcpiError(f"{name} is outside its allowed range")
    return value


def _signature(value, name="signature") -> str:
    if not isinstance(value, str) or not SIGNATURE_RE.fullmatch(value):
        raise AcpiError(f"invalid {name}")
    return value


def _basename(value: str) -> str:
    if not isinstance(value, str) or Path(value).name != value:
        raise AcpiError("node file must be a basename")
    if not re.fullmatch(r"acpi-(?:kernel|efi)-[0-9]{2}\.bin", value):
        raise AcpiError(f"invalid node file name: {value}")
    return value


@dataclass(frozen=True)
class Edge:
    link: str
    to: int


@dataclass
class Node:
    index: int
    kind: str
    signature: str
    instance: int
    address: int
    length: int
    digest: str
    file: str
    data: bytes = field(repr=False)
    edges: tuple[Edge, ...] = ()

    def edge(self, link: str) -> "Node | None":
        values = [edge.to for edge in self.edges if edge.link == link]
        if len(values) > 1:
            raise AcpiError(f"node {self.index} has duplicate {link} edges")
        return self.graph.nodes[values[0]] if values else None  # type: ignore[attr-defined]


@dataclass
class Graph:
    case: str
    domain_id: int
    generation: int
    source: str
    root: int
    nodes: list[Node]
    system_pa: int | None = None
    config_pa: int | None = None
    ebs_key: int | None = None
    memory_map: list[dict] | None = None
    metadata: dict = field(default_factory=dict)

    def __post_init__(self):
        for node in self.nodes:
            object.__setattr__(node, "graph", self)

    @property
    def root_node(self) -> Node:
        try:
            node = self.nodes[self.root]
        except (IndexError, TypeError) as error:
            raise AcpiError("graph root is out of range") from error
        if node.kind != "rsdp":
            raise AcpiError("graph root is not an RSDP")
        return node

    @property
    def xsdt(self) -> Node:
        links = [edge.to for edge in self.root_node.edges if edge.link == "xsdt"]
        if len(links) != 1:
            raise AcpiError("graph must contain one XSDT edge")
        node = self.nodes[links[0]]
        if node.signature != "XSDT" or node.kind != "sdt":
            raise AcpiError("RSDP XSDT edge does not target XSDT")
        return node

    @property
    def root_tables(self) -> list[Node]:
        return [self.nodes[edge.to] for edge in self.xsdt.edges if edge.link == "entry"]

    def by_signature(self, signature: str) -> list[Node]:
        return [node for node in self.nodes if node.signature == signature]

    @classmethod
    def from_manifest(cls, directory: Path, name: str) -> "Graph":
        manifest_path = directory / name
        manifest = _json_object(manifest_path)
        if manifest.get("schema_version") != 1:
            raise AcpiError(f"{name}: unsupported schema version")
        case = manifest.get("case")
        if not isinstance(case, str) or not case:
            raise AcpiError(f"{name}: invalid case")
        source = manifest.get("source")
        if source not in ("generated", "incoming"):
            raise AcpiError(f"{name}: invalid source")
        domain = _integer(manifest.get("domain_id"), "domain_id", maximum=(1 << 64) - 1)
        generation = _integer(manifest.get("generation"), "generation", maximum=(1 << 64) - 1)
        raw_nodes = manifest.get("nodes")
        if not isinstance(raw_nodes, list) or not raw_nodes or len(raw_nodes) > MAX_NODES:
            raise AcpiError(f"{name}: invalid node count")
        nodes: list[Node] = []
        for expected_index, raw in enumerate(raw_nodes):
            if not isinstance(raw, dict):
                raise AcpiError(f"{name}: node is not an object")
            index = _integer(raw.get("index"), "node index", maximum=MAX_NODES - 1)
            if index != expected_index:
                raise AcpiError(f"{name}: node indices are not contiguous")
            kind = raw.get("kind")
            if kind not in ("rsdp", "sdt", "facs", "asset"):
                raise AcpiError(f"{name}: invalid node kind")
            signature = raw.get("signature")
            if kind == "rsdp":
                if signature != "RSDP":
                    raise AcpiError("RSDP node has the wrong signature")
            elif kind == "facs":
                if signature != "FACS":
                    raise AcpiError("FACS node has the wrong signature")
            elif kind == "asset":
                if signature != "BGRT-image":
                    raise AcpiError("asset node has the wrong signature")
            else:
                signature = _signature(signature)
            instance = _integer(raw.get("instance"), "node instance", maximum=MAX_ROOTS)
            address = _integer(raw.get("address"), "node address", maximum=(1 << 64) - 1)
            length = _integer(raw.get("length"), "node length", minimum=1, maximum=MAX_PROOF)
            digest = raw.get("sha256")
            if not isinstance(digest, str) or not re.fullmatch(r"[0-9a-f]{64}", digest):
                raise AcpiError("node sha256 must be lowercase hexadecimal")
            file = _basename(raw.get("file"))
            if file != f"acpi-{name.removeprefix('acpi-').removesuffix('.json')}-" + f"{index:02d}.bin":
                # A manifest may be named acpi-kernel.json/acpi-efi.json only.
                expected_prefix = "kernel" if name == "acpi-kernel.json" else "efi"
                if file != f"acpi-{expected_prefix}-{index:02d}.bin":
                    raise AcpiError(f"{name}: node file does not match its index")
            if length > MAX_PROOF:
                raise AcpiError("node length exceeds the ACPI evidence limit")
            data = read_bounded(directory / file, MAX_PROOF)
            if len(data) != length or sha256(data) != digest:
                raise AcpiError(f"{file}: length or sha256 does not match manifest")
            edges_raw = raw.get("edges", [])
            if not isinstance(edges_raw, list):
                raise AcpiError("node edges must be an array")
            edges: list[Edge] = []
            for edge in edges_raw:
                if not isinstance(edge, dict) or edge.get("link") not in (
                    "xsdt", "entry", "dsdt", "facs", "asset"
                ):
                    raise AcpiError("invalid graph edge")
                to = _integer(edge.get("to"), "edge target", maximum=MAX_NODES - 1)
                edges.append(Edge(edge["link"], to))
            nodes.append(Node(index, kind, signature, instance, address, length, digest, file, data, tuple(edges)))
        root = _integer(manifest.get("root"), "root", maximum=MAX_NODES - 1)
        graph = cls(case, domain, generation, source, root, nodes)
        graph.system_pa = _optional_uint(manifest, "system_pa")
        graph.config_pa = _optional_uint(manifest, "config_pa")
        graph.ebs_key = _optional_uint(manifest, "ebs_key")
        memory_map = manifest.get("memory_map")
        if memory_map is not None:
            if not isinstance(memory_map, list):
                raise AcpiError("memory_map must be an array")
            if len(memory_map) > MAX_MEMORY_MAP:
                raise AcpiError("memory_map exceeds the descriptor limit")
            graph.memory_map = []
            for descriptor in memory_map:
                if not isinstance(descriptor, dict):
                    raise AcpiError("memory map descriptor is not an object")
                graph.memory_map.append({
                    key: _integer(descriptor.get(key), key, maximum=(1 << 64) - 1)
                    for key in ("type", "pa", "pages", "attributes")
                })
        graph.metadata = manifest
        graph.validate()
        return graph

    def validate(self) -> None:
        if len(self.nodes) > MAX_NODES:
            raise AcpiError("too many graph nodes")
        self.root_node
        self.xsdt
        intervals = []
        for node in self.nodes:
            if node.address + node.length > 1 << 64:
                raise AcpiError("ACPI address wraps")
            for start, end, other in intervals:
                if node.address < end and start < node.address + node.length:
                    raise AcpiError(f"ACPI nodes {other} and {node.index} overlap")
            intervals.append((node.address, node.address + node.length, node.index))
            if node.kind == "sdt":
                if len(node.data) < 36 or _u32(node.data, 4) != len(node.data):
                    raise AcpiError(f"{node.signature} has an invalid header length")
                if node.data[:4] != node.signature.encode("ascii") or checksum(node.data):
                    raise AcpiError(f"{node.signature} has an invalid signature/checksum")
            elif node.kind == "rsdp":
                self._validate_rsdp(node)
            elif node.kind == "facs":
                if node.data[:4] != b"FACS" or _u32(node.data, 4) < 64 or _u32(node.data, 4) != len(node.data):
                    raise AcpiError("invalid FACS")
            elif node.kind == "asset":
                _validate_bmp(node.data)
        self._validate_edges_and_links()
        self._validate_rsdt_alias()

    def _validate_rsdt_alias(self) -> None:
        """Validate a legacy RSDT pointer when the source publishes one."""
        rsdt_address = _u32(self.root_node.data, 16)
        aliases = [node for node in self.nodes if node.signature == "RSDT"]
        if not rsdt_address:
            if aliases:
                raise AcpiError("RSDT alias is present without an RSDP pointer")
            return
        aliases = [node for node in aliases if node.address == rsdt_address]
        if not aliases:
            # The kernel snapshot may intentionally retain only its selected
            # XSDT root.  Validate an RSDT alias whenever the capture includes
            # it, without rejecting a valid RSDP whose alias was not captured.
            return
        if len(aliases) != 1:
            raise AcpiError("RSDP RSDT alias is duplicated")
        alias = aliases[0]
        if len(alias.data) < 36 or (len(alias.data) - 36) % 4:
            raise AcpiError("RSDT alias has an invalid length")
        entries = [_u32(alias.data, offset) for offset in range(36, len(alias.data), 4)]
        expected = [node.address for node in self.root_tables]
        if entries != expected:
            raise AcpiError("RSDT alias does not match XSDT order")

    def validate_efi_bytes(self, directory: Path) -> None:
        """Rewalk the EFI System Table/configuration bytes, not the manifest."""
        if self.system_pa is None or self.config_pa is None or self.ebs_key in (None, 0):
            raise AcpiError("EFI graph is missing system/config/map metadata")
        system_path = directory / "acpi-efi-system.bin"
        config_path = directory / "acpi-efi-config.bin"
        memory_name = self.metadata.get("memory_map_file")
        if memory_name != "acpi-efi-memory.bin":
            raise AcpiError("EFI graph is missing its raw memory map")
        try:
            system = read_bounded(system_path, MAX_PROOF)
            config = read_bounded(config_path, MAX_PROOF)
            memory = read_bounded(directory / memory_name, MAX_PROOF)
        except OSError as error:
            raise MissingEvidence(f"missing raw EFI evidence: {error}") from error
        if system[:8] != b"IBI SYST":
            raise AcpiError("EFI System Table signature is invalid")
        if len(system) < 120 or len(system) % 8:
            raise AcpiError("EFI System Table bytes are truncated")
        # EFI_TABLE_HEADER: signature, revision, header size, CRC, reserved.
        header_size = _u32(system, 12)
        if header_size < 24 or header_size > len(system):
            raise AcpiError("EFI System Table header size is invalid")
        header = bytearray(system[:header_size])
        expected_crc = _u32(header, 16)
        header[16:20] = b"\0" * 4
        if zlib.crc32(header) & 0xffffffff != expected_crc:
            raise AcpiError("EFI System Table CRC mismatch")
        entries = _u64(system, 104)
        config_pointer = _u64(system, 112)
        if config_pointer != self.config_pa or entries > MAX_CONFIG_ENTRIES or len(config) != entries * 24:
            raise AcpiError("EFI configuration table pointer/count mismatch")
        acpi_entry = None
        for index in range(entries):
            raw_guid = config[index * 24:index * 24 + 16]
            address = _u64(config, index * 24 + 16)
            if raw_guid == ACPI_GUID:
                if acpi_entry is not None:
                    raise AcpiError("EFI publishes duplicate ACPI GUIDs")
                acpi_entry = address
        if acpi_entry != self.root_node.address:
            raise AcpiError("EFI ACPI GUID does not point to the graph RSDP")
        if self.metadata.get("memory_map_key") != self.ebs_key:
            raise AcpiError("EFI memory map key is not bound to EBS key")
        key_path = directory / "acpi-efi-memory-key.bin"
        try:
            key_data = read_bounded(key_path, 8)
        except OSError as error:
            raise MissingEvidence(f"missing EFI memory map key evidence: {error}") from error
        if len(key_data) != 8 or _u64(key_data, 0) != self.ebs_key:
            raise AcpiError("EFI memory map key evidence does not match EBS key")
        record_path = directory / "acpi-efi-ebs.json"
        if self.metadata.get("ebs_record_file") != "acpi-efi-ebs.json":
            raise AcpiError("EFI graph is missing its EBS observation record")
        try:
            if record_path.stat().st_size > MAX_EBS_RECORD:
                raise AcpiError("EFI EBS record is too large")
            ebs_record = _json_object(record_path)
        except OSError as error:
            raise MissingEvidence(f"missing EFI EBS record: {error}") from error
        if ebs_record.get("schema_version") != 1:
            raise AcpiError("EFI EBS record has an unsupported schema")
        if ebs_record.get("domain_id") != self.domain_id:
            raise AcpiError("EFI EBS record domain does not match graph")
        if ebs_record.get("exit_boot_services_key") != self.ebs_key:
            raise AcpiError("EFI EBS record key does not match graph")
        if ebs_record.get("get_memory_map_key") != self.ebs_key:
            raise AcpiError("EFI GetMemoryMap key is stale")
        if ebs_record.get("last_memory_map_key") != self.ebs_key:
            raise AcpiError("EFI last memory map key is stale")
        if ebs_record.get("map_cache_key") != self.ebs_key:
            raise AcpiError("EFI map cache key is stale")
        if not isinstance(ebs_record.get("inventory_version"), int) or ebs_record["inventory_version"] <= 0:
            raise AcpiError("EFI EBS inventory version is invalid")
        if ebs_record.get("descriptor_count") != len(self.memory_map or []):
            raise AcpiError("EFI EBS descriptor count is inconsistent")
        if ebs_record.get("memory_map_sha256") != sha256(memory):
            raise AcpiError("EFI EBS record is not bound to raw memory map")
        if ebs_record.get("phase") != "ExitBootServices":
            raise AcpiError("EFI EBS record is not an ExitBootServices observation")
        rsdt_address = _u32(self.root_node.data, 16)
        if rsdt_address:
            aliases = [node for node in self.nodes if node.signature == "RSDT" and node.address == rsdt_address]
            if aliases:
                if len(aliases) != 1:
                    raise AcpiError("RSDP RSDT alias is duplicated")
                alias = aliases[0]
                if len(alias.data) < 36 or (len(alias.data) - 36) % 4:
                    raise AcpiError("RSDT alias has an invalid length")
                alias_entries = [_u32(alias.data, offset) for offset in range(36, len(alias.data), 4)]
                xsdt_entries = [node.address for node in self.root_tables]
                if alias_entries != xsdt_entries:
                    raise AcpiError("RSDT alias does not match XSDT order")
        map_fields = []
        if len(memory) != len(self.memory_map or []) * 40:
            raise AcpiError("raw EFI memory map length mismatch")
        for index in range(0, len(memory), 40):
            descriptor = {
                "type": _u32(memory, index),
                "pa": _u64(memory, index + 8),
                "pages": _u64(memory, index + 24),
                "attributes": _u64(memory, index + 32),
            }
            if descriptor != (self.memory_map or [])[index // 40]:
                raise AcpiError("EFI memory map manifest differs from raw descriptors")
            map_fields.append(descriptor)
        def covered(address, length, wanted):
            return any(item["type"] == wanted and item["pa"] <= address and address + length <= item["pa"] + item["pages"] * 4096 for item in map_fields)
        for node in self.nodes:
            wanted = 10 if node.kind == "facs" else 9
            if not covered(node.address, node.length, wanted):
                raise AcpiError(f"{node.signature} is outside its EFI ACPI memory type")
            if node.kind == "facs" and node.address % 64:
                raise AcpiError("FACS is not 64-byte aligned")
        if not covered(self.system_pa, len(system), 6) or not covered(self.config_pa, len(config), 6):
            raise AcpiError("EFI System/configuration tables are not Runtime Services Data")

    def _validate_rsdp(self, node: Node) -> None:
        if node.data[:8] != b"RSD PTR " or len(node.data) < 36 or node.data[15] < 2:
            raise AcpiError("invalid ACPI 2.0 RSDP")
        if _u32(node.data, 20) != len(node.data) or checksum(node.data[:20]) or checksum(node.data):
            raise AcpiError("invalid RSDP length/checksum")
        if not _u64(node.data, 24):
            raise AcpiError("ARM64 ACPI graph requires XSDT")

    def _validate_edges_and_links(self) -> None:
        if len([edge for edge in self.root_node.edges if edge.link == "xsdt"]) != 1:
            raise AcpiError("RSDP must have one XSDT edge")
        xsdt = self.xsdt
        if _u64(self.root_node.data, 24) != xsdt.address:
            raise AcpiError("RSDP XSDT pointer does not match the graph")
        expected_entries = (len(xsdt.data) - 36) // 8
        if len(xsdt.data) < 44 or (len(xsdt.data) - 36) % 8 or expected_entries != len(
            [edge for edge in xsdt.edges if edge.link == "entry"]
        ):
            raise AcpiError("XSDT entry topology is inconsistent")
        address_map = {node.address: node for node in self.nodes}
        entry_edges = [edge for edge in xsdt.edges if edge.link == "entry"]
        for index, edge in enumerate(entry_edges):
            target = self.nodes[edge.to]
            pointer = _u64(xsdt.data, 36 + index * 8)
            if pointer != target.address:
                raise AcpiError("XSDT entry does not match its node address")
            if target.kind != "sdt" or target.signature in ("XSDT", "RSDT", "DSDT", "FACS"):
                raise AcpiError("XSDT contains an invalid child")
        for node in self.nodes:
            if node.kind != "sdt":
                continue
            if node.signature == "FACP":
                if len(node.data) < 40:
                    raise AcpiError("FADT is too short")
                legacy_dsdt = _u32(node.data, 40)
                legacy_facs = _u32(node.data, 36)
                dsdt = legacy_dsdt
                facs = legacy_facs
                if len(node.data) >= 140 and _u64(node.data, 132):
                    extended_facs = _u64(node.data, 132)
                    if extended_facs > 0xffffffff and legacy_facs:
                        raise AcpiError("high FACS address has a nonzero legacy mirror")
                    if extended_facs <= 0xffffffff and legacy_facs != extended_facs:
                        raise AcpiError("FADT FACS mirrors disagree")
                    facs = extended_facs
                if 140 <= len(node.data) < 148:
                    raise AcpiError("FADT X_DSDT field is truncated")
                if len(node.data) >= 148:
                    extended_dsdt = _u64(node.data, 140)
                    if not extended_dsdt:
                        raise AcpiError("FADT X_DSDT is missing")
                    if extended_dsdt > 0xffffffff and legacy_dsdt:
                        raise AcpiError("high DSDT address has a nonzero legacy mirror")
                    if extended_dsdt <= 0xffffffff and legacy_dsdt and legacy_dsdt != extended_dsdt:
                        raise AcpiError("FADT DSDT mirrors disagree")
                    dsdt = extended_dsdt
                self._check_link(node, "dsdt", dsdt, address_map, "DSDT")
                if facs:
                    self._check_link(node, "facs", facs, address_map, "FACS")
            elif node.signature == "BGRT":
                if len(node.data) < 56:
                    raise AcpiError("BGRT is too short")
                if _u16(node.data, 36) != 1:
                    raise AcpiError("BGRT version is invalid")
                status = node.data[38]
                validate_bgrt_status(status, node.data[39])
                image = _u64(node.data, 40)
                validate_bgrt_image_status(status, image)
                if image:
                    self._check_link(node, "asset", image, address_map, "BGRT-image")
                    asset = address_map.get(image)
                    if asset is None:
                        raise AcpiError("BGRT image is missing")
                    width = abs(struct.unpack_from("<i", asset.data, 18)[0])
                    height = abs(struct.unpack_from("<i", asset.data, 22)[0])
                    if _u32(node.data, 48) > 0x7FFFFFFF or _u32(node.data, 52) > 0x7FFFFFFF:
                        raise AcpiError("BGRT image offset is outside the bitmap")
                    if _u32(node.data, 48) + width > 0xFFFFFFFF or _u32(node.data, 52) + height > 0xFFFFFFFF:
                        raise AcpiError("BGRT image offset overflows the bitmap")

    def _check_link(self, node: Node, link: str, address: int, address_map: Mapping[int, Node], expected: str) -> None:
        matches = [edge for edge in node.edges if edge.link == link]
        if len(matches) != 1 or matches[0].to >= len(self.nodes):
            raise AcpiError(f"{node.signature} has a malformed {link} edge")
        target = self.nodes[matches[0].to]
        if address != target.address or target.signature != expected:
            raise AcpiError(f"{node.signature} {link} pointer is inconsistent")

    def table_order(self) -> list[Node]:
        return self.root_tables

    def all_tables(self) -> list[Node]:
        result = list(self.root_tables)
        for node in self.root_tables:
            if node.signature != "FACP":
                continue
            for edge in node.edges:
                child = self.nodes[edge.to]
                if edge.link == "dsdt" and child not in result:
                    result.append(child)
        return result


def _optional_uint(value: Mapping, key: str) -> int | None:
    if key not in value:
        return None
    return _integer(value[key], key, maximum=(1 << 64) - 1)


def _field_slice(data: bytes, start: int, size: int) -> bytes:
    if start + size > len(data):
        raise AcpiError("relocation field is outside the table")
    return data[start : start + size]


def _zero_fields(data: bytes, fields: Iterable[tuple[int, int]]) -> bytes:
    result = bytearray(data)
    for offset, size in fields:
        _field_slice(result, offset, size)
        result[offset : offset + size] = b"\0" * size
    return bytes(result)


def _relocation_fields(node: Node) -> list[tuple[int, int]]:
    if node.kind == "rsdp":
        return [(16, 4), (24, 8), (8, 1), (32, 1)]
    if node.kind != "sdt":
        return []
    fields = [(9, 1)]
    if node.signature == "XSDT":
        fields += [(4, 4), (36, len(node.data) - 36)]
    elif node.signature == "FACP":
        fields += [(36, 4), (40, 4)]
        if len(node.data) >= 140:
            fields.append((132, 8))
        if len(node.data) >= 148:
            fields.append((140, 8))
    elif node.signature == "BGRT" and len(node.data) >= 56:
        fields.append((40, 8))
    return fields


def compare_graphs(kernel: Graph, efi: Graph) -> list[dict]:
    """Compare source and EBS graphs, allowing only specified relocations."""
    checks: list[dict] = []
    if (kernel.case, kernel.domain_id, kernel.generation, kernel.source) != (
        efi.case, efi.domain_id, efi.generation, efi.source
    ):
        checks.append({"layer": "efi", "code": "domain-metadata-mismatch"})
        return checks
    left_order = kernel.table_order()
    right_order = efi.table_order()
    # Match root tables strictly by XSDT order; a shorter list is valid only
    # when it is exactly the pinned prefix after parser-discarded tables.
    right_signatures = {node.signature for node in right_order}
    left_order = [node for node in left_order if node.signature not in OPTIONAL_DISCARDED or node.signature in right_signatures]
    left_keys = [(node.signature, node.instance) for node in left_order]
    right_keys = [(node.signature, node.instance) for node in right_order]
    if right_keys != left_keys:
        checks.append({"layer": "efi", "code": "xsdt-order-mismatch", "expected": left_keys, "actual": right_keys})
    left_by_key = {(node.kind, node.signature, node.instance): node for node in kernel.nodes}
    right_nodes = [efi.root_node, efi.xsdt] + right_order
    seen = {(node.kind, node.signature, node.instance) for node in right_nodes}
    for node in right_order:
        for edge in node.edges:
            child = efi.nodes[edge.to]
            key = (child.kind, child.signature, child.instance)
            if edge.link in ("dsdt", "facs", "asset") and key not in seen:
                right_nodes.append(child)
                seen.add(key)
    for index, right in enumerate(right_nodes):
        left = left_by_key.get((right.kind, right.signature, right.instance))
        if left is None:
            checks.append({"layer": "efi", "code": "topology-mismatch", "offset": index, "expected": "present", "actual": right.signature})
            continue
        same_shape = (left.kind, left.signature, left.instance) == (right.kind, right.signature, right.instance)
        xsdt_reduction = left.signature == right.signature == "XSDT" and right.length <= left.length
        if not same_shape or (left.length != right.length and not xsdt_reduction):
            checks.append({"layer": "efi", "code": "topology-mismatch", "offset": index, "expected": left.signature, "actual": right.signature})
            continue
        left_data = left.data[: right.length] if xsdt_reduction else left.data
        right_data = right.data
        if _zero_fields(left_data, _relocation_fields(Node(left.index, left.kind, left.signature, left.instance, left.address, len(left_data), left.digest, left.file, left_data, left.edges))) != _zero_fields(right_data, _relocation_fields(right)):
            differing = next((offset for offset, (a, b) in enumerate(zip(left_data, right_data)) if a != b), 0)
            checks.append({"layer": "efi", "code": "table-bytes-mismatch", "table": left.signature, "instance": left.instance, "offset": differing, "expected": sha256(left.data), "actual": sha256(right.data)})
        if checksum(right.data) and right.kind == "sdt":
            checks.append({"layer": "efi", "code": "handoff-checksum", "table": right.signature, "instance": right.instance})
    left_assets = [node for node in kernel.nodes if node.kind == "asset"]
    right_assets = [node for node in efi.nodes if node.kind == "asset"]
    if len(left_assets) != len(right_assets):
        checks.append({"layer": "efi", "code": "asset-count-mismatch"})
    for left, right in zip(left_assets, right_assets):
        if left.length != right.length or left.data != right.data:
            checks.append({"layer": "efi", "code": "asset-bytes-mismatch", "expected": sha256(left.data), "actual": sha256(right.data)})
    for node in efi.nodes:
        if node.kind != "asset":
            continue
        try:
            _validate_bmp(node.data)
        except AcpiError as error:
            checks.append({"layer": "efi", "code": "bgrt-image-invalid", "actual": str(error)})
    return checks


@dataclass(frozen=True)
class WindowsProof:
    case: str
    invocation: str
    enum_ids: tuple[bytes, ...]
    records: tuple[tuple[str, bytes], ...]

    def records_for(self, signature: str) -> list[bytes]:
        return [data for name, data in self.records if name == signature]


def parse_windows_proof(data: bytes, expected_case: str | None = None, expected_invocation: str | None = None) -> WindowsProof:
    if len(data) > MAX_PROOF or len(data) < 20 or data[:8] != PROOF_MAGIC:
        raise AcpiError("invalid ACPIWIN header")
    case_length, invocation_length, enum_count, record_count = struct.unpack_from("<HHII", data, 8)
    if not 1 <= case_length <= 160 or invocation_length != 32 or enum_count > MAX_ROOTS or record_count > MAX_PROOF_RECORDS:
        raise AcpiError("ACPIWIN count or token length is invalid")
    offset = 20
    end = offset + case_length + invocation_length + enum_count * 4
    if end > len(data):
        raise AcpiError("truncated ACPIWIN metadata")
    try:
        case = data[offset : offset + case_length].decode("ascii")
        invocation = data[offset + case_length : offset + case_length + invocation_length].decode("ascii")
    except UnicodeDecodeError as error:
        raise AcpiError("ACPIWIN metadata is not ASCII") from error
    if not case.startswith("EFI-TEST-CASE-") or "\r" in case or "\n" in case:
        raise AcpiError("invalid ACPIWIN case")
    if not re.fullmatch(r"[0-9a-f]{32}", invocation):
        raise AcpiError("invalid ACPIWIN invocation")
    if expected_case is not None and case != expected_case:
        raise AcpiError("ACPIWIN case does not match this VM")
    if expected_invocation is not None and invocation != expected_invocation:
        raise AcpiError("ACPIWIN invocation does not match this run")
    offset += case_length + invocation_length
    enum_ids = tuple(data[offset + index * 4 : offset + (index + 1) * 4] for index in range(enum_count))
    offset = end
    records: list[tuple[str, bytes]] = []
    seen: set[str] = set()
    previous: bytes | None = None
    for _ in range(record_count):
        if offset + 8 > len(data):
            raise AcpiError("truncated ACPIWIN record header")
        raw_signature = data[offset : offset + 4]
        length = _u32(data, offset + 4)
        offset += 8
        try:
            signature = raw_signature.decode("ascii")
        except UnicodeDecodeError as error:
            raise AcpiError("non-ASCII ACPIWIN signature") from error
        _signature(signature, "ACPIWIN signature")
        if signature in seen or length < 36 or length > MAX_PROOF or offset + length > len(data):
            raise AcpiError("invalid, duplicate or truncated ACPIWIN record")
        if previous is not None and raw_signature < previous:
            raise AcpiError("ACPIWIN records are not sorted by raw signature")
        previous = raw_signature
        table = data[offset : offset + length]
        offset += length
        if table[:4] != raw_signature or _u32(table, 4) != length or checksum(table):
            raise AcpiError("ACPIWIN table has invalid length, signature or checksum")
        seen.add(signature)
        records.append((signature, table))
    if offset != len(data):
        raise AcpiError("ACPIWIN has trailing bytes")
    return WindowsProof(case, invocation, enum_ids, tuple(records))


def proof_id(signature: str) -> bytes:
    return signature.encode("ascii")


def compare_windows_proof(graph: Graph, proof: WindowsProof, features: Mapping[str, bool]) -> tuple[list[dict], list[dict]]:
    checks: list[dict] = []
    coverage: list[dict] = []
    required = {"FACP", "DSDT", "APIC", "GTDT"}
    for feature, signature in (("kd", "DBG2"), ("spcr", "SPCR"), ("pptt", "PPTT"), ("bgrt", "BGRT")):
        if features.get(feature):
            required.add(signature)
    if features.get("pci_ecam"):
        required.add("MCFG")
    if features.get("iort_dma"):
        required.add("IORT")
    if features.get("csrt_hal"):
        required.add("CSRT")
    table_nodes = [node for node in graph.all_tables() if node.kind == "sdt"]
    for signature in sorted({node.signature for node in table_nodes}):
        instances = [node for node in table_nodes if node.signature == signature]
        api = proof.records_for(signature)
        if signature in required and not api:
            checks.append({"layer": "windows", "code": "required-table-missing", "table": signature, "instance": 1})
        for instance, node in enumerate(instances, 1):
            visible = "bytes" if instance == 1 and api else "not-api-addressable"
            coverage.append({"signature": signature, "instance": instance, "windows": visible})
            if instance == 1:
                if not api:
                    continue
                if api[0] != node.data:
                    offset = next((index for index, (a, b) in enumerate(zip(api[0], node.data)) if a != b), min(len(api[0]), len(node.data)))
                    checks.append({"layer": "windows", "code": "table-bytes-mismatch", "table": signature, "instance": 1, "offset": offset, "expected": sha256(node.data), "actual": sha256(api[0])})
        enum_count = sum(1 for identifier in proof.enum_ids if identifier == proof_id(signature))
        if len(instances) > 1 and enum_count not in (1, len(instances)):
            checks.append({"layer": "windows", "code": "enum-instance-count", "table": signature, "expected": len(instances), "actual": enum_count})
    return checks, coverage


def parse_features(value: object) -> dict[str, bool]:
    names = ("pci_ecam", "iort_dma", "csrt_hal", "kd", "spcr", "pptt", "bgrt")
    if not isinstance(value, dict) or set(value) != set(names):
        raise AcpiError("features must contain the fixed ACPI feature set")
    if any(not isinstance(value[name], bool) for name in names):
        raise AcpiError("feature values must be booleans")
    return {name: value[name] for name in names}


def build_capture_contract(nodes: Sequence[object], namespace: Mapping[str, object]) -> tuple[dict[str, bool], list[dict]]:
    """Derive checker features and resource claims from captured ACPI bytes."""
    def field(node: object, name: str):
        return node[name] if isinstance(node, Mapping) else getattr(node, name)

    signatures = {field(node, "signature") for node in nodes}
    features = {
        "pci_ecam": "MCFG" in signatures,
        "iort_dma": "IORT" in signatures,
        "csrt_hal": "CSRT" in signatures,
        "kd": "DBG2" in signatures,
        "spcr": "SPCR" in signatures,
        "pptt": "PPTT" in signatures,
        "bgrt": "BGRT" in signatures,
    }
    values: dict[str, list[object]] = {}

    def add(field_name: str, value: object) -> None:
        values.setdefault(field_name, []).append(value)

    for node in nodes:
        signature = field(node, "signature")
        data = field(node, "data")
        if signature == "MCFG" and len(data) >= 60 and (len(data) - 44) % 16 == 0:
            for offset in range(44, len(data), 16):
                add("pcie.ecam", int.from_bytes(data[offset:offset + 8], "little"))
                add("pcie.segment", int.from_bytes(data[offset + 8:offset + 10], "little"))
                add("pcie.bus_first", data[offset + 10])
                add("pcie.bus_last", data[offset + 11])
        elif signature == "GTDT" and len(data) >= 68:
            add("timer.physical_ppi", int.from_bytes(data[56:60], "little"))
            add("timer.virtual_ppi", int.from_bytes(data[64:68], "little"))
        elif signature == "APIC":
            offset = 36
            while offset + 2 <= len(data):
                length = data[offset + 1]
                if length < 2 or offset + length > len(data):
                    break
                if data[offset] == 0x0B and length >= 80:
                    uid = int.from_bytes(data[offset + 8:offset + 12], "little")
                    mpidr = int.from_bytes(data[offset + 68:offset + 76], "little")
                    add("cpu.pair", {"uid": uid, "mpidr": mpidr})
                    add("gic.cpu_interface", int.from_bytes(data[offset + 32:offset + 40], "little"))
                elif data[offset] == 0x0C and length >= 24:
                    add("gic.distributor", int.from_bytes(data[offset + 8:offset + 16], "little"))
                    add("gic.version", data[offset + 20])
                offset += length
        elif signature == "IORT" and len(data) >= 44:
            count = int.from_bytes(data[36:40], "little")
            cursor = int.from_bytes(data[40:44], "little")
            parsed = []
            for _ in range(min(count, 64)):
                if cursor + 16 > len(data):
                    break
                length = int.from_bytes(data[cursor + 1:cursor + 3], "little")
                if length < 16 or cursor + length > len(data):
                    break
                parsed.append((cursor, length,
                               int.from_bytes(data[cursor + 8:cursor + 12], "little"),
                               int.from_bytes(data[cursor + 12:cursor + 16], "little")))
                cursor += length
            offsets = {item[0] for item in parsed}
            for base, length, mappings, mapping_offset in parsed:
                if mapping_offset < 16 or mapping_offset + mappings * 20 > length:
                    continue
                for index in range(min(mappings, 64)):
                    item = base + mapping_offset + index * 20
                    target = int.from_bytes(data[item + 12:item + 16], "little")
                    if target not in offsets:
                        continue
                    stream = int.from_bytes(data[item:item + 4], "little")
                    count_ids = int.from_bytes(data[item + 4:item + 8], "little")
                    for stream_id in range(min(count_ids + 1, 64)):
                        add("iommu.stream_id", stream + stream_id)
        elif signature == "CSRT" and len(data) >= 56:
            offset = 36
            while offset + 24 <= len(data):
                length = int.from_bytes(data[offset:offset + 4], "little")
                shared = int.from_bytes(data[offset + 20:offset + 24], "little")
                if length < 24 or offset + length > len(data) or 24 + shared > length:
                    break
                descriptor = offset + 24 + shared
                group_end = offset + length
                while descriptor + 12 <= group_end:
                    descriptor_length = int.from_bytes(data[descriptor:descriptor + 4], "little")
                    if descriptor_length < 12 or descriptor + descriptor_length > group_end:
                        break
                    add("csrt.group_id", int.from_bytes(data[descriptor + 8:descriptor + 12], "little"))
                    descriptor += descriptor_length
                offset += length

    checks = []
    for field_name, actuals in values.items():
        for expected in actuals:
            checks.append({"kind": "table", "node": field_name.split(".", 1)[0],
                           "field": field_name, "expected": expected})
    for path, row in namespace.items():
        if not isinstance(row, Mapping):
            continue
        for field_name in ("hid", "cid"):
            if field_name in row:
                checks.append({"kind": "aml", "node": path, "field": "aml." + field_name,
                               "expected": row[field_name]})
    if not checks:
        raise AcpiError("captured ACPI resource contract is empty")
    return features, checks


_AML_NAME_OBJECTS = {"HID", "CID", "UID", "CRS", "DEP", "ADR", "STA", "PRT"}


def _aml_segment(raw: bytes) -> str:
    try:
        text = raw.decode("ascii")
    except UnicodeDecodeError as error:
        raise AcpiError("AML namespace contains a non-ASCII NameSeg") from error
    if len(text) != 4 or not re.fullmatch(r"[A-Z_][A-Z0-9_]{3}", text):
        raise AcpiError("AML namespace contains an invalid NameSeg")
    return text.rstrip("_") or "_"


def _aml_path(current: str, rooted: bool, parents: int, segments: list[str]) -> str:
    if rooted:
        base = []
    else:
        base = [item for item in current.lstrip("\\").split(".") if item]
        if parents:
            base = base[:-parents] if parents <= len(base) else []
    return "\\" + ".".join(base + segments)


def _aml_namestring(data: bytes, offset: int, end: int, current: str) -> tuple[str, int]:
    if offset >= end:
        raise AcpiError("truncated AML NameString")
    rooted = data[offset] == 0x5C
    parents = 0
    if rooted:
        offset += 1
    else:
        while offset < end and data[offset] == 0x5E:
            parents += 1
            offset += 1
    if offset >= end:
        raise AcpiError("empty AML NameString")
    count = 1
    if data[offset] == 0x2E:
        count = 2
        offset += 1
    elif data[offset] == 0x2F:
        offset += 1
        if offset >= end:
            raise AcpiError("truncated AML MultiNamePrefix")
        count = data[offset]
        offset += 1
        if not 1 <= count <= MAX_NAMESPACE_DEPTH:
            raise AcpiError("AML namespace NameSeg count exceeds the limit")
    segments = []
    for _ in range(count):
        if offset + 4 > end:
            raise AcpiError("truncated AML NameSeg")
        segments.append(_aml_segment(data[offset:offset + 4]))
        offset += 4
    return _aml_path(current, rooted, parents, segments), offset


def _aml_pkg_length(data: bytes, offset: int, end: int) -> tuple[int, int]:
    if offset >= end:
        raise AcpiError("truncated AML package length")
    lead = data[offset]
    follow = lead >> 6
    length = lead & (0x3F if not follow else 0x0F)
    if offset + 1 + follow > end:
        raise AcpiError("truncated AML package length")
    for index in range(follow):
        length |= data[offset + 1 + index] << (4 + index * 8)
    body = offset + 1 + follow
    package_end = offset + length
    if package_end > end or package_end - body > MAX_PROOF:
        raise AcpiError("AML package exceeds the evidence limit")
    if package_end < body:
        raise AcpiError("AML package length is smaller than its header")
    return body, package_end


def _aml_is_name_start(value: int) -> bool:
    return value == 0x5C or value == 0x5E or value in range(ord("A"), ord("Z") + 1) or value == ord("_")


def _aml_data_object(data: bytes, offset: int, end: int, current: str):
    if offset >= end:
        raise AcpiError("truncated AML data object")
    opcode = data[offset]
    if opcode in (0x00, 0x01):
        return opcode, offset + 1
    if opcode == 0x0A:
        if offset + 2 > end:
            raise AcpiError("truncated AML byte")
        return data[offset + 1], offset + 2
    if opcode == 0x0B:
        return _u16(data, offset + 1, end), offset + 3
    if opcode == 0x0C:
        return _u32(data, offset + 1, end), offset + 5
    if opcode == 0x0E:
        return _u64(data, offset + 1, end), offset + 9
    if opcode == 0x0D:
        stop = data.find(b"\0", offset + 1, end)
        if stop < 0:
            raise AcpiError("unterminated AML string")
        try:
            return data[offset + 1:stop].decode("ascii"), stop + 1
        except UnicodeDecodeError as error:
            raise AcpiError("AML string is not ASCII") from error
    if opcode in (0x11, 0x12, 0x13):
        body, package_end = _aml_pkg_length(data, offset + 1, end)
        if opcode == 0x11:
            size, cursor = _aml_data_object(data, body, package_end, current)
            if not isinstance(size, int) or cursor > package_end:
                raise AcpiError("invalid AML BufferSize")
            payload = data[cursor:package_end]
            if size != len(payload):
                raise AcpiError("AML BufferSize does not match payload")
            return bytes(payload), package_end
        values = []
        cursor = body
        if opcode == 0x12:
            if cursor >= package_end:
                raise AcpiError("truncated AML Package element count")
            count = data[cursor]
            cursor += 1
        else:
            count, cursor = _aml_data_object(data, cursor, package_end, current)
            if not isinstance(count, int):
                raise AcpiError("invalid AML VarPackage element count")
        while cursor < package_end:
            value, cursor = _aml_data_object(data, cursor, package_end, current)
            values.append(value)
        if len(values) != count:
            raise AcpiError("AML Package element count does not match payload")
        return values, package_end
    if _aml_is_name_start(opcode):
        reference, cursor = _aml_namestring(data, offset, end, current)
        return {"reference": reference}, cursor
    raise AcpiError("unsupported AML data object")


def _parse_aml_namespace(data: bytes) -> dict[str, dict]:
    """Parse AML declaration scopes and named device objects from raw AML."""
    devices: dict[str, dict] = {}

    def terms(offset: int, end: int, scope: str, owner: str | None, depth: int) -> None:
        if depth > MAX_NAMESPACE_DEPTH:
            raise AcpiError("AML namespace nesting exceeds the limit")
        while offset < end:
            start = offset
            opcode = data[offset]
            if opcode == 0x10:  # ScopeOp
                body, package_end = _aml_pkg_length(data, offset + 1, end)
                name, cursor = _aml_namestring(data, body, package_end, scope)
                terms(cursor, package_end, name, owner, depth + 1)
                offset = package_end
                continue
            if opcode in (0xA0, 0xA2):  # IfOp, WhileOp
                body, package_end = _aml_pkg_length(data, offset + 1, end)
                _, cursor = _aml_data_object(data, body, package_end, scope)
                terms(cursor, package_end, scope, owner, depth + 1)
                offset = package_end
                continue
            if opcode == 0x5B and offset + 1 < end and data[offset + 1] == 0x82:
                body, package_end = _aml_pkg_length(data, offset + 2, end)
                name, cursor = _aml_namestring(data, body, package_end, scope)
                if name in devices:
                    raise AcpiError("duplicate AML Device declaration")
                devices[name] = {"objects": {}, "depends": []}
                terms(cursor, package_end, name, name, depth + 1)
                offset = package_end
                continue
            if opcode == 0x08:  # NameOp
                name, cursor = _aml_namestring(data, offset + 1, end, scope)
                value, cursor = _aml_data_object(data, cursor, end, name.rsplit(".", 1)[0] if "." in name else "\\")
                parent, leaf = name.rsplit(".", 1) if "." in name else ("\\", name.lstrip("\\"))
                if parent in devices and leaf in ("_" + item for item in _AML_NAME_OBJECTS):
                    devices[parent]["objects"][leaf[1:].lower()] = value
                offset = cursor
                continue
            if opcode == 0x14:  # MethodOp
                body, package_end = _aml_pkg_length(data, offset + 1, end)
                name, cursor = _aml_namestring(data, body, package_end, scope)
                if cursor >= package_end:
                    raise AcpiError("truncated AML MethodFlags")
                parent, leaf = name.rsplit(".", 1) if "." in name else ("\\", name.lstrip("\\"))
                if parent in devices and leaf in ("_" + item for item in _AML_NAME_OBJECTS):
                    devices[parent]["objects"][leaf[1:].lower()] = {"method": True}
                offset = package_end
                continue
            if opcode == 0x06:  # AliasOp
                _, offset = _aml_namestring(data, offset + 1, end, scope)
                _, offset = _aml_namestring(data, offset, end, scope)
                continue
            # A declaration we do not model is still a term.  Consume one byte;
            # the next loop either recognizes a nested declaration or advances.
            offset = start + (2 if opcode == 0x5B and start + 1 < end else 1)

    terms(0, len(data), "\\", None, 0)
    return devices


def _json_aml_value(value):
    if isinstance(value, bytes):
        return list(value)
    if isinstance(value, list):
        return [_json_aml_value(item) for item in value]
    if isinstance(value, dict):
        return {key: _json_aml_value(item) for key, item in value.items()}
    return value


def build_namespace_sidecar(aml_tables: Sequence[bytes]) -> dict:
    """Build a bound JSON namespace model from captured AML payloads."""
    aml = b"".join(aml_tables)
    devices = {}
    for table_data in aml_tables:
        for path, value in _parse_aml_namespace(table_data).items():
            if path in devices:
                raise AcpiError("duplicate AML Device across tables")
            objects = value["objects"]
            dependency = objects.get("dep")
            if dependency is not None:
                if not isinstance(dependency, list) or any(
                    not isinstance(item, dict) or "reference" not in item
                    for item in dependency
                ):
                    raise AcpiError("AML _DEP is not a package of NameStrings")
                value["depends"] = [item["reference"] for item in dependency]
            row = {"path": path}
            row.update({key: _json_aml_value(item)
                        for key, item in objects.items()})
            row["depends"] = list(value.get("depends", []))
            devices[path] = row
    return {
        "schema_version": 1,
        "aml_sha256": sha256(aml),
        "devices": [devices[path] for path in sorted(devices)],
    }


def _aml_value_matches(expected, actual) -> bool:
    if isinstance(actual, bytes):
        if isinstance(expected, str):
            try:
                return bytes.fromhex(expected) == actual
            except ValueError:
                return False
        if isinstance(expected, list):
            return all(isinstance(item, int) and 0 <= item <= 255 for item in expected) and bytes(expected) == actual
        return False
    if isinstance(actual, dict) and actual.get("method") is True:
        return isinstance(expected, dict) and expected.get("method") is True and set(expected) <= {"method"}
    if isinstance(actual, dict) and "reference" in actual:
        return expected == actual["reference"]
    if isinstance(actual, list):
        return isinstance(expected, list) and len(expected) == len(actual) and all(_aml_value_matches(a, b) for a, b in zip(expected, actual))
    return expected == actual


def validate_namespace(directory: Path, graph: Graph) -> list[dict]:
    """Validate the AML namespace model emitted with a graph.

    The producer may provide a compact ACPICA-derived namespace sidecar.  A
    missing sidecar falls back to conservative AML token checks; it never
    invents resource values from absent evidence.
    """
    path = directory / "aml-namespace.json"
    if not path.is_file():
        aml = b"".join(node.data for node in graph.all_tables() if node.signature in ("DSDT", "SSDT"))
        if any(token in aml for token in (b"_HID", b"_CID", b"_UID", b"_DEP", b"_CRS", b"_ADR", b"_STA", b"_PRT")):
            return [{"layer": "aml", "code": "namespace-evidence-missing"}]
        return []
    data = _json_object(path)
    if data.get("schema_version") != 1 or not isinstance(data.get("devices"), list):
        raise AcpiError("invalid AML namespace schema")
    aml_nodes = [node for node in graph.all_tables() if node.signature in ("DSDT", "SSDT")]
    aml_tables = [node.data[36:] for node in aml_nodes]
    aml = b"".join(aml_tables)
    legacy_aml = b"".join(node.data for node in aml_nodes)
    if data.get("aml_sha256") not in (sha256(aml), sha256(legacy_aml)):
        raise AcpiError("AML namespace sidecar is not bound to table bytes")
    parsed: dict[str, dict] = {}
    try:
        for table_data in aml_tables:
            for path_name, value in _parse_aml_namespace(table_data).items():
                if path_name in parsed:
                    raise AcpiError("duplicate AML Device across tables")
                parsed[path_name] = value
        for value in parsed.values():
            dependency = value["objects"].get("dep")
            if dependency is not None:
                if not isinstance(dependency, list) or any(
                    not isinstance(item, dict) or "reference" not in item for item in dependency
                ):
                    raise AcpiError("AML _DEP is not a package of NameStrings")
                value["depends"] = [item["reference"] for item in dependency]
    except AcpiError as error:
        return [{"layer": "aml", "code": "namespace-parser-incomplete", "actual": str(error)}]
    devices = data["devices"]
    if len(devices) > MAX_NAMESPACE_DEVICES:
        raise AcpiError("AML namespace device count exceeds the limit")
    names: set[str] = set()
    hid_uids: set[str] = set()
    deps: dict[str, list[str]] = {}
    checks: list[dict] = []
    for row in devices:
        if not isinstance(row, dict) or not isinstance(row.get("path"), str):
            raise AcpiError("invalid AML namespace device")
        path_name = row["path"]
        if not 1 <= len(path_name) <= MAX_NAMESPACE_VALUE:
            raise AcpiError("AML namespace path is outside the size limit")
        aml_segments = [segment for segment in path_name.lstrip("\\").split(".") if segment]
        if not aml_segments or any(not 1 <= len(segment) <= 4 or not segment.isascii() for segment in aml_segments):
            checks.append({"layer": "aml", "code": "namespace-device-not-in-aml", "actual": path_name})
        elif "\\" + ".".join(segment.rstrip("_") for segment in aml_segments) not in parsed:
            checks.append({"layer": "aml", "code": "namespace-device-not-in-aml", "actual": path_name})
        else:
            path_name = "\\" + ".".join(segment.rstrip("_") for segment in aml_segments)
        if path_name in names:
            checks.append({"layer": "aml", "code": "duplicate-device", "actual": path_name})
        names.add(path_name)
        actual_objects = parsed.get(path_name, {}).get("objects", {})
        processor = row.get("hid") == "ACPI0007" or (
            "hid" not in row and row.get("uid") is not None
        )
        required = () if processor else ("hid", "uid", "crs")
        for required in required:
            if required not in row:
                checks.append({"layer": "aml", "code": "missing-namespace-object", "actual": path_name, "expected": required})
        for field in ("hid", "cid", "uid", "crs", "depends", "adr", "sta", "prt"):
            if field not in row:
                if field in actual_objects or (field == "depends" and parsed.get(path_name, {}).get("depends")):
                    checks.append({"layer": "aml", "code": "missing-namespace-object", "actual": path_name, "expected": field})
                continue
            expected = row[field]
            actual = parsed.get(path_name, {}).get("depends", []) if field == "depends" else actual_objects.get(field)
            if actual is None:
                checks.append({"layer": "aml", "code": "namespace-object-not-in-aml", "actual": path_name, "expected": field})
                checks.append({"layer": "aml", "code": "namespace-value-not-in-aml", "actual": path_name, "expected": field})
            elif not _aml_value_matches(expected, actual):
                checks.append({"layer": "aml", "code": "namespace-value-mismatch", "actual": path_name, "expected": {field: expected}, "aml": {field: actual}})
        hid = row.get("hid")
        uid = row.get("uid")
        if uid is not None:
            key = f"{row.get('hid')}:{uid}"
            if key in hid_uids:
                checks.append({"layer": "aml", "code": "duplicate-hid-uid", "actual": key})
            hid_uids.add(key)
        depends = row.get("depends", [])
        if not isinstance(depends, list) or any(not isinstance(item, str) for item in depends):
            raise AcpiError("invalid AML _DEP")
        if len(depends) > MAX_NAMESPACE_DEVICES:
            raise AcpiError("AML namespace dependency list exceeds the limit")
        deps[path_name] = depends
    for path_name in parsed:
        if path_name not in names:
            checks.append({"layer": "aml", "code": "namespace-device-missing-sidecar", "actual": path_name})
    state: dict[str, int] = {}
    def visit(name: str, depth: int = 0) -> None:
        if depth > MAX_NAMESPACE_DEPTH:
            raise AcpiError("AML namespace dependency depth exceeds the limit")
        state[name] = 1
        for target in deps.get(name, []):
            if target not in deps:
                checks.append({"layer": "aml", "code": "missing-dependency", "actual": target, "expected": name})
            elif state.get(target) == 1:
                checks.append({"layer": "aml", "code": "dependency-cycle", "actual": f"{name}->{target}"})
            elif not state.get(target):
                visit(target, depth + 1)
        state[name] = 2
    for name in deps:
        if not state.get(name):
            visit(name)
    return checks


def write_windows_proof(case: str, invocation: str, enum_ids: Sequence[bytes], records: Mapping[str, bytes]) -> bytes:
    """Build a canonical proof; used by host tests and fixture generation."""
    if not isinstance(case, str) or not case.startswith("EFI-TEST-CASE-"):
        raise AcpiError("invalid case")
    if not re.fullmatch(r"[0-9a-f]{32}", invocation):
        raise AcpiError("invalid invocation")
    raw_ids = [bytes(identifier) for identifier in enum_ids]
    if len(raw_ids) > MAX_ROOTS or any(len(identifier) != 4 for identifier in raw_ids):
        raise AcpiError("invalid enum IDs")
    items = sorted(records.items(), key=lambda item: item[0].encode("ascii"))
    if len(items) > MAX_ROOTS:
        raise AcpiError("too many proof records")
    result = bytearray(struct.pack("<8sHHII", PROOF_MAGIC, len(case.encode()), 32, len(raw_ids), len(items)))
    result.extend(case.encode("ascii"))
    result.extend(invocation.encode("ascii"))
    result.extend(b"".join(raw_ids))
    for signature, table in items:
        _signature(signature)
        if len(table) < 36 or _u32(table, 4) != len(table) or checksum(table):
            raise AcpiError("invalid proof table")
        result.extend(signature.encode("ascii"))
        result.extend(struct.pack("<I", len(table)))
        result.extend(table)
    if len(result) > MAX_PROOF:
        raise AcpiError("proof is too large")
    return bytes(result)
