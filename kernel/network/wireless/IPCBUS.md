# Wireless IPCBUS ABI, version 1

`/kernel/wireless` exposes `Phys` (array of registered radio names) and `Events`
(`NewWiphy`, `DelWiphy`, with `sequence`, `phy`, `interface`). On LOST, call `Phys`
again. Each radio currently has one station interface created at registration.

`/kernel/wireless/phyN` has read-only `Info` and `Regulatory` properties. `Info`
lists the interface, authentication algorithms, cipher selectors and MFP support.
`Regulatory` lists frequency in MHz, flags (1 disabled, 2 no initiating radiation)
and maximum power in dBm. These are immutable driver restrictions. Dynamic
interface creation, country changes, AP, mesh and MLO are not implemented.

`/kernel/wireless/wlanN` exposes these methods. Requests are maps, or NULL when
there are no arguments. Return status is zero or a positive errno. Control
methods require uid 0. Except for an unclaimed `Scan`, changing station state
also requires ownership by the caller's bus.

| Method | Arguments / reply |
| --- | --- |
| Claim | Own the interface until Release or closing this bus; EBUSY for another owner |
| Release | Abort pending work, disconnect, erase keys and release ownership |
| Scan | Optional `ssid` blob or string (0–32 bytes), `active` boolean, `frequencies` array; reply is the scan cookie |
| ScanResults | Reply `{version, generation, results: SHM}`; SHM contains an IPCBUS array of BSS maps |
| Authenticate | `bssid` (6-byte blob), `frequency`, `auth_type` (0 open, 3 SAE), optional `auth_data` blob |
| Associate | `bssid`, `frequency`, optional `ies` blob, `privacy`, `mfp` |
| Connect | Open-network convenience authentication followed by association; same BSS arguments |
| Disconnect | Optional `reason` (default 3) |
| NewKey | `index`, `pairwise`, `cipher`, `key` blob, optional receive `sequence` blob |
| DelKey | `index`, `pairwise` |
| SetStation | `authorized` boolean; a protected association needs a pairwise key before authorization |
| SaeStart | `bssid`, `frequency`, `password` blob; returns group-19 commit in `data` |
| SaeCommit | Peer commit `data` blob; returns local confirm in `data` |
| SaeConfirm | Peer confirm `data` blob; returns PMK after verification |
| ControlPortTx | `frame`: full Ethernet EAPOL frame addressed to the associated AP |
| TxFrame | Reserved; currently returns EOPNOTSUPP |

Scan completion is asynchronous. Each `ScanDone` event includes its cookie and
status (zero or ECANCELED). The current subset scans only while idle. Passive
scanning does not transmit probes. A BSS expires after 30 seconds; the cache
holds at most 64 entries and replaces the oldest. SSIDs are binary data.

Each snapshot BSS has `bssid`, `ssid`, `frequency`, `signal_mbm`, `capability`,
`beacon_interval`, `age_ms`, and `ies`. The descriptor grants read access only;
the snapshot is independent of subsequent scans and survives interface removal.
Use `ipcbus_view_take_shm()` to retain its descriptor and `ipcbus_shm_map()` to
map it. `take_shm` returns the descriptor, not a zero status code.

The read-only `State` property contains ABI version, event sequence, connection
state, authorization, whether claimed/scanning, scan cookie/generation, interface
address, BSSID and frequency. `Events` contains `sequence`, `type`, `status` and
`scan_cookie`, with `frame` where applicable. Authentication/association responses,
management frames and EAPOL are sent only to the owning bus. Keys are never
included in properties or events. On LOST or an unexpected sequence, read State.

`Authenticate` and `Associate` report peer status codes in their completion
events. `Timeout` reports ETIMEDOUT. Connection success follows an actual
association response. Carrier indicates association; the controlled data port
stays closed until authorized. EAPOL uses ControlPortTx/ControlPortRx and bypasses
that gate. Disconnect or owner loss clears authorization and installed keys.

CCMP-128 uses selector 0x000fac04, a 16-byte key and optional 6-byte receive PN
in little-endian order. Pairwise key index is 0; group indexes are 0–3 in a
separate namespace. Reinstalling identical key material preserves packet
numbers. Software CCMP handles non-QoS, unfragmented data and robust management
frames. Aggregation, QoS and roaming remain unsupported.

SAE calls require the claimed owner. `Authenticate.auth_data` contains the
little-endian transaction and status fields followed by commit/confirm;
the kernel supplies the authentication algorithm field. Both SAE responses
arrive as `Authenticate` events. Successful `SaeConfirm` moves the station
to authenticated. Userspace then associates with SAE/CCMP RSN and PMF required.
The kernel owns SAE random scalars and ECP/bignum operations. Contexts are
cleared on disconnect and owner loss. The current exchange uses group 19
with hunting-and-pecking; H2E and anti-clogging-token negotiation are unverified.

PMF uses AES-CMAC selector 0x000fac06 with IGTK indexes 4 or 5 and a 6-byte
little-endian IPN. Authorization with PMF requires PTK and IGTK. Robust unicast
management frames use CCMP; robust multicast frames require a valid MMIE/CMAC
and increasing IPN. Invalid MICs do not advance receive counters.

For QEMU, `driver_selftest=wireless,wireless-crypto kernel_only_test` runs the
kernel tests. Boot with `mac80211_hwsim` to create a simulated station and the
independent test AP, then run `wifi-test` as root for scan/SHM/connect/DHCP/ping.
The radio and AP fixture are absent on normal boots. Fixed-key CCMP tests do
not constitute a WPA2 handshake or hardware validation.

`python3 utils/run-wireless-tests.py --wpa2 --sae` additionally boots the
authenticator fixtures and runs real EAPOL/SAE exchanges through the supplicant,
AF_ALG, IPCBUS and hwsim. Negative password and PMF corruption/replay tests
are included. Physical firmware/radio behavior remains unverified.
