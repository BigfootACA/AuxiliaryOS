target-user-audiod += $(O)/user/audiod/main.c.o
target-user-audiod += $(O)/user/libauxmedia.so
$(O)/user/audiod.elf: $(target-user-audiod)
audiod: $(O)/user/audiod.elf
.PHONY: audiod

target-user-audiod-selftest += $(O)/user/audiod/selftest.c.o
$(O)/user/audiod-selftest.elf: $(target-user-audiod-selftest)
audiod-selftest: $(O)/user/audiod-selftest.elf
.PHONY: audiod-selftest
