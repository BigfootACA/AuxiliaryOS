include $(TOPDIR)/kernel/drivers/remoteproc/rpmsg/qcom-glink-native/Makefile
include $(TOPDIR)/kernel/drivers/remoteproc/rpmsg/qcom-smd/Makefile
target-kernel-drivers-remoteproc-rpmsg += $(O)/kernel/drivers/remoteproc/rpmsg/core.c.o
target-kernel-drivers-remoteproc-rpmsg += $(O)/kernel/drivers/remoteproc/rpmsg/qcom-glink-smem.c.o
target-kernel-drivers-remoteproc-rpmsg += $(O)/kernel/drivers/remoteproc/rpmsg/qcom-glink-rpm.c.o
target-kernel-drivers-remoteproc-rpmsg += $(O)/kernel/drivers/remoteproc/rpmsg/qcom-qrtr.c.o
target-kernel-drivers-remoteproc-rpmsg += $(O)/kernel/drivers/remoteproc/rpmsg/qcom-glink-ssr.c.o
target-kernel-drivers-remoteproc-rpmsg += $(O)/kernel/drivers/remoteproc/rpmsg/qcom-glink-native/builtin.a
target-kernel-drivers-remoteproc-rpmsg += $(O)/kernel/drivers/remoteproc/rpmsg/qcom-smd/builtin.a
$(O)/kernel/drivers/remoteproc/rpmsg/builtin.a: $(target-kernel-drivers-remoteproc-rpmsg)
target-kernel-drivers-remoteproc += $(O)/kernel/drivers/remoteproc/rpmsg/builtin.a
