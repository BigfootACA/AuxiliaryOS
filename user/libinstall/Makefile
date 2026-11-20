target-user-libinstall += $(O)/user/libinstall/stream.c.o
target-user-libinstall += $(O)/user/libinstall/partition.c.o
target-user-libinstall += $(O)/user/libinstall/writer.c.o
target-flags-user-libinstall += -fPIC -DUSER -I$(TOPDIR)/user/libinstall
target-flags-user-libinstall += $(mbedtls-user-flags)
target-flags-user-libinstall.so += -Wl,-soname,libinstall.so \
	-Wl,--hash-style=sysv

$(O)/user/libinstall.so: $(target-user-libinstall) \
		$(O)/libs/mbedtls/builtin.a $(O)/user/libc.so
target-user += $(O)/user/libinstall.stripped.so

target-user-libinstall-selftest += \
	$(O)/user/libinstall/tests/selftest.c.o
target-user-libinstall-selftest += $(O)/user/libinstall.so
target-flags-user-libinstall-tests-selftest.c.o += \
	-I$(TOPDIR)/user/libinstall

$(O)/user/libinstall-selftest.elf: $(target-user-libinstall-selftest)
target-user += $(O)/user/libinstall-selftest.stripped.elf

default-incs += -I$(TOPDIR)/user/libinstall

ifeq ($(INSTALL_WRITER_TEST_UNALLOCATED),1)
target-flags-user-libinstall += -DINSTALL_WRITER_TEST_UNALLOCATED
target-flags-user-libinstall-tests-selftest.c.o += -DINSTALL_WRITER_TEST_UNALLOCATED
target-flags-user-ktools-write-image.c.o += -DINSTALL_WRITER_TEST_UNALLOCATED
endif
