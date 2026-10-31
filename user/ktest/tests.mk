# Test applet aggregates.  Each historical test executable is linked as
# one relocatable object whose local symbols cannot collide with another
# test, and whose main() is renamed to the applet entry point.

$(O)/user/ktests/obj/%.c.o: $(TOPDIR)/%.c $(O)/include/config.h $(build-options-stamp) $(O)/utils/print-folder
	@mkdir -p $(@D)
	@DST=$$(realpath --relative-to=$(O) $@);echo "  CC      $${DST}";\
	FLAGS="$(foreach var,$(shell $(O)/utils/print-folder $(O)/$*.c.o),$(target-flags-$(var)))";\
	$(CC) -MMD $(default-incs) $(default-ccflags) $(default-cflags) $${FLAGS} -fno-lto $(stack-warning-only) -c $< -o $@

$(O)/user/ktests/obj/%.S.o: $(TOPDIR)/%.S $(O)/include/config.h $(build-options-stamp) $(O)/utils/print-folder
	@mkdir -p $(@D)
	@DST=$$(realpath --relative-to=$(O) $@);echo "  CC      $${DST}";\
	FLAGS="$(foreach var,$(shell $(O)/utils/print-folder $(O)/$*.S.o),$(target-flags-$(var)))";\
	$(CC) -MMD $(default-incs) $(default-ccflags) $${FLAGS} -fno-lto $(stack-warning-only) -D_ASM_FILE -c $< -o $@

$(O)/user/ktests/libc-string-selftest.o:  $(O)/user/ktests/obj/user/libc/tests/string-selftest.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=libc_string_selftest_main --keep-global-symbol=libc_string_selftest_main $@
ktests-aggregates += $(O)/user/ktests/libc-string-selftest.o

$(O)/user/ktests/efi-bus-selftest.o:  $(O)/user/ktests/obj/user/efi/tests/selftest.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=efi_bus_selftest_main --keep-global-symbol=efi_bus_selftest_main $@
ktests-aggregates += $(O)/user/ktests/efi-bus-selftest.o

$(O)/user/ktests/calendar-selftest.o:  $(O)/user/ktests/obj/user/calendar/tests/selftest.c.o $(O)/user/ktests/obj/user/gui/tests/window-fake.c.o $(O)/user/ktests/obj/user/calendar/model.c.o $(O)/user/ktests/obj/user/calendar/ui.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=calendar_selftest_main --keep-global-symbol=calendar_selftest_main $@
ktests-aggregates += $(O)/user/ktests/calendar-selftest.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/gui-freetype-selftest.o:  $(O)/user/ktests/obj/user/gui/tests/freetype-selftest.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=gui_freetype_selftest_main --keep-global-symbol=gui_freetype_selftest_main $@
ktests-aggregates += $(O)/user/ktests/gui-freetype-selftest.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/busctl-scale-selftest.o:  $(O)/user/ktests/obj/user/busctl/tests/scale-selftest.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=busctl_scale_selftest_main --keep-global-symbol=busctl_scale_selftest_main $@
ktests-aggregates += $(O)/user/ktests/busctl-scale-selftest.o

$(O)/user/ktests/kvm-test.o:  $(O)/user/ktests/obj/user/kvm-test/main.c.o $(O)/user/ktests/obj/user/kvm-test/power.c.o $(O)/user/ktests/obj/user/kvm-test/interrupt.c.o $(O)/user/ktests/obj/user/kvm-test/vgic.c.o $(O)/user/ktests/obj/user/kvm-test/cpu.c.o $(O)/user/ktests/obj/user/kvm-test/cpu-guest.S.o $(O)/user/ktests/obj/user/kvm-test/vgic-guest.S.o $(O)/user/ktests/obj/user/kvm-test/guest.S.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=kvm_test_main --keep-global-symbol=kvm_test_main $@
ifeq ($(ARCH),arm64)
ktests-aggregates += $(O)/user/ktests/kvm-test.o
endif

$(O)/user/ktests/devctl-selftest.o:  $(O)/user/ktests/obj/user/devctl/tests/selftest.c.o $(O)/user/ktests/obj/user/busctl/value.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=devctl_selftest_main --keep-global-symbol=devctl_selftest_main $@
ktests-aggregates += $(O)/user/ktests/devctl-selftest.o
ktests-libs += $(O)/user/libcjson.so

$(O)/user/ktests/fuse-api-test.o:  $(O)/user/ktests/obj/user/libfuse/api-test.c.o $(O)/user/ktests/obj/user/libfuse/options.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=fuse_api_test_main --keep-global-symbol=fuse_api_test_main $@
ktests-aggregates += $(O)/user/ktests/fuse-api-test.o

$(O)/user/ktests/sve-selftest.o:  $(O)/user/ktests/obj/user/libc/tests/sve-selftest.c.o $(O)/user/ktests/obj/user/libc/tests/sve-state.S.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=sve_selftest_main --keep-global-symbol=sve_selftest_main $@
ifeq ($(ARCH),arm64)
ktests-aggregates += $(O)/user/ktests/sve-selftest.o
endif

$(O)/user/ktests/portal-selftest.o:  $(O)/user/ktests/obj/user/portal/tests/selftest.c.o $(O)/user/ktests/obj/user/portal/protocol.c.o $(O)/user/ktests/obj/user/portal/server.c.o $(O)/user/ktests/obj/user/portal/window.c.o $(O)/user/ktests/obj/user/portal/adb.c.o $(O)/user/ktests/obj/user/portal/credentials.c.o $(O)/user/ktests/obj/user/portal/chooser.c.o $(O)/user/ktests/obj/user/file-manager/path.c.o $(O)/user/ktests/obj/user/desktop-shell/icons.c.o $(O)/user/ktests/obj/user/portal/tests/auth.c.o $(O)/user/ktests/obj/user/gui/tests/window-fake.c.o $(O)/user/ktests/obj/user/notification/protocol.c.o $(O)/user/ktests/obj/user/notification/model.c.o $(O)/user/ktests/obj/user/notification/client.c.o $(O)/user/ktests/obj/user/notification/daemon.c.o $(O)/user/ktests/obj/user/notification/daemon-storage.c.o $(O)/user/ktests/obj/user/notification/window.c.o $(O)/user/ktests/obj/user/desktop-shell/icons.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=portal_selftest_main --keep-global-symbol=portal_selftest_main $@
ktests-aggregates += $(O)/user/ktests/portal-selftest.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so $(O)/libs/mbedtls/builtin.a $(O)/user/libconf.so

$(O)/user/ktests/bcdedit-compat-selftest.o:  $(O)/user/ktests/obj/user/bcdedit/tests/compat.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=bcdedit_compat_selftest_main --keep-global-symbol=bcdedit_compat_selftest_main $@
ktests-aggregates += $(O)/user/ktests/bcdedit-compat-selftest.o
ktests-libs += $(O)/user/libbcdedit.so $(O)/user/libhivex.so

$(O)/user/ktests/hive-parsing.o:  $(O)/user/ktests/obj/user/regedit/tests/hive-parsing.c.o $(O)/user/ktests/obj/user/gui/tests/hive-fixture.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=hive_parsing_main --keep-global-symbol=hive_parsing_main $@
ktests-aggregates += $(O)/user/ktests/hive-parsing.o
ktests-libs += $(O)/user/libhivex.so

$(O)/user/ktests/gui-lvgl-selftest.o:  $(O)/user/ktests/obj/user/gui/tests/lvgl-selftest.c.o $(O)/user/ktests/obj/user/gui/tests/window-fake.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=gui_lvgl_selftest_main --keep-global-symbol=gui_lvgl_selftest_main $@
ktests-aggregates += $(O)/user/ktests/gui-lvgl-selftest.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/touch-test.o:  $(O)/user/ktests/obj/user/touch-test/main.c.o $(O)/user/ktests/obj/user/touch-test/ui.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=touch_test_main --keep-global-symbol=touch_test_main $@
ktests-aggregates += $(O)/user/ktests/touch-test.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/regedit-selftest.o:  $(O)/user/ktests/obj/user/regedit/tests/selftest.c.o $(O)/user/ktests/obj/user/regedit/core.c.o $(O)/user/ktests/obj/user/gui/tests/hive-fixture.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=regedit_selftest_main --keep-global-symbol=regedit_selftest_main $@
ktests-aggregates += $(O)/user/ktests/regedit-selftest.o
ktests-libs += $(O)/user/libhivex.so

$(O)/user/ktests/touch-test-benchmark.o:  $(O)/user/ktests/obj/user/touch-test/tests/benchmark.c.o $(O)/user/ktests/obj/user/gui/tests/window-fake.c.o $(O)/user/ktests/obj/user/touch-test/ui.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=touch_test_benchmark_main --keep-global-symbol=touch_test_benchmark_main $@
ktests-aggregates += $(O)/user/ktests/touch-test-benchmark.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/desktop-session-selftest.o:  $(O)/user/ktests/obj/user/desktop-session/tests/selftest.c.o $(O)/user/ktests/obj/user/desktop-session/tests/output-selftest.c.o $(O)/user/ktests/obj/user/desktop-session/options.c.o $(O)/user/ktests/obj/user/desktop-session/outputs.c.o $(O)/user/ktests/obj/user/desktop-session/supervisor.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=desktop_session_selftest_main --keep-global-symbol=desktop_session_selftest_main $@
ktests-aggregates += $(O)/user/ktests/desktop-session-selftest.o

$(O)/user/ktests/gui-i18n-selftest.o:  $(O)/user/ktests/obj/user/gui/tests/i18n-selftest.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=gui_i18n_selftest_main --keep-global-symbol=gui_i18n_selftest_main $@
ktests-aggregates += $(O)/user/ktests/gui-i18n-selftest.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/image-viewer-selftest.o:  $(O)/user/ktests/obj/user/image-viewer/tests/main.c.o $(O)/user/ktests/obj/user/image-viewer/tests/mock.c.o $(O)/user/ktests/obj/user/image-viewer/tests/decoder-selftest.c.o $(O)/user/ktests/obj/user/image-viewer/tests/model-selftest.c.o $(O)/user/ktests/obj/user/image-viewer/tests/window-selftest.c.o $(O)/user/ktests/obj/user/gui/tests/window-fake.c.o $(O)/user/ktests/obj/user/image-viewer/image.c.o $(O)/user/ktests/obj/user/image-viewer/bmp.c.o $(O)/user/ktests/obj/user/image-viewer/pnm.c.o $(O)/user/ktests/obj/user/image-viewer/png.c.o $(O)/user/ktests/obj/user/image-viewer/jpeg.c.o $(O)/user/ktests/obj/user/image-viewer/model.c.o $(O)/user/ktests/obj/user/image-viewer/posix-backend.c.o $(O)/user/ktests/obj/user/image-viewer/keyboard.c.o $(O)/user/ktests/obj/user/image-viewer/ui.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=image_viewer_selftest_main --keep-global-symbol=image_viewer_selftest_main $@
ktests-aggregates += $(O)/user/ktests/image-viewer-selftest.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/registry-editor-selftest.o:  $(O)/user/ktests/obj/user/registry-editor/tests/selftest.c.o $(O)/user/ktests/obj/user/gui/tests/window-fake.c.o $(O)/user/ktests/obj/user/gui/tests/hive-fixture.c.o $(O)/user/ktests/obj/user/registry-editor/ui.c.o $(O)/user/ktests/obj/user/regedit/core.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=registry_editor_selftest_main --keep-global-symbol=registry_editor_selftest_main $@
ktests-aggregates += $(O)/user/ktests/registry-editor-selftest.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so $(O)/user/libhivex.so

$(O)/user/ktests/lvgl-benchmark.o:  $(O)/user/ktests/obj/user/lvgl-benchmark/main.c.o $(O)/user/ktests/obj/user/lvgl-benchmark/bench.c.o $(O)/user/ktests/obj/user/lvgl-benchmark/report.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=lvgl_benchmark_main --keep-global-symbol=lvgl_benchmark_main $@
ktests-aggregates += $(O)/user/ktests/lvgl-benchmark.o
ktests-external-objs += $(O)/user/lvgl-benchmark/font12.c.o $(O)/user/lvgl-benchmark/font18.c.o $(O)/user/lvgl-benchmark/font24.c.o
ktests-external-objs += $(O)/libs/lvgl/demos/benchmark/assets/img_benchmark_avatar.c.o $(O)/libs/lvgl/demos/benchmark/assets/img_benchmark_cogwheel_alpha256.c.o $(O)/libs/lvgl/demos/benchmark/assets/img_benchmark_cogwheel_argb.c.o $(O)/libs/lvgl/demos/benchmark/assets/img_benchmark_cogwheel_indexed16.c.o $(O)/libs/lvgl/demos/benchmark/assets/img_benchmark_cogwheel_rgb.c.o $(O)/libs/lvgl/demos/benchmark/assets/lv_font_benchmark_montserrat_12_compr_az.c.c.o $(O)/libs/lvgl/demos/benchmark/assets/lv_font_benchmark_montserrat_16_compr_az.c.c.o $(O)/libs/lvgl/demos/benchmark/assets/lv_font_benchmark_montserrat_28_compr_az.c.c.o $(O)/libs/lvgl/demos/widgets/lv_demo_widgets.c.o $(O)/libs/lvgl/demos/widgets/assets/img_clothes.c.o $(O)/libs/lvgl/demos/widgets/assets/img_demo_widgets_avatar.c.o $(O)/libs/lvgl/demos/widgets/assets/img_demo_widgets_needle.c.o $(O)/libs/lvgl/demos/widgets/assets/img_lvgl_logo.c.o
ktests-libs += $(O)/user/liblvgl.so $(O)/user/libgui.so $(O)/user/libcjson.so

$(O)/user/ktests/terminal-selftest.o:  $(O)/user/ktests/obj/user/terminal/tests/selftest.c.o $(O)/user/ktests/obj/user/gui/tests/window-fake.c.o $(O)/user/ktests/obj/user/terminal/screen.c.o $(O)/user/ktests/obj/user/terminal/selection.c.o $(O)/user/ktests/obj/user/terminal/clipboard.c.o $(O)/user/ktests/obj/user/terminal/search.c.o $(O)/user/ktests/obj/user/terminal/keyboard.c.o $(O)/user/ktests/obj/user/terminal/pointer.c.o $(O)/user/ktests/obj/user/terminal/backend-posix.c.o $(O)/user/ktests/obj/user/terminal/serial.c.o $(O)/user/ktests/obj/user/terminal/application.c.o $(O)/user/ktests/obj/user/terminal/accessibility.c.o $(O)/user/ktests/obj/user/terminal/ui.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=terminal_selftest_main --keep-global-symbol=terminal_selftest_main $@
ktests-aggregates += $(O)/user/ktests/terminal-selftest.o
ktests-libs += $(O)/user/libtsm.so $(O)/user/libgui.so $(O)/user/liblvgl.so $(O)/user/libconf.so

$(O)/user/ktests/sshd-session-test.o:  $(O)/user/ktests/obj/user/sshd/tests/session.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=sshd_session_test_main --keep-global-symbol=sshd_session_test_main $@
ktests-aggregates += $(O)/user/ktests/sshd-session-test.o

$(O)/user/ktests/system-monitor-selftest.o:  $(O)/user/ktests/obj/user/system-monitor/tests/selftest.c.o $(O)/user/ktests/obj/user/gui/tests/window-fake.c.o $(O)/user/ktests/obj/user/system-monitor/model.c.o $(O)/user/ktests/obj/user/system-monitor/storage.c.o $(O)/user/ktests/obj/user/system-monitor/backend-proc.c.o $(O)/user/ktests/obj/user/system-monitor/ui.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=system_monitor_selftest_main --keep-global-symbol=system_monitor_selftest_main $@
ktests-aggregates += $(O)/user/ktests/system-monitor-selftest.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/desktop-shell-mobile-history-selftest.o:  $(O)/user/ktests/obj/user/desktop-shell/tests/mobile-history-selftest.c.o $(O)/user/ktests/obj/user/desktop-shell/mobile-history.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=desktop_shell_mobile_history_selftest_main --keep-global-symbol=desktop_shell_mobile_history_selftest_main $@
ktests-aggregates += $(O)/user/ktests/desktop-shell-mobile-history-selftest.o

$(O)/user/ktests/desktop-shell-wallpaper-selftest.o:  $(O)/user/ktests/obj/user/desktop-shell/tests/wallpaper-selftest.c.o $(O)/user/ktests/obj/user/desktop-shell/wallpaper.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=desktop_shell_wallpaper_selftest_main --keep-global-symbol=desktop_shell_wallpaper_selftest_main $@
ktests-aggregates += $(O)/user/ktests/desktop-shell-wallpaper-selftest.o

$(O)/user/ktests/bootmgrd-selftest.o:  $(O)/user/ktests/obj/user/bootmgrd/tests/selftest.c.o $(O)/user/ktests/obj/user/bootmgrd/server.c.o $(O)/user/ktests/obj/user/bootmenu/entry.c.o $(O)/user/ktests/obj/user/bootmenu/wire.c.o $(O)/user/ktests/obj/user/bootmenu/volume.c.o $(O)/user/ktests/obj/user/bootmenu/scan.c.o $(O)/user/ktests/obj/user/bootmenu/backend-bls.c.o $(O)/user/ktests/obj/user/bootmenu/backend-uefi.c.o $(O)/user/ktests/obj/user/bootmenu/boot.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=bootmgrd_selftest_main --keep-global-symbol=bootmgrd_selftest_main $@
ktests-aggregates += $(O)/user/ktests/bootmgrd-selftest.o

$(O)/user/ktests/bcdedit-selftest.o:  $(O)/user/ktests/obj/user/bcdedit/tests/selftest.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=bcdedit_selftest_main --keep-global-symbol=bcdedit_selftest_main $@
ktests-aggregates += $(O)/user/ktests/bcdedit-selftest.o
ktests-libs += $(O)/user/libbcdedit.so $(O)/user/libhivex.so

$(O)/user/ktests/file-manager-selftest.o:  $(O)/user/ktests/obj/user/file-manager/tests/main.c.o $(O)/user/ktests/obj/user/file-manager/tests/path-selftest.c.o $(O)/user/ktests/obj/user/file-manager/tests/model-selftest.c.o $(O)/user/ktests/obj/user/file-manager/tests/controller-selftest.c.o $(O)/user/ktests/obj/user/file-manager/tests/posix-selftest.c.o $(O)/user/ktests/obj/user/file-manager/tests/window-selftest.c.o $(O)/user/ktests/obj/user/gui/tests/window-fake.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=file_manager_selftest_main --keep-global-symbol=file_manager_selftest_main $@
ktests-aggregates += $(O)/user/ktests/file-manager-selftest.o
ktests-libs += $(O)/user/file-manager/builtin.a $(O)/user/app-launcher/builtin.a $(O)/user/libgui.so $(O)/user/liblvgl.so $(O)/user/libmime.so

$(O)/user/ktests/logd-selftest.o:  $(O)/user/ktests/obj/user/logd/tests/selftest.c.o $(O)/user/ktests/obj/user/logd/tests/unix-stream.c.o $(O)/user/ktests/obj/user/logd/tests/fair-writers.c.o $(O)/user/ktests/obj/user/logd/tests/service-lines.c.o $(O)/user/ktests/obj/user/logd/tests/ipcbus-stream.c.o $(O)/user/ktests/obj/user/logd/store.c.o $(O)/user/ktests/obj/user/logd/format.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=logd_selftest_main --keep-global-symbol=logd_selftest_main $@
ktests-aggregates += $(O)/user/ktests/logd-selftest.o
ktests-libs += $(O)/user/libcjson.so

$(O)/user/ktests/desktop-shell-battery-selftest.o:  $(O)/user/ktests/obj/user/desktop-shell/tests/battery-selftest.c.o $(O)/user/ktests/obj/user/desktop-shell/battery.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=desktop_shell_battery_selftest_main --keep-global-symbol=desktop_shell_battery_selftest_main $@
ktests-aggregates += $(O)/user/ktests/desktop-shell-battery-selftest.o

$(O)/user/ktests/gui-gfx2d-bench.o:  $(O)/user/ktests/obj/user/gui/tests/gfx2d-bench.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=gui_gfx2d_bench_main --keep-global-symbol=gui_gfx2d_bench_main $@
ktests-aggregates += $(O)/user/ktests/gui-gfx2d-bench.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/notification-selftest.o:  $(O)/user/ktests/obj/user/notification/tests/selftest.c.o $(O)/user/ktests/obj/user/gui/tests/window-fake.c.o $(O)/user/ktests/obj/user/notification/protocol.c.o $(O)/user/ktests/obj/user/notification/model.c.o $(O)/user/ktests/obj/user/notification/client.c.o $(O)/user/ktests/obj/user/notification/daemon.c.o $(O)/user/ktests/obj/user/notification/daemon-storage.c.o $(O)/user/ktests/obj/user/notification/window.c.o $(O)/user/ktests/obj/user/desktop-shell/icons.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=notification_selftest_main --keep-global-symbol=notification_selftest_main $@
ktests-aggregates += $(O)/user/ktests/notification-selftest.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/kvm-linux-test.o:  $(O)/user/ktests/obj/user/kvm-linux-test/main.c.o $(O)/user/ktests/obj/user/kvm-linux-test/loader.c.o $(O)/user/ktests/obj/user/kvm-linux-test/machine.c.o $(O)/user/ktests/obj/user/kvm-linux-test/vcpu.c.o $(O)/user/ktests/obj/user/kvm-linux-test/uart.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=kvm_linux_test_main --keep-global-symbol=kvm_linux_test_main $@
ifeq ($(ARCH),arm64)
ktests-aggregates += $(O)/user/ktests/kvm-linux-test.o
ktests-libs += $(O)/libs/libfdt/builtin.a

endif

$(O)/user/ktests/sh-selftest.o:  $(O)/user/ktests/obj/user/sh/arithmetic.c.o $(O)/user/ktests/obj/user/sh/arguments.c.o $(O)/user/ktests/obj/user/sh/builtin_test.c.o $(O)/user/ktests/obj/user/sh/builtins.c.o $(O)/user/ktests/obj/user/sh/complete.c.o $(O)/user/ktests/obj/user/sh/eval.c.o $(O)/user/ktests/obj/user/sh/execute.c.o $(O)/user/ktests/obj/user/sh/expand.c.o $(O)/user/ktests/obj/user/sh/interactive.c.o $(O)/user/ktests/obj/user/sh/io.c.o $(O)/user/ktests/obj/user/sh/jobs.c.o $(O)/user/ktests/obj/user/sh/lexer.c.o $(O)/user/ktests/obj/user/sh/parser.c.o $(O)/user/ktests/obj/user/sh/parser_list.c.o $(O)/user/ktests/obj/user/sh/redir.c.o $(O)/user/ktests/obj/user/sh/state.c.o $(O)/user/ktests/obj/user/sh/tests/selftest.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=sh_selftest_main --keep-global-symbol=sh_selftest_main $@
ktests-aggregates += $(O)/user/ktests/sh-selftest.o

$(O)/user/ktests/compress-test.o:  $(O)/user/ktests/obj/user/compress-test/main.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=compress_test_main --keep-global-symbol=compress_test_main $@
ktests-aggregates += $(O)/user/ktests/compress-test.o
ktests-libs += $(O)/user/libcompress.so

$(O)/user/ktests/bootmenu-selftest.o:  $(O)/user/ktests/obj/user/bootmenu/tests/selftest.c.o $(O)/user/ktests/obj/user/bootmenu/entry.c.o $(O)/user/ktests/obj/user/bootmenu/wire.c.o $(O)/user/ktests/obj/user/bootmenu/volume.c.o $(O)/user/ktests/obj/user/bootmenu/scan.c.o $(O)/user/ktests/obj/user/bootmenu/backend-bls.c.o $(O)/user/ktests/obj/user/bootmenu/backend-uefi.c.o $(O)/user/ktests/obj/user/bootmenu/boot.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=bootmenu_selftest_main --keep-global-symbol=bootmenu_selftest_main $@
ktests-aggregates += $(O)/user/ktests/bootmenu-selftest.o

$(O)/user/ktests/confmgr-drop.o:  $(O)/user/ktests/obj/user/confmgr/tests/drop.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=confmgr_drop_main --keep-global-symbol=confmgr_drop_main $@
ktests-aggregates += $(O)/user/ktests/confmgr-drop.o

$(O)/user/ktests/log-viewer-selftest.o:  $(O)/user/ktests/obj/user/log-viewer/tests/selftest.c.o $(O)/user/ktests/obj/user/gui/tests/window-fake.c.o $(O)/user/ktests/obj/user/log-viewer/model.c.o $(O)/user/ktests/obj/user/log-viewer/page.c.o $(O)/user/ktests/obj/user/log-viewer/ui.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=log_viewer_selftest_main --keep-global-symbol=log_viewer_selftest_main $@
ktests-aggregates += $(O)/user/ktests/log-viewer-selftest.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so $(O)/user/libconf.so

$(O)/user/ktests/mount-manager-selftest.o:  $(O)/user/ktests/obj/user/mount-manager/tests/selftest.c.o $(O)/user/ktests/obj/user/mount-manager/model.c.o $(O)/user/ktests/obj/user/toolbox/mount_table.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=mount_manager_selftest_main --keep-global-symbol=mount_manager_selftest_main $@
ktests-aggregates += $(O)/user/ktests/mount-manager-selftest.o

$(O)/user/ktests/gui-xml-selftest.o:  $(O)/user/ktests/obj/user/gui/tests/xml-script-selftest.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=gui_xml_selftest_main --keep-global-symbol=gui_xml_selftest_main $@
ktests-aggregates += $(O)/user/ktests/gui-xml-selftest.o
ktests-libs += $(O)/user/libguiscript.so $(O)/user/libscript.so $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/bluetoothd-secret-selftest.o:  $(O)/user/ktests/obj/user/bluetoothd/secret-selftest.c.o $(O)/user/ktests/obj/user/bluetoothd/store.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=bluetoothd_secret_selftest_main --keep-global-symbol=bluetoothd_secret_selftest_main $@
ktests-aggregates += $(O)/user/ktests/bluetoothd-secret-selftest.o
ktests-libs += $(O)/user/libconf.so

$(O)/user/ktests/gui-accessibility-selftest.o:  $(O)/user/ktests/obj/user/gui/tests/accessibility-selftest.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=gui_accessibility_selftest_main --keep-global-symbol=gui_accessibility_selftest_main $@
ktests-aggregates += $(O)/user/ktests/gui-accessibility-selftest.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/gui-simd-selftest.o:  $(O)/user/ktests/obj/user/gui/tests/simd-selftest.c.o $(O)/user/ktests/obj/user/gui/tests/simd-reference.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=gui_simd_selftest_main --keep-global-symbol=gui_simd_selftest_main $@
ktests-aggregates += $(O)/user/ktests/gui-simd-selftest.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/gui-terminal-protocol-selftest.o:  $(O)/user/ktests/obj/user/gui/tests/terminal-protocol.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=gui_terminal_protocol_selftest_main --keep-global-symbol=gui_terminal_protocol_selftest_main $@
ktests-aggregates += $(O)/user/ktests/gui-terminal-protocol-selftest.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/tcp-mass-stress.o:  $(O)/user/ktests/obj/user/tcp-mass-stress/main.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=tcp_mass_stress_main --keep-global-symbol=tcp_mass_stress_main $@
ktests-aggregates += $(O)/user/ktests/tcp-mass-stress.o

$(O)/user/ktests/wifi-test.o:  $(O)/user/ktests/obj/user/wifi-test/main.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=wifi_test_main --keep-global-symbol=wifi_test_main $@
ktests-aggregates += $(O)/user/ktests/wifi-test.o

$(O)/user/ktests/settings-selftest.o:  $(O)/user/ktests/obj/user/settings/tests/selftest.c.o $(O)/user/ktests/obj/user/gui/tests/window-fake.c.o $(O)/user/ktests/obj/user/settings/model.c.o $(O)/user/ktests/obj/user/settings/storage.c.o $(O)/user/ktests/obj/user/settings/backend-posix.c.o $(O)/user/ktests/obj/user/settings/preferences.c.o $(O)/user/ktests/obj/user/settings/menu.c.o $(O)/user/ktests/obj/user/settings/live-information.c.o $(O)/user/ktests/obj/user/settings/datetime.c.o $(O)/user/ktests/obj/user/settings/services.c.o $(O)/user/ktests/obj/user/settings/bluetooth.c.o $(O)/user/ktests/obj/user/settings/ui.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=settings_selftest_main --keep-global-symbol=settings_selftest_main $@
ktests-aggregates += $(O)/user/ktests/settings-selftest.o
ktests-libs += $(O)/user/libconf.so $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/screen-test.o:  $(O)/user/ktests/obj/user/screen-test/main.c.o $(O)/user/ktests/obj/user/screen-test/ui.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=screen_test_main --keep-global-symbol=screen_test_main $@
ktests-aggregates += $(O)/user/ktests/screen-test.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/desktop-shell-production-accessibility-selftest.o:  $(O)/user/ktests/obj/user/desktop-shell/tests/production-accessibility-selftest.c.o $(O)/user/ktests/obj/user/desktop-shell/production-accessibility.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=desktop_shell_production_accessibility_selftest_main --keep-global-symbol=desktop_shell_production_accessibility_selftest_main $@
ktests-aggregates += $(O)/user/ktests/desktop-shell-production-accessibility-selftest.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/crypto-test.o:  $(O)/user/ktests/obj/user/crypto-test/main.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=crypto_test_main --keep-global-symbol=crypto_test_main $@
ktests-aggregates += $(O)/user/ktests/crypto-test.o

$(O)/user/ktests/confmgr-selftest.o:  $(O)/user/ktests/obj/user/confmgr/tests/selftest.c.o $(O)/user/ktests/obj/user/confmgr/model.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=confmgr_selftest_main --keep-global-symbol=confmgr_selftest_main $@
ktests-aggregates += $(O)/user/ktests/confmgr-selftest.o
ktests-libs += $(O)/user/libconf.so $(O)/user/libcjson.so

$(O)/user/ktests/gui-gfx2d-selftest.o:  $(O)/user/ktests/obj/user/gui/tests/gfx2d-selftest.c.o $(O)/user/ktests/obj/user/gui/tests/uncached-selftest.c.o $(O)/user/ktests/obj/user/gui/tests/window-fake.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=gui_gfx2d_selftest_main --keep-global-symbol=gui_gfx2d_selftest_main $@
ktests-aggregates += $(O)/user/ktests/gui-gfx2d-selftest.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/pkgd-selftest.o:  $(O)/user/ktests/obj/user/pkgd/tests/selftest.c.o $(O)/user/ktests/obj/user/pkgd/tests/service.c.o $(O)/user/ktests/obj/user/pkgd/manifest.c.o $(O)/user/ktests/obj/user/pkgd/archive.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=pkgd_selftest_main --keep-global-symbol=pkgd_selftest_main $@
ktests-aggregates += $(O)/user/ktests/pkgd-selftest.o
ktests-external-objs += $(O)/libs/mxml/mxml-attr.c.o $(O)/libs/mxml/mxml-entity.c.o $(O)/libs/mxml/mxml-file.c.o $(O)/libs/mxml/mxml-get.c.o $(O)/libs/mxml/mxml-index.c.o $(O)/libs/mxml/mxml-node.c.o $(O)/libs/mxml/mxml-private.c.o $(O)/libs/mxml/mxml-search.c.o $(O)/libs/mxml/mxml-set.c.o $(O)/libs/mxml/mxml-string.c.o
ktests-libs += $(O)/user/libcompress.so $(O)/libs/libzip/builtin.a $(O)/user/libcjson.so $(O)/libs/mbedtls/builtin.a $(O)/libs/mxml/builtin.a

$(O)/user/ktests/gui-shell-prefs-selftest.o:  $(O)/user/ktests/obj/user/gui/tests/shell-prefs-selftest.c.o $(O)/user/ktests/obj/user/gui/shell-prefs.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=gui_shell_prefs_selftest_main --keep-global-symbol=gui_shell_prefs_selftest_main $@
ktests-aggregates += $(O)/user/ktests/gui-shell-prefs-selftest.o
ktests-libs += $(O)/user/libconf.so

$(O)/user/ktests/gui-css-selftest.o:  $(O)/user/ktests/obj/user/gui/tests/css-selftest.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=gui_css_selftest_main --keep-global-symbol=gui_css_selftest_main $@
ktests-aggregates += $(O)/user/ktests/gui-css-selftest.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/ipcbus-stress.o:  $(O)/user/ktests/obj/user/ipcbus-stress/main.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=ipcbus_stress_main --keep-global-symbol=ipcbus_stress_main $@
ktests-aggregates += $(O)/user/ktests/ipcbus-stress.o

$(O)/user/ktests/screen-test-selftest.o:  $(O)/user/ktests/obj/user/screen-test/tests/selftest.c.o $(O)/user/ktests/obj/user/gui/tests/window-fake.c.o $(O)/user/ktests/obj/user/screen-test/ui.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=screen_test_selftest_main --keep-global-symbol=screen_test_selftest_main $@
ktests-aggregates += $(O)/user/ktests/screen-test-selftest.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/calculator-selftest.o:  $(O)/user/ktests/obj/user/calculator/tests/selftest.c.o $(O)/user/ktests/obj/user/gui/tests/window-fake.c.o $(O)/user/ktests/obj/user/calculator/model.c.o $(O)/user/ktests/obj/user/calculator/keyboard.c.o $(O)/user/ktests/obj/user/calculator/ui.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=calculator_selftest_main --keep-global-symbol=calculator_selftest_main $@
ktests-aggregates += $(O)/user/ktests/calculator-selftest.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/libc-tz-selftest.o:  $(O)/user/ktests/obj/user/libc/tests/tz-selftest.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=libc_tz_selftest_main --keep-global-symbol=libc_tz_selftest_main $@
ktests-aggregates += $(O)/user/ktests/libc-tz-selftest.o

$(O)/user/ktests/bluetoothd-selftest.o:  $(O)/user/ktests/obj/user/bluetoothd/selftest.c.o $(O)/user/ktests/obj/user/bluetoothd/store.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=bluetoothd_selftest_main --keep-global-symbol=bluetoothd_selftest_main $@
ktests-aggregates += $(O)/user/ktests/bluetoothd-selftest.o

$(O)/user/ktests/fuse-hello.o:  $(O)/user/ktests/obj/user/libfuse/hello.c.o $(O)/user/ktests/obj/user/libfuse/hello-main.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=fuse_hello_main --keep-global-symbol=fuse_hello_main $@
ktests-aggregates += $(O)/user/ktests/fuse-hello.o
ktests-libs += $(O)/user/libfuse3.so

$(O)/user/ktests/gfx2d-scene.o:  $(O)/user/ktests/obj/user/gfx2d-scene/main.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=gfx2d_scene_main --keep-global-symbol=gfx2d_scene_main $@
ktests-aggregates += $(O)/user/ktests/gfx2d-scene.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/xml-demo.o:  $(O)/user/ktests/obj/user/xml-demo/main.c.o $(O)/user/ktests/obj/user/xml-demo/demo.c.o $(O)/user/ktests/obj/user/xml-demo/assets.S.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=xml_demo_main --keep-global-symbol=xml_demo_main $@
ktests-aggregates += $(O)/user/ktests/xml-demo.o
ktests-libs += $(O)/user/libguiscript.so $(O)/user/libscript.so $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/portal-overlay-test.o:  $(O)/user/ktests/obj/user/portal/tests/overlay.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=portal_overlay_test_main --keep-global-symbol=portal_overlay_test_main $@
ktests-aggregates += $(O)/user/ktests/portal-overlay-test.o
ktests-libs += $(O)/user/libgui.so

$(O)/user/ktests/gui-window-client-selftest.o:  $(O)/user/ktests/obj/user/gui/tests/window-client-selftest.c.o $(O)/user/ktests/obj/user/gui/tests/window-fake.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=gui_window_client_selftest_main --keep-global-symbol=gui_window_client_selftest_main $@
ktests-aggregates += $(O)/user/ktests/gui-window-client-selftest.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/confd-selftest.o:  $(O)/user/ktests/obj/user/confd/tests/selftest.c.o $(O)/user/ktests/obj/user/confd/tests/values.c.o $(O)/user/ktests/obj/user/confd/namespace.c.o $(O)/user/ktests/obj/user/confd/store.c.o $(O)/user/ktests/obj/user/confd/file.c.o $(O)/user/ktests/obj/user/confd/server.c.o $(O)/user/ktests/obj/user/confd/format.c.o $(O)/user/ktests/obj/user/confd/secret.c.o $(O)/user/ktests/obj/user/confd/secret-file.c.o $(O)/user/ktests/obj/user/confd/secret-crypto.c.o $(O)/user/ktests/obj/user/confd/tests/namespaces.c.o $(O)/user/ktests/obj/user/confd/tests/secrets.c.o $(O)/user/ktests/obj/user/gui/shell-prefs.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=confd_selftest_main --keep-global-symbol=confd_selftest_main $@
ktests-aggregates += $(O)/user/ktests/confd-selftest.o
ktests-libs += $(O)/user/libcjson.so $(O)/user/libyaml.so $(O)/user/libconf.so

$(O)/user/ktests/httpd-selftest.o: $(O)/user/ktests/obj/user/nettools/tests/httpd.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=httpd_selftest_main --keep-global-symbol=httpd_selftest_main $@
ktests-aggregates += $(O)/user/ktests/httpd-selftest.o
ktests-libs += $(O)/user/libconf.so

$(O)/user/ktests/text-editor-selftest.o:  $(O)/user/ktests/obj/user/text-editor/tests/main.c.o $(O)/user/ktests/obj/user/text-editor/tests/mock.c.o $(O)/user/ktests/obj/user/text-editor/tests/model-selftest.c.o $(O)/user/ktests/obj/user/text-editor/tests/document-selftest.c.o $(O)/user/ktests/obj/user/text-editor/tests/prompt-selftest.c.o $(O)/user/ktests/obj/user/text-editor/tests/window-selftest.c.o $(O)/user/ktests/obj/user/gui/tests/window-fake.c.o $(O)/user/ktests/obj/user/text-editor/model.c.o $(O)/user/ktests/obj/user/text-editor/history.c.o $(O)/user/ktests/obj/user/text-editor/document.c.o $(O)/user/ktests/obj/user/text-editor/prompt.c.o $(O)/user/ktests/obj/user/text-editor/search.c.o $(O)/user/ktests/obj/user/text-editor/application.c.o $(O)/user/ktests/obj/user/text-editor/labels.c.o $(O)/user/ktests/obj/user/text-editor/posix-backend.c.o $(O)/user/ktests/obj/user/text-editor/ui.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=text_editor_selftest_main --keep-global-symbol=text_editor_selftest_main $@
ktests-aggregates += $(O)/user/ktests/text-editor-selftest.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/dlopen-selftest.o:  $(O)/user/ktests/obj/user/ldso/tests/selftest.c.o $(O)/user/ktests/obj/user/ldso/tests/reloc-selftest.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=dlopen_selftest_main --keep-global-symbol=dlopen_selftest_main $@
ktests-aggregates += $(O)/user/ktests/dlopen-selftest.o

$(O)/user/ktests/ipcbus-bench.o:  $(O)/user/ktests/obj/user/ipcbus-bench/main.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=ipcbus_bench_main --keep-global-symbol=ipcbus_bench_main $@
ktests-aggregates += $(O)/user/ktests/ipcbus-bench.o

$(O)/user/ktests/gui-image-animation-selftest.o:  $(O)/user/ktests/obj/user/gui/tests/image-animation-selftest.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=gui_image_animation_selftest_main --keep-global-symbol=gui_image_animation_selftest_main $@
ktests-aggregates += $(O)/user/ktests/gui-image-animation-selftest.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/xml-demo-selftest.o:  $(O)/user/ktests/obj/user/xml-demo/tests/selftest.c.o $(O)/user/ktests/obj/user/xml-demo/demo.c.o $(O)/user/ktests/obj/user/xml-demo/assets.S.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=xml_demo_selftest_main --keep-global-symbol=xml_demo_selftest_main $@
ktests-aggregates += $(O)/user/ktests/xml-demo-selftest.o
ktests-libs += $(O)/user/libguiscript.so $(O)/user/libscript.so $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/assistive-selftest.o:  $(O)/user/ktests/obj/user/assistive/tests/selftest.c.o $(O)/user/ktests/obj/user/gui/tests/window-fake.c.o $(O)/user/ktests/obj/user/assistive/consumer.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=assistive_selftest_main --keep-global-symbol=assistive_selftest_main $@
ktests-aggregates += $(O)/user/ktests/assistive-selftest.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/desktop-shell-notification-selftest.o:  $(O)/user/ktests/obj/user/desktop-shell/tests/notification-store-selftest.c.o $(O)/user/ktests/obj/user/desktop-shell/notification-store.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=desktop_shell_notification_selftest_main --keep-global-symbol=desktop_shell_notification_selftest_main $@
ktests-aggregates += $(O)/user/ktests/desktop-shell-notification-selftest.o

$(O)/user/ktests/app-launcher-selftest.o:  $(O)/user/ktests/obj/user/app-launcher/tests/selftest.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=app_launcher_selftest_main --keep-global-symbol=app_launcher_selftest_main $@
ktests-aggregates += $(O)/user/ktests/app-launcher-selftest.o
ktests-libs += $(O)/user/app-launcher/builtin.a $(O)/user/libmxml.so $(O)/user/libmime.so

$(O)/user/ktests/boot-config-selftest.o:  $(O)/user/ktests/obj/user/boot-config/tests/selftest.c.o $(O)/user/ktests/obj/user/gui/tests/window-fake.c.o $(O)/user/ktests/obj/user/gui/tests/hive-fixture.c.o $(O)/user/ktests/obj/user/boot-config/ui.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=boot_config_selftest_main --keep-global-symbol=boot_config_selftest_main $@
ktests-aggregates += $(O)/user/ktests/boot-config-selftest.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so $(O)/user/libbcdedit.so $(O)/user/libhivex.so

$(O)/user/ktests/fuse-passthrough.o:  $(O)/user/ktests/obj/user/libfuse/passthrough.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=fuse_passthrough_main --keep-global-symbol=fuse_passthrough_main $@
ktests-aggregates += $(O)/user/ktests/fuse-passthrough.o
ktests-libs += $(O)/user/libfuse3.so

$(O)/user/ktests/gui-activity-selftest.o:  $(O)/user/ktests/obj/user/gui/tests/activity-selftest.c.o $(O)/user/ktests/obj/user/gui/activity.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=gui_activity_selftest_main --keep-global-symbol=gui_activity_selftest_main $@
ktests-aggregates += $(O)/user/ktests/gui-activity-selftest.o

$(O)/user/ktests/window-manager-selftest.o:  $(O)/user/ktests/obj/user/window-manager/tests/selftest.c.o $(O)/user/ktests/obj/user/gui/tests/window-fake.c.o $(O)/user/ktests/obj/user/window-manager/manager.c.o $(O)/user/ktests/obj/user/window-manager/frame-state.c.o $(O)/user/ktests/obj/user/window-manager/border-input.c.o $(O)/user/ktests/obj/user/window-manager/resize-preview.c.o $(O)/user/ktests/obj/user/window-manager/snapshot.c.o $(O)/user/ktests/obj/user/window-manager/icon-pool.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=window_manager_selftest_main --keep-global-symbol=window_manager_selftest_main $@
ktests-aggregates += $(O)/user/ktests/window-manager-selftest.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/ktest.o:  $(O)/user/ktests/obj/user/ktest/main.c.o $(O)/user/ktests/obj/user/ktest/ipcbus.c.o $(O)/user/ktests/obj/user/ktools/ipcbus-common.c.o $(O)/user/ktests/obj/user/ktest/threads.c.o $(O)/user/ktests/obj/user/ktest/creds.c.o $(O)/user/ktests/obj/user/ktest/fsperm.c.o $(O)/user/ktests/obj/user/ktest/fuse.c.o $(O)/user/ktests/obj/user/ktest/fuse-regress.c.o $(O)/user/ktests/obj/user/ktest/fuse-review.c.o $(O)/user/ktests/obj/user/ktest/procctl.c.o $(O)/user/ktests/obj/user/ktest/cgroup.c.o $(O)/user/ktests/obj/user/ktest/namespace.c.o $(O)/user/ktests/obj/user/ktest/esysmgr.c.o $(O)/user/ktests/obj/user/ktest/link.c.o $(O)/user/ktests/obj/user/ktest/console.c.o $(O)/user/ktests/obj/user/ktest/boot.c.o $(O)/user/ktests/obj/user/ktest/shcmdsubst.c.o $(O)/user/ktests/obj/user/ktest/tls-schedule.c.o $(O)/user/ktests/obj/user/ktest/syscall-linux.c.o $(O)/user/ktests/obj/user/libfuse/hello.c.o
$(O)/user/ktests/ktest.o:  $(O)/user/ktests/obj/user/ktest/main.c.o $(O)/user/ktests/obj/user/ktest/ipcbus.c.o $(O)/user/ktests/obj/user/ktools/ipcbus-common.c.o $(O)/user/ktests/obj/user/ktest/threads.c.o $(O)/user/ktests/obj/user/ktest/creds.c.o $(O)/user/ktests/obj/user/ktest/fsperm.c.o $(O)/user/ktests/obj/user/ktest/fuse.c.o $(O)/user/ktests/obj/user/ktest/fuse-regress.c.o $(O)/user/ktests/obj/user/ktest/fuse-review.c.o $(O)/user/ktests/obj/user/ktest/procctl.c.o $(O)/user/ktests/obj/user/ktest/cgroup.c.o $(O)/user/ktests/obj/user/ktest/namespace.c.o $(O)/user/ktests/obj/user/ktest/numa.c.o $(O)/user/ktests/obj/user/ktest/esysmgr.c.o $(O)/user/ktests/obj/user/ktest/link.c.o $(O)/user/ktests/obj/user/ktest/console.c.o $(O)/user/ktests/obj/user/ktest/boot.c.o $(O)/user/ktests/obj/user/ktest/shcmdsubst.c.o $(O)/user/ktests/obj/user/ktest/tls-schedule.c.o $(O)/user/ktests/obj/user/ktest/syscall-linux.c.o $(O)/user/ktests/obj/user/libfuse/hello.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=ktest_main --keep-global-symbol=ktest_main $@
ktests-aggregates += $(O)/user/ktests/ktest.o
ktests-libs += $(O)/user/libfuse3.so

$(O)/user/ktests/imaged-selftest.o:  $(O)/user/ktests/obj/user/imaged/tests/selftest.c.o $(O)/user/ktests/obj/user/imaged/cache.c.o $(O)/user/ktests/obj/user/imaged/server.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=imaged_selftest_main --keep-global-symbol=imaged_selftest_main $@
ktests-aggregates += $(O)/user/ktests/imaged-selftest.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/desktop-shell-task-preview-selftest.o:  $(O)/user/ktests/obj/user/desktop-shell/tests/task-preview-selftest.c.o $(O)/user/ktests/obj/user/desktop-shell/task-preview.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=desktop_shell_task_preview_selftest_main --keep-global-symbol=desktop_shell_task_preview_selftest_main $@
ktests-aggregates += $(O)/user/ktests/desktop-shell-task-preview-selftest.o

$(O)/user/ktests/touch-test-selftest.o:  $(O)/user/ktests/obj/user/touch-test/tests/selftest.c.o $(O)/user/ktests/obj/user/gui/tests/window-fake.c.o $(O)/user/ktests/obj/user/touch-test/ui.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=touch_test_selftest_main --keep-global-symbol=touch_test_selftest_main $@
ktests-aggregates += $(O)/user/ktests/touch-test-selftest.o
ktests-libs += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/ktests/desktop-shell-selftest.o:  $(O)/user/ktests/obj/user/desktop-shell/tests/selftest.c.o $(O)/user/ktests/obj/user/desktop-shell/axis-navigation.c.o $(O)/user/ktests/obj/user/desktop-shell/input-options.c.o $(O)/user/ktests/obj/user/desktop-shell/desktop-list.c.o $(O)/user/ktests/obj/user/desktop-shell/desktop-tabs.c.o $(O)/user/ktests/obj/user/desktop-shell/desktop-shortcuts.c.o $(O)/user/ktests/obj/user/desktop-shell/keyboard-grid.c.o $(O)/user/ktests/obj/user/desktop-shell/launcher-apps.c.o $(O)/user/ktests/obj/user/desktop-shell/launcher-page.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=desktop_shell_selftest_main --keep-global-symbol=desktop_shell_selftest_main $@
ktests-aggregates += $(O)/user/ktests/desktop-shell-selftest.o
ktests-libs += $(O)/user/app-launcher/builtin.a $(O)/user/libgui.so $(O)/user/liblvgl.so $(O)/user/libmxml.so $(O)/user/libmime.so

$(O)/user/ktests/kexec-test.o:  $(O)/user/ktests/obj/user/kexec-test/main.c.o
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) -r -nostdlib -o $@ $(filter %.o,$^)
	@$(OBJCOPY) --redefine-sym main=kexec_test_main --keep-global-symbol=kexec_test_main $@
ktests-aggregates += $(O)/user/ktests/kexec-test.o
ktests-libs += $(O)/libs/libfdt/builtin.a

ifeq ($(ARCH),x86_64)
$(O)/user/ktests/ktest.o: $(O)/user/ktests/obj/user/ktest/x86-context.c.o
endif

ifneq ($(filter x86_64 riscv64 riscv32,$(ARCH)),)
$(ktests-aggregates): OBJCOPY += --globalize-symbol=main
endif
$(ktests-aggregates): $(TOPDIR)/user/ktest/tests.mk
