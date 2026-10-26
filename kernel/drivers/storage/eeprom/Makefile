target-kernel-drivers-storage-eeprom += $(O)/kernel/drivers/storage/eeprom/core.c.o
ifeq ($(CONFIG_EEPROM),y)
target-kernel-drivers-storage-eeprom += $(O)/kernel/drivers/storage/eeprom/at24.c.o
target-kernel-drivers-storage-eeprom += $(O)/kernel/drivers/storage/eeprom/fm19511.c.o
target-kernel-drivers-storage-eeprom += $(O)/kernel/drivers/storage/eeprom/sunxi-sid.c.o
target-kernel-drivers-storage-eeprom += $(O)/kernel/drivers/storage/eeprom/rockchip-otp.c.o
target-kernel-drivers-storage-eeprom += $(O)/kernel/drivers/storage/eeprom/rockchip-efuse.c.o
target-kernel-drivers-storage-eeprom += $(O)/kernel/drivers/storage/eeprom/qcom-qfprom.c.o
target-kernel-drivers-storage-eeprom += $(O)/kernel/drivers/storage/eeprom/qcom-spmi-sdam.c.o
endif
$(O)/kernel/drivers/storage/eeprom/builtin.a: $(target-kernel-drivers-storage-eeprom)
target-kernel-drivers-storage += $(O)/kernel/drivers/storage/eeprom/builtin.a
