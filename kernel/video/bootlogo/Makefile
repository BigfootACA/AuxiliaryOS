$(O)/kernel/video/bootlogo/logo.bin: $(TOPDIR)/data/icons/auxiliaryos-logo.svg $(O)/utils/gen-bootlogo
	@mkdir -p $$(dirname $@)
	@echo "  GEN     $$(realpath --relative-to=$(O) $@)"
	@$(O)/utils/gen-bootlogo $< $@

$(O)/kernel/video/bootlogo/logo.S.o: $(O)/kernel/video/bootlogo/logo.bin
target-flags-kernel-video-bootlogo += -DOUTDIR=$(O)
target-kernel-video-bootlogo += $(O)/kernel/video/bootlogo/logo.S.o
target-kernel-video-bootlogo += $(O)/kernel/video/bootlogo/render.c.o
target-kernel-video-bootlogo += $(O)/kernel/video/bootlogo/splash.c.o
$(O)/kernel/video/bootlogo/builtin.a: $(target-kernel-video-bootlogo)
target-kernel-video += $(O)/kernel/video/bootlogo/builtin.a
