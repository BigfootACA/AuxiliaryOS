# QuickJS-ng v0.10.1, embedded core only.
target-libs-quickjs := $(addprefix $(O)/libs/quickjs/upstream/,$(addsuffix .c.o,quickjs cutils libregexp libunicode xsum))
quickjs-src := $(O)/libs/quickjs/src
quickjs-patches := $(sort $(wildcard $(TOPDIR)/libs/quickjs/patches/*.patch))
target-flags-libs-quickjs += -DUSER -DNDEBUG -D__wasi__ -D__STDC_NO_ATOMICS__=1 \
	-fPIC -fno-lto -ffunction-sections -fdata-sections -std=gnu11 -Wno-error -Wno-undef \
	-Wno-implicit-fallthrough $(stack-unlimited) \
	-I$(TOPDIR)/kernel/lib/math/include -U__linux__ \
	-include $(TOPDIR)/kernel/lib/math/include/math-extra.h \
	-include $(TOPDIR)/libs/quickjs/compat.h -Wno-unused-parameter
target-flags-libs-quickjs += -isystem $(shell $(CC) -print-file-name=include)
$(quickjs-src)/.stamp: $(TOPDIR)/libs/quickjs/Makefile $(TOPDIR)/libs/quickjs/compat.h \
	$(quickjs-patches) $(wildcard $(TOPDIR)/libs/quickjs/upstream/*.[ch])
	$(guard-output)
	@rm -rf $(quickjs-src)
	@mkdir -p $(quickjs-src)
	@cp $(TOPDIR)/libs/quickjs/upstream/*.[ch] $(quickjs-src)/
	@for p in $(quickjs-patches);do patch -s -d $(quickjs-src) -p1 <$$p||exit;done
	@touch $@
$(quickjs-src)/%: $(quickjs-src)/.stamp ;
$(target-libs-quickjs): $(O)/libs/quickjs/upstream/%.c.o: $(quickjs-src)/%.c $(O)/include/config.h $(build-options-stamp)
	@DIR=$$(dirname $@);mkdir -p $${DIR}
	@DST=$$(realpath --relative-to=$(O) $@);\
	echo "  CC      $${DST}";\
	FLAGS="$(foreach var,$(shell $(O)/utils/print-folder $@),$(target-flags-$(var)))";\
	CMD="$(CC) -MMD $(default-incs) $(default-ccflags) $(default-cflags) $${FLAGS} -c $< -o $@";\
	$${CMD}&&echo "$<" "$@" "$${CMD}" >> $(O)/commands.lst
$(O)/libs/quickjs.a: $(target-libs-quickjs)
