ifneq ($(tcc-target),)
script-native := c execmem
script-native-libs := $(O)/libs/tinycc.a
target-flags-user-script += -DSCRIPT_NATIVE
endif
target-user-script-backend := \
	$(addprefix $(O)/user/script/,$(addsuffix .c.o,backend value javascript lua python $(script-native) $(script-wasm)))
target-user-script-backend += $(O)/libs/quickjs.a $(O)/libs/lua.a $(O)/libs/micropython.a \
	$(script-native-libs) $(script-wasm-libs) $(O)/user/libmath.a
target-flags-user-script += -fPIC
target-flags-user-script += -DSCRIPT_TEST
target-flags-user-script += -I$(TOPDIR)/libs/lua/upstream -isystem$(TOPDIR)/libs/quickjs/upstream \
	-isystem$(TOPDIR)/libs/micropython \
	-isystem$(TOPDIR)/libs/micropython/upstream/ports/embed -I$(O)/libs/micropython/embed \
	-I$(TOPDIR)/kernel/lib/math/include -I$(TOPDIR)/libs
target-flags-user-script.elf += -Wl,--gc-sections
target-flags-user-script-python.c.o += \
	-Wno-unused-parameter -DMICROPY_ROM_TEXT_COMPRESSION=0 \
	-DMICROPY_PY_SSL_ECDSA_SIGN_ALT=0
target-flags-user-script-tests-ownership.c.o += -fno-lto
$(O)/user/script/python.c.o: $(O)/libs/micropython/embed/genhdr/qstrdefs.generated.h

# The CLI, the GUI bridge and tests share one backend and the same interpreter front ends.
$(O)/user/libscript.so: $(target-user-script-backend) \
	$(O)/user/libconf.so $(O)/user/libc.so
target-user += $(O)/user/libscript.stripped.so

target-user-scriptd := $(O)/user/script/main.c.o $(O)/user/script/dispatch.c.o \
	$(O)/user/multicall.c.o $(O)/user/libscript.so
target-user-scriptd += $(O)/user/script/tests/selftest.c.o \
	$(if $(script-native),$(O)/user/script/execmem.c.o)
ifneq ($(script-native),)
script-ownership-object := $(O)/user/script/tests/ownership.local.o
$(script-ownership-object): $(O)/user/script/tests/ownership.c.o
	@echo "  LOCALIZE $<"
	@$(NM) -g --defined-only $< | awk '$$3 != "script_ownership_main" {print $$3}' > $@.sym
	@$(OBJCOPY) --localize-symbols=$@.sym $< $@
target-user-scriptd += $(script-ownership-object) \
	$(O)/user/script/execmem.c.o $(script-native-libs) $(O)/user/libmath.a $(O)/user/libconf.so
endif

$(O)/user/scriptd.elf: $(target-user-scriptd)
target-user += $(O)/user/scriptd.stripped.elf

ifneq ($(script-wasm),)
target-flags-user-script += -DSCRIPT_WASM
endif
