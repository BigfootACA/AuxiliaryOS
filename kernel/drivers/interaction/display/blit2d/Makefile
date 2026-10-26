obj-y :=
obj-$(CONFIG_BLIT_RGA) += rga-hw.c.o rga-device.c.o rga-engine.c.o
obj-$(CONFIG_BLIT_QCOM_ROT) += qcom-rot-hw.c.o qcom-rot-device.c.o qcom-rot-engine.c.o
target-kernel-drivers-interaction-display-blit2d += $(addprefix $(O)/kernel/drivers/interaction/display/blit2d/,$(obj-y))

$(O)/kernel/drivers/interaction/display/blit2d/builtin.a: \
	$(target-kernel-drivers-interaction-display-blit2d)
