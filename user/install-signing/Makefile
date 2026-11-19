target-user-install-signing := $(O)/user/install-signing/signing.c.o
target-flags-user-install-signing += $(mbedtls-user-flags)

$(O)/user/libinstall-signing.so: $(target-user-install-signing) \
	$(O)/user/libc.so $(O)/libs/mbedtls/builtin.a
target-user += $(O)/user/libinstall-signing.stripped.so
