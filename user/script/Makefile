target-user-script-core := $(addprefix $(O)/user/script/,$(addsuffix .c.o,backend value))
$(O)/user/script-core.a: $(target-user-script-core)

target-user-script-js := $(O)/user/script/javascript.c.o
target-flags-user-script += -I$(TOPDIR)/libs/script-math/include

target-user-script-lua := $(O)/user/script/lua.c.o
