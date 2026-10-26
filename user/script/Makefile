target-user-script := $(addprefix $(O)/user/script/,$(addsuffix .c.o,main backend value javascript lua python))
target-user-script += $(O)/libs/quickjs.a $(O)/libs/lua.a $(O)/libs/micropython.a \
	$(O)/libs/script-math.a $(O)/user/libconf.so
target-flags-user-script += -I$(TOPDIR)/libs/micropython \
	-I$(TOPDIR)/libs/micropython/ports/embed -I$(O)/libs/micropython/embed \
	-I$(TOPDIR)/libs/script-math/include
target-flags-user-script.elf += -Wl,--gc-sections
target-flags-user-script-python.c.o += -Wno-unused-parameter
$(O)/user/script/python.c.o: $(O)/libs/micropython/embed/genhdr/qstrdefs.generated.h
$(O)/user/script.elf: $(target-user-script)
target-user += $(O)/user/script.stripped.elf
