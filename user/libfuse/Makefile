target-user-libfuse += $(O)/user/libfuse/session.c.o
target-user-libfuse += $(O)/user/libfuse/highlevel.c.o
target-user-libfuse += $(O)/user/libfuse/options.c.o
$(O)/user/libfuse3.so: $(target-user-libfuse) $(O)/user/libc.so
target-flags-user-libfuse3.so += -Wl,-soname,libfuse3.so
target-user += $(O)/user/libfuse3.stripped.so
target-user-libfuse-helper += $(O)/user/libfuse/helper.c.o
target-user-libfuse-hello += $(O)/user/libfuse/hello.c.o $(O)/user/libfuse/hello-main.c.o
target-user-libfuse-passthrough += $(O)/user/libfuse/passthrough.c.o
target-user-libfuse-api-test += $(O)/user/libfuse/api-test.c.o
