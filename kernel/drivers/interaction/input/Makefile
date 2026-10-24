include $(TOPDIR)/kernel/drivers/interaction/input/core/Makefile
include $(TOPDIR)/kernel/drivers/interaction/input/hid/Makefile
include $(TOPDIR)/kernel/drivers/interaction/input/touchscreen/Makefile
include $(TOPDIR)/kernel/drivers/interaction/input/touchpad/Makefile
include $(TOPDIR)/kernel/drivers/interaction/input/tablet/Makefile
include $(TOPDIR)/kernel/drivers/interaction/input/keyboard/Makefile
include $(TOPDIR)/kernel/drivers/interaction/input/button/Makefile
include $(TOPDIR)/kernel/drivers/interaction/input/remote-control/Makefile
include $(TOPDIR)/kernel/drivers/interaction/input/virtio-input/Makefile
target-kernel-drivers-interaction-input += $(target-kernel-drivers-interaction-input-core)
target-kernel-drivers-interaction-input += $(target-kernel-drivers-interaction-input-hid)
target-kernel-drivers-interaction-input += $(target-kernel-drivers-interaction-input-touchscreen)
target-kernel-drivers-interaction-input += $(target-kernel-drivers-interaction-input-touchpad)
target-kernel-drivers-interaction-input += $(target-kernel-drivers-interaction-input-tablet)
target-kernel-drivers-interaction-input += $(target-kernel-drivers-interaction-input-keyboard)
target-kernel-drivers-interaction-input += $(target-kernel-drivers-interaction-input-button)
target-kernel-drivers-interaction-input += $(target-kernel-drivers-interaction-input-remote-control)
target-kernel-drivers-interaction-input += $(target-kernel-drivers-interaction-input-virtio-input)
target-kernel-drivers-interaction-input += $(O)/kernel/drivers/interaction/input/qcom-spmi-haptics.c.o
$(O)/kernel/drivers/interaction/input/builtin.a: $(target-kernel-drivers-interaction-input)
target-kernel-drivers-interaction += $(O)/kernel/drivers/interaction/input/builtin.a
