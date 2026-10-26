target-kernel-drivers-ipack += $(O)/kernel/drivers/ipack/core.c.o
obj-y :=
obj-$(CONFIG_IPACK_TPCI200) += tpci200.c.o ipoctal.c.o
target-kernel-drivers-ipack += $(addprefix $(O)/kernel/drivers/ipack/,$(obj-y))
$(O)/kernel/drivers/ipack/builtin.a: $(target-kernel-drivers-ipack)
target-kernel-drivers += $(O)/kernel/drivers/ipack/builtin.a
