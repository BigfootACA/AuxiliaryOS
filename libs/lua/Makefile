# Lua 5.4.8, without OS, I/O or dynamic module loading libraries.
lua-core := lapi lauxlib lbaselib lcode lcorolib lctype ldebug ldo ldump lfunc \
	lgc llex lmem lobject lopcodes lparser lstate lstring lstrlib ltable \
	ltablib ltm lundump lutf8lib lvm lzio
target-libs-lua := $(addprefix $(O)/libs/lua/upstream/,$(addsuffix .c.o,$(lua-core)))
target-flags-libs-lua += -DUSER -fPIC -fno-lto -ffunction-sections -fdata-sections -std=gnu11 -Wno-error \
	-I$(TOPDIR)/libs/script-math/include \
	-include $(TOPDIR)/libs/script-math/include/math-extra.h \
	-include $(TOPDIR)/libs/lua/compat.h
$(target-libs-lua): $(TOPDIR)/libs/lua/Makefile $(TOPDIR)/libs/lua/compat.h
$(O)/libs/lua.a: $(target-libs-lua)
