# Keep this list aligned with mbedtls_config.h.  Compiling every upstream
# module roughly doubles clean-build work despite most modules being disabled.
mbedtls-upstream-includes := \
	-isystem$(TOPDIR)/libs/mbedtls/upstream/include \
	-isystem$(TOPDIR)/libs/mbedtls/upstream/library
mbedtls-config-file := \
	$(TOPDIR)/libs/mbedtls/config/include/mbedtls/mbedtls_config.h
mbedtls-user-flags := \
	-DMBEDTLS_CONFIG_FILE=<$(mbedtls-config-file)> \
	-isystem$(TOPDIR)/libs/mbedtls/config/include \
	$(mbedtls-upstream-includes)

mbedtls-library-source-names := \
	aes.c \
	asn1parse.c \
	asn1write.c \
	base64.c \
	bignum.c \
	bignum_core.c \
	chacha20.c \
	chachapoly.c \
	cipher.c \
	cipher_wrap.c \
	constant_time.c \
	ctr_drbg.c \
	ecdh.c \
	ecdsa.c \
	ecp.c \
	ecp_curves.c \
	entropy.c \
	error.c \
	gcm.c \
	hkdf.c \
	md.c \
	md5.c \
	oid.c \
	pem.c \
	pk.c \
	pk_ecc.c \
	pkparse.c \
	pk_wrap.c \
	platform.c \
	platform_util.c \
	poly1305.c \
	psa_crypto.c \
	psa_crypto_aead.c \
	psa_crypto_cipher.c \
	psa_crypto_client.c \
	psa_crypto_driver_wrappers_no_static.c \
	psa_crypto_ecp.c \
	psa_crypto_hash.c \
	psa_crypto_mac.c \
	psa_crypto_random.c \
	psa_crypto_rsa.c \
	psa_crypto_slot_management.c \
	psa_util.c \
	rsa.c \
	rsa_alt_helpers.c \
	sha1.c \
	sha256.c \
	sha512.c \
	ssl_ciphersuites.c \
	ssl_client.c \
	ssl_msg.c \
	ssl_tls.c \
	ssl_tls12_client.c \
	ssl_tls13_client.c \
	ssl_tls13_generic.c \
	ssl_tls13_keys.c \
	threading.c \
	version.c \
	x509.c \
	x509_crt.c

mbedtls-library-sources := $(addprefix \
	$(TOPDIR)/libs/mbedtls/upstream/library/,$(mbedtls-library-source-names) \
)
target-libs-mbedtls := \
	$(patsubst $(TOPDIR)/%.c,$(O)/%.c.o,$(mbedtls-library-sources)) \
	$(O)/libs/mbedtls/auxiliaryos.c.o
$(target-libs-mbedtls): $(mbedtls-config-file)

target-flags-libs-mbedtls += \
	-DUSER \
	-fPIC \
	-fno-lto \
	-include $(TOPDIR)/include/defines.h \
	-include $(TOPDIR)/include/stdc/assert.h \
	$(mbedtls-user-flags) \
	-isystem$(TOPDIR)/libs/mbedtls/upstream/include \
	-isystem$(TOPDIR)/libs/mbedtls/upstream/library \
	-U__ARM_NEON \
	-U__ARM_NEON__ \
	-Wno-unused-function \
	-Wno-unused-parameter
target-flags-libs-mbedtls-upstream-library += -Wno-undef

$(O)/libs/mbedtls/builtin.a: $(target-libs-mbedtls)

mbedtls-config-selftest := $(O)/libs/mbedtls/tests/config-selftest.c.o
$(mbedtls-config-selftest): $(TOPDIR)/libs/mbedtls/tests/config-selftest.c \
	$(mbedtls-config-file)
	@mkdir -p $(@D)
	@echo "  HOSTCC  $$(realpath --relative-to=$(O) $@)"
	@FLAGS='$(mbedtls-user-flags)';CMD="$(HOSTCC) -std=c11 -Wall -Wextra -Werror $${FLAGS} -MD -MF $@.d -c $< -o $@";$$CMD
	@grep -Fq '$(mbedtls-config-file)' $@.d
.PHONY: mbedtls-config-selftest
mbedtls-config-selftest: $(mbedtls-config-selftest)
