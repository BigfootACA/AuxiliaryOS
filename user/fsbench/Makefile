target-user-fsbench += $(O)/user/fsbench/main.c.o
target-user-fsbench += $(O)/user/fsbench/main-entry.c.o
target-user-fsbench += $(O)/user/libcjson.so
target-flags-user-fsbench += -I$(TOPDIR)/libs/cjson/upstream
target-flags-user-fsbench += -fno-lto
$(O)/user/fsbench.elf: $(target-user-fsbench)
target-user += $(O)/user/fsbench.stripped.elf

target-user-fsbench-init += $(O)/user/fsbench/init.c.o
target-user-fsbench-init += $(O)/user/fsbench/main.c.o
target-user-fsbench-init += $(O)/libs/cjson/upstream/cJSON.c.o
target-user-fsbench-init += $(O)/user/libcjson.so
target-flags-libs-cjson-upstream-cJSON.c.o += -fPIC -fno-lto
target-flags-user-fsbench-init += -fPIC -fno-lto
$(O)/user/fsbench-init.elf: $(target-user-fsbench-init) $(O)/user/start.c.o $(O)/user/libc.so
	@mkdir -p $$(dirname $@)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@FLAGS="$(target-flags-user-fsbench-init) -fPIC -fno-lto";\
	$(CCLD) $(default-ccflags) $(default-cflags) $(user-dyn-ldflags) \
		-Wl,-e,user_start \
		$${FLAGS} \
		$(sort $(filter-out %.a,$(filter-out $(O)/user/libc.so,$(filter-out %.so,$^)))) \
		$(sort $(filter %.a,$^)) \
		-L$(O)/user -Wl,--rpath-link,$(O)/user \
		$(O)/user/libc.so $(default-libs) -o $@
target-user += $(O)/user/fsbench-init.stripped.elf
