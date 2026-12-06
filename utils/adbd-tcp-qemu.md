# QEMU ADB TCP test image

Boot the ARM64 fixture with QEMU, cpio, dtc, Python 3 and an ARM64 build
toolchain installed. You can authorize an existing host ADB key when you launch QEMU.

```sh
O=/path/to/arm64-build ADB_KEYS="$HOME/.android/adbkey.pub" \
    utils/run-adbd-tcp-qemu.sh --port 5555
```

The launcher builds `kernel.kern` and creates
`$O/adbd-tcp/adbd-tcp-initramfs.cpio` from `initramfs.cpio` and the supplied
Android-format public keys. Use `--no-build` to reuse an ARM64 kernel and
base initramfs from the same build directory. QEMU user networking gives
`eth0` the address `10.0.2.15` via DHCP. The launcher passes
`adb_tcp_port=5555 adb_tcp_interface=eth0` for this boot, and forwards only
the host loopback address `127.0.0.1:5555`. Normal boots leave TCP ADB disabled.

After the guest configures its network, connect from the QEMU host.

```sh
adb connect 127.0.0.1:5555
adb -s 127.0.0.1:5555 shell 'echo ok'
adb -s 127.0.0.1:5555 exec-out 'printf exec-ok'
adb -s 127.0.0.1:5555 push ./file /tmp/file
adb -s 127.0.0.1:5555 pull /tmp/file ./file.copy
```

If you omit `ADB_KEYS`, the launcher generates and prints the path to a
private test key under `$O/adbd-tcp/` and installs its public key in the image.
Start a dedicated host ADB server with that private key.

```sh
ADB_VENDOR_KEYS=/path/to/arm64-build/adbd-tcp/adbkey adb -P 5038 start-server
adb -P 5038 connect 127.0.0.1:5555
```

Use `adb -P 5038` for subsequent commands on that server. Quit QEMU with
`Ctrl+A`, then `x`.

For ya-webadb, point the bridge's TCP target at `127.0.0.1:5555` on the QEMU
host. For example, a local binary WebSocket bridge can be started with
`websockify 127.0.0.1:8765 127.0.0.1:5555`, then used at
`ws://127.0.0.1:8765/`. Include the browser client's ADB public key in the
`ADB_KEYS` file before boot, and let ya-webadb sign with the matching private
key. The bridge forwards bytes and does not authenticate to ADB on behalf of
the browser. The guest serves one TCP client at a time, so disconnect the
host ADB client before opening a browser session.

Run the automated smoke test with `RUN_TEST_GROUPS=adb-tcp utils/run-tests.sh -k`
and the same `O`. It boots the launcher with a disposable key and a private
host ADB server, checks `shell_v2` output and exit status and `exec:` output,
then checks that a 1 MiB file survives `adb push` and `adb pull` byte for byte.
