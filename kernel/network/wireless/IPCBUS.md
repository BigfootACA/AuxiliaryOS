# Wireless IPCBUS ABI

`/kernel/wireless` exposes `Phys` and `Events`. Each radio has immutable `Info`
and `Regulatory` properties at `/kernel/wireless/phyN`. Frequencies are MHz;
channel flags are 1 (disabled) and 2 (no initiating radiation).
Both the phy and station objects carry read-only `Device`, `Instance`,
`NetworkInterface` and `Rfkill` links.  A link is null when the provider has
no canonical object.  The interface link names the network bus object and
does not change when the interface is renamed.

Station control methods at `/kernel/wireless/wlanN` require uid 0. `Connect`
takes a binary `ssid` (1–32 bytes), `security` (`open`, `psk`, `psk-sha256`,
`sae`), optional `reconnect` (default true), and optional `h2e` (SAE only).
Omitting `h2e` selects H2E when the peer advertises it in a valid RSNXE,
otherwise hunting-and-pecking. Explicit true requires peer H2E support;
explicit false selects hunting-and-pecking. A malformed RSNXE is rejected.
Protected connections need `credential: {type, value}`: `value` is
a blob, `type` is `passphrase` or `pmk`. PSK passphrases are 8–63 bytes, SAE
passwords 1–255 bytes, and pre-derived PSK PMKs exactly 32 bytes. SAE requires
a password. A secret-store client can supply this map without text files.
Credentials and derived keys never appear in properties or events.

The kernel scans, selects a compatible BSS by signal strength, authenticates,
associates, exchanges EAPOL-Key messages, installs keys and authorizes the data
port. It retains the profile for three attempts, with one-second retry delays.
Authorization resets that budget. `Disconnect` takes an optional reason
(default 3), cancels retries and erases the profile and keys. Closing an
unclaimed controller bus leaves authentication running. The existing network
DHCP leases and address policy are owned by userspace `netd`/`dhcpd`; this
object only authenticates and authorizes the station data port.

Read-only `State` and the `Status` method include `state`, `authorized`, `authentication`, `error`,
`sequence`, `bssid`, `frequency`, interface/address, claimed/scanning flags
and scan cookie/generation. Authentication phases are idle, scanning,
authenticating, associating, four-way, connected and reconnecting. `Events`
contains `sequence`, `type`, `status`, `scan_cookie`. `Connected` means port
authorization; `ConnectFailed` gives an errno; `Disconnected` gives a reason.
Read State after LOST or a sequence gap.

`Scan` accepts optional SSID, active boolean and frequency array, returning a
cookie. `ScanResults` returns `{version, generation, results: SHM}`. The sealed
snapshot contains BSS maps with BSSID, SSID, frequency, signal in mBm,
capabilities, beacon interval, age in ms and IEs. The cache holds 64 BSSs,
expiring after 30 s. Snapshots survive scans and interface removal; read with
`ipcbus_view_take_shm()` and `ipcbus_shm_map()`.

Low-level diagnostics retain `Claim`, `Release`, `Authenticate`, `Associate`,
`NewKey`, `DelKey`, `SetStation`, `ControlPortTx`, `TxFrame`. These require a
claimed bus and are unavailable during managed authentication. Legacy open
`Connect` accepts BSSID/frequency. Claim loss cancels its connection. Raw
frame events belong only to that owner. Managed EAPOL stays in the kernel;
SAE methods never export session keys.

CCMP-128 uses 0x000fac04; BIP-CMAC-128 uses 0x000fac06. Group indexes are 0–3,
IGTK 4–5, BIGTK 6–7, pairwise 0 in a separate namespace. Keys are 16 bytes;
receive packet numbers are six bytes, little-endian. Identical-key reinstall
preserves packet numbers. SAE requires PMF; robust management frames require
a valid MIC and increasing packet number.

Four-way/group-key exchanges check replay, ANonce, descriptor version, MIC,
wrapped key data and RSN IE. Authenticated duplicates receive a reply without
key reinstall. PSK uses SHA-1 PRF/HMAC-SHA1 MIC; SHA-256 PSK and SAE use the
SHA-256 KDF/AES-CMAC MIC. The SAE crypto interface supports NIST groups 19/20;
group 15 provides FFC hunting-and-pecking. The station uses group 19,
hunting-and-pecking or H2E (peer RSNXE required),
and bounded anti-clogging retries. EAP, WPA1, AP mode, MLO, roaming and QoS
aggregation are outside this interface.

QEMU: `python3 utils/run-wireless-tests.py --wpa2 --sae` checks Open, PSK and
SAE through ipcbus and hwsim, including userspace DHCP/ping, wrong credentials, group
rekey, PMF corruption/replay, H2E and anti-clogging. The radio fixture exists
only with explicit test boot options. Hardware behavior is unverified.
