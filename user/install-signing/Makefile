target-user-install-signing := $(O)/user/install-signing/signing.c.o
target-flags-user-install-signing += $(mbedtls-user-flags)

$(O)/user/libinstall-signing.so: $(target-user-install-signing) \
	$(O)/user/libc.so $(O)/libs/mbedtls/builtin.a
target-user += $(O)/user/libinstall-signing.stripped.so

target-user-install-signing-selftest := \
	$(O)/user/install-signing/tests/selftest.c.o
target-flags-user-install-signing-tests-selftest.c.o += \
	-I$(TOPDIR)/user/libinstall -I$(O)/user/install-signing/tests

install-signing-tests := $(TOPDIR)/user/install-signing/tests
install-signing-vector := $(O)/user/install-signing/tests/vector.h
$(install-signing-vector): $(install-signing-tests)/make-vector.py \
		$(TOPDIR)/utils/sign-install-manifest.py $(install-signing-tests)/manifest.yaml
	@mkdir -p $(@D)
	@python3 $^ $@

$(O)/user/install-signing/tests/selftest.c.o: $(install-signing-vector)

$(O)/user/install-signing-selftest.elf: \
	$(target-user-install-signing-selftest) \
	$(O)/user/libinstall-signing.so $(O)/user/libinstall.so
target-user += $(O)/user/install-signing-selftest.stripped.elf
