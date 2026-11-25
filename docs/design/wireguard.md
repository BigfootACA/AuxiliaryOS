# WireGuard over IPv4

netd manages transient WireGuard links. To start a split tunnel, pass the
interface name, existing underlay, local tunnel address, permitted peer
address, fixed peer UDP endpoint, listen port and peer public key:

```sh
netctl vpn start wg0 eth0 10.12.0.2 10.12.0.1 192.0.2.42 51820 51820 \
    "$PEER_PUBLIC_KEY" --key-fd 3 3<local-private.key
netctl vpn status wg0
netctl vpn stop wg0
```

Use WireGuard's standard base64 encoding for both keys. With no
`--key-fd`, netctl prompts on the terminal with echo disabled. The
private key is passed to netd and the kernel by anonymous file descriptor;
status reports only the link name, interface index, administrative state
and whether a transport key has been established. Connections are lost
when netd exits or the system reboots.

Configure the peer with this host's public key, the reverse tunnel /32 and
the reverse UDP endpoint. Each link supports one peer and one IPv4 /32.
Outbound traffic must use the link's assigned IPv4 address, and inbound
traffic must match the peer /32. The kernel routes outer packets over the
requested underlay only. The underlay must already have an IPv4 route to the
peer. The tunnel adds no default route and changes no DNS settings.
Stopping it removes the peer route, so the normal routing table applies again.

The kernel implements the WireGuard initiator and responder with Noise
IKpsk2, timed session rotation, replay rejection and the standard UDP wire
format. It accepts a cookie challenge for an outgoing initiation and limits
authenticated handshake responses per peer. Endpoint roaming,
preshared keys, IPv6, multiple peers, persistent keepalives and dynamic
default routing are outside this subset. No Linux `wg` control ABI is
provided; local management uses the root-only ipcbus methods `StartVpn`,
`StopVpn` and `VpnStatus` on `/system/network`.
