user-exec-deps := $(O)/user/libc.so $(O)/user/start.c.o
include $(TOPDIR)/user/libc/Makefile
include $(TOPDIR)/user/gui/Makefile
include $(TOPDIR)/user/app-launcher/Makefile
include $(TOPDIR)/user/calculator/Makefile
include $(TOPDIR)/user/terminal/Makefile
include $(TOPDIR)/user/file-manager/Makefile
include $(TOPDIR)/user/text-editor/Makefile
include $(TOPDIR)/user/image-viewer/Makefile
include $(TOPDIR)/user/notification/Makefile
include $(TOPDIR)/user/desktop-shell/Makefile
include $(TOPDIR)/user/desktop-session/Makefile
include $(TOPDIR)/user/settings/Makefile
include $(TOPDIR)/user/system-monitor/Makefile
include $(TOPDIR)/user/kinit/Makefile
include $(TOPDIR)/user/ktest/Makefile
include $(TOPDIR)/user/ktools/Makefile
include $(TOPDIR)/user/perf/Makefile
include $(TOPDIR)/user/nettools/Makefile
include $(TOPDIR)/user/toolbox/Makefile
include $(TOPDIR)/user/sh/Makefile
target-user += $(O)/user/start.c.o
target-flags-user += -DUSER
user: $(target-user)
.PHONY: user

# Everything a statically linked program needs: the crt, the libc objects and
# the freestanding helper libraries. Same list libc.so is built from.
user-static-deps := $(target-user-libc)

# The bare-metal ARM linker starts executables at 0x8000, below the user VMA.
ifeq ($(ARCH),arm)
user-exec-ldflags += -Wl,-Ttext-segment=0x10000
endif

# Static link. The kernel has no dynamic loader, so an image carrying a
# PT_INTERP is rejected outright and everything has to be in the image.
$(O)/user/%.elf: $(user-static-deps)
	@mkdir -p $$(dirname $@)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@FLAGS="$(foreach var,$(shell $(O)/utils/print-folder $@),$(target-flags-$(var)))";\
	$(CCLD) \
		$(default-ccflags) \
		$(default-ldflags) \
		-static -no-pie \
		$(user-exec-ldflags) \
		-Wl,-e,user_crt_start \
		$${FLAGS} \
		$(filter-out $(user-static-deps),$^) \
		$(user-static-deps) \
		$(default-libs) \
		-o $@

$(O)/user/%.stripped.elf: $(O)/user/%.elf
	@echo "  STRIP   $$(realpath --relative-to=$(O) $@)"
	@$(STRIP) -o $@ $<

$(O)/user/%.stripped.so: $(O)/user/%.so
	@echo "  STRIP   $$(realpath --relative-to=$(O) $@)"
	@$(STRIP) -o $@ $<

$(O)/user/%.so:
	@mkdir -p $$(dirname $@)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@FLAGS="$(foreach var,$(shell $(O)/utils/print-folder $@),$(target-flags-$(var)))";\
	$(CCLD) \
		$(default-ccflags) \
		$(default-ldflags) \
		-shared \
		$${FLAGS} \
		-Wl,--whole-archive \
		$^ \
		-Wl,--no-whole-archive \
		$(default-libs) \
		-o $@
