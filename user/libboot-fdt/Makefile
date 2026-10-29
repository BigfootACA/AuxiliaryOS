boot-fdt-user-objects := $(O)/user/libboot-fdt/native-linux.c.o

target-flags-kernel-lib-boot-fdt += -DUSER -fPIC

$(O)/user/libboot-fdt/%.c.o: $(TOPDIR)/kernel/lib/boot-fdt/%.c \
		$(O)/include/config.h $(build-options-stamp)
	@mkdir -p $(@D)
	@[ -x $(O)/utils/print-folder ]
	@DST=$$(realpath --relative-to=$(O) $@);\
	echo "  CC      $${DST}";\
	FLAGS="$(foreach var,$(shell $(O)/utils/print-folder $@),$(target-flags-$(var)))";\
	CMD="$(CC) -MMD $(default-incs) $(default-ccflags) $(default-cflags) \
		$${FLAGS} -c $< -o $@";\
	$${CMD}&&echo "$<" "$@" "$${CMD}" >> $(O)/commands.lst

$(O)/user/libboot-fdt.a: $(boot-fdt-user-objects)
target-user += $(O)/user/libboot-fdt.a
