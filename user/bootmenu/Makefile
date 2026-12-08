# What the menu needs to hold bootmgrd's entries; the scan and the boot are bootmgrd's.
target-user-bootmenu-list += $(O)/user/bootmenu/entry.c.o
target-user-bootmenu-list += $(O)/user/bootmenu/wire.c.o

target-user-bootmenu-core += $(target-user-bootmenu-list)
target-user-bootmenu-core += $(O)/user/bootmenu/boot-item.c.o
target-user-bootmenu-core += $(O)/user/bootmenu/boot-item-codec.c.o
target-user-bootmenu-core += $(O)/user/bootmenu/boot-item-form.c.o
target-user-bootmenu-core += $(O)/user/bootmenu/extra-data.c.o
target-user-bootmenu-core += $(O)/user/bootmenu/volume.c.o
target-user-bootmenu-core += $(O)/user/bootmenu/scan.c.o
target-user-bootmenu-core += $(O)/user/bootmenu/backend-bls.c.o
target-user-bootmenu-core += $(O)/user/bootmenu/backend-uefi.c.o

target-flags-user-bootmenu += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src

target-user-bootmenu += $(O)/user/bootmenu/main.c.o
target-user-bootmenu += $(O)/user/bootmenu/ui.c.o
target-user-bootmenu += $(O)/user/bootmenu/item-manager.c.o
target-user-bootmenu += $(target-user-bootmenu-list)
target-user-bootmenu += $(O)/user/bootmenu/boot-item.c.o
target-user-bootmenu += $(O)/user/bootmenu/boot-item-codec.c.o
target-user-bootmenu += $(O)/user/bootmenu/boot-item-form.c.o
target-user-bootmenu += $(O)/user/bootmenu/boot-item-list.c.o
target-user-bootmenu += $(O)/user/bootmenu/boot-item-store.c.o
target-user-bootmenu += $(O)/user/bootmenu/extra-data.c.o
target-user-bootmenu += $(O)/user/libconf.so
target-user-bootmenu += $(O)/user/libgui.so
target-user-bootmenu += $(O)/user/liblvgl.so

$(O)/user/bootmenu.elf: $(target-user-bootmenu)
target-user += $(O)/user/bootmenu.stripped.elf

target-user-bootmenu-selftest += $(O)/user/bootmenu/tests/selftest.c.o
target-user-bootmenu-selftest += $(target-user-bootmenu-core)
target-user-bootmenu-selftest += $(O)/user/bootmenu/tests/ui-selftest.c.o
target-user-bootmenu-selftest += $(O)/user/bootmenu/item-manager.c.o
target-user-bootmenu-selftest += $(O)/user/bootmenu/boot-item-list.c.o
target-user-bootmenu-selftest += $(O)/user/bootmenu/boot-item-store.c.o
target-user-bootmenu-selftest += $(O)/user/libconf.so $(O)/user/libgui.so $(O)/user/liblvgl.so
target-user-bootmenu-selftest += $(O)/user/gui/tests/window-fake.c.o
target-flags-user-bootmenu-tests-ui-selftest.c.o += \
	$(target-flags-user-bootmenu) -I$(TOPDIR)/user/gui/tests

$(O)/user/bootmenu-selftest.elf: $(target-user-bootmenu-selftest)

bootmenu-selftest: $(O)/user/bootmenu-selftest.elf
.PHONY: bootmenu-selftest
