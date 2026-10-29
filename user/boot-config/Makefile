target-user-boot-config-core += $(O)/user/boot-config/ui.c.o

target-flags-user-boot-config += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/hivex/include \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src \
	-I$(TOPDIR)/user/libbcdedit

target-user-boot-config += $(O)/user/boot-config/main.c.o
target-user-boot-config += $(target-user-boot-config-core)
target-user-boot-config += $(O)/user/libgui.so
target-user-boot-config += $(O)/user/liblvgl.so
target-user-boot-config += $(O)/user/libbcdedit.so
target-user-boot-config += $(O)/user/libhivex.so

$(O)/user/boot-config.elf: $(target-user-boot-config)
target-user += $(O)/user/boot-config.stripped.elf

target-user-boot-config-selftest += $(O)/user/boot-config/tests/selftest.c.o
target-user-boot-config-selftest += $(O)/user/gui/tests/window-fake.c.o
target-user-boot-config-selftest += $(O)/user/gui/tests/hive-fixture.c.o
target-user-boot-config-selftest += $(target-user-boot-config-core)
target-user-boot-config-selftest += $(O)/user/libgui.so
target-user-boot-config-selftest += $(O)/user/liblvgl.so
target-user-boot-config-selftest += $(O)/user/libbcdedit.so
target-user-boot-config-selftest += $(O)/user/libhivex.so
target-flags-user-boot-config-tests-selftest.c.o += \
	-I$(TOPDIR)/libs/hivex/include \
	-I$(TOPDIR)/user/libbcdedit
target-flags-user-gui-tests-hive-fixture.c.o += -I$(TOPDIR)/libs/hivex/include

$(O)/user/boot-config-selftest.elf: $(target-user-boot-config-selftest)
target-user += $(O)/user/boot-config-selftest.stripped.elf

boot-config-selftest: $(O)/user/boot-config-selftest.elf
.PHONY: boot-config-selftest
