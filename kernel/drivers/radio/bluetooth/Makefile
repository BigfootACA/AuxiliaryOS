obj-y :=
obj-$(CONFIG_SPMI_QCOM) += qcom-wcn-acpi.c.o
target-kernel-drivers-radio-bluetooth += $(addprefix $(O)/kernel/drivers/radio/bluetooth/,$(obj-y))
target-kernel-drivers-radio-bluetooth += $(O)/kernel/drivers/radio/bluetooth/firmware.c.o
target-kernel-drivers-radio-bluetooth += $(O)/kernel/drivers/radio/bluetooth/hci_h4.c.o
target-kernel-drivers-radio-bluetooth += $(O)/kernel/drivers/radio/bluetooth/hci_vhci.c.o
target-kernel-drivers-radio-bluetooth += $(O)/kernel/drivers/radio/bluetooth/btqca.c.o
target-kernel-drivers-radio-bluetooth += $(O)/kernel/drivers/radio/bluetooth/hci_qca.c.o
target-kernel-drivers-radio-bluetooth += $(O)/kernel/drivers/radio/bluetooth/btusb.c.o
$(O)/kernel/drivers/radio/bluetooth/builtin.a: $(target-kernel-drivers-radio-bluetooth)
target-kernel-drivers-radio += $(O)/kernel/drivers/radio/bluetooth/builtin.a
