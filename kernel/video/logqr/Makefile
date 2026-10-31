qrcodegen-flags := -DLV_USE_QRCODE=1 -DLV_CONF_SKIP \
	-DLV_ASSERT_HANDLER_INCLUDE=<assert.h> -DLV_ASSERT_HANDLER=abort();
target-flags-kernel-video-logqr += -I$(TOPDIR)/libs/lvgl/src/libs/qrcode \
	-DLV_USE_QRCODE=1 -DLV_CONF_SKIP -DLV_ASSERT_HANDLER_INCLUDE=<assert.h> \
	-DLV_ASSERT_HANDLER=abort();
target-kernel-video-logqr := $(O)/kernel/video/logqr/core.c.o \
	$(O)/kernel/video/logqr/snapshot.c.o $(O)/kernel/video/logqr/logqr.c.o \
	$(O)/kernel/video/logqr/qrcodegen.c.o

$(O)/kernel/video/logqr/qrcodegen.c.o: $(TOPDIR)/libs/lvgl/src/libs/qrcode/qrcodegen.c $(O)/include/config.h $(build-options-stamp)
	@mkdir -p $(@D)
	@echo "  CC      $$(realpath --relative-to=$(O) $@)"
	@CMD="$(CC) -MMD $(default-incs) $(default-ccflags) $(default-cflags) -DKERNEL \
		$(qrcodegen-flags) -c $< -o $@";\
	$${CMD}&&echo "$<" "$@" "$${CMD}" >> $(O)/commands.lst
