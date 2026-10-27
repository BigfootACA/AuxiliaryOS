xml-demo-assets := $(O)/user/xml-demo/assets.S.o
xml-demo-core := $(O)/user/xml-demo/demo.c.o $(xml-demo-assets)

target-flags-user-xml-demo += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src

$(xml-demo-assets): $(TOPDIR)/user/xml-demo/demo.xml \
	$(TOPDIR)/user/xml-demo/demo.css $(TOPDIR)/user/xml-demo/demo.js

target-user-xml-demo += $(O)/user/xml-demo/main.c.o $(xml-demo-core)
target-user-xml-demo += $(O)/user/libguiscript.so $(O)/user/libscript.so
target-user-xml-demo += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/xml-demo.elf: $(target-user-xml-demo)
target-user += $(O)/user/xml-demo.stripped.elf

target-user-xml-demo-selftest += $(O)/user/xml-demo/tests/selftest.c.o
target-user-xml-demo-selftest += $(xml-demo-core)
target-user-xml-demo-selftest += $(O)/user/libguiscript.so $(O)/user/libscript.so
target-user-xml-demo-selftest += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/xml-demo-selftest.elf: $(target-user-xml-demo-selftest)

xml-demo-selftest: $(O)/user/xml-demo-selftest.elf
.PHONY: xml-demo-selftest
