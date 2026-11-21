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
default-cflags += -DINSTALL_WRITER_TEST_UNALLOCATED
endif

# Wrap only the writer selftest's I/O, with no test hooks in libinstall.
$(O)/user/libinstall-writer-selftest.elf: $(O)/user/libinstall/tests/writer-selftest.c.o \
		$(target-user-libinstall) $(O)/libs/mbedtls/builtin.a
target-flags-user-libinstall-writer-selftest.elf += \
	-Wl,--wrap=open,--wrap=fstat,--wrap=ioctl,--wrap=pread,--wrap=pwrite,--wrap=malloc
target-user += $(O)/user/libinstall-writer-selftest.stripped.elf
