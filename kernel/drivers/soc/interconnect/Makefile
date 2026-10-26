include $(if $(CONFIG_INTERCONNECT_QCOM),$(TOPDIR)/kernel/drivers/soc/interconnect/qcom/Makefile)
target-kernel-drivers-soc-interconnect += $(O)/kernel/drivers/soc/interconnect/core.c.o
$(O)/kernel/drivers/soc/interconnect/builtin.a: $(target-kernel-drivers-soc-interconnect)
target-kernel-drivers-soc += $(O)/kernel/drivers/soc/interconnect/builtin.a
