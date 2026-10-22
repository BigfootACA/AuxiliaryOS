target-user-calendar-core += $(O)/user/calendar/model.c.o
target-user-calendar-core += $(O)/user/calendar/ui.c.o

target-flags-user-calendar += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src

target-user-calendar += $(O)/user/calendar/main.c.o
target-user-calendar += $(target-user-calendar-core)
target-user-calendar += $(O)/user/libgui.so
target-user-calendar += $(O)/user/liblvgl.so

$(O)/user/calendar.elf: $(target-user-calendar)
target-user += $(O)/user/calendar.stripped.elf

target-user-calendar-selftest += $(O)/user/calendar/tests/selftest.c.o
target-user-calendar-selftest += $(O)/user/gui/tests/window-fake.c.o
target-user-calendar-selftest += $(target-user-calendar-core)
target-user-calendar-selftest += $(O)/user/libgui.so
target-user-calendar-selftest += $(O)/user/liblvgl.so

$(O)/user/calendar-selftest.elf: $(target-user-calendar-selftest)

calendar-selftest: $(O)/user/calendar-selftest.elf
.PHONY: calendar-selftest
