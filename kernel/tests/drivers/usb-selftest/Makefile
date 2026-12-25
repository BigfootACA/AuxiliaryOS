target-kernel-tests-drivers-usb-selftest += $(O)/kernel/tests/drivers/usb-selftest/host.c.o
target-kernel-tests-drivers-usb-selftest += $(O)/kernel/tests/drivers/usb-selftest/urb-lifecycle.c.o
target-kernel-tests-drivers-usb-selftest += $(O)/kernel/tests/drivers/usb-selftest/handoff-lifecycle.c.o
target-kernel-tests-drivers-usb-selftest += $(O)/kernel/tests/drivers/usb-selftest/gadget.c.o
target-kernel-tests-drivers-usb-selftest += $(O)/kernel/tests/drivers/usb-selftest/composite-functions.c.o
target-kernel-tests-drivers-usb-selftest += $(O)/kernel/tests/drivers/usb-selftest/adb-protocol.c.o
target-kernel-tests-drivers-usb-selftest += $(O)/kernel/tests/drivers/usb-selftest/adb-auth-fixture.S.o
$(O)/kernel/tests/drivers/usb-selftest/adb-auth-fixture.S.o: \
	$(TOPDIR)/kernel/tests/drivers/usb-selftest/adb-auth-key.bin \
	$(TOPDIR)/kernel/tests/drivers/usb-selftest/adb-auth-signature.bin
target-kernel-tests-drivers-usb-selftest += $(O)/kernel/tests/drivers/usb-selftest/adb-auth-retry.c.o
target-kernel-tests-drivers-usb-selftest += $(O)/kernel/tests/drivers/usb-selftest/adb-halt.c.o
target-kernel-tests-drivers-usb-selftest += $(O)/kernel/tests/drivers/usb-selftest/fastboot-bridge.c.o
target-kernel-tests-drivers-usb-selftest += $(O)/kernel/tests/drivers/usb-selftest/dwc3-reset-selftest.c.o
target-kernel-tests-drivers-usb-selftest += $(O)/kernel/tests/drivers/usb-selftest/dwc3-core-selftest.c.o
target-kernel-tests-drivers-usb-selftest += $(O)/kernel/tests/drivers/usb-selftest/role.c.o
target-kernel-tests-drivers-usb-selftest += $(O)/kernel/tests/drivers/usb-selftest/selftest.c.o
target-kernel-tests-drivers-usb-selftest += $(O)/kernel/tests/drivers/usb-selftest/rndis-protocol.c.o
target-kernel-tests-drivers-usb-selftest += $(O)/kernel/tests/drivers/usb-selftest/rndis-lifecycle.c.o
target-kernel-tests-drivers-usb-selftest += $(O)/kernel/tests/drivers/usb-selftest/ncm-lifecycle.c.o
target-kernel-tests-drivers-usb-selftest += $(O)/kernel/tests/drivers/usb-selftest/cdc-tx.c.o
target-kernel-tests-drivers-usb-selftest += $(O)/kernel/tests/drivers/usb-selftest/adb-shell.c.o
ifneq ($(CONFIG_AUXINSTALL_ENFORCING),y)
target-kernel-tests-drivers-usb-selftest += $(O)/kernel/tests/drivers/usb-selftest/adb-unroot.c.o
endif
$(O)/kernel/tests/drivers/usb-selftest/builtin.a: $(target-kernel-tests-drivers-usb-selftest)
target-kernel-tests-drivers += $(O)/kernel/tests/drivers/usb-selftest/builtin.a

target-flags-kernel-tests-drivers-usb-selftest += \
	$(mbedtls-upstream-includes) -I$(shell $(CC) -print-file-name=include) \
	-I$(TOPDIR)/kernel/drivers/crypt/crypto -DMBEDTLS_CONFIG_FILE=<ecdh-config.h> \
	-U__ARM_NEON -U__ARM_NEON__
