target-kernel-drivers-gpu-adreno += $(O)/kernel/drivers/gpu/adreno/gmu-firmware.c.o
target-kernel-drivers-gpu-adreno += $(O)/kernel/drivers/gpu/adreno/gmu-block.c.o
target-kernel-drivers-gpu-adreno += $(O)/kernel/drivers/gpu/adreno/hfi-queue.c.o
target-kernel-drivers-gpu-adreno += $(O)/kernel/drivers/gpu/adreno/hfi.c.o
target-kernel-drivers-gpu-adreno += $(O)/kernel/drivers/gpu/adreno/exec.c.o
target-kernel-drivers-gpu-adreno += $(O)/kernel/drivers/gpu/adreno/catalog.c.o
target-kernel-drivers-gpu-adreno += $(O)/kernel/drivers/gpu/adreno/a630-info.c.o
target-kernel-drivers-gpu-adreno += $(O)/kernel/drivers/gpu/adreno/a690-info.c.o
target-kernel-drivers-gpu-adreno += $(O)/kernel/drivers/gpu/adreno/a8xx.c.o
target-kernel-drivers-gpu-adreno += $(O)/kernel/drivers/gpu/adreno/a830.c.o
target-kernel-drivers-gpu-adreno += $(O)/kernel/drivers/gpu/adreno/a840.c.o
target-kernel-drivers-gpu-adreno += $(O)/kernel/drivers/gpu/adreno/a8xx-config.c.o
target-kernel-drivers-gpu-adreno += $(O)/kernel/drivers/gpu/adreno/a830.dtb.o
target-kernel-drivers-gpu-adreno += $(O)/kernel/drivers/gpu/adreno/a840.dtb.o
target-kernel-drivers-gpu-adreno += $(O)/kernel/drivers/gpu/adreno/a8xx-gmu.c.o
target-kernel-drivers-gpu-adreno += $(O)/kernel/drivers/gpu/adreno/a8xx-resources.c.o
target-kernel-drivers-gpu-adreno += $(O)/kernel/drivers/gpu/adreno/resources.c.o
target-kernel-drivers-gpu-adreno += $(O)/kernel/drivers/gpu/adreno/binding.c.o
target-kernel-drivers-gpu-adreno += $(O)/kernel/drivers/gpu/adreno/platform.c.o
target-kernel-drivers-gpu-adreno += $(O)/kernel/drivers/gpu/adreno/gfx2d.c.o
target-kernel-drivers-gpu-adreno += $(O)/kernel/drivers/gpu/adreno/cache.c.o
target-kernel-drivers-gpu-adreno += $(O)/kernel/drivers/gpu/adreno/import.c.o
target-kernel-drivers-gpu-adreno += $(O)/kernel/drivers/gpu/adreno/render.c.o
target-kernel-drivers-gpu-adreno += $(O)/kernel/drivers/gpu/adreno/a6xx.c.o
target-kernel-drivers-gpu-adreno += $(O)/kernel/drivers/gpu/adreno/hwcg.c.o
target-kernel-drivers-gpu-adreno += $(O)/kernel/drivers/gpu/adreno/a630-hwcg.c.o
target-kernel-drivers-gpu-adreno += $(O)/data/gpu/a630-hwcg.dtb.o
target-kernel-drivers-gpu-adreno += $(O)/kernel/drivers/gpu/adreno/a6xx-gmu.c.o
target-kernel-drivers-gpu-adreno += $(O)/kernel/drivers/gpu/adreno/a6xx-snapshot.c.o
target-kernel-drivers-gpu-adreno += $(O)/kernel/drivers/gpu/adreno/block-gmu.c.o
target-kernel-drivers-gpu-adreno += $(O)/kernel/drivers/gpu/adreno/a7xx.c.o
target-kernel-drivers-gpu-adreno += $(O)/kernel/drivers/gpu/adreno/a740.c.o
target-kernel-drivers-gpu-adreno += $(O)/kernel/drivers/gpu/adreno/a6xx-resources.c.o
target-kernel-drivers-gpu-adreno += $(O)/kernel/drivers/gpu/adreno/a6xx-blit.c.o
target-kernel-drivers-gpu-adreno += $(O)/kernel/drivers/gpu/adreno/screen.c.o
target-kernel-drivers-gpu-adreno += $(O)/kernel/drivers/gpu/adreno/blit2d.c.o
target-kernel-drivers-gpu-adreno += $(O)/kernel/drivers/gpu/adreno/compute.c.o
target-kernel-drivers-gpu-adreno += $(O)/kernel/drivers/gpu/adreno/paint.c.o
target-kernel-drivers-gpu-adreno += $(O)/kernel/drivers/gpu/adreno/shaders/paint.S.o
# The programs of paint.S by name: one that is missing stops the build.
$(O)/kernel/drivers/gpu/adreno/shaders/paint.S.o: $(foreach g,paint- gen6/paint- gen7/paint-,\
	$(patsubst %,$(TOPDIR)/kernel/drivers/gpu/adreno/shaders/$(g)%.bin,0 1 2 3 4 6 7 8 10 11 12 13 14))
target-kernel-drivers-gpu-adreno += $(O)/kernel/drivers/gpu/adreno/hardware-test.c.o
$(O)/kernel/drivers/gpu/adreno/builtin.a: $(target-kernel-drivers-gpu-adreno)
