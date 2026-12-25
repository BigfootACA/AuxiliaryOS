# SPDX-License-Identifier: LGPL-3.0-or-later
#
# System applications packaged as XML + JS + CSS (+ optional native .so)
# archives. The C applications are the default; XML_APPS=1 installs the archives
# into /kifs/share/auxiliaryos/packages/ in place of their desktop entries,
# verified via /kifs/share/auxiliaryos/security/system-packages.

XML_APPS ?= 0
system-apps := calculator calendar clipboard \
	log-viewer text-editor system-monitor file-manager image-viewer \
	acpi emulated-input mount-manager confmgr busmgr settings \
	abootimg boot-config registry-editor pointer-test \
	boot-linux uefi-dxe-load bootmenu terminal
system-apps-installed := $(if $(filter 1,$(XML_APPS)),$(system-apps))

# Native extension shared libraries for migrated system apps.
# Each libaux-<name>.so links against libscript.so, libgui.so, liblvgl.so, libc.so
# and any domain-specific C model objects.

target-user-libaux-clipboard += $(O)/apps/clipboard/native.c.o
target-user-libaux-clipboard += $(O)/user/clipboard/model.c.o
target-user-libaux-clipboard += $(O)/user/clipboard/store.c.o
target-user-libaux-clipboard += $(O)/user/libscript.so $(O)/user/libgui.so
target-user-libaux-clipboard += $(O)/user/liblvgl.so $(O)/user/libconf.so
target-user-libaux-clipboard += $(O)/user/libc.so
target-flags-apps-clipboard += -I$(TOPDIR)/include -I$(TOPDIR)/include/stdc \
	-I$(TOPDIR)/libs/lvgl -I$(TOPDIR)/libs/lvgl/src -I$(TOPDIR)/user \
	-I$(TOPDIR)/user/clipboard -DLV_CONF_INCLUDE_SIMPLE -DLV_LVGL_H_INCLUDE_SIMPLE \
	-DUSER -fPIC -Wall -Werror -fno-lto $(stack-warning-only)
$(O)/user/libaux-clipboard.so: $(target-user-libaux-clipboard)
target-user += $(O)/user/libaux-clipboard.stripped.so

system-app-native-clipboard := $(O)/user/libaux-clipboard.stripped.so

target-user-libaux-calculator += $(O)/apps/calculator/native.c.o
target-user-libaux-calculator += $(O)/user/calculator/keyboard.c.o
target-user-libaux-calculator += $(O)/user/libscript.so $(O)/user/libgui.so
target-user-libaux-calculator += $(O)/user/liblvgl.so $(O)/user/libc.so
target-flags-apps-calculator += -I$(TOPDIR)/include -I$(TOPDIR)/include/stdc \
	-I$(TOPDIR)/libs/lvgl -I$(TOPDIR)/libs/lvgl/src -I$(TOPDIR)/user \
	-I$(TOPDIR)/user/calculator -DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE -DUSER -fPIC -Wall -Werror $(stack-warning-only)
$(O)/user/libaux-calculator.so: $(target-user-libaux-calculator)
target-user += $(O)/user/libaux-calculator.stripped.so
system-app-native-calculator := $(O)/user/libaux-calculator.stripped.so

target-user-libaux-calendar += $(O)/apps/calendar/native.c.o
target-user-libaux-calendar += $(O)/user/calendar/model.c.o
target-user-libaux-calendar += $(O)/user/libscript.so $(O)/user/libgui.so
target-user-libaux-calendar += $(O)/user/liblvgl.so $(O)/user/libc.so
target-flags-apps-calendar += -I$(TOPDIR)/include -I$(TOPDIR)/include/stdc \
	-I$(TOPDIR)/libs/lvgl -I$(TOPDIR)/libs/lvgl/src -I$(TOPDIR)/user \
	-I$(TOPDIR)/user/calendar -DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE -DUSER -fPIC -Wall -Werror $(stack-warning-only)
$(O)/user/libaux-calendar.so: $(target-user-libaux-calendar)
target-user += $(O)/user/libaux-calendar.stripped.so
system-app-native-calendar := $(O)/user/libaux-calendar.stripped.so

target-user-libaux-text-editor += $(O)/user/text-editor/model.c.o \
	$(O)/user/text-editor/history.c.o $(O)/user/text-editor/document.c.o \
	$(O)/user/text-editor/prompt.c.o $(O)/user/text-editor/search.c.o \
	$(O)/user/text-editor/posix-backend.c.o $(O)/user/text-editor/atomic-save.c.o \
	$(O)/user/text-editor/application.c.o $(O)/user/text-editor/labels.c.o \
	$(O)/user/text-editor/surface.c.o
target-flags-apps-text-editor += -I$(TOPDIR)/include -I$(TOPDIR)/include/stdc \
	-I$(TOPDIR)/libs/lvgl -I$(TOPDIR)/libs/lvgl/src -I$(TOPDIR)/user \
	-I$(TOPDIR)/user/text-editor -DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE -DUSER -fPIC -Wall -Werror $(stack-warning-only)

# Common flags for app native shared libraries. Without -fno-lto the link would
# generate the code, with the limits of the link and not these.
apps-native-flags := -I$(TOPDIR)/include -I$(TOPDIR)/include/stdc \
	-I$(TOPDIR)/libs/lvgl -I$(TOPDIR)/libs/lvgl/src -I$(TOPDIR)/user \
	-DLV_CONF_INCLUDE_SIMPLE -DLV_LVGL_H_INCLUDE_SIMPLE \
	-DUSER -fPIC -fno-lto $(stack-warning-only)

define system-app-native-rule
target-user-libaux-$(1) += $(O)/apps/$(1)/native.c.o $(2) \
	$(O)/user/libscript.so $(O)/user/libgui.so $(O)/user/liblvgl.so $(O)/user/libc.so
target-flags-apps-$(1) += $$(apps-native-flags) $(3)
$(O)/user/libaux-$(1).so: $$(target-user-libaux-$(1))
target-user += $(O)/user/libaux-$(1).stripped.so
system-app-native-$(1) := $(O)/user/libaux-$(1).stripped.so
endef

target-user-libaux-log-viewer += \
	$(O)/user/log-viewer/model.c.o $(O)/user/log-viewer/page.c.o \
	$(O)/user/log-viewer/settings.c.o \
	$(O)/user/log-viewer/options.c.o \
	$(O)/user/log-viewer/ui.c.o \
	$(O)/user/libconf.so
target-flags-apps-log-viewer += -I$(TOPDIR)/user/log-viewer
$(eval $(call system-app-native-rule,log-viewer,,))
$(eval $(call system-app-native-rule,calculator,,))
$(eval $(call system-app-native-rule,calendar,,))
$(eval $(call system-app-native-rule,text-editor,,))
$(eval $(call system-app-native-rule,system-monitor,\
	$(O)/user/system-monitor/model.c.o \
	$(O)/user/system-monitor/storage.c.o \
	$(O)/user/system-monitor/backend-proc.c.o,\
	-I$(TOPDIR)/user/system-monitor))
target-flags-apps-image-viewer += -Wall -Werror
target-user-libaux-image-viewer += $(O)/user/image-viewer/image.c.o \
	$(O)/user/image-viewer/bmp.c.o $(O)/user/image-viewer/pnm.c.o \
	$(O)/user/image-viewer/png.c.o $(O)/user/image-viewer/jpeg.c.o \
	$(O)/user/image-viewer/model.c.o $(O)/user/image-viewer/posix-backend.c.o \
	$(O)/user/image-viewer/keyboard.c.o $(O)/user/image-viewer/canvas.c.o
target-flags-apps-image-viewer += -I$(TOPDIR)/user/image-viewer
$(eval $(call system-app-native-rule,file-manager,\
  $(O)/user/file-manager/path.c.o \
  $(O)/user/file-manager/model.c.o \
  $(O)/user/file-manager/controller.c.o \
  $(O)/user/file-manager/operations.c.o \
  $(O)/user/file-manager/prompt.c.o \
  $(O)/user/file-manager/chooser.c.o \
  $(O)/user/file-manager/posix-backend.c.o \
  $(O)/user/file-manager/posix-tree.c.o \
  $(O)/user/file-tree.c.o \
  $(O)/user/file-manager/surface.c.o \
  $(O)/user/file-manager/listing.c.o,\
  -I$(TOPDIR)/user/file-manager))
$(eval $(call system-app-native-rule,image-viewer,$(O)/user/libimage.so,))
$(eval $(call system-app-native-rule,acpi,\
	$(O)/user/acpi/table.c.o \
	$(O)/user/acpi/bus.c.o \
	$(O)/user/atomic-write.c.o,\
	-I$(TOPDIR)/user/acpi -I$(TOPDIR)/user))
$(eval $(call system-app-native-rule,emulated-input,\
	$(O)/user/emulated-input/model.c.o \
	$(O)/user/emulated-input/keyboard-client.c.o,\
	-I$(TOPDIR)/user/emulated-input))
$(eval $(call system-app-native-rule,mount-manager,\
  $(O)/user/mount-manager/model.c.o \
  $(O)/user/mount-manager/surface.c.o \
  $(O)/user/toolbox/mount_table.c.o,\
  -I$(TOPDIR)/user/mount-manager -I$(TOPDIR)/user/toolbox))
$(eval $(call system-app-native-rule,confmgr,$(O)/user/confmgr/model.c.o $(O)/user/atomic-write.c.o $(O)/user/libconf.so $(O)/user/libcjson.so,-I$(TOPDIR)/user/confmgr -I$(TOPDIR)/libs/cjson/upstream))
$(eval $(call system-app-native-rule,busmgr,$(O)/user/busmgr/model.c.o $(O)/user/busmgr/view.c.o $(O)/user/busctl/value.c.o $(O)/user/libcjson.so,-I$(TOPDIR)/user/busmgr -I$(TOPDIR)/user/busctl))
$(eval $(call system-app-native-rule,settings,$(O)/user/libconf.so \
	$(O)/user/libnotification.so \
	$(O)/user/settings/model.c.o \
	$(O)/user/settings/storage.c.o \
	$(O)/user/settings/backend-posix.c.o \
	$(O)/user/settings/preferences.c.o \
	$(O)/user/settings/backlight.c.o \
	$(O)/user/settings/datetime.c.o \
	$(O)/user/settings/services.c.o \
	$(O)/user/settings/vibration.c.o \
	$(O)/user/settings/bluetooth.c.o \
	$(O)/user/settings/usb-gadget.c.o \
	$(O)/user/settings/menu.c.o \
	$(O)/user/settings/live-information.c.o \
	$(O)/user/settings/errors.c.o \
	$(O)/user/settings/pin-keys.c.o,-I$(TOPDIR)/user/settings))
$(eval $(call system-app-native-rule,abootimg,$(O)/user/abootimg/image.c.o $(O)/user/atomic-write.c.o $(O)/libs/mbedtls/builtin.a,-I$(TOPDIR)/user/abootimg $(mbedtls-user-flags)))
$(eval $(call system-app-native-rule,boot-config,$(O)/user/boot-config/model.c.o $(O)/user/boot-config/store.c.o $(O)/user/libbcdedit.so $(O)/user/libhivex.so,-I$(TOPDIR)/user/boot-config -I$(TOPDIR)/user/libbcdedit -I$(TOPDIR)/libs/hivex/include))
$(eval $(call system-app-native-rule,registry-editor,$(target-user-regedit-core) $(O)/user/registry-editor/model.c.o $(O)/user/registry-editor/value.c.o $(O)/user/libhivex.so,-I$(TOPDIR)/user/regedit -I$(TOPDIR)/user/registry-editor -I$(TOPDIR)/libs/hivex/include))
target-flags-apps-boot-config += -Wall -Werror
target-flags-apps-registry-editor += -Wall -Werror
$(eval $(call system-app-native-rule,pointer-test,\
	$(O)/user/pointer-test/model.c.o \
	$(O)/user/pointer-test/ui.c.o,\
	-I$(TOPDIR)/user/pointer-test))
$(eval $(call system-app-native-rule,boot-linux,$(O)/user/boot-linux/config.c.o,-I$(TOPDIR)/user/boot-linux))
$(eval $(call system-app-native-rule,uefi-dxe-load,$(O)/user/uefi-dxe-load/dxe.c.o $(O)/user/efi/client.c.o,-I$(TOPDIR)/user/uefi-dxe-load))
target-user-libaux-terminal += \
	$(O)/user/terminal/application.c.o \
	$(O)/user/terminal/backend-posix.c.o \
	$(O)/user/terminal/clipboard.c.o \
	$(O)/user/terminal/keyboard.c.o \
	$(O)/user/terminal/pointer.c.o \
	$(O)/user/terminal/screen.c.o \
	$(O)/user/terminal/search.c.o \
	$(O)/user/terminal/selection.c.o \
	$(O)/user/terminal/serial.c.o \
	$(O)/user/terminal/accessibility.c.o \
	$(O)/user/terminal/options.c.o \
	$(O)/user/terminal/ui.c.o
target-flags-apps-terminal += -I$(TOPDIR)/user/terminal
target-user-libaux-terminal += $(O)/user/libconf.so
$(eval $(call system-app-native-rule,bootmenu,\
	$(O)/user/bootmenu/item-manager.c.o \
	$(O)/user/bootmenu/boot-item-list.c.o \
	$(O)/user/bootmenu/boot-item-store.c.o \
	$(O)/user/bootmenu/boot-item.c.o \
	$(O)/user/bootmenu/boot-item-codec.c.o \
	$(O)/user/bootmenu/boot-item-form.c.o \
	$(O)/user/bootmenu/extra-data.c.o \
	$(O)/user/bootmenu/entry.c.o \
	$(O)/user/bootmenu/wire.c.o \
	$(O)/user/libconf.so,-I$(TOPDIR)/user/bootmenu))
$(eval $(call system-app-native-rule,terminal,$(O)/user/libtsm.so,-I$(TOPDIR)/libs/libtsm/src/tsm -isystem$(TOPDIR)/libs/libtsm/src/shared -I$(TOPDIR)/libs/libtsm/external))

target-flags-apps-bootmenu += -Wall -Werror
target-flags-apps-boot-linux += -Wall -Werror
target-flags-apps-uefi-dxe-load += -Wall -Werror
target-flags-apps-abootimg += -Wall -Werror

system-app-icon-name-boot-config := bootmenu
system-app-icon-name-registry-editor := settings

# Pack rule: $(1) = app directory name (e.g. calculator)
define system-app-rule
system-app-srcs-$(1) := $$(shell find $(TOPDIR)/apps/$(1) -type f \
	! -name '*.c' ! -name '*.h' ! -path '$(TOPDIR)/apps/$(1)/tests/*' 2>/dev/null | sort)
system-app-tests-$(1) := $$(sort $$(wildcard $(TOPDIR)/apps/$(1)/tests/*))
system-app-icon-name-$(1) ?= $(1)
system-app-icon-$(1) := $(TOPDIR)/data/icons/$$(system-app-icon-name-$(1)).svg
# The C version, where there is one, says which groups and capabilities it takes.
system-app-desktop-$(1) := $$(wildcard $(TOPDIR)/user/$(1)/$(1).desktop)
system-app-extra-deps-$(1) := $$(system-app-native-$(1)) $$(system-app-desktop-$(1)) \
	$$(if $$(wildcard $$(system-app-icon-$(1))),$$(system-app-icon-$(1)))
system-app-extra-args-$(1) := \
	$$(addprefix --match-desktop ,$$(system-app-desktop-$(1))) \
	$$(if $$(system-app-native-$(1)),--add-file /lib/libaux-$(1).so=$$(system-app-native-$(1))) \
	$$(if $$(wildcard $$(system-app-icon-$(1))),--add-file /icons/$$(system-app-icon-name-$(1)).svg=$$(system-app-icon-$(1)))

$(O)/apps/$(1).zip: $$(system-app-srcs-$(1)) \
		$$(system-app-extra-deps-$(1)) $(TOPDIR)/utils/aux-app.py
	@mkdir -p $$(dir $$@)
	@echo "  APP     apps/$(1).zip"
	@python3 $(TOPDIR)/utils/aux-app.py pack --quiet \
		$$(system-app-extra-args-$(1)) \
		--sha256-out $(O)/apps/$(1).sha256 \
		$(TOPDIR)/apps/$(1) $(O)/apps/$(1).zip

$(O)/apps/$(1).sha256: $(O)/apps/$(1).zip
	@sha256sum $$< | awk '{print $$$$1}' > $$@

# With its tests, for app-selftest only.
$(O)/apps/tests/$(1).zip: $$(system-app-srcs-$(1)) $$(system-app-tests-$(1)) \
		$$(system-app-extra-deps-$(1)) $(TOPDIR)/utils/aux-app.py
	@mkdir -p $$(dir $$@)
	@echo "  APP     apps/tests/$(1).zip"
	@python3 $(TOPDIR)/utils/aux-app.py pack --quiet --tests \
		$$(system-app-extra-args-$(1)) \
		$(TOPDIR)/apps/$(1) $$@
endef

$(foreach app,$(system-apps),$(eval $(call system-app-rule,$(app))))

# The calculator's view, style and script are those of the C program.
calculator-assets := $(addprefix $(TOPDIR)/user/calculator/calculator.,xml css lua)
system-app-extra-args-calculator += \
	--add-file /views/main.xml=$(TOPDIR)/user/calculator/calculator.xml \
	--add-file /styles/main.css=$(TOPDIR)/user/calculator/calculator.css \
	--add-file /scripts/calculator.lua=$(TOPDIR)/user/calculator/calculator.lua
$(O)/apps/calculator.zip $(O)/apps/tests/calculator.zip: $(calculator-assets)

system-app-zips := $(foreach app,$(system-apps),$(O)/apps/$(app).zip)
system-app-hashes := $(foreach app,$(system-apps),$(O)/apps/$(app).sha256)
system-app-test-zips := $(foreach app,$(system-apps),$(if \
	$(wildcard $(addprefix $(TOPDIR)/apps/$(app)/tests/selftest.,js lua)),$(O)/apps/tests/$(app).zip))

$(O)/system-packages: $(TOPDIR)/data/security/system-packages $(system-app-hashes)
	@mkdir -p $(dir $@)
	@echo "  GEN     $$(realpath --relative-to=$(O) $@)"
	@{ cat $(TOPDIR)/data/security/system-packages; \
	   for h in $(system-app-hashes); do cat "$$h"; done; } > $@.tmp
	@mv -f $@.tmp $@

apps: $(system-app-zips) $(O)/system-packages
.PHONY: apps
