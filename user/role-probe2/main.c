#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int write_report(const char *path, const char *line){
	char text[256];
	int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	int n = snprintf(text, sizeof(text), "%s\n", line);

	if (fd < 0 || n <= 0 || (size_t)n >= sizeof(text)) {
		if (fd >= 0)
			close(fd);
		return 1;
	}
	n = write(fd, text, (size_t)n) == n ? 0 : 1;
	close(fd);
	return n;
}

int main(int argc, char **argv){
	char *text = calloc(1, 8192), *line;
	int fd, n;

	if (argc != 3 || !text) {
		free(text);
		return 1;
	}
	fd = open(argv[1], O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		free(text);
		return 1;
	}
	n = read(fd, text, 8191);
	close(fd);
	if (n <= 0) {
		free(text);
		return 1;
	}
	text[n] = 0;
	line = strstr(text, "AuxRole:");
	if (!line) {
		free(text);
		return 1;
	}
	n = 0;
	while (line[n] && line[n] != '\n')
		n++;
	line[n] = 0;
	n = write_report(argv[2], line);
	free(text);
	return n;
}
