target-user-imaged-core += $(O)/user/imaged/cache.c.o
target-user-imaged-core += $(O)/user/imaged/server.c.o

target-user-imaged += $(O)/user/imaged/main.c.o
target-user-imaged += $(target-user-imaged-core)
target-user-imaged += $(O)/user/libgui.so
target-user-imaged += $(O)/user/liblvgl.so

$(O)/user/imaged.elf: $(target-user-imaged)
target-user += $(O)/user/imaged.stripped.elf

target-user-imaged-selftest += $(O)/user/imaged/tests/selftest.c.o
target-user-imaged-selftest += $(target-user-imaged-core)
target-user-imaged-selftest += $(O)/user/libgui.so
target-user-imaged-selftest += $(O)/user/liblvgl.so

$(O)/user/imaged-selftest.elf: $(target-user-imaged-selftest)
target-user += $(O)/user/imaged-selftest.stripped.elf

imaged-selftest: $(O)/user/imaged-selftest.elf
.PHONY: imaged-selftest
