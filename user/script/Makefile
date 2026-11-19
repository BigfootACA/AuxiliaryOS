ifneq ($(tcc-target),)
script-native := c execmem
script-native-libs := $(O)/libs/tinycc.a
target-flags-user-script += -DSCRIPT_NATIVE
endif
script-backend-sources := backend value javascript lua partmgr $(script-native) $(script-wasm)
script-backend-libs := $(O)/libs/quickjs.a $(O)/libs/lua.a $(script-native-libs) \
	$(script-wasm-libs) $(O)/user/libmath.a
script-backend-incs :=
ifeq ($(CONFIG_SCRIPT_MICROPYTHON),y)
script-backend-sources += python
script-backend-libs += $(O)/libs/micropython.a
script-backend-incs += -isystem$(TOPDIR)/libs/micropython \
	-isystem$(TOPDIR)/libs/micropython/upstream/ports/embed -I$(O)/libs/micropython/embed
target-flags-user-script-python.c.o += \
	-Wno-unused-parameter -DMICROPY_ROM_TEXT_COMPRESSION=0 \
	-DMICROPY_PY_SSL_ECDSA_SIGN_ALT=0
$(O)/user/script/python.c.o: $(O)/libs/micropython/embed/genhdr/qstrdefs.generated.h
endif
target-user-script-backend := $(addprefix $(O)/user/script/,$(addsuffix .c.o,$(script-backend-sources)))
target-user-script-backend += $(script-backend-libs)
target-flags-user-script += -fPIC
target-flags-user-script += -DSCRIPT_TEST
target-flags-user-script += -I$(TOPDIR)/libs/lua/upstream -I$(TOPDIR)/libs/quickjs/upstream \
	-I$(TOPDIR)/kernel/lib/math/include -I$(TOPDIR)/libs $(script-backend-incs)
target-flags-user-script.elf += -Wl,--gc-sections
target-flags-user-script-tests-ownership.c.o += -fno-lto

# The CLI, the GUI bridge and tests share one backend and the same interpreter front ends.
$(O)/user/libscript.so: $(target-user-script-backend) \
	$(O)/user/libconf.so $(O)/user/libc.so $(O)/user/libpartmgr.so $(O)/user/libgpt.so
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
