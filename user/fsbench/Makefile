target-user-fsbench += $(O)/user/fsbench/main.c.o
target-user-fsbench += $(O)/user/fsbench/main-entry.c.o
target-user-fsbench += $(O)/user/libcjson.so
target-flags-user-fsbench += -I$(TOPDIR)/libs/cjson/upstream
target-flags-user-fsbench += -fno-lto
$(O)/user/fsbench.elf: $(target-user-fsbench)
target-user += $(O)/user/fsbench.stripped.elf
