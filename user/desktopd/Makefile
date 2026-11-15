target-user-desktopd += $(O)/user/desktopd/dispatch.c.o $(O)/user/desktopd/tasks.c.o \
	$(O)/user/desktopd/start-activity.c.o $(O)/user/desktopd/activity-bus.c.o \
	$(O)/user/multicall.c.o
target-user-desktopd += $(sort \
	$(target-user-desktop-session) $(target-user-window-manager) \
	$(target-user-screenshot) $(target-user-desktop-shell) \
	$(target-user-notification-daemon) $(target-user-notify-send) \
	$(target-user-portald) $(target-user-imaged) $(O)/user/app-launcher/builtin.a \
	$(target-user-wallpaperd) \
	$(target-user-assistive) $(target-user-open) $(target-user-app-registry) \
	$(target-user-livewallpaperd))

$(O)/user/desktopd.elf: $(target-user-desktopd) $(O)/user/app-launcher/builtin.a \
	$(O)/user/libmxml.so $(O)/user/libmime.so
target-user += $(O)/user/desktopd.stripped.elf
