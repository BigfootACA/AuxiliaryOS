sh-core := \
	$(O)/user/sh/arithmetic.c.o \
	$(O)/user/sh/arguments.c.o \
	$(O)/user/sh/builtin_test.c.o \
	$(O)/user/sh/builtins.c.o \
	$(O)/user/sh/complete.c.o \
	$(O)/user/sh/eval.c.o \
	$(O)/user/sh/execute.c.o \
	$(O)/user/sh/expand.c.o \
	$(O)/user/sh/interactive.c.o \
	$(O)/user/sh/io.c.o \
	$(O)/user/sh/jobs.c.o \
	$(O)/user/sh/lexer.c.o \
	$(O)/user/sh/parser.c.o \
	$(O)/user/sh/parser_list.c.o \
	$(O)/user/sh/redir.c.o \
	$(O)/user/sh/state.c.o
target-user-sh := $(sh-core) $(O)/user/sh/main.c.o
$(O)/user/sh.elf: $(target-user-sh)
target-user += $(O)/user/sh.stripped.elf

target-user-sh-selftest := $(sh-core) $(O)/user/sh/tests/selftest.c.o
$(O)/user/sh-selftest.elf: $(target-user-sh-selftest)
target-user += $(O)/user/sh-selftest.stripped.elf
