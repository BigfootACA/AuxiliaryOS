# IPv4 network sharing

Sharing uses an existing downstream Ethernet-style link and an explicit
upstream link. For USB, select the existing CDC NCM gadget and configure its
network interface. An administrator can select the composition with
`busctl set /kernel/usb/storage Composition '"adb,cdc-ncm"'`. Read the
`Switch` property to check whether the change completed, then use
`nettools netctl link list` to find the interface. The same network setup
applies to CDC ECM.

Bring the downstream link up and assign a static IPv4 gateway, for example
`192.168.50.1/24`. For a temporary setup, use
`nettools netctl link ncm0 up` and
`nettools ip addr add 192.168.50.1/24 dev ncm0`. The upstream must be up,
have an IPv4 address and have
routes to the destinations clients need. Use a downstream subnet that does
not overlap the upstream. The following example uses `ncm0` and `eth0`;
substitute the actual interface names and a configured downstream profile ID.

```json
{
  "id": "usb-share",
  "profile": "usb-downstream",
  "interface": "ncm0",
  "uplink": "eth0",
  "address": "192.168.50.1/24",
  "pool_start": "192.168.50.10",
  "pool_end": "192.168.50.99",
  "reservations": []
}
```

Enable it with `nettools netctl dhcp-server enable --file share.json`. With
`uplink` present, the server address itself is advertised as the DHCP router.
For name resolution, set the server's `dns` option to reachable resolvers,
or configure the local resolver to serve on the downstream address. Check
`nettools netctl dhcp-server list` for `running`, `tether_active` and any
`tether_error` (an errno). Use `nettools netctl dhcp-server disable usb-share`
to stop sharing. Choose a different USB composition independently if desired.

The IPv4 forwarding path is off by default. It masquerades outbound TCP and
UDP for one active interface pair, decrements TTL and accepts only matching
return tuples. Each protocol table holds 256 flows and limits one LAN client
to a quarter of them. Mappings expire and are discarded when the policy ends.
The policy belongs to the network daemon's IPCBUS owner, and removing either
interface clears it. Traffic addressed to local services follows local input.
IPv6, forwarding ICMP, IP options, output fragmentation and roaming between
uplinks are outside this subset.

Wi-Fi hotspot creation needs wireless AP mode. The current wireless control
interface supports stations only. An existing AP-style Ethernet link can
use the same DHCP and NAT configuration once an AP provider exposes it.
