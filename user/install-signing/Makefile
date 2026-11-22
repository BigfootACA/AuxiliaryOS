target-user-install-signing := $(O)/user/install-signing/signing.c.o
target-flags-user-install-signing += -I$(TOPDIR)/libs/monocypher/upstream/src \
	-I$(TOPDIR)/libs/monocypher/upstream/src/optional

$(O)/user/libinstall-signing.so: $(target-user-install-signing) \
	$(O)/user/libauxinstall.a $(O)/libs/monocypher/builtin.a $(O)/user/libc.so
target-user += $(O)/user/libinstall-signing.stripped.so

target-user-install-signing-selftest := \
	$(O)/user/install-signing/tests/selftest.c.o
target-flags-user-install-signing-tests-selftest.c.o += \
	-I$(O)/include

$(O)/user/install-signing/tests/selftest.c.o: $(auxinstall-vector-header)

$(O)/user/install-signing-selftest.elf: \
	$(target-user-install-signing-selftest) \
	$(O)/user/libinstall-signing.so $(O)/user/libauxinstall.a \
	$(O)/libs/monocypher/builtin.a
target-user += $(O)/user/install-signing-selftest.stripped.elf
