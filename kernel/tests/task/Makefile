include $(TOPDIR)/kernel/tests/task/task-selftest/Makefile
target-kernel-tests-task += $(O)/kernel/tests/task/sync-file-selftest.c.o
include $(TOPDIR)/kernel/tests/task/efi-input-selftest/Makefile
include $(TOPDIR)/kernel/tests/task/efi-firmware-selftest/Makefile
include $(TOPDIR)/kernel/tests/task/acpi-generation-selftest/Makefile
include $(TOPDIR)/kernel/tests/task/acpi-instance.mk
target-kernel-tests-task += $(O)/kernel/tests/task/display-dp-events-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/workqueue-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/irq-thread-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/handoff-freeze-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/handoff-io-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/typec-dp-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/typec-dp-lease-selftest.c.o
target-kernel-tests-task += $(target-kernel-tests-task-efi-firmware)
target-kernel-tests-task += $(O)/kernel/tests/task/exec-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/vfs-perm-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/pe-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/te-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-te-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-metronome-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-dt-fixup-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-dt-fixup-seed-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-dt-fixup-platform-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-dt-fixup-memory-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-dt-fixup-reservations-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-dt-fixup-efi-boot-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-hash-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-provider-dependency-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-tcg2-absent-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-tcg2-unavailable-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-tcg2-access-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-tcg2-event-log-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-tcg2-impostor-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-tcg2-present-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-tcg2-removal-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-tcg2-replacement-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-bluetooth-hc-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-bluetooth-hc-access-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-bluetooth-hc-event-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-bluetooth-config-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-bluetooth-io-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-bluetooth-attribute-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-loadfile2-initrd-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-smbios-protocol-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-timer-arch-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-mp-services-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/pe-resource-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/pinned-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/perm-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/task-review-b10-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/reaper-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/task-review-misc-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/futex-wake-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/syscall-restart-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/poll-compat-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-domain-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-arena-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-execution-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-cpu0-lend-selftest.c.o
ifeq ($(ARCH),arm64)
target-kernel-tests-task += $(O)/kernel/tests/task/efi-sdboot-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/seccomp-binding-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/arm64-secondary-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/arm64-register-hardening-test.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/arm64-mitigation-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/execmem-selftest.c.o \
	$(O)/kernel/tests/task/execmem-selftest.S.o
target-kernel-tests-task += $(O)/kernel/tests/task/arm64-backtrace-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/arm64-stack-overflow-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/arm64-user-fault-report-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-el1-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-vm-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-vm-ram-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-service-bridge-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-nv-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-el1-translation-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-el1-large-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-identity-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-device-window-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-cpu-arch-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-cache-selftest.c.o
endif
target-kernel-tests-task += $(O)/kernel/tests/task/efi-provider-abi-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/firmware-tables-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/uefi-fdt-loader-test.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/smbios-dt-selftest.c.o

$(O)/kernel/tests/task/smbios-external.dtb: kernel/tests/task/smbios-external.dts
	@mkdir -p $(@D)
	@dtc -Wno-unit_address_vs_reg -I dts -O dtb -o $@ $<
target-kernel-tests-task += $(O)/kernel/tests/task/acpi-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/acpi-interpreter-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/acpi-dt-roundtrip-selftest.c.o
target-flags-kernel-tests-task-acpi-dt-roundtrip-selftest.c.o += \
	$(acpica-common-flags) \
	-Wno-unused-parameter \
	-Wno-unused-function \
	-Wno-unused-but-set-variable
target-kernel-tests-task += $(O)/kernel/tests/task/acpi-arm-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/acpi-published-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/acpi-table-walk.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-configuration-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-monotonic-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/mm-inventory-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/mm-pfn-span-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/physical-map-reserve-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/device-cache-attr-selftest.c.o
target-flags-kernel-tests-task-device-cache-attr-selftest.c.o += \
	$(acpica-common-flags) \
	-Wno-unused-parameter \
	-Wno-unused-function \
	-Wno-unused-but-set-variable
target-kernel-tests-task += $(O)/kernel/tests/task/efi-memory-map-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-map-capture-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-map-loader-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-path-protocol-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-management-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-variable-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-event-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-watchdog-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-notification-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-rtc-selftest.c.o
ifeq ($(ARCH),arm64)
target-kernel-tests-task += $(O)/kernel/tests/task/arm64-upper-map-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/arm64-pan-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/arm64-pan-selftest.S.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-arm64-cpu-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-arm64-cpu-features.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-native-alias-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-arm64-exceptions-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-arm64-pmu-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-retained-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-retained-binding-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-address-metadata-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-conventional-selftest.c.o
endif
target-kernel-tests-task += $(O)/kernel/tests/task/efi-callback-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-protocol-open-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-service-binding-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-hash2-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-wifi-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-memory-attribute-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-protocol-capacity-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-image-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-controller-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-controller-concurrent-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-dispatcher-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-discovery-fixture.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-discovery-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-discovery-lifecycle-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-console-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-console-binding-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-console-redirect-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-serial-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-rng-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-net-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-net-regression.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-net-ip6-config.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-input-selftest.c.o
target-kernel-tests-task += $(target-kernel-tests-task-efi-input-selftest)
target-kernel-tests-task += $(O)/kernel/tests/task/efi-display-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-edid-consumer-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-load-source-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-fv2-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-extraction-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-dxe-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-hii-resource-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-hii-database-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-hii-string-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-hii-string-packages.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-hii-image-packages.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-hii-image-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-image-ex-selftest.c.o
# the image files the two selftests above decode, shared with the EFI probes
target-kernel-tests-task += $(O)/utils/efi-fixtures/image-codec-data.S.o
target-kernel-tests-task += $(O)/utils/efi-fixtures/image-ex-data.S.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-hii-font-packages.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-font-render-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-font-ex-basis-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-font-ex-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-unicode-collation-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-config-routing-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-configaccess-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-hii-popup-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-ifr-storage-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-filesystem-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-block-fixture.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-block-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-block-async-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-block-batch-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-block-filesystem-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/efi-eltorito-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/role-ptrace-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/role-exec-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/devtmpfs-worker-selftest.c.o
target-kernel-tests-task += $(O)/kernel/tests/task/devtmpfs-snapshot-selftest.c.o
