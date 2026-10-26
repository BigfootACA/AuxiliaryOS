lvgl-demo-root := $(TOPDIR)/libs/lvgl/demos
lvgl-benchmark-demos := \
	$(wildcard $(lvgl-demo-root)/benchmark/assets/*.c) \
	$(lvgl-demo-root)/widgets/lv_demo_widgets.c \
	$(wildcard $(lvgl-demo-root)/widgets/assets/*.c)

target-user-lvgl-benchmark += $(O)/user/lvgl-benchmark/main.c.o
target-user-lvgl-benchmark += $(O)/user/lvgl-benchmark/bench.c.o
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
target-flags-user-lvgl-benchmark-bench.c.o += -Wno-unused-function

$(O)/user/lvgl-benchmark.elf: $(target-user-lvgl-benchmark)
target-user += $(O)/user/lvgl-benchmark.stripped.elf
