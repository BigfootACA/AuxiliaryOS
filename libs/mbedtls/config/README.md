# Mbed TLS configuration

`include/mbedtls/mbedtls_config.h` is the AuxiliaryOS HTTPS client profile
carried over from the pre-submodule tree.  It is not generated from the
upstream default configuration.

The profile enables the TLS 1.2/1.3 client, PSA crypto, X.509 verification,
the RSA/ECDSA/ECDHE key exchanges, AES-GCM, ChaCha20-Poly1305 and the hashes
they require.  Platform hooks provide time and a hardware entropy source
backed by `getrandom(2)`.  The profile disables filesystem and socket I/O,
server mode, DTLS, PSA persistent storage, self-tests and algorithms not used
by that client.  It also fixes TLS record buffers at 16 KiB, MPI values at
512 bytes and the entropy source count at one.

The wrapper selects this file explicitly with
`-DMBEDTLS_CONFIG_FILE=<absolute config path>`; it does not depend on include
ordering.  `mbedtls-config-selftest` compiles a probe that rejects the upstream
default profile and checks the local limits.
