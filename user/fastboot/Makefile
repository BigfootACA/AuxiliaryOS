fastboot-install-objects := $(O)/user/fastboot/install.c.o \
	$(O)/user/fastboot/tcp.c.o $(O)/user/fastboot/kernel-protocol.c.o \
	$(O)/user/fastboot/kernel-secure.c.o
fastboot-libs := $(O)/user/libfastboot.so $(O)/user/libcompress.so \
	$(O)/user/libinstall.so $(O)/libs/mbedtls/builtin.a
fastboot-flags := -I$(TOPDIR)/user/fastboot $(mbedtls-user-flags)
target-flags-user-fastboot += $(fastboot-flags)

$(O)/user/fastboot/kernel-protocol.c.o: \
		$(TOPDIR)/kernel/drivers/usb/gadget/fastboot/protocol.c
	@mkdir -p $(@D)
	@echo "  CC      $$(realpath --relative-to=$(O) $@)"
	@CMD="$(CC) -MMD $(default-incs) $(default-ccflags) $(default-cflags) \
		-DUSER -fPIC -I$(TOPDIR)/kernel/drivers/usb/gadget/fastboot \
		-c $< -o $@"; \
	$${CMD} && echo "$<" "$@" "$${CMD}" >> $(O)/commands.lst

$(O)/user/fastboot/kernel-secure.c.o: \
		$(TOPDIR)/kernel/drivers/usb/gadget/fastboot/secure.c
	@mkdir -p $(@D)
	@echo "  CC      $$(realpath --relative-to=$(O) $@)"
	@CMD="$(CC) -MMD $(default-incs) $(default-ccflags) $(default-cflags) \
		-DUSER -fPIC -I$(TOPDIR)/kernel/drivers/usb/gadget/fastboot \
		-c $< -o $@"; \
	$${CMD} && echo "$<" "$@" "$${CMD}" >> $(O)/commands.lst

target-user-fastboot-installd += $(O)/user/fastboot/main.c.o
target-user-fastboot-installd += $(fastboot-install-objects) $(fastboot-libs)
$(O)/user/fastboot-installd.elf: $(target-user-fastboot-installd)
target-user += $(O)/user/fastboot-installd.stripped.elf

target-user-fastboot-selftest += $(O)/user/fastboot/selftest.c.o
target-user-fastboot-selftest += $(O)/user/fastboot/testd.c.o
target-user-fastboot-selftest += $(fastboot-install-objects) $(fastboot-libs)
$(O)/user/fastboot-selftest.elf: $(target-user-fastboot-selftest)

target-flags-user-fastboot-tcploop += $(fastboot-flags)
target-user-fastboot-tcploop += $(O)/user/fastboot/tcploop.c.o
target-user-fastboot-tcploop += $(O)/user/fastboot/tcp.c.o
$(O)/user/fastboot-tcploop.elf: $(target-user-fastboot-tcploop)
