target-kernel-drivers-crypt-rng += $(O)/kernel/drivers/crypt/rng/core.c.o
obj-y :=
obj-$(CONFIG_RNG_ROCKCHIP) += rockchip-rng.c.o
obj-$(CONFIG_RNG_QCOM) += qcom-rng.c.o
target-kernel-drivers-crypt-rng += $(addprefix $(O)/kernel/drivers/crypt/rng/,$(obj-y))
target-kernel-drivers-crypt-rng += $(O)/kernel/drivers/crypt/rng/virtio-rng.c.o
$(O)/kernel/drivers/crypt/rng/builtin.a: $(target-kernel-drivers-crypt-rng)
target-kernel-drivers-crypt += $(O)/kernel/drivers/crypt/rng/builtin.a
