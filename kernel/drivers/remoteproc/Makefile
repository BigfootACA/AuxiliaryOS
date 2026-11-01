target-kernel-drivers-remoteproc += $(O)/kernel/drivers/remoteproc/core.c.o
target-kernel-drivers-remoteproc += $(O)/kernel/drivers/remoteproc/coredump.c.o
ifeq ($(CONFIG_QCOM_SOC),y)
target-kernel-drivers-remoteproc += $(O)/kernel/drivers/remoteproc/qcom-glink.c.o
target-kernel-drivers-remoteproc += $(O)/kernel/drivers/remoteproc/qcom-smd.c.o
target-kernel-drivers-remoteproc += $(O)/kernel/drivers/remoteproc/qcom-ssr.c.o
target-kernel-drivers-remoteproc += $(O)/kernel/drivers/remoteproc/qcom-minidump.c.o
target-kernel-drivers-remoteproc += $(O)/kernel/drivers/remoteproc/qcom-q6v5.c.o
include $(TOPDIR)/kernel/drivers/remoteproc/qcom-q6v5-pas/Makefile
target-kernel-drivers-remoteproc += $(O)/kernel/drivers/remoteproc/qcom-q6v5-pas/builtin.a
include $(TOPDIR)/kernel/drivers/remoteproc/qcom-q6v5-mss/Makefile
target-kernel-drivers-remoteproc += $(O)/kernel/drivers/remoteproc/qcom-q6v5-mss/builtin.a
include $(TOPDIR)/kernel/drivers/remoteproc/rpmsg/Makefile
endif
$(O)/kernel/drivers/remoteproc/builtin.a: $(target-kernel-drivers-remoteproc)
target-kernel-drivers += $(O)/kernel/drivers/remoteproc/builtin.a
