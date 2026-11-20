/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "android-images.h"
#include "io.h"
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int number(const char *s, uint64_t *value)
{
	char *end;
	if (!s || *s < '0' || *s > '9')
		return EINVAL;
	errno = 0;
	*value = strtoull(s, &end, 10);
	return errno || *end ? EINVAL : 0;
}

static int super_cmd(int argc, char **argv)
{
	struct lp_request r = {.output = stdout};
	const char *op = argv[4];
	int rc, fd;

	if (strlen(argv[3]) != 2 || argv[3][0] != '_' ||
	    argv[3][1] < 'a' || argv[3][1] > 'p')
		return EINVAL;
	r.slot = argv[3][1] - 'a';
	if (!strcmp(op, "list") && argc == 5)
		r.action = LP_LIST;
	else if (!strcmp(op, "add") && argc == 7) {
		r.action = LP_ADD;
		r.group = argv[6];
	} else if (!strcmp(op, "remove") && argc == 6)
		r.action = LP_REMOVE;
	else if (!strcmp(op, "remove-group") && argc == 6)
		r.action = LP_REMOVE_GROUP;
	else if (argc == 7 && !number(argv[6], &r.bytes)) {
		if (!strcmp(op, "resize"))
			r.action = LP_RESIZE;
		else if (!strcmp(op, "resize-group"))
			r.action = LP_RESIZE_GROUP;
		else if (!strcmp(op, "add-group"))
			r.action = LP_ADD_GROUP;
		else
			return EINVAL;
	} else
		return EINVAL;
	r.name = argv[5];
	fd = open(argv[2], r.action == LP_LIST ? O_RDONLY : O_RDWR);
	if (fd < 0)
		return errno;
	rc = android_super(fd, &r);
	close(fd);
	return rc;
}

static int vbmeta_cmd(int argc, char **argv)
{
	enum avb_action action;
	uint8_t public_key[8 + 2 * 1024];
	uint32_t locations[64];
	uint64_t indexes[64];
	uint64_t n = 0, flags = 0;
	size_t count = 0;
	int fd = -1, rc;

	if (!strcmp(argv[3], "info") && argc == 4)
		action = AVB_INFO;
	else if (!strcmp(argv[3], "verify") && (argc == 4 || argc == 5)) {
		action = AVB_VERIFY;
		if (argc == 5) {
			fd = open(argv[4], O_RDONLY);
			if (fd < 0)
				return errno;
			rc = image_size(fd, &n, 1);
			if (!rc)
				rc = n > sizeof(public_key) || !n ? EINVAL :
				     image_io(fd, 0, public_key, n, 0);
			close(fd);
			if (rc)
				return rc;
		}
	} else if (!strcmp(argv[3], "flags") && argc == 5 &&
		   !number(argv[4], &flags) && flags <= 3)
		action = AVB_FLAGS;
	else if (!strcmp(argv[3], "rollback") && argc == 4) {
		action = AVB_INFO;
		rc = android_vbmeta_rollback(argv[2], locations, indexes,
					     64, &count);
		if (rc)
			return rc;
		for (size_t i = 0; i < count; i++)
			printf("rollback-index location %u index %llu\n",
			       locations[i], (unsigned long long)indexes[i]);
		return 0;
	}
	else
		return EINVAL;
	fd = open(argv[2], action == AVB_FLAGS ? O_RDWR : O_RDONLY);
	if (fd < 0)
		return errno;
	rc = android_vbmeta(fd, action, flags, n ? public_key : NULL, n, stdout);
	close(fd);
	return rc;
}

int main(int argc, char **argv)
{
	int rc = EINVAL;

	if (geteuid())
		rc = EPERM;
	else if (argc >= 5 && !strcmp(argv[1], "super"))
		rc = super_cmd(argc, argv);
	else if (argc >= 4 && !strcmp(argv[1], "vbmeta"))
		rc = vbmeta_cmd(argc, argv);
	if (rc)
		fprintf(stderr, "android-images: %s\n", strerror(rc));
	return !!rc;
}
