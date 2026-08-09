target-user-libc += $(O)/user/start.c.o
target-user-libc += $(O)/user/libc/$(ARCH).S.o
target-user-libc += $(O)/user/libc/start.c.o
target-user-libc += $(O)/user/libc/linux.c.o
target-user-libc += $(O)/user/libc/exit.c.o
target-user-libc += $(O)/user/libc/abort.c.o
target-user-libc += $(O)/user/libc/memory.c.o
target-user-libc += $(O)/user/libc/errno.c.o
target-user-libc += $(O)/user/libc/print.c.o
target-user-libc += $(O)/user/libc/unistd.c.o
target-user-libc += $(O)/user/libc/fs.c.o
target-user-libc += $(O)/user/libc/socket.c.o
target-user-libc += $(O)/user/libc/inet.c.o
target-user-libc += $(O)/user/libc/time.c.o
target-user-libc += $(O)/user/libc/poll.c.o
target-user-libc += $(O)/user/libc/epoll.c.o
target-user-libc += $(O)/user/libc/system.c.o
target-user-libc += $(O)/user/libc/convert.c.o
target-user-libc += $(O)/user/libc/getopt.c.o
target-user-libc += $(O)/user/libc/main.c.o
target-user-libc += $(O)/libc/builtin.a
target-user-libc += $(O)/libs/stb/builtin.a
target-flags-user-libc.so += \
	-Wl,-h,libc.so \
	-Wl,-e,user_crt_start
$(O)/user/libc.so: $(target-user-libc)
target-user += $(O)/user/libc.stripped.so
