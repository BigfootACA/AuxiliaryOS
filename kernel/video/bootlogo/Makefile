$(O)/kernel/video/bootlogo/logo.bin: $(TOPDIR)/data/icons/auxiliaryos-logo.svg $(O)/utils/gen-bootlogo
	@mkdir -p $$(dirname $@)
	@echo "  GEN     $$(realpath --relative-to=$(O) $@)"
	@$(O)/utils/gen-bootlogo $< $@

# Half the logo's height: the wordmark is drawn no taller than the logo, and it is wide.
$(O)/kernel/video/bootlogo/wordmark.bin: $(TOPDIR)/data/icons/auxiliaryos-wordmark.svg $(O)/utils/gen-bootlogo
	@mkdir -p $$(dirname $@)
	@echo "  GEN     $$(realpath --relative-to=$(O) $@)"
	@$(O)/utils/gen-bootlogo $< $@ 256

$(O)/kernel/video/bootlogo/logo.S.o: $(O)/kernel/video/bootlogo/logo.bin $(O)/kernel/video/bootlogo/wordmark.bin
target-flags-kernel-video-bootlogo += -DOUTDIR=$(O)
target-kernel-video-bootlogo += $(O)/kernel/video/bootlogo/logo.S.o
target-kernel-video-bootlogo += $(O)/kernel/video/bootlogo/render.c.o
target-kernel-video-bootlogo += $(O)/kernel/video/bootlogo/splash.c.o
$(O)/kernel/video/bootlogo/builtin.a: $(target-kernel-video-bootlogo)
target-kernel-video += $(O)/kernel/video/bootlogo/builtin.a
