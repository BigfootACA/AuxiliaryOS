ifneq ($(tcc-target),)
script-native := c execmem
script-native-libs := $(O)/libs/tinycc.a
target-flags-user-script += -DSCRIPT_NATIVE
endif
target-user-script-backend := \
	$(addprefix $(O)/user/script/,$(addsuffix .c.o,backend value javascript lua python $(script-native) $(script-wasm)))
target-user-script-backend += $(O)/libs/quickjs.a $(O)/libs/lua.a $(O)/libs/micropython.a \
	$(script-native-libs) $(script-wasm-libs) $(O)/libs/script-math.a
target-flags-user-script += -fPIC
target-flags-user-script += -I$(TOPDIR)/libs/lua/upstream -I$(TOPDIR)/libs/quickjs/upstream \
	-I$(TOPDIR)/libs/micropython \
	-I$(TOPDIR)/libs/micropython/upstream/ports/embed -I$(O)/libs/micropython/embed \
	-I$(TOPDIR)/libs/script-math/include -I$(TOPDIR)/libs
target-flags-user-script.elf += -Wl,--gc-sections
target-flags-user-script-python.c.o += -Wno-unused-parameter
$(O)/user/script/python.c.o: $(O)/libs/micropython/embed/genhdr/qstrdefs.generated.h

# The CLI, the GUI bridge and tests share one backend and the same interpreter front ends.
$(O)/user/libscript.so: $(target-user-script-backend) \
	$(O)/user/libconf.so $(O)/user/libc.so
target-user += $(O)/user/libscript.stripped.so

target-user-script := $(O)/user/script/main.c.o $(O)/user/libscript.so
$(O)/user/script.elf: $(target-user-script)
target-user += $(O)/user/script.stripped.elf

target-user-script-selftest := $(O)/user/script/tests/selftest.c.o \
	$(if $(script-native),$(O)/user/script/execmem.c.o)
$(O)/user/script-selftest.elf: $(target-user-script-selftest)
target-user += $(O)/user/script-selftest.stripped.elf

target-user-script-check := $(O)/user/script/tests/runner.c.o \
	$(if $(script-native),$(O)/user/script/execmem.c.o) \
	$(O)/libs/quickjs.a $(O)/libs/lua.a $(O)/libs/micropython.a \
	$(script-native-libs) $(script-wasm-libs) $(O)/libs/script-math.a $(O)/user/libconf.so
target-flags-user-script-tests-runner.c.o += -Wno-unused-parameter
$(O)/user/script/tests/runner.c.o: $(O)/libs/micropython/embed/genhdr/qstrdefs.generated.h
$(O)/user/script-check.elf: $(target-user-script-check)
target-user += $(O)/user/script-check.stripped.elf

ifneq ($(script-native),)
target-user-script-ownership := $(O)/user/script/tests/ownership.c.o \
	$(O)/user/script/execmem.c.o $(script-native-libs) $(O)/libs/script-math.a $(O)/user/libconf.so
$(O)/user/script-ownership.elf: $(target-user-script-ownership)
target-user += $(O)/user/script-ownership.stripped.elf
endif

ifneq ($(script-wasm),)
target-flags-user-script += -DSCRIPT_WASM
endif
