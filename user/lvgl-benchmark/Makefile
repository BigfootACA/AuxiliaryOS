lvgl-demo-root := $(TOPDIR)/libs/lvgl/demos
lvgl-benchmark-images := \
	$(lvgl-demo-root)/benchmark/assets/img_benchmark_cogwheel_alpha256.c \
	$(lvgl-demo-root)/benchmark/assets/img_benchmark_cogwheel_argb.c \
	$(lvgl-demo-root)/benchmark/assets/img_benchmark_cogwheel_indexed16.c \
	$(lvgl-demo-root)/benchmark/assets/img_benchmark_cogwheel_rgb.c
lvgl-benchmark-demos := \
	$(lvgl-benchmark-images)

target-user-lvgl-benchmark += $(O)/user/lvgl-benchmark/main.c.o
target-user-lvgl-benchmark += $(O)/user/lvgl-benchmark/bench.c.o
target-user-lvgl-benchmark += $(O)/user/lvgl-benchmark/scenes.c.o
target-user-lvgl-benchmark += $(O)/user/lvgl-benchmark/report.c.o
target-user-lvgl-benchmark += $(O)/user/lvgl-benchmark/font12.c.o
target-user-lvgl-benchmark += $(O)/user/lvgl-benchmark/font18.c.o
target-user-lvgl-benchmark += $(O)/user/lvgl-benchmark/font24.c.o
target-user-lvgl-benchmark += $(patsubst $(TOPDIR)/%.c,$(O)/%.c.o,$(lvgl-benchmark-demos))
target-user-lvgl-benchmark += $(O)/user/liblvgl.so
target-user-lvgl-benchmark += $(O)/user/libgui.so
target-user-lvgl-benchmark += $(O)/user/libcjson.so

target-flags-user-lvgl-benchmark += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/user/lvgl-benchmark \
	-I$(TOPDIR)/libs/cjson/upstream \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src
target-flags-libs-lvgl-demos += -I$(TOPDIR)/user/lvgl-benchmark
