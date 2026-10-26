target-kernel-drivers-soc-spmi += $(O)/kernel/drivers/soc/spmi/spmi.c.o
include $(if $(CONFIG_SPMI_QCOM),$(TOPDIR)/kernel/drivers/soc/spmi/qcom-spmi-pmic-arb/Makefile)
obj-y :=
obj-$(CONFIG_SPMI_QCOM) += qcom-spmi-pmic-arb/builtin.a qcom-spmi-pmic.c.o
target-kernel-drivers-soc-spmi += $(addprefix $(O)/kernel/drivers/soc/spmi/,$(obj-y))
$(O)/kernel/drivers/soc/spmi/builtin.a: $(target-kernel-drivers-soc-spmi)
target-kernel-drivers-soc += $(O)/kernel/drivers/soc/spmi/builtin.a
