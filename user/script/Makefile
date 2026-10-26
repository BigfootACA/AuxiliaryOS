target-user-script-core := $(addprefix $(O)/user/script/,$(addsuffix .c.o,backend value))
$(O)/user/script-core.a: $(target-user-script-core)

target-user-script-js := $(O)/user/script/javascript.c.o
target-flags-user-script += -I$(TOPDIR)/libs/script-math/include

target-user-script-lua := $(O)/user/script/lua.c.o

target-user-script-python := $(O)/user/script/python.c.o
target-flags-user-script += -I$(TOPDIR)/libs/micropython \
	-I$(TOPDIR)/libs/micropython/ports/embed -I$(O)/libs/micropython/embed
target-flags-user-script-python.c.o += -Wno-unused-parameter
$(O)/user/script/python.c.o: $(O)/libs/micropython/embed/genhdr/qstrdefs.generated.h
