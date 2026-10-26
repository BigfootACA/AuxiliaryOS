Monocypher 4.0.2 is included as a submodule in `upstream`, pinned to commit
0d85f98c9d9b0227e42cf795cb527dff372b40a4.

Source: https://github.com/LoupVaillant/Monocypher

The core and optional Ed25519 sources are built unchanged. SSH uses Ed25519
because Mbed TLS 3.6 does not implement that algorithm. See
`upstream/LICENCE.md`.
