user-exec-deps := $(O)/user/libc.so $(O)/user/start.c.o
include $(TOPDIR)/user/libc/Makefile
include $(TOPDIR)/user/init/Makefile
target-user += $(O)/user/start.c.o
target-flags-user += -DUSER
user: $(target-user)
.PHONY: user

$(O)/user/%.elf: $(user-exec-deps)
	@mkdir -p $$(dirname $@)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@FLAGS="$(foreach var,$(shell $(O)/utils/print-folder $@),$(target-flags-$(var)))";\
	$(CCLD) \
		$(default-ccflags) \
		$(default-ldflags) \
		-no-pie \
		-Wl,-e,user_crt_start \
		-Wl,-I,libc.so \
		$${FLAGS} \
		$(O)/user/start.c.o \
		$(filter-out $(user-exec-deps),$^) \
		-lc -L$(O)/user \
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
