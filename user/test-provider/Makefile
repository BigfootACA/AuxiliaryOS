target-user-test-provider += $(addprefix $(O)/user/test-provider/,\
	core.c.o display.c.o topology.c.o policy.c.o input.c.o)
target-user-test-provider += $(O)/user/window-manager/test-provider.c.o
$(O)/user/test-provider.elf: $(target-user-test-provider)
target-user += $(O)/user/test-provider.stripped.elf
