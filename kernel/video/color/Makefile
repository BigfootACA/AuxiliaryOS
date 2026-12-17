target-flags-kernel-video-color-scalar.c.o += $(no-loop-vectorize)
target-kernel-video-color += $(O)/kernel/video/color/24_to_32.c.o
target-kernel-video-color += $(O)/kernel/video/color/32_to_24.c.o
target-kernel-video-color += $(O)/kernel/video/color/32_24_swap.c.o
target-kernel-video-color += $(O)/kernel/video/color/1bit.c.o
target-kernel-video-color += $(O)/kernel/video/color/direct.c.o
target-kernel-video-color += $(O)/kernel/video/color/color.c.o
target-kernel-video-color += $(O)/kernel/video/color/convertor.c.o
target-kernel-video-color += $(O)/kernel/video/color/middle_convert.c.o
target-kernel-video-color += $(O)/kernel/video/color/scalar.c.o
target-kernel-video-color += $(O)/kernel/video/color/benchmark.c.o
ifeq ($(ARCH),arm64)
target-kernel-video-color += $(O)/kernel/video/color/simd-neon.c.o
target-kernel-video-color += $(O)/kernel/video/color/simd-neon-asm.S.o
target-kernel-video-color += $(O)/kernel/video/color/simd-sve.c.o
target-kernel-video-color += $(O)/kernel/video/color/simd-sve-asm.S.o
target-kernel-video-color += $(O)/kernel/video/color/simd-sve2.c.o
target-kernel-video-color += $(O)/kernel/video/color/simd-sve2-asm.S.o
endif
ifeq ($(ARCH),x86_64)
target-kernel-video-color += $(O)/kernel/video/color/simd-x86.c.o
target-kernel-video-color += $(O)/kernel/video/color/simd-x86-asm.S.o
endif
$(O)/kernel/video/color/builtin.a: $(target-kernel-video-color)
target-kernel-video += $(O)/kernel/video/color/builtin.a
