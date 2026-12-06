#define _POSIX_C_SOURCE 200809L
#include <ctype.h>
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <cJSON.h>

struct draft_rule {
	struct draft_rule *next;
	char text[];
};

static const char *field(cJSON *object, const char *name)
{
	cJSON *value = cJSON_GetObjectItemCaseSensitive(object, name);
	return cJSON_IsString(value) ? value->valuestring : NULL;
}

static bool identifier(const char *value, size_t length)
{
	if (!length || !(isalpha((unsigned char)value[0]) || value[0] == '_'))
		return false;
	for (size_t index = 1; index < length; index++)
		if (!(isalnum((unsigned char)value[index]) || value[index] == '_'))
			return false;
	return true;
}

static bool context_type(const char *context, char *type, size_t size)
{
	if (!context)
		return false;
	const char *start = strchr(context, ':');
	if (start)
		start = strchr(start + 1, ':');
	if (!start)
		return false;
	start++;
	const char *end = strchr(start, ':');
	if (!end || (size_t)(end - start) >= size || !identifier(start, end - start))
		return false;
	memcpy(type, start, end - start);
	type[end - start] = 0;
	return true;
}

static int append_rule(cJSON *object, struct draft_rule ***tail, struct draft_rule *head,
		       size_t *skipped)
{
	const char *type = field(object, "type"), *class = field(object, "tclass");
	const char *perms = field(object, "perms");
	char source[128], target[128], normalized[256], line[640];
	size_t used = 0;
	if (!type || strcmp(type, "AVC_DENIED"))
		return 0;
	if (!context_type(field(object, "scontext"), source, sizeof(source)) ||
	    !context_type(field(object, "tcontext"), target, sizeof(target))) {
		(*skipped)++;
		return 0;
	}
	if (!class || !identifier(class, strlen(class)) || !perms)
		return 0;
	while (*perms) {
		while (isspace((unsigned char)*perms))
			perms++;
		if (!*perms)
			break;
		const char *start = perms;
		while (*perms && !isspace((unsigned char)*perms))
			perms++;
		size_t length = perms - start;
		if (!identifier(start, length) || used + length + 2 > sizeof(normalized))
			return 0;
		if (used)
			normalized[used++] = ' ';
		memcpy(normalized + used, start, length);
		used += length;
	}
	if (!used)
		return 0;
	normalized[used] = 0;
	if (snprintf(line, sizeof(line), "allow %s %s:%s { %s };",
		     source, target, class, normalized) >= (int)sizeof(line))
		return 0;
	for (struct draft_rule *rule = head; rule; rule = rule->next)
		if (!strcmp(rule->text, line))
			return 0;
	struct draft_rule *rule = malloc(sizeof(*rule) + strlen(line) + 1);
	if (!rule)
		return -1;
	rule->next = NULL;
	memcpy(rule->text, line, strlen(line) + 1);
	**tail = rule;
	*tail = &rule->next;
	return 0;
}

static int read_audit(FILE *input, struct draft_rule **head, struct draft_rule ***tail,
		      size_t *skipped)
{
	char line[8192];
	while (fgets(line, sizeof(line), input)) {
		if (!strchr(line, '\n') && !feof(input)) {
			int character;
			do {
				character = fgetc(input);
			} while (character != '\n' && character != EOF);
			continue;
		}
		cJSON *object = cJSON_ParseWithOpts(line, NULL, true);
		int result = object ? append_rule(object, tail, *head, skipped) : 0;
		cJSON_Delete(object);
		if (result)
			return result;
	}
	return ferror(input) ? -1 : 0;
}

static bool same_file(const char *left, const char *right)
{
	struct stat first, second;
	if (!strcmp(left, right))
		return true;
	return !stat(left, &first) && !stat(right, &second) &&
		first.st_dev == second.st_dev && first.st_ino == second.st_ino;
}

int audit2allow_main(int argc, char **argv)
{
	const char *output = NULL;
	struct draft_rule *head = NULL, **tail = &head;
	size_t skipped = 0;
	int first = 0, result = 1;
	if (argc >= 2 && !strcmp(argv[0], "-o")) {
		output = argv[1];
		first = 2;
	}
	if (first == argc) {
		fprintf(stderr, "usage: secpolc --audit2allow [-o FILE] LOG...\n");
		return 1;
	}
	for (int index = first; index < argc; index++) {
		if (output && same_file(output, argv[index])) {
			fprintf(stderr, "secpolc: output overlaps audit log\n");
			goto out;
		}
		FILE *input = !strcmp(argv[index], "-") ? stdin : fopen(argv[index], "r");
		if (!input) {
			perror(argv[index]);
			goto out;
		}
		int error = read_audit(input, &head, &tail, &skipped);
		if (input != stdin && fclose(input))
			error = -1;
		if (error) {
			fprintf(stderr, "secpolc: cannot read audit log\n");
			goto out;
		}
	}
	if (skipped)
		fprintf(stderr, "secpolc: skipped %zu AVC records with unknown or invalid contexts\n", skipped);
	FILE *stream = stdout;
	char *temporary = NULL;
	if (output) {
		temporary = malloc(strlen(output) + sizeof(".tmp.XXXXXX"));
		if (!temporary)
			goto out;
		sprintf(temporary, "%s.tmp.XXXXXX", output);
		int fd = mkstemp(temporary);
		stream = fd < 0 ? NULL : fdopen(fd, "w");
		if (!stream) {
			if (fd >= 0) {
				close(fd);
				unlink(temporary);
			}
			perror(output);
			free(temporary);
			goto out;
		}
	}
	bool ok = true;
	for (struct draft_rule *rule = head; rule; rule = rule->next)
		if (fprintf(stream, "%s\n", rule->text) < 0) ok = false;
	if (output) {
		if (fflush(stream) || fsync(fileno(stream))) ok = false;
		if (fclose(stream)) ok = false;
		if (ok && rename(temporary, output)) ok = false;
		if (!ok) unlink(temporary);
		free(temporary);
	} else if (fflush(stream)) ok = false;
	if (!ok) fprintf(stderr, "secpolc: cannot write audit draft\n");
	result = ok ? 0 : 1;
out:
	while (head) {
		struct draft_rule *next = head->next;
		free(head);
		head = next;
	}
	return result;
}
