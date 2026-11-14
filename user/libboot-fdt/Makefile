boot-fdt-user-objects := $(O)/user/libboot-fdt/native-linux.c.o
boot-fdt-user-objects += $(O)/user/libboot-fdt/load.c.o
boot-fdt-user-libs := $(O)/user/libboot-fdt.a $(O)/libs/libfdt/builtin.a

target-flags-kernel-lib-boot-fdt += -DUSER -fPIC

define boot-fdt-user-cc
	@mkdir -p $(@D)
	@[ -x $(O)/utils/print-folder ]
	@DST=$$(realpath --relative-to=$(O) $@);\
	echo "  CC      $${DST}";\
	FLAGS="$(foreach var,$(shell $(O)/utils/print-folder $@),$(target-flags-$(var)))";\
	CMD="$(CC) -MMD $(default-incs) $(default-ccflags) $(default-cflags) \
		$${FLAGS} -c $< -o $@";\
	$${CMD}&&echo "$<" "$@" "$${CMD}" >> $(O)/commands.lst
endef

$(O)/user/libboot-fdt/%.c.o: $(TOPDIR)/kernel/lib/boot-fdt/%.c \
		$(O)/include/config.h $(build-options-stamp)
	$(boot-fdt-user-cc)

$(O)/user/libboot-fdt/%.c.o: $(TOPDIR)/user/libboot-fdt/%.c \
		$(O)/include/config.h $(build-options-stamp)
	$(boot-fdt-user-cc)

$(O)/user/libboot-fdt.a: $(boot-fdt-user-objects)
target-user += $(boot-fdt-user-libs)
