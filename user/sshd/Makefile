target-user-sshd += $(addprefix $(O)/user/sshd/,\
	main.c.o buffer.c.o crypto.c.o packet.c.o keys.c.o kex.c.o auth.c.o channel.c.o group.c.o sftp.c.o tests/protocol.c.o)
target-flags-user-sshd += $(mbedtls-user-flags) \
	-I$(TOPDIR)/libs/monocypher/upstream/src \
	-I$(TOPDIR)/libs/monocypher/upstream/src/optional
target-user-sshd-session-test += $(O)/user/sshd/tests/session.c.o
$(O)/user/sshd-session-test.elf: $(target-user-sshd-session-test)
target-user += $(O)/user/sshd-session-test.stripped.elf
