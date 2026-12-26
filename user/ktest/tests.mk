# Test applet aggregates.  Each historical test executable is linked as
# one relocatable object whose local symbols cannot collide with another
# test, and whose main() is renamed to the applet entry point.

# GNU objcopy cannot combine --redefine-sym with --keep-global-symbol.
objcopy-applet = $(OBJCOPY) --globalize-symbol=main $@ && \
	$(OBJCOPY) --redefine-sym main=$(1) $@ && \
	$(OBJCOPY) --keep-global-symbol=$(1) \
		$(if $(2),--keep-global-symbol=$(2)) \
		$(if $(3),--keep-global-symbol=$(3)) \
		$(if $(4),--keep-global-symbol=$(4)) \
		$(if $(5),--keep-global-symbol=$(5)) $@

ktests-aggregates += $(O)/user/ktests/obj/user/gui/tests/motion-timeline.c.o
ktests-aggregates += $(O)/user/ktests/obj/user/gui/tests/motion-policy.c.o
ktests-aggregates += $(O)/user/ktests/obj/user/gui/tests/motion-adapter.c.o

ktests-aggregates += $(O)/user/ktests/obj/user/test-provider/tests/contracts.c.o
ktests-aggregates += $(O)/user/ktests/obj/user/ktest/lifetime-close.c.o
ktests-aggregates += $(O)/user/ktests/obj/user/ktest/service-idle-race.c.o
ktests-aggregates += $(O)/user/ktests/obj/user/test-provider/tests/client.c.o
ktests-aggregates += $(O)/user/ktests/obj/user/test-provider/tests/display.c.o
ktests-aggregates += $(O)/user/ktests/obj/user/test-provider/tests/topology.c.o
ktests-aggregates += $(O)/user/ktests/obj/user/test-provider/tests/policy.c.o
ktests-aggregates += $(O)/user/ktests/obj/user/test-provider/tests/input.c.o
ktests-aggregates += $(O)/user/ktests/obj/user/ktest/adb-peer.c.o

# The main dependency list does not include objects inside test aggregates.
ktests-dependency-files := $(shell if test -d "$(O)/user/ktests/obj"; then \
	find "$(O)/user/ktests/obj" -name '*.d' -type f; fi)
ifeq ($(build-source-topdir-current),yes)
-include $(ktests-dependency-files)
endif

target-flags-user-ktests-obj-user-bootmenu-tests-ui-selftest.c.o += \
	$(target-flags-user-bootmenu) -I$(TOPDIR)/user/gui/tests

$(O)/user/ktests/standby-selftest.o: $(O)/user/ktests/obj/user/standby/selftest.c.o $(O)/user/ktests/obj/user/standby/policy.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,standby_selftest_main)
ktests-aggregates += $(O)/user/ktests/standby-selftest.o

$(O)/user/ktests/obj/%.c.o: $(TOPDIR)/%.c $(O)/include/config.h $(build-options-stamp) $(O)/utils/print-folder
	@mkdir -p $(@D)
	@DST=$$(realpath --relative-to=$(O) $@);echo "  CC      $${DST}";\
	FLAGS="$(foreach var,$(shell $(O)/utils/print-folder $(O)/$*.c.o),$(target-flags-$(var))) $(target-flags-ktests-$(subst /,-,$*).c.o)";\
	$(CC) -MMD -MP $(default-incs) $(default-ccflags) $(default-cflags) $${FLAGS} -fPIC -fno-lto -fno-stack-protector $(ktest-protect) $(stack-warning-only) -c $< -o $@

# the one object that keeps the protector, to see that an overrun is caught
$(O)/user/ktests/obj/user/ktest/libc-smash.c.o: ktest-protect := -fstack-protector-all

$(O)/user/ktests/obj/%.S.o: $(TOPDIR)/%.S $(O)/include/config.h $(build-options-stamp) $(O)/utils/print-folder
	@mkdir -p $(@D)
	@DST=$$(realpath --relative-to=$(O) $@);echo "  CC      $${DST}";\
	FLAGS="$(foreach var,$(shell $(O)/utils/print-folder $(O)/$*.S.o),$(target-flags-$(var)))";\
	$(CC) -MMD -MP $(default-incs) $(default-ccflags) $${FLAGS} -fPIC -fno-lto -fno-stack-protector $(stack-warning-only) -D_ASM_FILE -c $< -o $@

$(O)/user/ktests/obj/user/nettools/tests/httpd-server.c.o: $(TOPDIR)/user/nettools/httpd.c

$(O)/user/ktests/libc-string-selftest.o:  $(O)/user/ktests/obj/user/libc/tests/string-selftest.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,libc_string_selftest_main)
ktests-aggregates += $(O)/user/ktests/libc-string-selftest.o

$(O)/user/ktests/toolbox-selftest.o: $(O)/user/ktests/obj/user/toolbox/tests/selftest.c.o $(O)/user/toolbox/common.c.o $(O)/user/toolbox/format.c.o $(O)/user/ktests/obj/user/toolbox/tests/write-wrapper.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -Wl,--wrap=write -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,toolbox_selftest_main)
ktests-aggregates += $(O)/user/ktests/toolbox-selftest.o

$(O)/user/ktests/alarmd-selftest.o:  $(O)/user/ktests/obj/user/alarmd/tests/selftest.c.o $(O)/user/ktests/obj/user/alarmd/protocol.c.o $(O)/user/ktests/obj/user/alarmd/rtc.c.o $(O)/user/ktests/obj/user/alarmd/service.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,alarmd_selftest_main)
ktests-aggregates += $(O)/user/ktests/alarmd-selftest.o

$(O)/user/ktests/efi-bus-selftest.o:  $(O)/user/ktests/obj/user/efi/tests/selftest.c.o $(O)/user/ktests/obj/user/efi/client.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,efi_bus_selftest_main)
ktests-aggregates += $(O)/user/ktests/efi-bus-selftest.o

$(O)/user/ktests/calendar-selftest.o:  $(O)/user/ktests/obj/user/calendar/tests/selftest.c.o $(O)/user/ktests/obj/user/gui/tests/window-fake.c.o $(O)/user/ktests/obj/user/calendar/model.c.o $(O)/user/ktests/obj/user/calendar/ui.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,calendar_selftest_main)
ktests-aggregates += $(O)/user/ktests/calendar-selftest.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/ktest.o: $(O)/user/ktests/obj/user/ktest/role.c.o
$(O)/user/ktests/ktest.o: $(O)/user/ktests/obj/user/esysmgr/cfg.c.o $(O)/user/ktests/obj/user/esysmgr/util.c.o
$(O)/user/ktests/ktest.o: $(O)/user/ktests/obj/user/userd/catalog.c.o $(O)/user/ktests/obj/user/userd/tests/catalog.c.o
$(O)/user/ktests/ktest.o: $(addprefix $(O)/user/ktests/obj/user/userd/,accounts.c.o store.c.o tests/store.c.o)
$(O)/user/ktests/ktest.o: $(O)/user/ktests/obj/user/ktest/file-lock.c.o
$(O)/user/ktests/ktest.o: $(O)/user/ktests/obj/user/userd/tests/work-profile.c.o
$(O)/user/ktests/ktest.o: $(O)/user/ktests/obj/user/esysmgr/role-path.c.o
$(O)/user/ktests/ktest.o: $(O)/user/ktests/obj/user/ktest/access.c.o
$(O)/user/ktests/ktest.o: $(O)/user/ktests/obj/user/ktest/vfs-parity.c.o
$(O)/user/ktests/ktest.o: $(O)/user/ktests/obj/user/ktest/dir-position.c.o
$(O)/user/ktests/ktest.o: $(O)/user/ktests/obj/user/ktest/hardlink.c.o
$(O)/user/ktests/ktest.o: $(O)/user/ktests/obj/user/ktest/unix-connect.c.o
$(O)/user/ktests/ktest.o: $(O)/user/ktests/obj/user/ktest/prot-none.c.o
$(O)/user/ktests/ktest.o: $(O)/user/ktests/obj/user/ktest/seccomp.c.o
$(O)/user/ktests/ktest.o: $(O)/user/ktests/obj/user/ktest/battstats.c.o $(O)/user/ktests/obj/user/ktools/battstats-model.c.o
$(O)/user/ktests/ktest.o: $(patsubst $(TOPDIR)/%,$(O)/user/ktests/obj/%.o,$(wildcard $(TOPDIR)/user/ktest/access-*.c))

$(O)/user/ktests/gui-freetype-selftest.o:  $(O)/user/ktests/obj/user/gui/tests/freetype-selftest.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,gui_freetype_selftest_main)
ktests-aggregates += $(O)/user/ktests/gui-freetype-selftest.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/busctl-scale-selftest.o:  $(O)/user/ktests/obj/user/busctl/tests/scale-selftest.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,busctl_scale_selftest_main)
ktests-aggregates += $(O)/user/ktests/busctl-scale-selftest.o

$(O)/user/ktests/trace-selftest.o: $(O)/user/ktests/obj/user/ktest/trace.c.o \
		$(O)/user/ktests/obj/user/ktools/trace.c.o $(O)/user/ktests/obj/user/ktools/ipcbus-common.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,trace_selftest_main)
ktests-aggregates += $(O)/user/ktests/trace-selftest.o
target-flags-user-ktest-trace.c.o += -I$(TOPDIR)/libs/cjson/upstream

$(O)/user/ktests/kvm-test.o:  $(O)/user/ktests/obj/user/kvm-test/main.c.o $(O)/user/ktests/obj/user/kvm-test/power.c.o $(O)/user/ktests/obj/user/kvm-test/interrupt.c.o $(O)/user/ktests/obj/user/kvm-test/vgic.c.o $(O)/user/ktests/obj/user/kvm-test/cpu.c.o $(O)/user/ktests/obj/user/kvm-test/cpu-guest.S.o $(O)/user/ktests/obj/user/kvm-test/vgic-guest.S.o $(O)/user/ktests/obj/user/kvm-test/guest.S.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,kvm_test_main)
ifeq ($(ARCH),arm64)
ktests-aggregates += $(O)/user/ktests/kvm-test.o
endif

$(O)/user/ktests/devctl-selftest.o:  $(O)/user/ktests/obj/user/devctl/tests/selftest.c.o $(O)/user/ktests/obj/user/busctl/value.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,devctl_selftest_main)
ktests-aggregates += $(O)/user/ktests/devctl-selftest.o
ktests-libs += $(O)/user/libcjson.so

ifeq ($(CONFIG_FUSE_FS),y)
$(O)/user/ktests/fuse-api-test.o:  $(O)/user/ktests/obj/user/libfuse/api-test.c.o $(O)/user/ktests/obj/user/libfuse/options.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,fuse_api_test_main)
ktests-aggregates += $(O)/user/ktests/fuse-api-test.o
endif

$(O)/user/ktests/sve-selftest.o:  $(O)/user/ktests/obj/user/libc/tests/sve-selftest.c.o $(O)/user/ktests/obj/user/libc/tests/sve-state.S.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,sve_selftest_main)
ifeq ($(ARCH),arm64)
ktests-aggregates += $(O)/user/ktests/sve-selftest.o
endif

$(O)/user/ktests/portal-selftest.o:  $(O)/user/ktests/obj/user/portal/tests/selftest.c.o $(O)/user/ktests/obj/user/portal/protocol.c.o $(O)/user/ktests/obj/user/portal/server.c.o $(O)/user/ktests/obj/user/portal/permission-catalog.c.o $(O)/user/ktests/obj/user/portal/window.c.o $(O)/user/ktests/obj/user/portal/adb.c.o $(O)/user/ktests/obj/user/portal/credentials.c.o $(O)/user/ktests/obj/user/portal/chooser.c.o $(O)/user/ktests/obj/user/portal/uri.c.o $(O)/user/ktests/obj/user/portal/notify.c.o $(O)/user/ktests/obj/user/file-manager/path.c.o $(O)/user/ktests/obj/user/desktop-shell/icons.c.o $(O)/user/ktests/obj/user/portal/tests/auth.c.o $(O)/user/ktests/obj/user/gui/app-principal.c.o $(O)/user/ktests/obj/user/gui/tests/window-fake.c.o $(O)/user/ktests/obj/user/notification/protocol.c.o $(O)/user/ktests/obj/user/notification/model.c.o $(O)/user/ktests/obj/user/notification/client.c.o $(O)/user/ktests/obj/user/notification/daemon.c.o $(O)/user/ktests/obj/user/notification/daemon-storage.c.o $(O)/user/ktests/obj/user/notification/window.c.o $(O)/user/ktests/obj/user/desktop-shell/icons.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,portal_selftest_main)
ktests-aggregates += $(O)/user/ktests/portal-selftest.o
widget-core-src := widget-activity/options widget-activity/service widget-activity/window
$(O)/user/ktests/portal-selftest.o: $(addprefix $(O)/user/ktests/obj/user/,$(addsuffix .c.o,$(widget-core-src) widget-activity/tests/file-compat))
$(O)/user/ktests/portal-selftest.o: $(O)/user/ktests/obj/user/desktop-shell/icons.S.o
$(O)/user/ktests/portal-selftest.o: $(O)/user/ktests/obj/user/portal/tests/fuse-store.c.o
widget-test-src := widget-activity/tests/selftest $(widget-core-src) gui/tests/window-fake
$(O)/user/ktests/widget-activity-selftest.o: $(addprefix $(O)/user/ktests/obj/user/,$(addsuffix .c.o,$(widget-test-src)))
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,widget_activity_selftest_main)
ktests-aggregates += $(O)/user/ktests/widget-activity-selftest.o
ktests-aggregates += $(O)/user/ktests/obj/user/widget-activity/tests/desktop.c.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so $(O)/libs/mbedtls/builtin.a $(O)/user/libconf.so

$(O)/user/ktests/bcdedit-compat-selftest.o:  $(O)/user/ktests/obj/user/bcdedit/tests/compat.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,bcdedit_compat_selftest_main)
ktests-aggregates += $(O)/user/ktests/bcdedit-compat-selftest.o
ktests-libs += $(O)/user/libbcdedit.so $(O)/user/libhivex.so

$(O)/user/ktests/hive-parsing.o:  $(O)/user/ktests/obj/user/regedit/tests/hive-parsing.c.o $(O)/user/ktests/obj/user/gui/tests/hive-fixture.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,hive_parsing_main)
ktests-aggregates += $(O)/user/ktests/hive-parsing.o
ktests-libs += $(O)/user/libhivex.so

$(O)/user/ktests/gui-lvgl-selftest.o:  $(O)/user/ktests/obj/user/gui/tests/lvgl-selftest.c.o $(O)/user/ktests/obj/user/gui/tests/window-fake.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,gui_lvgl_selftest_main)
ktests-aggregates += $(O)/user/ktests/gui-lvgl-selftest.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/touch-test.o:  $(O)/user/ktests/obj/user/touch-test/main.c.o $(O)/user/ktests/obj/user/touch-test/ui.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,touch_test_main)
ktests-aggregates += $(O)/user/ktests/touch-test.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/regedit-selftest.o:  $(O)/user/ktests/obj/user/regedit/tests/selftest.c.o $(O)/user/ktests/obj/user/regedit/core.c.o $(O)/user/ktests/obj/user/gui/tests/hive-fixture.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,regedit_selftest_main)
ktests-aggregates += $(O)/user/ktests/regedit-selftest.o
ktests-libs += $(O)/user/libhivex.so

$(O)/user/ktests/touch-test-benchmark.o:  $(O)/user/ktests/obj/user/touch-test/tests/benchmark.c.o $(O)/user/ktests/obj/user/gui/tests/window-fake.c.o $(O)/user/ktests/obj/user/touch-test/ui.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,touch_test_benchmark_main)
ktests-aggregates += $(O)/user/ktests/touch-test-benchmark.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/desktop-session-selftest.o: \
	$(O)/user/ktests/obj/user/desktop-session/tests/selftest.c.o \
	$(O)/user/ktests/obj/user/desktop-session/tests/output-selftest.c.o \
	$(O)/user/ktests/obj/user/desktop-session/tests/multimon-selftest.c.o \
	$(O)/user/ktests/obj/user/desktop-session/options.c.o \
	$(O)/user/ktests/obj/user/desktop-session/outputs.c.o \
	$(O)/user/ktests/obj/user/desktop-session/launch.c.o \
	$(O)/user/ktests/obj/user/desktop-session/supervisor.c.o \
	$(O)/user/ktests/obj/user/desktop-session/multimon.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,desktop_session_selftest_main)
ktests-aggregates += $(O)/user/ktests/desktop-session-selftest.o

$(O)/user/ktests/desktop-shell-backoff-selftest.o:  $(O)/user/ktests/obj/user/desktop-shell/tests/backoff-selftest.c.o $(O)/user/ktests/obj/user/desktop-shell/backoff.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,desktop_shell_backoff_selftest_main)
ktests-aggregates += $(O)/user/ktests/desktop-shell-backoff-selftest.o

$(O)/user/ktests/gui-i18n-selftest.o:  $(O)/user/ktests/obj/user/gui/tests/i18n-selftest.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,gui_i18n_selftest_main)
ktests-aggregates += $(O)/user/ktests/gui-i18n-selftest.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/gui-resource-qualifier-selftest.o:  $(O)/user/ktests/obj/user/gui/tests/resource-qualifier-selftest.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,gui_resource_qualifier_selftest_main)
ktests-aggregates += $(O)/user/ktests/gui-resource-qualifier-selftest.o
ktests-libs += $(O)/user/libgui.so

$(O)/user/ktests/image-viewer-selftest.o:  $(O)/user/ktests/obj/user/image-viewer/tests/main.c.o $(O)/user/ktests/obj/user/image-viewer/tests/mock.c.o $(O)/user/ktests/obj/user/image-viewer/tests/decoder-selftest.c.o $(O)/user/ktests/obj/user/image-viewer/tests/model-selftest.c.o $(O)/user/ktests/obj/user/image-viewer/tests/window-selftest.c.o $(O)/user/ktests/obj/user/gui/tests/window-fake.c.o $(O)/user/ktests/obj/user/image-viewer/image.c.o $(O)/user/ktests/obj/user/image-viewer/bmp.c.o $(O)/user/ktests/obj/user/image-viewer/pnm.c.o $(O)/user/ktests/obj/user/image-viewer/png.c.o $(O)/user/ktests/obj/user/image-viewer/jpeg.c.o $(O)/user/ktests/obj/user/image-viewer/model.c.o $(O)/user/ktests/obj/user/image-viewer/posix-backend.c.o $(O)/user/ktests/obj/user/image-viewer/keyboard.c.o $(O)/user/ktests/obj/user/image-viewer/canvas.c.o $(O)/user/ktests/obj/user/image-viewer/ui.c.o $(O)/user/ktests/obj/user/image-viewer/tests/fixtures.S.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,image_viewer_selftest_main)
ktests-aggregates += $(O)/user/ktests/image-viewer-selftest.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/registry-editor-selftest.o:  $(O)/user/ktests/obj/user/registry-editor/tests/selftest.c.o $(O)/user/ktests/obj/user/gui/tests/window-fake.c.o $(O)/user/ktests/obj/user/gui/tests/hive-fixture.c.o $(O)/user/ktests/obj/user/registry-editor/ui.c.o $(O)/user/ktests/obj/user/registry-editor/value.c.o $(O)/user/ktests/obj/user/registry-editor/model.c.o $(O)/user/ktests/obj/user/regedit/core.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,registry_editor_selftest_main)
ktests-aggregates += $(O)/user/ktests/registry-editor-selftest.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so $(O)/user/libhivex.so

$(O)/user/ktests/lvgl-benchmark.o:  $(O)/user/ktests/obj/user/lvgl-benchmark/main.c.o $(O)/user/ktests/obj/user/lvgl-benchmark/bench.c.o $(O)/user/ktests/obj/user/lvgl-benchmark/scenes.c.o $(O)/user/ktests/obj/user/lvgl-benchmark/report.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,lvgl_benchmark_main)
ktests-aggregates += $(O)/user/ktests/lvgl-benchmark.o
ktests-external-objs += $(O)/user/lvgl-benchmark/font12.c.o $(O)/user/lvgl-benchmark/font18.c.o $(O)/user/lvgl-benchmark/font24.c.o
ktests-external-objs += $(O)/libs/lvgl/demos/benchmark/assets/img_benchmark_cogwheel_alpha256.c.o
ktests-external-objs += $(O)/libs/lvgl/demos/benchmark/assets/img_benchmark_cogwheel_argb.c.o
ktests-external-objs += $(O)/libs/lvgl/demos/benchmark/assets/img_benchmark_cogwheel_indexed16.c.o
ktests-external-objs += $(O)/libs/lvgl/demos/benchmark/assets/img_benchmark_cogwheel_rgb.c.o
ktests-libs += $(O)/user/liblvgl.so $(O)/user/libgui.so $(O)/user/libcjson.so

$(O)/user/ktests/terminal-selftest.o:  $(O)/user/ktests/obj/user/terminal/tests/selftest.c.o $(O)/user/ktests/obj/user/gui/tests/window-fake.c.o $(O)/user/ktests/obj/user/terminal/screen.c.o $(O)/user/ktests/obj/user/terminal/selection.c.o $(O)/user/ktests/obj/user/terminal/clipboard.c.o $(O)/user/ktests/obj/user/terminal/search.c.o $(O)/user/ktests/obj/user/terminal/keyboard.c.o $(O)/user/ktests/obj/user/terminal/pointer.c.o $(O)/user/ktests/obj/user/terminal/backend-posix.c.o $(O)/user/ktests/obj/user/terminal/serial.c.o $(O)/user/ktests/obj/user/terminal/application.c.o $(O)/user/ktests/obj/user/terminal/accessibility.c.o $(O)/user/ktests/obj/user/terminal/ui.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,terminal_selftest_main)
ktests-aggregates += $(O)/user/ktests/terminal-selftest.o
ktests-libs += $(O)/user/libtsm.so $(O)/user/libgui.so $(O)/user/liblvgl.so $(O)/user/libconf.so

$(O)/user/ktests/sshd-session-test.o:  $(O)/user/ktests/obj/user/sshd/tests/session.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,sshd_session_test_main)
ktests-aggregates += $(O)/user/ktests/sshd-session-test.o

$(O)/user/ktests/system-monitor-selftest.o:  $(O)/user/ktests/obj/user/system-monitor/tests/selftest.c.o $(O)/user/ktests/obj/user/gui/tests/window-fake.c.o $(O)/user/ktests/obj/user/system-monitor/model.c.o $(O)/user/ktests/obj/user/system-monitor/storage.c.o $(O)/user/ktests/obj/user/system-monitor/backend-proc.c.o $(O)/user/ktests/obj/user/system-monitor/ui.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,system_monitor_selftest_main)
ktests-aggregates += $(O)/user/ktests/system-monitor-selftest.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/desktop-shell-mobile-history-selftest.o:  $(O)/user/ktests/obj/user/desktop-shell/tests/mobile-history-selftest.c.o $(O)/user/ktests/obj/user/desktop-shell/mobile-history.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,desktop_shell_mobile_history_selftest_main)
ktests-aggregates += $(O)/user/ktests/desktop-shell-mobile-history-selftest.o

$(O)/user/ktests/desktop-shell-wallpaper-selftest.o:  $(O)/user/ktests/obj/user/desktop-shell/tests/wallpaper-selftest.c.o $(O)/user/ktests/obj/user/desktop-shell/wallpaper.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,desktop_shell_wallpaper_selftest_main)
ktests-aggregates += $(O)/user/ktests/desktop-shell-wallpaper-selftest.o

$(O)/user/ktests/wallpaperd-selftest.o:  $(O)/user/ktests/obj/user/wallpaperd/tests/selftest.c.o $(O)/user/ktests/obj/user/wallpaperd/storage.c.o $(O)/user/ktests/obj/user/wallpaperd/server.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,wallpaperd_selftest_main)
ktests-aggregates += $(O)/user/ktests/wallpaperd-selftest.o

boot-linux-kexec-objs := $(O)/user/ktests/obj/user/ktools/kexec-raw.c.o
boot-linux-kexec-objs += $(O)/user/ktests/obj/user/ktools/kexec-buffer.c.o
ifeq ($(ARCH),arm64)
boot-linux-kexec-objs += $(O)/user/ktests/obj/user/ktools/kexec-purgatory.S.o
endif

$(O)/user/ktests/bootmgrd-selftest.o:  $(O)/user/ktests/obj/user/bootmgrd/tests/selftest.c.o $(O)/user/ktests/obj/user/bootmgrd/server.c.o $(O)/user/ktests/obj/user/bootmgrd/efi.c.o $(O)/user/ktests/obj/user/bootmgrd/boot.c.o $(O)/user/ktests/obj/user/bootmgrd/bootdebug.c.o $(O)/user/ktests/obj/user/bootmgrd/dma.c.o $(O)/user/ktests/obj/user/bootmgrd/items.c.o $(O)/user/ktests/obj/user/bootmgrd/item-linux.c.o $(O)/user/ktests/obj/user/efi/client.c.o $(O)/user/ktests/obj/user/bootmenu/entry.c.o $(O)/user/ktests/obj/user/bootmenu/wire.c.o $(O)/user/ktests/obj/user/bootmenu/boot-item.c.o $(O)/user/ktests/obj/user/bootmenu/boot-item-codec.c.o $(O)/user/ktests/obj/user/bootmenu/boot-item-list.c.o $(O)/user/ktests/obj/user/bootmenu/boot-item-store.c.o $(O)/user/ktests/obj/user/bootmenu/extra-data.c.o $(O)/user/ktests/obj/user/bootmenu/volume.c.o $(O)/user/ktests/obj/user/bootmenu/scan.c.o $(O)/user/ktests/obj/user/bootmenu/backend-bls.c.o $(O)/user/ktests/obj/user/bootmenu/backend-uefi.c.o $(O)/user/ktests/obj/user/boot-linux/boot.c.o $(O)/user/ktests/obj/user/boot-linux/config.c.o $(O)/user/ktests/obj/user/boot-linux/checks.c.o $(boot-linux-kexec-objs)
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,bootmgrd_selftest_main)
ktests-aggregates += $(O)/user/ktests/bootmgrd-selftest.o
$(O)/user/ktests/bootmgrd-selftest.o: $(O)/user/ktests/obj/user/bootmgrd/item-linux.c.o $(O)/user/ktests/obj/user/boot-linux/boot.c.o $(O)/user/ktests/obj/user/boot-linux/config.c.o $(O)/user/ktests/obj/user/boot-linux/checks.c.o
$(O)/user/ktests/bootmgrd-selftest.o: $(O)/user/ktests/obj/user/bootmenu/boot-item-store.c.o

$(O)/user/ktests/bcdedit-selftest.o:  $(O)/user/ktests/obj/user/bcdedit/tests/selftest.c.o $(O)/user/ktests/obj/user/libbcdedit/tests/selftest.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,bcdedit_selftest_main)
ktests-aggregates += $(O)/user/ktests/bcdedit-selftest.o
ktests-libs += $(O)/user/libbcdedit.so $(O)/user/libhivex.so

$(O)/user/ktests/file-manager-selftest.o:  $(O)/user/ktests/obj/user/file-manager/tests/main.c.o $(O)/user/ktests/obj/user/file-manager/tests/path-selftest.c.o $(O)/user/ktests/obj/user/file-manager/tests/model-selftest.c.o $(O)/user/ktests/obj/user/file-manager/tests/controller-selftest.c.o $(O)/user/ktests/obj/user/file-manager/tests/posix-selftest.c.o $(O)/user/ktests/obj/user/file-manager/tests/window-selftest.c.o $(O)/user/ktests/obj/user/file-manager/tests/chooser-selftest.c.o $(O)/user/ktests/obj/user/file-manager/tests/listing-selftest.c.o $(O)/user/ktests/obj/user/file-manager/tests/transfer-selftest.c.o $(O)/user/ktests/obj/user/file-manager/listing.c.o $(O)/user/ktests/obj/user/gui/tests/window-fake.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,file_manager_selftest_main)
ktests-aggregates += $(O)/user/ktests/file-manager-selftest.o
ktests-libs += $(O)/user/file-manager/builtin.a $(O)/user/app-launcher/builtin.a $(O)/user/libgui.so $(O)/user/liblvgl.so $(O)/user/libmime.so

$(O)/user/ktests/obj/user/logd/tests/store.c.o: $(TOPDIR)/user/logd/store.c
$(O)/user/ktests/logd-selftest.o:  $(O)/user/ktests/obj/user/logd/tests/selftest.c.o $(O)/user/ktests/obj/user/logd/tests/unix-stream.c.o $(O)/user/ktests/obj/user/logd/tests/fair-writers.c.o $(O)/user/ktests/obj/user/logd/tests/service-lines.c.o $(O)/user/ktests/obj/user/logd/tests/ipcbus-stream.c.o $(O)/user/ktests/obj/user/logd/tests/store.c.o $(O)/user/ktests/obj/user/logd/format.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,logd_selftest_main)
ktests-aggregates += $(O)/user/ktests/logd-selftest.o

$(O)/user/ktests/vmmgrd-selftest.o: \
	$(O)/user/ktests/obj/user/vmmgrd/tests/service.c.o \
	$(O)/user/ktests/obj/user/vmmgrd/core.c.o \
	$(O)/user/ktests/obj/user/vmmgrd/bus.c.o \
	$(O)/user/ktests/obj/user/vmmgrd/cgroup.c.o \
	$(addprefix $(O)/user/ktests/obj/user/vmmgrd/,$(addsuffix .c.o,worker native request lifecycle operations)) \
	$(O)/user/ktests/obj/user/vm-host/dtb.c.o \
	$(O)/user/ktests/obj/user/vm-host/error.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,vmmgrd_selftest_main)
ktests-aggregates += $(O)/user/ktests/vmmgrd-selftest.o
ktests-libs += $(O)/user/libcjson.so

ifeq ($(ARCH),arm64)
$(O)/user/ktests/virt-vmm-fixture.o: \
	$(O)/user/ktests/obj/user/vmmgrd/tests/compat.c.o \
	$(O)/user/ktests/obj/user/virt-vmm/ipcbus.c.o \
	$(O)/user/ktests/obj/user/vmmgrd/tests/compat-guest.S.o \
	$(O)/user/virt-vmm/tiny.S.o
	@mkdir -p $(@D)
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,virt_vmm_fixture_main)
ktests-aggregates += $(O)/user/ktests/virt-vmm-fixture.o
endif

$(O)/user/ktests/desktop-shell-battery-selftest.o:  $(O)/user/ktests/obj/user/desktop-shell/tests/battery-selftest.c.o $(O)/user/ktests/obj/user/desktop-shell/battery.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,desktop_shell_battery_selftest_main)
ktests-aggregates += $(O)/user/ktests/desktop-shell-battery-selftest.o

$(O)/user/ktests/desktop-shell-network-selftest.o:  $(O)/user/ktests/obj/user/desktop-shell/tests/network-selftest.c.o $(O)/user/ktests/obj/user/desktop-shell/network.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,desktop_shell_network_selftest_main)
ktests-aggregates += $(O)/user/ktests/desktop-shell-network-selftest.o

$(O)/user/ktests/desktop-shell-app-principal-selftest.o:  $(O)/user/ktests/obj/user/desktop-shell/tests/app-principal-selftest.c.o $(O)/user/ktests/obj/user/desktop-shell/tests/app-identity-selftest.c.o $(O)/user/ktests/obj/user/desktop-shell/app-principal.c.o $(O)/user/ktests/obj/user/gui/app-principal.c.o $(O)/user/ktests/obj/user/desktop-shell/launcher-apps.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,desktop_shell_app_principal_selftest_main)
ktests-aggregates += $(O)/user/ktests/desktop-shell-app-principal-selftest.o

$(O)/user/ktests/gui-gfx2d-bench.o:  $(O)/user/ktests/obj/user/gui/tests/gfx2d-bench.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,gui_gfx2d_bench_main)
ktests-aggregates += $(O)/user/ktests/gui-gfx2d-bench.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/notification-selftest.o:  $(O)/user/ktests/obj/user/notification/tests/selftest.c.o $(O)/user/ktests/obj/user/gui/tests/window-fake.c.o $(O)/user/ktests/obj/user/notification/daemon.c.o $(O)/user/ktests/obj/user/notification/daemon-storage.c.o $(O)/user/ktests/obj/user/notification/window.c.o $(O)/user/ktests/obj/user/desktop-shell/icons.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,notification_selftest_main)
ktests-aggregates += $(O)/user/ktests/notification-selftest.o
$(O)/user/ktests/notification-selftest.o: $(O)/user/ktests/obj/user/desktop-shell/icons.S.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/kvm-linux-test.o:  $(O)/user/ktests/obj/user/kvm-linux-test/main.c.o $(O)/user/ktests/obj/user/kvm-linux-test/loader.c.o $(O)/user/ktests/obj/user/kvm-linux-test/machine.c.o $(O)/user/ktests/obj/user/kvm-linux-test/vcpu.c.o $(O)/user/ktests/obj/user/kvm-linux-test/uart.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,kvm_linux_test_main)
ifeq ($(ARCH),arm64)
ktests-aggregates += $(O)/user/ktests/kvm-linux-test.o
ktests-libs += $(O)/libs/libfdt/builtin.a

endif

$(O)/user/ktests/sh-selftest.o:  $(O)/user/ktests/obj/user/sh/arithmetic.c.o $(O)/user/ktests/obj/user/sh/arguments.c.o $(O)/user/ktests/obj/user/sh/builtin_test.c.o $(O)/user/ktests/obj/user/sh/builtins.c.o $(O)/user/ktests/obj/user/sh/complete.c.o $(O)/user/ktests/obj/user/sh/eval.c.o $(O)/user/ktests/obj/user/sh/execute.c.o $(O)/user/ktests/obj/user/sh/expand.c.o $(O)/user/ktests/obj/user/sh/glob.c.o $(O)/user/ktests/obj/user/sh/pattern.c.o $(O)/user/ktests/obj/user/sh/interactive.c.o $(O)/user/ktests/obj/user/sh/io.c.o $(O)/user/ktests/obj/user/sh/jobs.c.o $(O)/user/ktests/obj/user/sh/lexer.c.o $(O)/user/ktests/obj/user/sh/parser.c.o $(O)/user/ktests/obj/user/sh/parser_list.c.o $(O)/user/ktests/obj/user/sh/redir.c.o $(O)/user/ktests/obj/user/sh/state.c.o $(O)/user/ktests/obj/user/sh/tests/selftest.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib $(target-flags-user-sh-selftest.elf) -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,sh_selftest_main)
ktests-aggregates += $(O)/user/ktests/sh-selftest.o

$(O)/user/ktests/compress-test.o:  $(O)/user/ktests/obj/user/compress-test/main.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,compress_test_main)
ktests-aggregates += $(O)/user/ktests/compress-test.o
ktests-libs += $(O)/user/libcompress.so

$(O)/user/ktests/bootmenu-selftest.o:  $(O)/user/ktests/obj/user/bootmenu/tests/selftest.c.o $(O)/user/ktests/obj/user/bootmenu/tests/ui-selftest.c.o $(O)/user/ktests/obj/user/bootmenu/entry.c.o $(O)/user/ktests/obj/user/bootmenu/wire.c.o $(O)/user/ktests/obj/user/bootmenu/boot-item.c.o $(O)/user/ktests/obj/user/bootmenu/boot-item-codec.c.o $(O)/user/ktests/obj/user/bootmenu/boot-item-form.c.o $(O)/user/ktests/obj/user/bootmenu/extra-data.c.o $(O)/user/ktests/obj/user/bootmenu/volume.c.o $(O)/user/ktests/obj/user/bootmenu/scan.c.o $(O)/user/ktests/obj/user/bootmenu/backend-bls.c.o $(O)/user/ktests/obj/user/bootmenu/backend-uefi.c.o $(O)/user/ktests/obj/user/bootmenu/item-manager.c.o $(O)/user/ktests/obj/user/bootmenu/boot-item-list.c.o $(O)/user/ktests/obj/user/bootmenu/boot-item-store.c.o $(O)/user/ktests/obj/user/gui/tests/window-fake.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,bootmenu_selftest_main)
ktests-aggregates += $(O)/user/ktests/bootmenu-selftest.o
ktests-libs += $(O)/user/libconf.so $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/confmgr-drop.o:  $(O)/user/ktests/obj/user/confmgr/tests/drop.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,confmgr_drop_main)
ktests-aggregates += $(O)/user/ktests/confmgr-drop.o

$(O)/user/ktests/log-viewer-selftest.o:  $(O)/user/ktests/obj/user/log-viewer/tests/selftest.c.o $(O)/user/ktests/obj/user/gui/tests/window-fake.c.o $(O)/user/ktests/obj/user/log-viewer/model.c.o $(O)/user/ktests/obj/user/log-viewer/page.c.o $(O)/user/ktests/obj/user/log-viewer/settings.c.o $(O)/user/ktests/obj/user/log-viewer/ui.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,log_viewer_selftest_main)
ktests-aggregates += $(O)/user/ktests/log-viewer-selftest.o

$(O)/user/ktests/app-dialog-selftest.o: \
	$(O)/user/ktests/obj/user/gui/tests/app-dialog-selftest.c.o \
	$(O)/user/ktests/obj/user/gui/tests/window-fake.c.o \
	$(O)/user/ktests/obj/user/acpi/table.c.o \
	$(O)/user/ktests/obj/user/acpi/bus.c.o \
	$(O)/user/ktests/obj/user/acpi/ui.c.o \
	$(O)/user/ktests/obj/user/atomic-write.c.o \
	$(O)/user/ktests/obj/user/clipboard/model.c.o \
	$(O)/user/ktests/obj/user/clipboard/store.c.o \
	$(O)/user/ktests/obj/user/clipboard/ui.c.o \
	$(O)/user/ktests/obj/user/confmgr/model.c.o \
	$(O)/user/ktests/obj/user/confmgr/ui.c.o \
	$(O)/user/ktests/obj/user/mount-manager/model.c.o \
	$(O)/user/ktests/obj/user/mount-manager/surface.c.o \
	$(O)/user/ktests/obj/user/mount-manager/ui.c.o \
	$(O)/user/ktests/obj/user/toolbox/mount_table.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,app_dialog_selftest_main)
ktests-aggregates += $(O)/user/ktests/app-dialog-selftest.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so $(O)/user/libconf.so

$(O)/user/ktests/mount-manager-selftest.o:  $(O)/user/ktests/obj/user/mount-manager/tests/selftest.c.o $(O)/user/ktests/obj/user/mount-manager/model.c.o $(O)/user/ktests/obj/user/toolbox/mount_table.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,mount_manager_selftest_main)
ktests-aggregates += $(O)/user/ktests/mount-manager-selftest.o

$(O)/user/ktests/storaged-selftest.o:  $(O)/user/ktests/obj/user/storaged/tests/selftest.c.o $(O)/user/ktests/obj/user/storaged/tests/service.c.o $(O)/user/ktests/obj/user/storaged/volume.c.o $(O)/user/ktests/obj/user/storaged/policy.c.o $(O)/user/ktests/obj/user/storaged/format.c.o $(O)/user/ktests/obj/user/storaged/server.c.o $(O)/user/ktests/obj/user/storaged/group.c.o $(O)/user/ktests/obj/user/toolbox/mount_table.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,storaged_selftest_main)
ktests-aggregates += $(O)/user/ktests/storaged-selftest.o

$(O)/user/ktests/storaged-usb-test.o:  $(O)/user/ktests/obj/user/storaged/tests/usb.c.o $(O)/user/ktests/obj/user/storaged/volume.c.o $(O)/user/ktests/obj/user/storaged/policy.c.o $(O)/user/ktests/obj/user/storaged/format.c.o $(O)/user/ktests/obj/user/storaged/server.c.o $(O)/user/ktests/obj/user/storaged/group.c.o $(O)/user/ktests/obj/user/toolbox/mount_table.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,storaged_usb_test_main)
ktests-aggregates += $(O)/user/ktests/storaged-usb-test.o

$(O)/user/ktests/abootimg-selftest.o:  $(O)/user/ktests/obj/user/abootimg/tests/selftest.c.o $(O)/user/ktests/obj/user/abootimg/image.c.o $(O)/user/ktests/obj/user/abootimg/modern.c.o $(O)/user/ktests/obj/user/atomic-write.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,abootimg_selftest_main)
ktests-aggregates += $(O)/user/ktests/abootimg-selftest.o

$(O)/user/ktests/acpi-selftest.o:  $(O)/user/ktests/obj/user/acpi/tests/selftest.c.o $(O)/user/ktests/obj/user/acpi/tests/replace.c.o $(O)/user/ktests/obj/user/acpi/table.c.o $(O)/user/ktests/obj/user/acpi/bus.c.o $(O)/user/ktests/obj/user/atomic-write.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,acpi_selftest_main)
ktests-aggregates += $(O)/user/ktests/acpi-selftest.o

$(O)/user/ktests/boot-linux-selftest.o:  $(O)/user/ktests/obj/user/boot-linux/tests/selftest.c.o $(O)/user/ktests/obj/user/boot-linux/boot.c.o $(O)/user/ktests/obj/user/boot-linux/config.c.o $(O)/user/ktests/obj/user/boot-linux/checks.c.o $(boot-linux-kexec-objs)
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,boot_linux_selftest_main)
ktests-aggregates += $(O)/user/ktests/boot-linux-selftest.o
ktests-libs += $(boot-fdt-user-libs)

$(O)/user/ktests/ramdisk-create-selftest.o: \
	$(O)/user/ktests/obj/user/ramdisk-create/tests/selftest.c.o \
	$(O)/user/ktests/obj/user/ramdisk-create/create.c.o \
	$(O)/user/ktests/obj/user/ramdisk-create/ui.c.o \
	$(O)/user/ktests/obj/user/gui/tests/window-fake.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,ramdisk_create_selftest_main)
ktests-aggregates += $(O)/user/ktests/ramdisk-create-selftest.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/uefi-dxe-load-selftest.o: \
	$(O)/user/ktests/obj/user/uefi-dxe-load/tests/selftest.c.o \
	$(O)/user/ktests/obj/user/uefi-dxe-load/tests/ui-selftest.c.o \
	$(O)/user/ktests/obj/user/uefi-dxe-load/tests/ui.c.o \
	$(O)/user/ktests/obj/user/gui/tests/window-fake.c.o \
	$(O)/user/ktests/obj/user/uefi-dxe-load/dxe.c.o \
	$(O)/user/ktests/obj/user/efi/client.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,uefi_dxe_load_selftest_main)
ktests-aggregates += $(O)/user/ktests/uefi-dxe-load-selftest.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/clipboard-selftest.o:  $(O)/user/ktests/obj/user/clipboard/tests/selftest.c.o $(O)/user/ktests/obj/user/clipboard/model.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,clipboard_selftest_main)
ktests-aggregates += $(O)/user/ktests/clipboard-selftest.o

$(O)/user/ktests/pointer-test-selftest.o:  $(O)/user/ktests/obj/user/pointer-test/tests/selftest.c.o $(O)/user/ktests/obj/user/pointer-test/model.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,pointer_test_selftest_main)
ktests-aggregates += $(O)/user/ktests/pointer-test-selftest.o

$(O)/user/ktests/obj/user/emulated-input/keyboard.c.o: default-cflags += -Demulated_input_client_send=emulated_input_test_send
$(O)/user/ktests/emulated-input-selftest.o: \
	$(O)/user/ktests/obj/user/emulated-input/tests/selftest.c.o \
	$(O)/user/ktests/obj/user/gui/tests/window-fake.c.o \
	$(O)/user/ktests/obj/user/emulated-input/client.c.o \
	$(O)/user/ktests/obj/user/emulated-input/gesture.c.o \
	$(O)/user/ktests/obj/user/emulated-input/keyboard.c.o \
	$(O)/user/ktests/obj/user/emulated-input/keyboard-client.c.o \
	$(O)/user/ktests/obj/user/emulated-input/model.c.o \
	$(O)/user/ktests/obj/user/emulated-input/ui.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,emulated_input_selftest_main)
ktests-aggregates += $(O)/user/ktests/emulated-input-selftest.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/gui-xml-selftest.o:  $(O)/user/ktests/obj/user/gui/tests/xml-script-selftest.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,gui_xml_selftest_main)
ktests-aggregates += $(O)/user/ktests/gui-xml-selftest.o
ktests-libs += $(O)/user/libguiscript.so $(O)/user/libscript.so $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/bluetoothd-secret-selftest.o:  $(O)/user/ktests/obj/user/bluetoothd/secret-selftest.c.o $(O)/user/ktests/obj/user/bluetoothd/store.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,bluetoothd_secret_selftest_main)
ktests-aggregates += $(O)/user/ktests/bluetoothd-secret-selftest.o
ktests-libs += $(O)/user/libconf.so

$(O)/user/ktests/gui-watch-ambient-selftest.o: $(O)/user/ktests/obj/user/gui/tests/watch-ambient-selftest.c.o $(O)/user/ktests/obj/user/gui/watch-ambient.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,gui_watch_ambient_selftest_main)
ktests-aggregates += $(O)/user/ktests/gui-watch-ambient-selftest.o

$(O)/user/ktests/bluetoothd-backend-selftest.o:  $(O)/user/ktests/obj/user/bluetoothd/backend-test.c.o $(O)/user/ktests/obj/user/bluetoothd/backend.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,bluetoothd_backend_selftest_main)
ktests-aggregates += $(O)/user/ktests/bluetoothd-backend-selftest.o
ktests-libs += $(O)/user/libconf.so

$(O)/user/ktests/gui-accessibility-selftest.o:  $(O)/user/ktests/obj/user/gui/tests/accessibility-selftest.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,gui_accessibility_selftest_main)
ktests-aggregates += $(O)/user/ktests/gui-accessibility-selftest.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/gui-simd-selftest.o:  $(O)/user/ktests/obj/user/gui/tests/simd-selftest.c.o $(O)/user/ktests/obj/user/gui/tests/simd-reference.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,gui_simd_selftest_main)
ktests-aggregates += $(O)/user/ktests/gui-simd-selftest.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/gui-terminal-protocol-selftest.o:  $(O)/user/ktests/obj/user/gui/tests/terminal-protocol.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,gui_terminal_protocol_selftest_main)
ktests-aggregates += $(O)/user/ktests/gui-terminal-protocol-selftest.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/tcp-mass-stress.o:  $(O)/user/ktests/obj/user/tcp-mass-stress/main.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,tcp_mass_stress_main)
ktests-aggregates += $(O)/user/ktests/tcp-mass-stress.o
ktests-libs += $(O)/user/libcoro.so

$(O)/user/ktests/wifi-test.o:  $(O)/user/ktests/obj/user/wifi-test/main.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,wifi_test_main)
ktests-aggregates += $(O)/user/ktests/wifi-test.o

$(O)/user/ktests/obj/user/settings/tests/selftest.c.o \
$(O)/user/ktests/obj/user/settings/vibration.c.o \
$(O)/user/ktests/obj/user/settings/services.c.o: default-cflags += -DSETTINGS_KERNEL_ROOT='"/system/settings-test"'
$(O)/user/ktests/obj/user/settings/backend-posix.c.o: default-cflags += -DSETTINGS_SYSTEM_PATH='"/system/settings-test"'
$(O)/user/ktests/obj/user/settings/tests/selftest.c.o \
$(O)/user/ktests/obj/user/settings/vibration.c.o: default-cflags += -DSETTINGS_VIBRATION_ROOT='"/system/settings-test/input"'
$(O)/user/ktests/settings-selftest.o: \
	$(O)/user/ktests/obj/user/settings/tests/selftest.c.o \
	$(O)/user/ktests/obj/user/gui/tests/window-fake.c.o \
	$(O)/user/ktests/obj/user/settings/model.c.o \
	$(O)/user/ktests/obj/user/settings/storage.c.o \
	$(O)/user/ktests/obj/user/settings/backend-posix.c.o \
	$(O)/user/ktests/obj/user/settings/preferences.c.o \
	$(O)/user/ktests/obj/user/settings/menu.c.o \
	$(O)/user/ktests/obj/user/settings/live-information.c.o \
	$(O)/user/ktests/obj/user/settings/datetime.c.o \
	$(O)/user/ktests/obj/user/settings/backlight.c.o \
	$(O)/user/ktests/obj/user/settings/services.c.o \
	$(O)/user/ktests/obj/user/settings/bluetooth.c.o \
	$(O)/user/ktests/obj/user/settings/errors.c.o \
	$(O)/user/ktests/obj/user/settings/vibration.c.o \
	$(O)/user/ktests/obj/user/settings/usb-gadget.c.o \
	$(O)/user/ktests/obj/user/settings/pin-keys.c.o \
	$(O)/user/ktests/obj/user/settings/ui.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,settings_selftest_main)
ktests-aggregates += $(O)/user/ktests/settings-selftest.o
ktests-libs += $(O)/user/libnotification.a
ktests-libs += $(O)/user/libconf.so $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/screen-test.o:  $(O)/user/ktests/obj/user/screen-test/main.c.o $(O)/user/ktests/obj/user/screen-test/ui.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,screen_test_main)
ktests-aggregates += $(O)/user/ktests/screen-test.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/desktop-shell-production-accessibility-selftest.o:  $(O)/user/ktests/obj/user/desktop-shell/tests/production-accessibility-selftest.c.o $(O)/user/ktests/obj/user/desktop-shell/production-accessibility.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,desktop_shell_production_accessibility_selftest_main)
ktests-aggregates += $(O)/user/ktests/desktop-shell-production-accessibility-selftest.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/crypto-test.o:  $(O)/user/ktests/obj/user/crypto-test/main.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,crypto_test_main)
ktests-aggregates += $(O)/user/ktests/crypto-test.o

$(O)/user/ktests/confmgr-selftest.o:  $(O)/user/ktests/obj/user/confmgr/tests/selftest.c.o $(O)/user/ktests/obj/user/confmgr/model.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,confmgr_selftest_main)
ktests-aggregates += $(O)/user/ktests/confmgr-selftest.o
ktests-libs += $(O)/user/libconf.so $(O)/user/libcjson.so

$(O)/user/ktests/gui-gfx2d-selftest.o:  $(O)/user/ktests/obj/user/gui/tests/gfx2d-selftest.c.o $(O)/user/ktests/obj/user/gui/tests/uncached-selftest.c.o $(O)/user/ktests/obj/user/gui/tests/window-fake.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,gui_gfx2d_selftest_main)
ktests-aggregates += $(O)/user/ktests/gui-gfx2d-selftest.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/pkgd-selftest.o:  $(O)/user/ktests/obj/user/pkgd/tests/selftest.c.o $(O)/user/ktests/obj/user/pkgd/tests/service.c.o $(O)/user/ktests/obj/user/pkgd/tests/snapshot.c.o $(O)/user/ktests/obj/user/pkgd/manifest.c.o $(O)/user/ktests/obj/user/pkgd/archive.c.o $(O)/user/ktests/obj/user/pkgd/security.c.o $(O)/user/ktests/obj/user/pkgd/snapshot.c.o $(O)/user/ktests/obj/user/pkgd/system-image.c.o $(O)/user/ktests/obj/user/gui/app-principal.c.o $(O)/user/libhttp/http.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,pkgd_selftest_main)
ktests-aggregates += $(O)/user/ktests/pkgd-selftest.o
target-flags-user-pkgd-tests-window-selftest.c.o += \
	$(target-flags-user-apphost) -fno-lto
$(O)/user/ktests/pkgd-window-selftest.o: $(O)/user/ktests/obj/user/pkgd/tests/window-selftest.c.o $(O)/user/ktests/obj/user/apphost/window.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,pkgd_window_selftest_main)
ktests-aggregates += $(O)/user/ktests/pkgd-window-selftest.o
ktests-libs += $(O)/user/libguiscript.so $(O)/user/libscript.so \
	$(O)/user/libgui.so $(O)/user/liblvgl.so
ktests-external-objs += $(O)/libs/mxml/mxml-attr.c.o $(O)/libs/mxml/mxml-entity.c.o $(O)/libs/mxml/mxml-file.c.o $(O)/libs/mxml/mxml-get.c.o $(O)/libs/mxml/mxml-index.c.o $(O)/libs/mxml/mxml-node.c.o $(O)/libs/mxml/mxml-private.c.o $(O)/libs/mxml/mxml-search.c.o $(O)/libs/mxml/mxml-set.c.o $(O)/libs/mxml/mxml-string.c.o
ktests-libs += $(O)/user/libcompress.so $(O)/libs/libzip/builtin.a $(O)/user/libcjson.so $(O)/libs/mbedtls/builtin.a $(O)/libs/mxml/builtin.a

gui-shell-prefs-selftest-shell-objs := $(filter %.c.o %.S.o,$(patsubst $(O)/user/%,$(O)/user/ktests/obj/user/%,$(filter-out $(O)/user/desktop-shell/lvgl-main.c.o,$(target-user-desktop-shell))))
gui-shell-prefs-selftest-shell-libs := $(filter %.so %.a,$(target-user-desktop-shell))
$(O)/user/ktests/gui-shell-prefs-selftest.o: \
	$(O)/user/ktests/obj/user/gui/tests/shell-prefs-selftest.c.o \
	$(O)/user/ktests/obj/user/gui/shell-prefs.c.o \
	$(O)/user/ktests/obj/user/gui/tests/window-fake.c.o \
	$(gui-shell-prefs-selftest-shell-objs)
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,gui_shell_prefs_selftest_main)
ktests-aggregates += $(O)/user/ktests/gui-shell-prefs-selftest.o
ktests-libs += $(O)/user/libconf.so $(gui-shell-prefs-selftest-shell-libs)

$(O)/user/ktests/gui-cutout-selftest.o:  $(O)/user/ktests/obj/user/gui/tests/cutout-selftest.c.o $(O)/user/ktests/obj/user/gui/safe-area.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,gui_cutout_selftest_main)
ktests-aggregates += $(O)/user/ktests/gui-cutout-selftest.o
$(O)/user/ktests/ff-eink.o:  $(O)/user/ktests/obj/user/gui/tests/eink-selftest.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,ff_eink_main)
ktests-aggregates += $(O)/user/ktests/ff-eink.o
ktests-libs += $(O)/user/libgui.so

$(O)/user/ktests/gui-rotation-selftest.o:  $(O)/user/ktests/obj/user/gui/tests/rotation-selftest.c.o $(O)/user/ktests/obj/user/gui/rotation-lock.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,gui_rotation_selftest_main)
ktests-aggregates += $(O)/user/ktests/gui-rotation-selftest.o
$(O)/user/ktests/gui-form-factor-selftest.o:  $(O)/user/ktests/obj/user/gui/tests/form-factor-selftest.c.o $(O)/user/ktests/obj/user/gui/form-factor.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,gui_form_factor_selftest_main)
ktests-aggregates += $(O)/user/ktests/gui-form-factor-selftest.o

$(O)/user/ktests/gui-stylus-selftest.o:  $(O)/user/ktests/obj/user/gui/tests/stylus-selftest.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,gui_stylus_selftest_main)
ktests-aggregates += $(O)/user/ktests/gui-stylus-selftest.o

$(O)/user/ktests/gui-css-selftest.o:  $(O)/user/ktests/obj/user/gui/tests/css-selftest.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,gui_css_selftest_main)
ktests-aggregates += $(O)/user/ktests/gui-css-selftest.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/ipcbus-stress.o:  $(O)/user/ktests/obj/user/ipcbus-stress/main.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,ipcbus_stress_main)
ktests-aggregates += $(O)/user/ktests/ipcbus-stress.o

$(O)/user/ktests/screen-test-selftest.o:  $(O)/user/ktests/obj/user/screen-test/tests/selftest.c.o $(O)/user/ktests/obj/user/gui/tests/window-fake.c.o $(O)/user/ktests/obj/user/screen-test/ui.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,screen_test_selftest_main)
ktests-aggregates += $(O)/user/ktests/screen-test-selftest.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/calculator-selftest.o:  $(O)/user/ktests/obj/user/calculator/tests/selftest.c.o $(O)/user/ktests/obj/user/gui/tests/window-fake.c.o $(O)/user/ktests/obj/user/calculator/model.c.o $(O)/user/ktests/obj/user/calculator/keyboard.c.o $(O)/user/ktests/obj/user/calculator/ui.c.o $(O)/user/ktests/obj/user/calculator/script.c.o $(O)/user/ktests/obj/user/calculator/assets.S.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,calculator_selftest_main)
ktests-aggregates += $(O)/user/ktests/calculator-selftest.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so $(O)/user/libguiscript.so $(O)/user/libscript.so

$(O)/user/ktests/libc-tz-selftest.o:  $(O)/user/ktests/obj/user/libc/tests/tz-selftest.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,libc_tz_selftest_main)
ktests-aggregates += $(O)/user/ktests/libc-tz-selftest.o

$(O)/user/ktests/bluetoothd-selftest.o:  $(O)/user/ktests/obj/user/bluetoothd/selftest.c.o $(O)/user/ktests/obj/user/bluetoothd/store.c.o $(O)/user/ktests/obj/user/bluetoothd/address.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,bluetoothd_selftest_main)
ktests-aggregates += $(O)/user/ktests/bluetoothd-selftest.o

ifeq ($(CONFIG_FUSE_FS),y)
$(O)/user/ktests/fuse-hello.o:  $(O)/user/ktests/obj/user/libfuse/hello.c.o $(O)/user/ktests/obj/user/libfuse/hello-main.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,fuse_hello_main)
ktests-aggregates += $(O)/user/ktests/fuse-hello.o
endif

$(O)/user/ktests/gfx2d-scene.o:  $(O)/user/ktests/obj/user/gfx2d-scene/main.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,gfx2d_scene_main)
ktests-aggregates += $(O)/user/ktests/gfx2d-scene.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/xml-demo.o:  $(O)/user/ktests/obj/user/xml-demo/main.c.o $(O)/user/ktests/obj/user/xml-demo/demo.c.o $(O)/user/ktests/obj/user/xml-demo/assets.S.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,xml_demo_main)
ktests-aggregates += $(O)/user/ktests/xml-demo.o
ktests-libs += $(O)/user/libguiscript.so $(O)/user/libscript.so $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/portal-overlay-test.o:  $(O)/user/ktests/obj/user/portal/tests/overlay.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,portal_overlay_test_main)
ktests-aggregates += $(O)/user/ktests/portal-overlay-test.o
ktests-libs += $(O)/user/libgui.so

$(O)/user/ktests/gui-window-client-selftest.o:  $(O)/user/ktests/obj/user/gui/tests/window-client-selftest.c.o $(O)/user/ktests/obj/user/gui/tests/window-fake.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,gui_window_client_selftest_main)
ktests-aggregates += $(O)/user/ktests/gui-window-client-selftest.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/gui-window-configuration-selftest.o: \
	$(O)/user/ktests/obj/user/gui/tests/window-configuration-selftest.c.o \
	$(O)/user/ktests/obj/user/gui/form-factor.c.o \
	$(O)/user/ktests/obj/user/gui/window-configuration.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,gui_window_configuration_selftest_main)
ktests-aggregates += $(O)/user/ktests/gui-window-configuration-selftest.o

$(O)/user/ktests/confd-selftest.o:  $(O)/user/ktests/obj/user/confd/tests/selftest.c.o $(O)/user/ktests/obj/user/confd/tests/boot-item.c.o $(O)/user/ktests/obj/user/confd/tests/boot-item-list.c.o $(O)/user/ktests/obj/user/confd/tests/boot-item-gui.c.o $(O)/user/ktests/obj/user/gui/tests/window-fake.c.o $(O)/user/ktests/obj/user/bootmenu/boot-item.c.o $(O)/user/ktests/obj/user/bootmenu/boot-item-codec.c.o $(O)/user/ktests/obj/user/bootmenu/boot-item-form.c.o $(O)/user/ktests/obj/user/bootmenu/boot-item-store.c.o $(O)/user/ktests/obj/user/bootmenu/boot-item-list.c.o $(O)/user/ktests/obj/user/bootmenu/extra-data.c.o $(O)/user/ktests/obj/user/confd/tests/values.c.o $(O)/user/ktests/obj/user/confd/tests/savedstate.c.o $(O)/user/ktests/obj/user/confd/namespace.c.o $(O)/user/ktests/obj/user/confd/store.c.o $(O)/user/ktests/obj/user/confd/file.c.o $(O)/user/ktests/obj/user/confd/server.c.o $(O)/user/ktests/obj/user/confd/format.c.o $(O)/user/ktests/obj/user/confd/secret.c.o $(O)/user/ktests/obj/user/confd/secret-file.c.o $(O)/user/ktests/obj/user/confd/secret-crypto.c.o $(O)/user/ktests/obj/user/confd/tests/namespaces.c.o $(O)/user/ktests/obj/user/confd/tests/secrets.c.o $(O)/user/ktests/obj/user/gui/shell-prefs.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,confd_selftest_main)
ktests-aggregates += $(O)/user/ktests/confd-selftest.o
$(O)/user/ktests/confd-selftest.o: $(O)/user/ktests/obj/user/bootmgrd/items.c.o
$(O)/user/ktests/confd-selftest.o: $(O)/user/ktests/obj/user/bootmenu/entry.c.o
$(O)/user/ktests/confd-selftest.o: $(O)/user/ktests/obj/user/bootmenu/wire.c.o
$(O)/user/ktests/confd-selftest.o: $(O)/user/ktests/obj/user/confd/savedstate.c.o
$(O)/user/ktests/confd-selftest.o: $(O)/user/ktests/obj/user/confd/policy.c.o \
	$(O)/user/ktests/obj/user/confd/policy-signature.c.o
ktests-libs += $(O)/user/libcjson.so $(O)/user/libyaml.so $(O)/user/libconf.so $(O)/libs/monocypher/builtin.a

$(O)/user/ktests/httpd-selftest.o: $(O)/user/ktests/obj/user/nettools/tests/httpd.c.o $(O)/user/ktests/obj/user/nettools/tests/httpd-server.c.o $(O)/user/ktests/obj/user/nettools/httpd-script.c.o $(O)/user/ktests/obj/user/nettools/httpd-api-http.c.o $(O)/user/ktests/obj/user/nettools/httpd-api-bus.c.o $(O)/user/ktests/obj/user/nettools/httpd-api-conf.c.o $(O)/user/ktests/obj/user/nettools/httpd-api-log.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,httpd_selftest_main)
ktests-aggregates += $(O)/user/ktests/httpd-selftest.o
ktests-libs += $(O)/user/libconf.so

$(O)/user/ktests/text-editor-selftest.o:  $(O)/user/ktests/obj/user/text-editor/tests/main.c.o $(O)/user/ktests/obj/user/text-editor/tests/mock.c.o $(O)/user/ktests/obj/user/text-editor/tests/model-selftest.c.o $(O)/user/ktests/obj/user/text-editor/tests/document-selftest.c.o $(O)/user/ktests/obj/user/text-editor/tests/prompt-selftest.c.o $(O)/user/ktests/obj/user/text-editor/tests/window-selftest.c.o $(O)/user/ktests/obj/user/gui/tests/window-fake.c.o $(O)/user/ktests/obj/user/text-editor/tests/save-selftest.c.o $(O)/user/ktests/obj/user/text-editor/atomic-save.c.o $(O)/user/ktests/obj/user/text-editor/model.c.o $(O)/user/ktests/obj/user/text-editor/history.c.o $(O)/user/ktests/obj/user/text-editor/document.c.o $(O)/user/ktests/obj/user/text-editor/prompt.c.o $(O)/user/ktests/obj/user/text-editor/search.c.o $(O)/user/ktests/obj/user/text-editor/application.c.o $(O)/user/ktests/obj/user/text-editor/labels.c.o $(O)/user/ktests/obj/user/text-editor/posix-backend.c.o $(O)/user/ktests/obj/user/text-editor/surface.c.o $(O)/user/ktests/obj/user/text-editor/ui.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,text_editor_selftest_main)
ktests-aggregates += $(O)/user/ktests/text-editor-selftest.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/dlopen-selftest.o:  $(O)/user/ktests/obj/user/ldso/tests/selftest.c.o $(O)/user/ktests/obj/user/ldso/tests/reloc-selftest.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,dlopen_selftest_main)
ktests-aggregates += $(O)/user/ktests/dlopen-selftest.o

$(O)/user/ktests/ipcbus-bench.o:  $(O)/user/ktests/obj/user/ipcbus-bench/main.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,ipcbus_bench_main)
ktests-aggregates += $(O)/user/ktests/ipcbus-bench.o

$(O)/user/ktests/gui-image-animation-selftest.o:  $(O)/user/ktests/obj/user/gui/tests/image-animation-selftest.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,gui_image_animation_selftest_main)
ktests-aggregates += $(O)/user/ktests/gui-image-animation-selftest.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/xml-demo-selftest.o:  $(O)/user/ktests/obj/user/xml-demo/tests/selftest.c.o $(O)/user/ktests/obj/user/xml-demo/demo.c.o $(O)/user/ktests/obj/user/xml-demo/assets.S.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,xml_demo_selftest_main)
ktests-aggregates += $(O)/user/ktests/xml-demo-selftest.o
ktests-libs += $(O)/user/libguiscript.so $(O)/user/libscript.so $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/assistive-selftest.o:  $(O)/user/ktests/obj/user/assistive/tests/selftest.c.o $(O)/user/ktests/obj/user/gui/tests/window-fake.c.o $(O)/user/ktests/obj/user/assistive/consumer.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,assistive_selftest_main)
ktests-aggregates += $(O)/user/ktests/assistive-selftest.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/desktop-shell-notification-selftest.o:  $(O)/user/ktests/obj/user/desktop-shell/tests/notification-store-selftest.c.o $(O)/user/ktests/obj/user/desktop-shell/notification-store.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,desktop_shell_notification_selftest_main)
ktests-aggregates += $(O)/user/ktests/desktop-shell-notification-selftest.o

$(O)/user/ktests/esysmgr-config-selftest.o:  $(O)/user/ktests/obj/user/esysmgr/tests/config-selftest.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,esysmgr_config_selftest_main)
ktests-aggregates += $(O)/user/ktests/esysmgr-config-selftest.o

$(O)/user/ktests/app-launcher-selftest.o:  $(O)/user/ktests/obj/user/app-launcher/tests/selftest.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,app_launcher_selftest_main)
ktests-aggregates += $(O)/user/ktests/app-launcher-selftest.o
ktests-libs += $(O)/user/app-launcher/builtin.a $(O)/user/libmxml.so $(O)/user/libmime.so

$(O)/user/ktests/ff-launch-entry.o: $(O)/user/ktests/obj/user/desktopd/tests/ff-launch-entry.c.o $(O)/user/ktests/obj/user/desktopd/start-activity.c.o $(O)/user/ktests/obj/user/desktopd/activity-bus.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,ff_launch_entry_main)
ktests-aggregates += $(O)/user/ktests/ff-launch-entry.o
ktests-libs += $(O)/user/app-launcher/builtin.a $(O)/user/libmxml.so $(O)/user/libmime.so

$(O)/user/ktests/delegation-test.o: $(O)/user/ktests/obj/user/ktest/delegation.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,delegation_test_main)
ktests-aggregates += $(O)/user/ktests/delegation-test.o

$(O)/user/ktests/boot-config-selftest.o: $(O)/user/ktests/obj/user/boot-config/tests/selftest.c.o $(O)/user/ktests/obj/user/gui/tests/window-fake.c.o $(O)/user/ktests/obj/user/gui/tests/hive-fixture.c.o $(O)/user/ktests/obj/user/boot-config/ui.c.o $(O)/user/ktests/obj/user/boot-config/store.c.o $(O)/user/ktests/obj/user/boot-config/model.c.o $(O)/user/ktests/obj/user/bootmenu/extra-data.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,boot_config_selftest_main)
ktests-aggregates += $(O)/user/ktests/boot-config-selftest.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so $(O)/user/libbcdedit.so $(O)/user/libhivex.so

ifeq ($(CONFIG_FUSE_FS),y)
$(O)/user/ktests/fuse-passthrough.o:  $(O)/user/ktests/obj/user/libfuse/passthrough.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,fuse_passthrough_main)
ktests-aggregates += $(O)/user/ktests/fuse-passthrough.o
endif

$(O)/user/ktests/gui-activity-selftest.o:  $(O)/user/ktests/obj/user/gui/tests/activity-selftest.c.o $(O)/user/ktests/obj/user/gui/activity.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,gui_activity_selftest_main)
ktests-aggregates += $(O)/user/ktests/gui-activity-selftest.o

window-manager-selftest-src := $(addprefix user/window-manager/, \
	tests/selftest.c tests/scene-ipc.c main.c manager.c scene.c trust.c frame-state.c border-input.c gesture-input.c \
	resize-preview.c snapshot.c icon-pool.c kiosk-policy.c tablet.c tv.c) \
	user/gui/tests/window-fake.c user/atomic-write.c
window-manager-selftest-objects := $(addprefix $(O)/user/ktests/obj/,$(addsuffix .o,$(window-manager-selftest-src)))

$(O)/user/ktests/window-manager-selftest.o: $(window-manager-selftest-objects)
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -Wl,--wrap=wm_state_open,--wrap=wm_state_close,--wrap=aux_lv_window_create \
		-Wl,--wrap=shell_prefs_load,--wrap=shell_prefs_watch -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,window_manager_selftest_main,window_manager_activation_selftest_main,window_manager_tablet_split_selftest_main,window_manager_tablet_float_selftest_main,window_manager_tv_selftest_main)
ktests-aggregates += $(O)/user/ktests/window-manager-selftest.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/ktest.o:  $(O)/user/ktests/obj/user/ktest/main.c.o $(O)/user/ktests/obj/user/ktest/service-creds.c.o $(O)/user/ktests/obj/user/ktest/ipcbus.c.o $(O)/user/ktests/obj/user/ktools/ipcbus-common.c.o $(O)/user/ktests/obj/user/ktest/threads.c.o $(O)/user/ktests/obj/user/ktest/creds.c.o $(O)/user/ktests/obj/user/ktest/fsperm.c.o $(O)/user/ktests/obj/user/ktest/procctl.c.o $(O)/user/ktests/obj/user/ktest/cgroup.c.o $(O)/user/ktests/obj/user/ktest/namespace.c.o $(O)/user/ktests/obj/user/ktest/numa.c.o $(O)/user/ktests/obj/user/ktest/security-p0-priv.c.o $(O)/user/ktests/obj/user/ktest/security-p0-ptrace.c.o $(O)/user/ktests/obj/user/ktest/security-p0-net.c.o $(O)/user/ktests/obj/user/ktest/esysmgr.c.o $(O)/user/ktests/obj/user/ktest/link.c.o $(O)/user/ktests/obj/user/ktest/console.c.o $(O)/user/ktests/obj/user/ktest/boot.c.o $(O)/user/ktests/obj/user/ktest/shcmdsubst.c.o $(O)/user/ktests/obj/user/ktest/tls-schedule.c.o $(O)/user/ktests/obj/user/ktest/syscall-linux.c.o
$(O)/user/ktests/ktest.o:  $(O)/user/ktests/obj/user/ktest/main.c.o $(O)/user/ktests/obj/user/ktest/ipcbus.c.o $(O)/user/ktests/obj/user/ktools/ipcbus-common.c.o $(O)/user/ktests/obj/user/ktest/threads.c.o $(O)/user/ktests/obj/user/ktest/creds.c.o $(O)/user/ktests/obj/user/ktest/fsperm.c.o $(O)/user/ktests/obj/user/ktest/procctl.c.o $(O)/user/ktests/obj/user/ktest/cgroup.c.o $(O)/user/ktests/obj/user/ktest/namespace.c.o $(O)/user/ktests/obj/user/ktest/numa.c.o $(O)/user/ktests/obj/user/ktest/security-p0-priv.c.o $(O)/user/ktests/obj/user/ktest/security-p0-ptrace.c.o $(O)/user/ktests/obj/user/ktest/security-p0-net.c.o $(O)/user/ktests/obj/user/ktest/esysmgr.c.o $(O)/user/ktests/obj/user/ktest/link.c.o $(O)/user/ktests/obj/user/ktest/console.c.o $(O)/user/ktests/obj/user/ktest/boot.c.o $(O)/user/ktests/obj/user/ktest/shcmdsubst.c.o $(O)/user/ktests/obj/user/ktest/tls-schedule.c.o $(O)/user/ktests/obj/user/ktest/syscall-linux.c.o $(O)/user/ktests/obj/user/toolbox/bugreport-file.c.o
$(O)/user/ktests/ktest.o: $(O)/user/ktests/obj/user/ktest/cgroup-writes.c.o
$(O)/user/ktests/ktest.o: $(O)/user/ktests/obj/user/ktest/child-wait.c.o
$(O)/user/ktests/ktest.o: $(O)/user/ktests/obj/user/ktest/fork-code.c.o
$(O)/user/ktests/ktest.o: $(O)/user/ktests/obj/user/ktest/user-cache.c.o
$(O)/user/ktests/ktest.o: $(O)/user/ktests/obj/user/ktest/tty-jobs.c.o
$(O)/user/ktests/ktest.o: $(O)/user/ktests/obj/user/ktest/restart.c.o
$(O)/user/ktests/ktest.o: $(O)/user/ktests/obj/user/ktest/restart-timed.c.o
$(O)/user/ktests/ktest.o: $(O)/user/ktests/obj/user/ktest/transfer.c.o
$(O)/user/ktests/ktest.o: $(O)/user/ktests/obj/user/ktest/restart-file.c.o
$(O)/user/ktests/ktest.o: $(O)/user/ktests/obj/user/ktest/restart-socket.c.o
$(O)/user/ktests/ktest.o: $(O)/user/ktests/obj/user/ktest/restart-poll.c.o
$(O)/user/ktests/ktest.o: $(O)/user/ktests/obj/user/ktest/tcp-ack-loop.c.o
$(O)/user/ktests/ktest.o: $(O)/user/ktests/obj/user/ktest/url-memory.c.o
$(O)/user/ktests/ktest.o: $(O)/user/ktests/obj/user/ktest/libc-abort.c.o
$(O)/user/ktests/ktest.o: $(O)/user/ktests/obj/user/ktest/libc-smash.c.o
$(O)/user/ktests/ktest.o: $(O)/user/ktests/obj/user/ktest/security.c.o
$(O)/user/ktests/ktest.o: $(O)/user/ktests/obj/user/ktest/fat.c.o
$(O)/user/ktests/ktest.o: $(O)/user/ktests/obj/user/ktest/review-cap.c.o
$(O)/user/ktests/ktest.o: $(O)/user/ktests/obj/user/ktest/review-exec.c.o
$(O)/user/ktests/ktest.o: $(O)/user/ktests/obj/user/ktest/review-sched.c.o

$(O)/user/ktests/ktest.o: $(O)/user/ktests/obj/user/ktest/locks.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,ktest_main)
ktests-aggregates += $(O)/user/ktests/ktest.o
ktests-libs += $(O)/user/libyaml.so $(O)/user/libcjson.so
$(O)/user/ktests/window-latency.o: $(O)/user/ktests/obj/user/ktest/window-latency.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,window_latency_main)
ktests-aggregates += $(O)/user/ktests/window-latency.o
$(O)/user/ktests/ktest.o: $(O)/user/ktests/obj/user/ktest/s2idle.c.o
ifeq ($(CONFIG_FUSE_FS),y)
$(O)/user/ktests/ktest.o: $(O)/user/ktests/obj/user/ktest/mount-lock.c.o
$(O)/user/ktests/ktest.o: $(O)/user/ktests/obj/user/ktest/fuse.c.o $(O)/user/ktests/obj/user/ktest/fuse-regress.c.o $(O)/user/ktests/obj/user/ktest/fuse-review.c.o $(O)/user/ktests/obj/user/libfuse/hello.c.o
$(O)/user/ktests/ktest.o: $(O)/user/ktests/obj/user/ktest/toolbox-race.c.o $(O)/user/ktests/obj/user/ktest/tree-race.c.o $(O)/user/ktests/obj/user/file-tree.c.o
$(O)/user/ktests/ktest.o: $(O)/user/ktests/obj/user/ktest/file-manager-race.c.o
ktests-libs += $(O)/user/libfuse3.so
endif

$(O)/user/ktests/imaged-selftest.o:  $(O)/user/ktests/obj/user/imaged/tests/selftest.c.o $(O)/user/ktests/obj/user/imaged/cache.c.o $(O)/user/ktests/obj/user/imaged/server.c.o $(O)/user/ktests/obj/user/imaged/tests/fixtures.S.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,imaged_selftest_main)
ktests-aggregates += $(O)/user/ktests/imaged-selftest.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/desktop-shell-task-preview-selftest.o:  $(O)/user/ktests/obj/user/desktop-shell/tests/task-preview-selftest.c.o $(O)/user/ktests/obj/user/desktop-shell/task-preview.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,desktop_shell_task_preview_selftest_main)
ktests-aggregates += $(O)/user/ktests/desktop-shell-task-preview-selftest.o

$(O)/user/ktests/desktop-shell-taskbar-selftest.o: \
	$(O)/user/ktests/obj/user/desktop-shell/tests/taskbar-selftest.c.o \
	$(O)/user/ktests/obj/user/desktop-shell/taskbar.c.o \
	$(O)/user/ktests/obj/user/desktop-shell/launcher-apps.c.o \
	$(O)/user/ktests/obj/user/desktop-shell/launcher-page.c.o \
	$(O)/user/ktests/obj/user/gui/desktop-entry.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,desktop_shell_taskbar_selftest_main)
ktests-aggregates += $(O)/user/ktests/desktop-shell-taskbar-selftest.o
ktests-libs += $(O)/user/app-launcher/builtin.a $(O)/user/libgui.so $(O)/user/liblvgl.so $(O)/user/libmxml.so $(O)/user/libmime.so

$(O)/user/ktests/touch-test-selftest.o:  $(O)/user/ktests/obj/user/touch-test/tests/selftest.c.o $(O)/user/ktests/obj/user/gui/tests/window-fake.c.o $(O)/user/ktests/obj/user/touch-test/ui.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,touch_test_selftest_main)
ktests-aggregates += $(O)/user/ktests/touch-test-selftest.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/desktop-shell-selftest.o: \
	$(O)/user/ktests/obj/user/desktop-shell/tests/selftest.c.o \
	$(target-user-desktop-shell)
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,desktop_shell_selftest_main)
ktests-aggregates += $(O)/user/ktests/desktop-shell-selftest.o
ktests-libs += $(O)/user/app-launcher/builtin.a $(O)/user/libgui.so $(O)/user/liblvgl.so $(O)/user/libmxml.so $(O)/user/libmime.so

$(O)/user/ktests/kexec-test.o:  $(O)/user/ktests/obj/user/kexec-test/main.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(call objcopy-applet,kexec_test_main)
ktests-aggregates += $(O)/user/ktests/kexec-test.o
ktests-libs += $(O)/libs/libfdt/builtin.a

ifeq ($(ARCH),x86_64)
$(O)/user/ktests/ktest.o: $(O)/user/ktests/obj/user/ktest/x86-context.c.o
endif

ktests-external-objs += $(O)/user/libext4/profile.c.o

$(ktests-aggregates): $(TOPDIR)/user/ktest/tests.mk
