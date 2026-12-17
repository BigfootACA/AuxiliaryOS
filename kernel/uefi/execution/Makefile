include $(TOPDIR)/kernel/uefi/execution/arm64/Makefile
target-kernel-uefi-execution += $(target-kernel-uefi-execution-arm64)
target-kernel-uefi-execution += $(O)/kernel/uefi/execution/image.c.o
target-kernel-uefi-execution += $(O)/kernel/uefi/execution/te.c.o
target-kernel-uefi-execution += $(O)/kernel/uefi/execution/image-loader.c.o
target-kernel-uefi-execution += $(O)/kernel/uefi/execution/hii-resource.c.o
target-kernel-uefi-execution += $(O)/kernel/uefi/execution/image-lifecycle.c.o
target-kernel-uefi-execution += $(O)/kernel/uefi/execution/image-connections.c.o
target-kernel-uefi-execution += $(O)/kernel/uefi/execution/image-source.c.o
include $(TOPDIR)/kernel/uefi/execution/load-source/Makefile
target-kernel-uefi-execution += $(target-kernel-uefi-execution-load-source)
target-kernel-uefi-execution += $(O)/kernel/uefi/execution/service-image.c.o
target-kernel-uefi-execution += $(O)/kernel/uefi/execution/guest-call.c.o
target-kernel-uefi-execution += $(O)/kernel/uefi/execution/driver-call.c.o
target-kernel-uefi-execution += $(O)/kernel/uefi/execution/controller-candidates.c.o
target-kernel-uefi-execution += $(O)/kernel/uefi/execution/controller-override.c.o
target-kernel-uefi-execution += $(O)/kernel/uefi/execution/controller-chain.c.o
target-kernel-uefi-execution += $(O)/kernel/uefi/execution/controller-connect.c.o
target-kernel-uefi-execution += $(O)/kernel/uefi/execution/controller-disconnect.c.o
target-kernel-uefi-execution += $(O)/kernel/uefi/execution/service-controller.c.o
target-kernel-uefi-execution += $(O)/kernel/uefi/execution/lifecycle.c.o
target-kernel-uefi-execution += $(O)/kernel/uefi/execution/virtual.c.o
target-kernel-uefi-execution += $(O)/kernel/uefi/execution/dispatcher.c.o
target-kernel-uefi-execution += $(O)/kernel/uefi/execution/tables.c.o
target-kernel-uefi-execution += $(O)/kernel/uefi/execution/service.c.o
target-kernel-uefi-execution += $(O)/kernel/uefi/execution/service-delay.c.o
target-kernel-uefi-execution += $(O)/kernel/uefi/execution/service-trace.c.o
target-kernel-uefi-execution += $(O)/kernel/uefi/execution/service-memory.c.o
target-kernel-uefi-execution += $(O)/kernel/uefi/execution/service-memory-map.c.o
ifeq ($(ARCH),arm64)
target-kernel-uefi-execution += $(O)/kernel/uefi/execution/retained-binding.c.o
target-kernel-uefi-execution += $(O)/kernel/uefi/execution/retained-activation.c.o
target-kernel-uefi-execution += $(O)/kernel/uefi/execution/boot-exit.c.o
target-kernel-uefi-execution += $(O)/kernel/uefi/execution/boot-exit-backend.c.o
target-kernel-uefi-execution += $(O)/kernel/uefi/execution/handoff-results.c.o
target-kernel-uefi-execution += $(O)/kernel/uefi/execution/vm-platform.c.o
target-kernel-uefi-execution += $(O)/kernel/uefi/execution/vm-acpi.c.o
target-kernel-uefi-execution += $(O)/kernel/uefi/execution/vm-handoff.c.o
endif
target-kernel-uefi-execution += $(O)/kernel/uefi/execution/service-console.c.o
target-kernel-uefi-execution += $(O)/kernel/uefi/execution/configuration.c.o
target-kernel-uefi-execution += $(O)/kernel/uefi/execution/control.c.o
target-kernel-uefi-execution += $(O)/kernel/uefi/execution/loadfile2-source.c.o
target-kernel-uefi-execution += $(O)/kernel/uefi/execution/path.c.o
target-kernel-uefi-execution += $(O)/kernel/uefi/execution/service-protocol.c.o
target-kernel-uefi-execution += $(O)/kernel/uefi/execution/service-protocol-open.c.o
target-kernel-uefi-execution += $(O)/kernel/uefi/execution/service-protocol-multiple.c.o
target-kernel-uefi-execution += $(O)/kernel/uefi/execution/service-protocol-mutation.c.o
target-kernel-uefi-execution += $(O)/kernel/uefi/execution/service-protocol-path.c.o
target-kernel-uefi-execution += $(O)/kernel/uefi/execution/service-runtime.c.o
target-kernel-uefi-execution += $(O)/kernel/uefi/execution/service-time.c.o
target-kernel-uefi-execution += $(O)/kernel/uefi/execution/service-event.c.o
target-kernel-uefi-execution += $(O)/kernel/uefi/execution/service-watchdog.c.o
target-kernel-uefi-execution += $(O)/kernel/uefi/execution/callback.c.o
ifeq ($(ARCH),arm64)
target-kernel-uefi-execution += $(O)/kernel/uefi/execution/system-register.c.o
endif
$(O)/kernel/uefi/execution/builtin.a: $(target-kernel-uefi-execution)
target-kernel-uefi += $(O)/kernel/uefi/execution/builtin.a
