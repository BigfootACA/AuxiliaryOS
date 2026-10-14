ifeq ($(ARCH),arm64)
target-user-kexec-test += $(O)/user/kexec-test/main.c.o
$(O)/user/kexec-test.elf: $(target-user-kexec-test) $(O)/libs/libfdt/builtin.a
target-user += $(O)/user/kexec-test.stripped.elf
endif
