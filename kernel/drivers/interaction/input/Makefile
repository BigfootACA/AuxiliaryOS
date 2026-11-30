include $(TOPDIR)/kernel/drivers/interaction/input/core/Makefile
include $(TOPDIR)/kernel/drivers/interaction/input/hid/Makefile
include $(if $(CONFIG_TOUCHSCREEN_I2C),$(TOPDIR)/kernel/drivers/interaction/input/touchscreen/Makefile)
include $(TOPDIR)/kernel/drivers/interaction/input/touchpad/Makefile
include $(TOPDIR)/kernel/drivers/interaction/input/tablet/Makefile
include $(TOPDIR)/kernel/drivers/interaction/input/keyboard/Makefile
include $(if $(CONFIG_INPUT_BUTTONS),$(TOPDIR)/kernel/drivers/interaction/input/button/Makefile)
include $(if $(CONFIG_INPUT_IR),$(TOPDIR)/kernel/drivers/interaction/input/remote-control/Makefile)
include $(TOPDIR)/kernel/drivers/interaction/input/virtio-input/Makefile
ifneq ($(filter x86_64 riscv64 riscv32,$(ARCH)),)
target-flags-kernel-drivers-interaction-input-hid-input.c.o += $(call stack-limit,8192)
target-flags-kernel-drivers-interaction-input-keyboard-usb-hid-keyboard.c.o += $(call stack-limit,8192)
target-flags-kernel-drivers-interaction-input-tablet-usb-wacom-penpartner.c.o += $(call stack-limit,8192)
target-flags-kernel-drivers-interaction-input-touchpad-usb-hid-pointer.c.o += $(call stack-limit,8192)
endif
target-kernel-drivers-interaction-input += $(target-kernel-drivers-interaction-input-core)
target-kernel-drivers-interaction-input += $(target-kernel-drivers-interaction-input-hid)
target-kernel-drivers-interaction-input += $(target-kernel-drivers-interaction-input-touchscreen)
target-kernel-drivers-interaction-input += $(if $(CONFIG_INPUT_TOUCHPAD),$(target-kernel-drivers-interaction-input-touchpad))
target-kernel-drivers-interaction-input += $(if $(CONFIG_INPUT_TABLET),$(target-kernel-drivers-interaction-input-tablet))
target-kernel-drivers-interaction-input += $(target-kernel-drivers-interaction-input-keyboard)
target-kernel-drivers-interaction-input += $(target-kernel-drivers-interaction-input-button)
target-kernel-drivers-interaction-input += $(if $(CONFIG_INPUT_IR),$(target-kernel-drivers-interaction-input-remote-control))
target-kernel-drivers-interaction-input += $(if $(CONFIG_VIRTIO_INPUT),$(target-kernel-drivers-interaction-input-virtio-input))
obj-y :=
obj-y += ipcbus.c.o
obj-y += qcom-hbtp.c.o
obj-y += mcu-gamepad-proto.c.o
obj-y += mcu-gamepad.c.o
obj-$(CONFIG_INPUT_QCOM_HAPTICS) += qcom-spmi-haptics.c.o
obj-$(CONFIG_INPUT_QCOM_HAPTICS) += qcom-hv-haptics.c.o
target-kernel-drivers-interaction-input += $(addprefix $(O)/kernel/drivers/interaction/input/,$(obj-y))
$(O)/kernel/drivers/interaction/input/builtin.a: $(target-kernel-drivers-interaction-input)
target-kernel-drivers-interaction += $(O)/kernel/drivers/interaction/input/builtin.a
