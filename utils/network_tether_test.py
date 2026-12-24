# SPDX-License-Identifier: LGPL-3.0-or-later
"""Exercise DHCP and masquerade across two isolated QEMU Ethernet links."""

import base64
import json
import shlex
import socket
import struct
import time

from test_wait import Wait, recv_exact

GATEWAY = socket.inet_aton("192.168.50.1")
LEASE = socket.inet_aton("192.168.50.10")
EXTERNAL = socket.inet_aton("192.0.2.1")
REMOTE = socket.inet_aton("192.0.2.2")
BROADCAST = b"\xff" * 6
LAN_MAC = bytes.fromhex("525400503001")
WAN_MAC = bytes.fromhex("525400503002")
CLIENT_MAC = bytes.fromhex("025000000001")
REMOTE_MAC = bytes.fromhex("025000000002")
XID = 0x13579BDF


def checksum(data):
    if len(data) % 2:
        data += b"\0"
    total = sum(struct.unpack(f"!{len(data) // 2}H", data))
    while total >> 16:
        total = (total & 0xFFFF) + (total >> 16)
    return (~total) & 0xFFFF


def udp_packet(source, destination, sport, dport, payload):
    header = struct.pack("!BBHHHBBH4s4s", 0x45, 0, 28 + len(payload),
                         1, 0, 64, 17, 0, source, destination)
    header = header[:10] + struct.pack("!H", checksum(header)) + header[12:]
    return header + struct.pack("!HHHH", sport, dport, 8 + len(payload), 0) + payload


def decode_udp(packet):
    if len(packet) < 28 or packet[0] != 0x45 or packet[9] != 17:
        return None
    size, = struct.unpack_from("!H", packet, 2)
    sport, dport, length, check = struct.unpack_from("!HHHH", packet, 20)
    assert 28 <= size <= len(packet) and length == size - 20
    assert checksum(packet[:20]) == 0
    addresses = packet[12:20]
    if check:
        assert checksum(addresses + struct.pack("!BBH", 0, 17, length)
                        + packet[20:size]) == 0
    return addresses[:4], addresses[4:], sport, dport, packet[8], packet[28:size]


class Peer:
    def __init__(self, endpoint, mac, ip, respond_arp=True):
        self.endpoint = endpoint
        self.mac = mac
        self.ip = ip
        self.respond_arp = respond_arp

    def send(self, destination, protocol, payload):
        frame = destination + self.mac + struct.pack("!H", protocol) + payload
        self.endpoint.settimeout(15)
        self.endpoint.sendall(struct.pack("!I", len(frame)) + frame)

    def receive_udp(self, wait, predicate):
        def state():
            return {"peer": socket.inet_ntoa(self.ip)}

        while True:
            size, = struct.unpack("!I", recv_exact(self.endpoint, 4, wait, state))
            assert 14 <= size <= 1518, size
            frame = recv_exact(self.endpoint, size, wait, state)
            ethertype = frame[12:14]
            if ethertype == b"\x08\x06":
                arp = frame[14:]
                if (self.respond_arp and len(arp) >= 28 and arp[6:8] == b"\x00\x01"
                        and arp[24:28] == self.ip):
                    reply = arp[:6] + b"\x00\x02" + self.mac + self.ip + arp[8:18]
                    self.send(frame[6:12], 0x0806, reply)
            elif ethertype == b"\x08\x00":
                udp = decode_udp(frame[14:])
                if udp and predicate(udp):
                    return udp


def dhcp(peer, message, requested=None):
    data = bytearray(240)
    data[:4] = b"\x01\x01\x06\x00"
    struct.pack_into("!I", data, 4, XID)
    struct.pack_into("!H", data, 10, 0x8000)
    data[28:34] = CLIENT_MAC
    data[236:240] = b"\x63\x82\x53\x63"
    data += bytes([53, 1, message, 55, 3, 1, 3, 6])
    if requested is not None:
        data += b"\x32\x04" + requested + b"\x36\x04" + GATEWAY
    data += b"\xff"
    data += b"\0" * max(0, 300 - len(data))
    peer.send(BROADCAST, 0x0800, udp_packet(bytes(4), b"\xff" * 4, 68, 67, data))
    response = peer.receive_udp(Wait(f"DHCP reply to {message}"),
                                lambda udp: udp[0] == GATEWAY and udp[2:4] == (67, 68)
                                and len(udp[5]) >= 240 and udp[5][4:8] == data[4:8])
    reply = response[5]
    assert response[0] == GATEWAY and reply[4:8] == data[4:8]
    options = {}
    at = 240
    while at < len(reply) and reply[at] != 255:
        option = reply[at]
        at += 1
        if option == 0:
            continue
        length = reply[at]
        at += 1
        options[option] = reply[at:at + length]
        at += length
    assert reply[16:20] == LEASE, reply[16:20]
    assert options[3] == GATEWAY and options[53] == bytes([2 if message == 1 else 5]), options


def run_tether(guest_type, build, output):
    lan_socket, lan_fd = socket.socketpair()
    wan_socket, wan_fd = socket.socketpair()
    with lan_socket, lan_fd, wan_socket, wan_fd:
        lan = Peer(lan_socket, CLIENT_MAC, LEASE, respond_arp=False)
        wan = Peer(wan_socket, REMOTE_MAC, REMOTE)
        net_args, fds = [], []
        for name, fd, mac in (("up", wan_fd, WAN_MAC), ("down", lan_fd, LAN_MAC)):
            fds.append(fd.fileno())
            net_args += ["-netdev", f"socket,id={name},fd={fd.fileno()}",
                         "-device", f"virtio-net-pci,netdev={name},mac={mac.hex(':')}"]
        guest = guest_type(build, output, net_args=net_args, pass_fds=fds)
        lan_fd.close()
        wan_fd.close()
        try:
            exercise_guest(guest, lan, wan)
        finally:
            guest.close()


def exercise_guest(guest, lan, wan):
    def configure(server, expected=0):
        payload = shlex.quote(json.dumps(server))
        return guest.command(f"printf '%s' {payload} | "
                             "nettools netctl --json dhcp-server enable --file -",
                             expected_status=expected)

    interfaces = {}
    wait = Wait("both virtual Ethernet links are present")
    for _ in wait.poll(guest.wait_diagnostics):
        links = guest.command("nettools netctl --json link list || printf '[]\\n'", wait=wait)
        if not isinstance(links, list):
            time.sleep(0.1)
            continue
        for link in links:
            if link["kind"] != "ethernet":
                continue
            info = guest.property(f"/system/network/Links/{link['id']}", "Info")
            mac = base64.b64decode(info["hardware"]["$blob"])
            interfaces[mac] = link["name"]
        if WAN_MAC in interfaces and LAN_MAC in interfaces:
            break
        time.sleep(0.1)
    downstream = interfaces[LAN_MAC]
    upstream = interfaces[WAN_MAC]
    for link, address in ((downstream, GATEWAY), (upstream, EXTERNAL)):
        guest.command(f"nettools ip addr add {socket.inet_ntoa(address)}/24 "
                      f"dev {shlex.quote(link)} && printf '{{}}\\n'")
        guest.command(f"nettools netctl --json link {shlex.quote(link)} up")
    server = {"id": "shared", "profile": "wired-default", "interface": downstream,
              "uplink": downstream, "address": "192.168.50.1/24",
              "pool_start": "192.168.50.10", "pool_end": "192.168.50.20", "reservations": []}
    bad = configure(server, expected=1)
    assert bad["error"]["code"] == 22, bad
    server["uplink"] = upstream
    configure(server)
    wait = Wait("DHCP server and NAT become active")
    for _ in wait.poll(guest.wait_diagnostics):
        state = guest.command("nettools netctl --json dhcp-server list", wait=wait)
        if any(row["id"] == "shared" and row.get("tether_active") for row in state):
            break
        time.sleep(0.1)
    dhcp(lan, 1)
    dhcp(lan, 3, LEASE)
    lan.respond_arp = True
    print("PASS: downstream DHCP offers and acknowledges a lease with the NAT gateway", flush=True)
    lan.send(LAN_MAC, 0x0800, udp_packet(LEASE, REMOTE, 35000, 9000, b"request"))
    packet = wan.receive_udp(Wait("translated UDP request"), lambda udp: udp[3] == 9000)
    assert packet[:2] == (EXTERNAL, REMOTE) and packet[4:] == (63, b"request"), packet
    mapped = packet[2]
    assert mapped != 35000
    wan.send(WAN_MAC, 0x0800, udp_packet(REMOTE, EXTERNAL, 9001, mapped, b"forged"))
    wan.send(WAN_MAC, 0x0800, udp_packet(REMOTE, EXTERNAL, 9000, mapped, b"reply"))
    packet = lan.receive_udp(Wait("matching UDP reply"), lambda udp: udp[3] == 35000)
    assert packet == (REMOTE, LEASE, 9000, 35000, 63, b"reply"), packet
    print("PASS: UDP is translated in both directions; wrong remote port is rejected", flush=True)
    guest.command("nettools netctl --json dhcp-server disable shared")
    wait = Wait("disable withdraws the sharing configuration")
    for _ in wait.poll(guest.wait_diagnostics):
        state = guest.command("nettools netctl --json dhcp-server list", wait=wait)
        if not any(row.get("tether_active") for row in state):
            break
        time.sleep(0.1)
    # NAT also stops when the gateway address goes; the rule itself must be off.
    shared = next(row for row in state if row["id"] == "shared")
    assert not shared["running"] and shared["tether_error"] == 0, shared
    print("PASS: disabling the DHCP sharing rule withdraws NAT", flush=True)
