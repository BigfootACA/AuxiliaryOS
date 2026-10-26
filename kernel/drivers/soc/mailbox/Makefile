target-kernel-drivers-soc-mailbox += $(O)/kernel/drivers/soc/mailbox/core.c.o
obj-y :=
obj-$(CONFIG_MAILBOX_SUN6I) += sun6i-mailbox.c.o
obj-$(CONFIG_MAILBOX_BCM2835) += bcm2835-mailbox.c.o
obj-$(CONFIG_MAILBOX_QCOM) += qcom-ipcc.c.o qcom-apcs-ipc.c.o qcom-cpucp.c.o
target-kernel-drivers-soc-mailbox += $(addprefix $(O)/kernel/drivers/soc/mailbox/,$(obj-y))
$(O)/kernel/drivers/soc/mailbox/builtin.a: $(target-kernel-drivers-soc-mailbox)
target-kernel-drivers-soc += $(O)/kernel/drivers/soc/mailbox/builtin.a
