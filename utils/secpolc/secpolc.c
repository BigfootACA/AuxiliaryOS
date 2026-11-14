#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700
#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <mbedtls/sha256.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#define MAX_NAMES 256
#define MAX_PERMS 64
#define MAX_RULES 16384
#define MAX_EXPR 64
#define MAX_FILE (16U * 1024U * 1024U)
#define NONE UINT32_MAX

struct name {
	char *text;
};
struct type {
	char *name;
	bool attrs[MAX_NAMES];
};
struct class {
	char *name;
	char *perms[MAX_PERMS];
	unsigned int count;
};
struct boolean {
	char *name;
	bool value;
	bool tunable;
};
struct level {
	char *name;
	bool categories[MAX_NAMES];
};
struct node {
	uint32_t op, arg;
};
struct expr {
	struct node nodes[MAX_EXPR];
	unsigned int count, depth, maxdepth;
};
struct selector {
	bool types[MAX_NAMES], attributes[MAX_NAMES], self, invert;
};
struct rule {
	struct selector source, target;
	unsigned int class_id, kind;
	uint64_t perms;
	struct expr condition;
	bool emit;
	const char *file;
	unsigned int line;
};
struct transition {
	uint32_t kind, source, target, class_id, result;
	char *name;
};
struct constraint {
	uint32_t class_id;
	uint64_t perms;
	struct expr expression;
};
struct context {
	uint32_t kind;
	char *key, *value;
};
struct buffer {
	unsigned char *data;
	size_t length, capacity;
};
static void bytes(struct buffer *buffer, const void *data, size_t length);

static struct type types[MAX_NAMES];
static struct name attrs[MAX_NAMES];
static struct class classes[MAX_NAMES];
static struct boolean booleans[MAX_NAMES];
static struct name categories[MAX_NAMES];
static struct level levels[MAX_NAMES];
static struct rule rules[MAX_RULES];
static struct transition transitions[MAX_RULES];
static struct constraint constraints[MAX_NAMES];
static struct context contexts[MAX_NAMES];
static unsigned int ntypes, nattrs, nclasses, nbools, nrules, ntransitions, nconstraints;
static unsigned int ncategories, nlevels;
static unsigned int ncontexts;
static uint64_t serial;
static bool have_serial;
static const char *input_file;
static unsigned int input_line;
static char *input, *cursor, token[4096];
static bool quoted;
static unsigned int recursion;
static uint64_t work_units;

static _Noreturn void fail(const char *format, ...)
{
	va_list args;
	fprintf(stderr, "%s:%u: ", input_file ? input_file : "secpolc", input_line);
	va_start(args, format);
	vfprintf(stderr, format, args);
	va_end(args);
	fputc('\n', stderr);
	exit(1);
}

static void *allocate(size_t length)
{
	void *result = calloc(1, length ? length : 1);
	if (!result)
		fail("out of memory");
	return result;
}

static void work(void)
{
	if (++work_units > UINT64_C(10000000))
		fail("policy complexity limit exceeded");
}

static char *copy(const char *text)
{
	char *result = strdup(text);
	if (!result)
		fail("out of memory");
	return result;
}

static void next(void)
{
	size_t length = 0;
	quoted = false;
	for (;;) {
		while (isspace((unsigned char)*cursor)) {
			if (*cursor == '\n')
				input_line++;
			cursor++;
		}
		if (*cursor != '#')
			break;
		while (*cursor && *cursor != '\n')
			cursor++;
	}
	if (!*cursor) {
		token[0] = 0;
		return;
	}
	if (*cursor == '"') {
		quoted = true;
		cursor++;
		while (*cursor && *cursor != '"') {
			if (*cursor == '\n')
				fail("newline in string");
			if ((unsigned char)*cursor >= 128)
				fail("non-ASCII string");
			if (length + 1 >= sizeof(token))
				fail("token too long");
			if (*cursor == '\\') {
				cursor++;
				if (*cursor != '\\' && *cursor != '"')
					fail("invalid string escape");
			}
			token[length++] = *cursor++;
		}
		if (*cursor != '"')
			fail("unterminated string");
		cursor++;
	} else if (isalnum((unsigned char)*cursor) || *cursor == '_') {
		while (isalnum((unsigned char)*cursor) || *cursor == '_') {
			if (length + 1 >= sizeof(token))
				fail("token too long");
			token[length++] = *cursor++;
		}
	} else {
		token[length++] = *cursor++;
		if ((token[0] == '=' || token[0] == '!' || token[0] == '&' || token[0] == '|') &&
		    (*cursor == '=' || *cursor == token[0]))
			token[length++] = *cursor++;
	}
	token[length] = 0;
}

static bool accept(const char *text)
{
	if (quoted || strcmp(token, text))
		return false;
	next();
	return true;
}

static void expect(const char *text)
{
	if (!accept(text))
		fail("expected '%s', got '%s'", text, token);
}

static char *identifier(void)
{
	char *result;
	if (quoted || !(isalpha((unsigned char)token[0]) || token[0] == '_'))
		fail("expected identifier, got '%s'", token);
	result = copy(token);
	next();
	return result;
}

static int find_type(const char *name)
{
	for (unsigned int index = 0; index < ntypes; index++)
		if (!strcmp(types[index].name, name))
			return (int)index;
	return -1;
}

static int find_attr(const char *name)
{
	for (unsigned int index = 0; index < nattrs; index++)
		if (!strcmp(attrs[index].text, name))
			return (int)index;
	return -1;
}

static int find_class(const char *name)
{
	for (unsigned int index = 0; index < nclasses; index++)
		if (!strcmp(classes[index].name, name))
			return (int)index;
	return -1;
}

static int find_bool(const char *name)
{
	for (unsigned int index = 0; index < nbools; index++)
		if (!strcmp(booleans[index].name, name))
			return (int)index;
	return -1;
}

static void unique_name(const char *name)
{
	static const char *const variables[] = {"u1", "u2", "t1", "t2", "r1",
					       "r2", "l1", "l2", "h1", "h2"};
	static const char *const reserved[] = {"true", "false", "self", "not", "and",	"or",
					       "xor",  "eq",	"ne",	"dom", "domby", "incomp"};
	for (unsigned int index = 0; index < sizeof(reserved) / sizeof(reserved[0]); index++)
		if (!strcmp(reserved[index], name))
			fail("reserved name '%s'", name);
	for (unsigned int index = 0; index < sizeof(variables) / sizeof(variables[0]); index++)
		if (!strcmp(variables[index], name))
			fail("reserved name '%s'", name);
	if (find_type(name) >= 0 || find_attr(name) >= 0 || find_class(name) >= 0 ||
	    find_bool(name) >= 0)
		fail("duplicate name '%s'", name);
	for (unsigned int index = 0; index < ncategories; index++)
		if (!strcmp(categories[index].text, name))
			fail("duplicate name '%s'", name);
	for (unsigned int index = 0; index < nlevels; index++)
		if (!strcmp(levels[index].name, name))
			fail("duplicate name '%s'", name);
}

static unsigned int class_reference(void)
{
	int found = find_class(token);
	if (quoted || found < 0)
		fail("unknown class '%s'", token);
	next();
	return (unsigned int)found;
}

static unsigned int type_reference(void)
{
	int found = find_type(token);
	if (quoted || found < 0)
		fail("unknown type '%s'", token);
	next();
	return (unsigned int)found;
}

static uint64_t permissions(unsigned int class_id)
{
	struct class *class = &classes[class_id];
	uint64_t mask = 0;
	bool braces = accept("{");
	if (accept("*"))
		mask = class->count == 64 ? UINT64_MAX : (UINT64_C(1) << class->count) - 1;
	else
		do {
			unsigned int index;
			for (index = 0; index < class->count; index++)
				if (!quoted && !strcmp(token, class->perms[index]))
					break;
			if (index == class->count)
				fail("unknown permission '%s' for class '%s'", token, class->name);
			mask |= UINT64_C(1) << index;
			next();
		} while (braces && strcmp(token, "}"));
	if (braces)
		expect("}");
	if (!mask)
		fail("empty permission set");
	return mask;
}

static void selector_item(struct selector *set, bool target)
{
	int index;
	if (!quoted && !strcmp(token, "self")) {
		if (!target)
			fail("self is only valid as a target");
		set->self = true;
		next();
		return;
	}
	index = find_type(token);
	if (index >= 0 && !quoted)
		set->types[index] = true;
	else {
		index = quoted ? -1 : find_attr(token);
		if (index < 0)
			fail("unknown type or attribute '%s'", token);
		set->attributes[index] = true;
	}
	next();
}

static struct selector selector(bool target)
{
	struct selector set = {0};
	bool invert = accept("~"), braces = accept("{");
	if (accept("*")) {
		set.invert = true;
	} else {
		selector_item(&set, target);
		while (braces && strcmp(token, "}"))
			selector_item(&set, target);
	}
	if (braces)
		expect("}");
	if (invert) {
		if (set.self)
			fail("cannot complement self");
		set.invert = !set.invert;
	}
	return set;
}

static bool selector_matches(const struct selector *set, unsigned int type, unsigned int source)
{
	bool matched = set->types[type] || (set->self && type == source);
	work();
	for (unsigned int index = 0; index < nattrs && !matched; index++) {
		work();
		if (set->attributes[index] && types[type].attrs[index])
			matched = true;
	}
	return set->invert ? !matched : matched;
}

static void node(struct expr *expression, uint32_t op, uint32_t arg, unsigned int operands)
{
	if (expression->count >= MAX_EXPR || expression->depth < operands)
		fail("expression too large or invalid");
	expression->depth = expression->depth - operands + 1;
	if (expression->depth > expression->maxdepth)
		expression->maxdepth = expression->depth;
	if (expression->maxdepth > 16)
		fail("expression stack exceeds 16");
	expression->nodes[expression->count++] = (struct node){op, arg};
}

static void append_expr(struct expr *dest, const struct expr *source)
{
	for (unsigned int index = 0; index < source->count; index++) {
		struct node item = source->nodes[index];
		unsigned int operands = item.op == 1 ? 0 : item.op == 2 ? 1 : 2;
		node(dest, item.op, item.arg, operands);
	}
}

struct condition {
	struct expr expr;
	bool constant, value, runtime;
};

static struct condition bool_or(void);

static struct condition bool_primary(void)
{
	struct condition result = {0};
	if (++recursion > MAX_EXPR)
		fail("expression nesting too deep");
	if (accept("!") || accept("not")) {
		result = bool_primary();
		if (result.constant)
			result.value = !result.value;
		else
			node(&result.expr, 2, 0, 1);
	} else if (accept("(")) {
		result = bool_or();
		expect(")");
	} else if (accept("true")) {
		result.constant = true;
		result.value = true;
	} else if (accept("false")) {
		result.constant = true;
		result.value = false;
	} else {
		int index = find_bool(token);
		if (quoted || index < 0)
			fail("unknown boolean or tunable '%s'", token);
		if (booleans[index].tunable) {
			result.constant = true;
			result.value = booleans[index].value;
		} else {
			unsigned int runtime_index = 0;
			for (int item = 0; item < index; item++)
				if (!booleans[item].tunable)
					runtime_index++;
			node(&result.expr, 1, runtime_index, 0);
			result.runtime = true;
		}
		next();
	}
	recursion--;
	return result;
}

static struct condition bool_combine(struct condition left, struct condition right, uint32_t op)
{
	bool runtime = left.runtime || right.runtime;
	if (left.constant && right.constant) {
		bool value = op == 3   ? left.value && right.value
			     : op == 4 ? left.value || right.value
			     : op == 5 ? left.value != right.value
				       : left.value == right.value;
		return (struct condition){.constant = true, .value = value, .runtime = runtime};
	}
	if (left.constant || right.constant) {
		bool value = left.constant ? left.value : right.value;
		struct condition other = left.constant ? right : left;
		if ((op == 3 && !value) || (op == 4 && value))
			return (struct condition){
			    .constant = true, .value = value, .runtime = runtime};
		if ((op == 5 && value) || (op == 6 && !value))
			node(&other.expr, 2, 0, 1);
		other.runtime = runtime;
		return other;
	}
	append_expr(&left.expr, &right.expr);
	node(&left.expr, op, 0, 2);
	left.runtime = runtime;
	return left;
}

static struct condition bool_eq(void)
{
	struct condition result = bool_primary();
	while (accept("eq") || accept("=="))
		result = bool_combine(result, bool_primary(), 6);
	return result;
}

static struct condition bool_and(void)
{
	struct condition result = bool_eq();
	while (accept("and") || accept("&&"))
		result = bool_combine(result, bool_eq(), 3);
	return result;
}

static struct condition bool_xor(void)
{
	struct condition result = bool_and();
	while (accept("xor") || accept("^"))
		result = bool_combine(result, bool_and(), 5);
	return result;
}

static struct condition bool_or(void)
{
	struct condition result = bool_xor();
	while (accept("or") || accept("||"))
		result = bool_combine(result, bool_xor(), 4);
	return result;
}

static unsigned int constraint_variable(const char *name)
{
	static const char *const names[] = {"u1", "u2", "t1", "t2", "r1",
					    "r2", "l1", "l2", "h1", "h2"};
	for (unsigned int index = 0; index < sizeof(names) / sizeof(names[0]); index++)
		if (!strcmp(name, names[index]))
			return index;
	return NONE;
}

static void constraint_or(struct expr *expression);

static unsigned int constraint_operand(struct expr *expression)
{
	unsigned int variable = constraint_variable(token);
	int index;
	if (!quoted && variable != NONE) {
		node(expression, 1, variable, 0);
		next();
		return variable < 2 ? 1 : variable < 4 ? 2 : variable < 6 ? 3 : 4;
	}
	index = quoted ? -1 : find_type(token);
	if (index >= 0)
		node(expression, 2, (uint32_t)index, 0);
	else {
		index = quoted ? -1 : find_attr(token);
		if (index < 0)
			fail("unknown constraint operand '%s'", token);
		node(expression, 3, (uint32_t)index, 0);
	}
	next();
	return 2;
}

static void constraint_primary(struct expr *expression)
{
	unsigned int left, right, op, left_node, right_node;
	if (++recursion > MAX_EXPR)
		fail("expression nesting too deep");
	if (accept("!") || accept("not")) {
		constraint_primary(expression);
		node(expression, 9, 0, 1);
		recursion--;
		return;
	}
	if (accept("(")) {
		constraint_or(expression);
		expect(")");
		recursion--;
		return;
	}
	left_node = expression->count;
	left = constraint_operand(expression);
	if (accept("==") || accept("eq"))
		op = 4;
	else if (accept("!=") || accept("ne"))
		op = 5;
	else if (accept("dom"))
		op = 6;
	else if (accept("domby"))
		op = 7;
	else if (accept("incomp"))
		op = 8;
	else
		fail("expected constraint comparison");
	right_node = expression->count;
	right = constraint_operand(expression);
	if (left != right || (op >= 6 && left != 4))
		fail("incompatible constraint operands");
	if (left == 2 && expression->nodes[left_node].op != 1 &&
	    expression->nodes[right_node].op != 1)
		fail("type constraint requires a variable");
	node(expression, op, 0, 2);
	recursion--;
}

static void constraint_and(struct expr *expression)
{
	constraint_primary(expression);
	while (accept("and") || accept("&&")) {
		constraint_primary(expression);
		node(expression, 10, 0, 2);
	}
}

static void constraint_or(struct expr *expression)
{
	constraint_and(expression);
	while (accept("or") || accept("||")) {
		constraint_and(expression);
		node(expression, 11, 0, 2);
	}
}

static void parse_statements(struct condition parent, bool in_block, bool check_branch);

static void parse_declaration(const char *keyword)
{
	if (!strcmp(keyword, "policy_serial")) {
		char *end;
		unsigned long long value;
		if (have_serial || quoted || !isdigit((unsigned char)token[0]))
			fail("invalid or duplicate policy_serial");
		errno = 0;
		value = strtoull(token, &end, 10);
		if (errno || *end || !value)
			fail("invalid policy serial '%s'", token);
		serial = value;
		have_serial = true;
		next();
		expect(";");
	} else if (!strcmp(keyword, "attribute")) {
		char *name = identifier();
		unique_name(name);
		if (nattrs == MAX_NAMES)
			fail("too many attributes");
		attrs[nattrs++].text = name;
		expect(";");
	} else if (!strcmp(keyword, "type")) {
		char *name = identifier();
		unique_name(name);
		if (ntypes == MAX_NAMES)
			fail("too many types");
		types[ntypes].name = name;
		while (accept(",")) {
			int index = quoted ? -1 : find_attr(token);
			if (index < 0)
				fail("unknown attribute '%s'", token);
			if (types[ntypes].attrs[index])
				fail("duplicate attribute '%s'", token);
			types[ntypes].attrs[index] = true;
			next();
		}
		ntypes++;
		expect(";");
	} else if (!strcmp(keyword, "class")) {
		char *name = identifier();
		struct class *class;
		unique_name(name);
		for (unsigned int index = 0; index < nclasses; index++)
			if (!strcasecmp(classes[index].name, name))
				fail("class header name collision '%s'", name);
		if (nclasses == MAX_NAMES)
			fail("too many classes");
		class = &classes[nclasses++];
		class->name = name;
		expect("{");
		while (strcmp(token, "}")) {
			char *perm = identifier();
			if (class->count == MAX_PERMS)
				fail("too many permissions in '%s'", name);
			for (unsigned int index = 0; index < class->count; index++)
				if (!strcasecmp(class->perms[index], perm))
					fail("duplicate permission '%s'", perm);
			class->perms[class->count++] = perm;
		}
		expect("}");
		if (!class->count)
			fail("empty class '%s'", name);
		accept(";");
	} else if (!strcmp(keyword, "category")) {
		char *name = identifier();
		unique_name(name);
		if (ncategories == MAX_NAMES)
			fail("too many categories");
		categories[ncategories++].text = name;
		expect(";");
	} else if (!strcmp(keyword, "level")) {
		char *name = identifier();
		struct level *level;
		unique_name(name);
		if (nlevels == MAX_NAMES)
			fail("too many levels");
		level = &levels[nlevels++];
		level->name = name;
		expect("{");
		while (strcmp(token, "}")) {
			unsigned int index;
			for (index = 0; index < ncategories; index++)
				if (!quoted && !strcmp(token, categories[index].text))
					break;
			if (index == ncategories)
				fail("unknown category '%s'", token);
			if (level->categories[index])
				fail("duplicate category '%s'", token);
			level->categories[index] = true;
			next();
		}
		expect("}");
		expect(";");
	} else {
		char *name = identifier();
		bool value;
		unique_name(name);
		if (nbools == MAX_NAMES)
			fail("too many booleans and tunables");
		if (accept("true"))
			value = true;
		else if (accept("false"))
			value = false;
		else
			fail("expected boolean value");
		booleans[nbools++] = (struct boolean){name, value, !strcmp(keyword, "tunable")};
		expect(";");
	}
}

static void parse_rule(const char *keyword, struct condition parent, bool check_branch)
{
	struct rule *rule;
	if (nrules == MAX_RULES)
		fail("too many rules");
	rule = &rules[nrules];
	*rule = (struct rule){0};
	rule->file = input_file;
	rule->line = input_line;
	rule->kind = !strcmp(keyword, "allow")	      ? 1
		     : !strcmp(keyword, "auditallow") ? 2
		     : !strcmp(keyword, "dontaudit")  ? 3
						      : 4;
	rule->source = selector(false);
	rule->target = selector(true);
	expect(":");
	rule->class_id = class_reference();
	rule->perms = permissions(rule->class_id);
	expect(";");
	if (!parent.constant)
		rule->condition = parent.expr;
	rule->emit = !parent.constant || parent.value;
	if (check_branch)
		nrules++;
}

static void parse_transition(const char *keyword, struct condition parent)
{
	struct transition item = {0};
	if (!parent.constant)
		fail("runtime conditional transitions are not supported");
	item.kind = !strcmp(keyword, "type_transition") ? 1 : 2;
	item.source = type_reference();
	item.target = type_reference();
	if (item.kind == 1) {
		expect(":");
		item.class_id = class_reference();
		if (quoted) {
			item.name = copy(token);
			next();
		}
	} else
		item.class_id = NONE;
	item.result = type_reference();
	expect(";");
	if (!parent.value) {
		free(item.name);
		return;
	}
	for (unsigned int index = 0; index < ntransitions; index++) {
		struct transition *old = &transitions[index];
		if (old->kind == item.kind && old->source == item.source &&
		    old->target == item.target && old->class_id == item.class_id &&
		    ((!old->name && !item.name) ||
		     (old->name && item.name && !strcmp(old->name, item.name))))
			fail("duplicate transition");
	}
	if (ntransitions == MAX_RULES)
		fail("too many transitions");
	transitions[ntransitions++] = item;
}

static void parse_constraint(struct condition parent)
{
	struct constraint item = {0};
	if (!parent.constant)
		fail("runtime conditional constraints are not supported");
	item.class_id = class_reference();
	item.perms = permissions(item.class_id);
	expect("(");
	constraint_or(&item.expression);
	expect(")");
	expect(";");
	if (item.expression.depth != 1)
		fail("invalid constraint");
	if (!parent.value)
		return;
	if (nconstraints == MAX_NAMES)
		fail("too many constraints");
	constraints[nconstraints++] = item;
}

static char *quoted_string(void)
{
	char *value;
	if (!quoted)
		fail("expected quoted string");
	value = copy(token);
	next();
	return value;
}

static void validate_path(const char *path, bool glob)
{
	if (*path != '/' || strstr(path, "//") || strstr(path, "/../") || strstr(path, "/./") ||
	    !strcmp(path, "/..") || !strcmp(path, "/.") || strchr(path, ':'))
		fail("invalid context path '%s'", path);
	size_t length = strlen(path);
	if (length > 1 &&
	    (path[length - 1] == '/' || (length >= 3 && !strcmp(path + length - 3, "/..")) ||
	     (length >= 2 && !strcmp(path + length - 2, "/."))))
		fail("invalid context path '%s'", path);
	for (const char *character = path; *character; character++) {
		unsigned char value = (unsigned char)*character;
		if (value < 33 || value >= 127 || value == '?' || value == '[' || value == ']' ||
		    (!glob && value == '*'))
			fail("invalid context path '%s'", path);
	}
}

static char *context_value(void)
{
	struct buffer value = {0};
	char *parts[4];
	for (unsigned int index = 0; index < 4; index++) {
		parts[index] = identifier();
		if (index != 3)
			expect(":");
	}
	if (strcmp(parts[0], "system_u") && strcmp(parts[0], "user_u") && strcmp(parts[0], "app_u"))
		fail("unknown context user '%s'", parts[0]);
	if (strcmp(parts[1], "object_r") && strcmp(parts[1], "system_r") &&
	    strcmp(parts[1], "user_r") && strcmp(parts[1], "app_r"))
		fail("unknown context role '%s'", parts[1]);
	if (find_type(parts[2]) < 0)
		fail("unknown context type '%s'", parts[2]);
	unsigned int level;
	for (level = 0; level < nlevels; level++)
		if (!strcmp(levels[level].name, parts[3]))
			break;
	if (level == nlevels)
		fail("unknown context level '%s'", parts[3]);
	for (unsigned int index = 0; index < 4; index++) {
		if (index)
			bytes(&value, ":", 1);
		bytes(&value, parts[index], strlen(parts[index]));
		free(parts[index]);
	}
	if (accept(":")) {
		bool seen[MAX_NAMES] = {0};
		bool first = true;
		do {
			unsigned int category;
			for (category = 0; category < ncategories; category++)
				if (!quoted && !strcmp(token, categories[category].text))
					break;
			if (category == ncategories || !levels[level].categories[category])
				fail("unknown or disallowed context category '%s'", token);
			if (seen[category])
				fail("duplicate context category '%s'", token);
			seen[category] = true;
			bytes(&value, first ? ":" : ",", 1);
			first = false;
			bytes(&value, token, strlen(token));
			next();
		} while (accept(","));
	}
	bytes(&value, "", 1);
	return (char *)value.data;
}

static void parse_context(const char *keyword, struct condition parent)
{
	struct context item = {0};
	if (!parent.constant)
		fail("runtime conditional contexts are not supported");
	if (!strcmp(keyword, "ipcbus_context"))
		item.kind = 1;
	else if (!strcmp(keyword, "device_context"))
		item.kind = 2;
	else if (!strcmp(keyword, "genfs"))
		item.kind = 3;
	else
		item.kind = 4;
	if (item.kind <= 2) {
		item.key = quoted_string();
		validate_path(item.key, item.kind == 2);
	} else {
		char *filesystem = identifier();
		if (item.kind == 3) {
			char *path = quoted_string();
			validate_path(path, false);
			item.key = allocate(strlen(filesystem) + strlen(path) + 2);
			sprintf(item.key, "%s:%s", filesystem, path);
			free(filesystem);
			free(path);
		} else
			item.key = filesystem;
	}
	item.value = context_value();
	accept(";");
	if (!parent.value) {
		free(item.key);
		free(item.value);
		return;
	}
	for (unsigned int index = 0; index < ncontexts; index++)
		if (contexts[index].kind == item.kind && !strcmp(contexts[index].key, item.key))
			fail("duplicate context '%s'", item.key);
	if (ncontexts == MAX_NAMES)
		fail("too many contexts");
	contexts[ncontexts++] = item;
}

static void parse_statements(struct condition parent, bool in_block, bool check_branch)
{
	if (++recursion > MAX_EXPR)
		fail("conditional nesting too deep");
	while (*token && (!in_block || strcmp(token, "}"))) {
		char *keyword = identifier();
		if (!strcmp(keyword, "if")) {
			struct condition branch, inverse;
			expect("(");
			branch = bool_or();
			expect(")");
			inverse = branch;
			if (inverse.constant)
				inverse.value = !inverse.value;
			else
				node(&inverse.expr, 2, 0, 1);
			expect("{");
			parse_statements(bool_combine(parent, branch, 3), true,
					 check_branch &&
					     (branch.runtime || !branch.constant || branch.value));
			expect("}");
			if (accept("else")) {
				expect("{");
				parse_statements(
				    bool_combine(parent, inverse, 3), true,
				    check_branch &&
					(branch.runtime || !branch.constant || !branch.value));
				expect("}");
			}
		} else if (!strcmp(keyword, "allow") || !strcmp(keyword, "auditallow") ||
			   !strcmp(keyword, "dontaudit") || !strcmp(keyword, "neverallow"))
			parse_rule(keyword, parent, check_branch);
		else if (!strcmp(keyword, "type_transition") ||
			 !strcmp(keyword, "domain_transition"))
			parse_transition(keyword, parent);
		else if (!strcmp(keyword, "constrain") || !strcmp(keyword, "mls_constrain"))
			parse_constraint(parent);
		else if (!strcmp(keyword, "ipcbus_context") || !strcmp(keyword, "device_context") ||
			 !strcmp(keyword, "genfs") || !strcmp(keyword, "fs_use_xattr"))
			parse_context(keyword, parent);
		else if (!strcmp(keyword, "policy_serial") || !strcmp(keyword, "attribute") ||
			 !strcmp(keyword, "type") || !strcmp(keyword, "class") ||
			 !strcmp(keyword, "bool") || !strcmp(keyword, "tunable") ||
			 !strcmp(keyword, "category") || !strcmp(keyword, "level")) {
			if (in_block)
				fail("declaration inside conditional");
			parse_declaration(keyword);
		} else
			fail("unsupported statement '%s'", keyword);
		free(keyword);
	}
	recursion--;
}

static void check_neverallow(void)
{
	for (unsigned int forbidden = 0; forbidden < nrules; forbidden++) {
		struct rule *deny = &rules[forbidden];
		if (deny->kind != 4)
			continue;
		for (unsigned int allowed = 0; allowed < nrules; allowed++) {
			struct rule *allow = &rules[allowed];
			work();
			if (allow->kind != 1 || allow->class_id != deny->class_id ||
			    !(allow->perms & deny->perms))
				continue;
			for (unsigned int source = 0; source < ntypes; source++) {
				if (!selector_matches(&allow->source, source, source) ||
				    !selector_matches(&deny->source, source, source))
					continue;
				for (unsigned int target = 0; target < ntypes; target++) {
					bool allow_target =
					    selector_matches(&allow->target, target, source);
					bool deny_target =
					    selector_matches(&deny->target, target, source);
					if (allow_target && deny_target) {
						input_file = allow->file;
						input_line = allow->line;
						fail("neverallow violation: %s %s:%s (neverallow "
						     "%s:%u)",
						     types[source].name, types[target].name,
						     classes[allow->class_id].name, deny->file,
						     deny->line);
					}
				}
			}
		}
	}
}

static void reserve(struct buffer *buffer, size_t length)
{
	size_t needed;
	unsigned char *data;
	if (length > MAX_FILE || buffer->length > MAX_FILE - length)
		fail("output exceeds size limit");
	needed = buffer->length + length;
	if (needed <= buffer->capacity)
		return;
	size_t capacity = buffer->capacity ? buffer->capacity : 256;
	while (capacity < needed)
		capacity *= 2;
	data = realloc(buffer->data, capacity);
	if (!data)
		fail("out of memory");
	buffer->data = data;
	buffer->capacity = capacity;
}

static void bytes(struct buffer *buffer, const void *data, size_t length)
{
	reserve(buffer, length);
	memcpy(buffer->data + buffer->length, data, length);
	buffer->length += length;
}

static void number32(struct buffer *buffer, uint32_t value)
{
	unsigned char data[4];
	for (unsigned int index = 0; index < 4; index++)
		data[index] = (unsigned char)(value >> (index * 8));
	bytes(buffer, data, sizeof(data));
}

static void number64(struct buffer *buffer, uint64_t value)
{
	unsigned char data[8];
	for (unsigned int index = 0; index < 8; index++)
		data[index] = (unsigned char)(value >> (index * 8));
	bytes(buffer, data, sizeof(data));
}

static uint32_t string(struct buffer *strings, const char *text)
{
	uint32_t offset = (uint32_t)strings->length;
	bytes(strings, text, strlen(text) + 1);
	return offset;
}

static uint32_t expression_nodes(struct buffer *nodes, const struct expr *expression)
{
	uint32_t first = (uint32_t)(nodes->length / 8);
	for (unsigned int index = 0; index < expression->count; index++) {
		number32(nodes, expression->nodes[index].op);
		number32(nodes, expression->nodes[index].arg);
	}
	return first;
}

static void write_binary(const char *path, const char *digest_path)
{
	struct buffer sections[17] = {0}, result = {0};
	struct buffer *strings = &sections[0];
	unsigned int perm_index = 0;
	unsigned char zero[32] = {0}, digest[32];
	char *temporary;
	int descriptor;
	FILE *file;
	string(strings, "");
	for (unsigned int index = 0; index < nclasses; index++) {
		struct class *class = &classes[index];
		number32(&sections[1], string(strings, class->name));
		number32(&sections[1], perm_index);
		number32(&sections[1], class->count);
		number32(&sections[1], 0);
		for (unsigned int perm = 0; perm < class->count; perm++) {
			number32(&sections[2], string(strings, class->perms[perm]));
			number32(&sections[2], index);
			perm_index++;
		}
	}
	for (unsigned int index = 0; index < ntypes; index++) {
		number32(&sections[3], string(strings, types[index].name));
		number32(&sections[3], 0);
	}
	for (unsigned int index = 0; index < nattrs; index++) {
		uint32_t first = (uint32_t)(sections[5].length / 4), count = 0;
		for (unsigned int type = 0; type < ntypes; type++)
			if (types[type].attrs[index]) {
				number32(&sections[5], type);
				count++;
			}
		number32(&sections[4], string(strings, attrs[index].text));
		number32(&sections[4], first);
		number32(&sections[4], count);
		number32(&sections[4], 0);
	}
	for (unsigned int index = 0; index < nbools; index++)
		if (!booleans[index].tunable) {
			number32(&sections[8], string(strings, booleans[index].name));
			number32(&sections[8], booleans[index].value);
		}
	for (unsigned int index = 0; index < nrules; index++) {
		struct rule *rule = &rules[index];
		uint32_t condition = NONE;
		if (rule->kind == 4 || !rule->emit)
			continue;
		if (rule->condition.count) {
			condition = (uint32_t)(sections[9].length / 8);
			number32(&sections[9], expression_nodes(&sections[10], &rule->condition));
			number32(&sections[9], rule->condition.count);
		}
		for (unsigned int source = 0; source < ntypes; source++)
			if (selector_matches(&rule->source, source, source)) {
				for (unsigned int target = 0; target < ntypes; target++) {
					if (!selector_matches(&rule->target, target, source))
						continue;
					number32(&sections[6], source);
					number32(&sections[6], target);
					number32(&sections[6], rule->class_id);
					number32(&sections[6], rule->kind);
					number64(&sections[6], rule->perms);
					number32(&sections[6], condition);
					number32(&sections[6], 0);
				}
			}
	}
	for (unsigned int index = 0; index < ntransitions; index++) {
		struct transition *item = &transitions[index];
		number32(&sections[7], item->kind);
		number32(&sections[7], item->source);
		number32(&sections[7], item->target);
		number32(&sections[7], item->class_id);
		number32(&sections[7], item->result);
		number32(&sections[7], item->name ? string(strings, item->name) : NONE);
	}
	for (unsigned int index = 0; index < nconstraints; index++) {
		struct constraint *item = &constraints[index];
		number32(&sections[11], item->class_id);
		number32(&sections[11], expression_nodes(&sections[12], &item->expression));
		number32(&sections[11], item->expression.count);
		number32(&sections[11], 0);
		number64(&sections[11], item->perms);
	}
	for (unsigned int index = 0; index < ncategories; index++)
		number32(&sections[13], string(strings, categories[index].text));
	for (unsigned int index = 0; index < nlevels; index++) {
		uint32_t first = (uint32_t)(sections[15].length / 4), count = 0;
		for (unsigned int category = 0; category < ncategories; category++)
			if (levels[index].categories[category]) {
				number32(&sections[15], category);
				count++;
			}
		number32(&sections[14], string(strings, levels[index].name));
		number32(&sections[14], first);
		number32(&sections[14], count);
		number32(&sections[14], 0);
	}
	for (unsigned int index = 0; index < ncontexts; index++) {
		number32(&sections[16], contexts[index].kind);
		number32(&sections[16], string(strings, contexts[index].key));
		number32(&sections[16], string(strings, contexts[index].value));
		number32(&sections[16], 0);
	}
	bytes(&result, "AUXPOL\0\1", 8);
	number32(&result, 1);
	number32(&result, 80 + 17 * 24);
	number64(&result, serial);
	number32(&result, 17);
	number32(&result, 0);
	bytes(&result, zero, 32);
	bytes(&result, zero, 16);
	uint64_t offset = 80 + 17 * 24;
	for (unsigned int index = 0; index < 17; index++) {
		if (sections[index].length > 8U * 1024U * 1024U)
			fail("section exceeds size limit");
		number32(&result, index + 1);
		number32(&result, 0);
		number64(&result, offset);
		number64(&result, sections[index].length);
		offset += sections[index].length;
	}
	for (unsigned int index = 0; index < 17; index++) {
		if (sections[index].length)
			bytes(&result, sections[index].data, sections[index].length);
	}
	if (mbedtls_sha256(result.data, result.length, digest, 0))
		fail("SHA-256 failed");
	memcpy(result.data + 32, digest, 32);
	if (digest_path) {
		FILE *digest_file = fopen(digest_path, "w");
		if (!digest_file)
			fail("cannot open digest '%s': %s", digest_path, strerror(errno));
		for (unsigned int index = 0; index < 32; index++)
			fprintf(digest_file, "%02x", digest[index]);
		fputc('\n', digest_file);
		if (fclose(digest_file))
			fail("cannot write digest '%s'", digest_path);
	}
	temporary = allocate(strlen(path) + 16);
	sprintf(temporary, "%s.tmp.XXXXXX", path);
	descriptor = mkstemp(temporary);
	if (descriptor < 0)
		fail("cannot create output '%s': %s", path, strerror(errno));
	file = fdopen(descriptor, "wb");
	if (!file)
		fail("cannot open output: %s", strerror(errno));
	bool write_failed = fwrite(result.data, 1, result.length, file) != result.length;
	if (fclose(file))
		write_failed = true;
	if (write_failed) {
		remove(temporary);
		fail("cannot write output '%s'", path);
	}
	if (rename(temporary, path)) {
		remove(temporary);
		fail("cannot replace output '%s': %s", path, strerror(errno));
	}
	free(temporary);
	for (unsigned int index = 0; index < 17; index++)
		free(sections[index].data);
	free(result.data);
}

static void write_report(const char *path)
{
	FILE *file = fopen(path, "w");
	if (!file)
		fail("cannot open report '%s': %s", path, strerror(errno));
	for (unsigned int source = 0; source < ntypes; source++) {
		fprintf(file, "domain %s\n", types[source].name);
		for (unsigned int index = 0; index < nrules; index++) {
			struct rule *rule = &rules[index];
			struct class *class = &classes[rule->class_id];
			if (rule->kind == 4 || !rule->emit ||
			    !selector_matches(&rule->source, source, source))
				continue;
			for (unsigned int target = 0; target < ntypes; target++) {
				if (!selector_matches(&rule->target, target, source))
					continue;
				fprintf(file, "  %s %s:%s {",
					rule->kind == 1	  ? "allow"
					: rule->kind == 2 ? "auditallow"
							  : "dontaudit",
					types[target].name, class->name);
				for (unsigned int perm = 0; perm < class->count; perm++)
					if (rule->perms & (UINT64_C(1) << perm))
						fprintf(file, " %s", class->perms[perm]);
				fprintf(file, " }");
				if (rule->condition.count) {
					fprintf(file, " if-postfix");
					for (unsigned int item = 0; item < rule->condition.count;
					     item++) {
						struct node expression =
						    rule->condition.nodes[item];
						static const char *const ops[] = {
						    "", "", "not", "and", "or", "xor", "eq"};
						if (expression.op == 1) {
							unsigned int runtime = 0;
							for (unsigned int bool_id = 0;
							     bool_id < nbools; bool_id++) {
								if (booleans[bool_id].tunable)
									continue;
								if (runtime++ == expression.arg) {
									fprintf(
									    file, " %s",
									    booleans[bool_id].name);
									break;
								}
							}
						} else
							fprintf(file, " %s", ops[expression.op]);
					}
				}
				fputc('\n', file);
			}
		}
	}
	if (fclose(file))
		fail("cannot write report '%s'", path);
}

static void upper(FILE *file, const char *name)
{
	while (*name) {
		fputc(toupper((unsigned char)*name), file);
		name++;
	}
}

static void write_header(const char *path)
{
	FILE *file = fopen(path, "w");
	if (!file)
		fail("cannot open header '%s': %s", path, strerror(errno));
	fprintf(file,
		"#ifndef AUXPOL_CLASSES_H\n#define AUXPOL_CLASSES_H\n\n#include <stdint.h>\n\n");
	fprintf(file, "#define AUXPOL_CLASS_COUNT %uU\n", nclasses);
	fprintf(file, "#define AUXPOL_CLASS_LIST(X)");
	for (unsigned int index = 0; index < nclasses; index++)
		fprintf(file, " \\\n\tX(%u, %s, %u)", index, classes[index].name,
			classes[index].count);
	fprintf(file, "\n#define AUXPOL_PERMISSION_LIST(X)");
	for (unsigned int index = 0; index < nclasses; index++)
		for (unsigned int perm = 0; perm < classes[index].count; perm++)
			fprintf(file, " \\\n\tX(%u, %u, %s, %s)", index, perm, classes[index].name,
				classes[index].perms[perm]);
	fprintf(file, "\n\n");
	for (unsigned int index = 0; index < nclasses; index++) {
		fprintf(file, "#define AUXPOL_CLASS_");
		upper(file, classes[index].name);
		fprintf(file, " %uU\n", index);
		for (unsigned int perm = 0; perm < classes[index].count; perm++) {
			fprintf(file, "#define AUXPOL_PERM_%u_", index);
			upper(file, classes[index].name);
			fputc('_', file);
			upper(file, classes[index].perms[perm]);
			fprintf(file, " (UINT64_C(1) << %u)\n", perm);
		}
	}
	fprintf(file, "\n#endif\n");
	if (fclose(file))
		fail("cannot write header '%s'", path);
}

static int path_compare(const void *left, const void *right)
{
	return strcmp(*(const char *const *)left, *(const char *const *)right);
}

static void parse_file(const char *path)
{
	FILE *file = fopen(path, "rb");
	long length;
	struct condition always = {.constant = true, .value = true};
	input_file = path;
	input_line = 1;
	if (!file)
		fail("cannot open source: %s", strerror(errno));
	if (fseek(file, 0, SEEK_END))
		fail("invalid source size");
	length = ftell(file);
	if (length < 0 || length > MAX_FILE || fseek(file, 0, SEEK_SET))
		fail("invalid source size");
	input = allocate((size_t)length + 1);
	bool read_failed = fread(input, 1, (size_t)length, file) != (size_t)length;
	if (fclose(file))
		read_failed = true;
	if (read_failed)
		fail("cannot read source");
	if (memchr(input, 0, (size_t)length))
		fail("NUL in source");
	cursor = input;
	next();
	parse_statements(always, false, true);
	free(input);
}

static char *canonical_destination(const char *path)
{
	char *scratch = copy(path), *slash = strrchr(scratch, '/');
	char *base = slash ? slash + 1 : scratch;
	char *directory, *result = NULL;

	if (slash) {
		*slash = 0;
		directory = slash == scratch ? "/" : scratch;
	} else {
		directory = ".";
	}
	char *parent = realpath(directory, NULL);
	if (parent && *base) {
		result = allocate(strlen(parent) + strlen(base) + 2);
		sprintf(result, "%s/%s", parent, base);
	}
	free(parent);
	free(scratch);
	return result;
}

static bool same_file(const char *left, const char *right)
{
	struct stat left_stat, right_stat;
	char *left_path, *right_path;
	bool same;

	if (!strcmp(left, right))
		return true;
	if (!stat(left, &left_stat) && !stat(right, &right_stat) &&
	    left_stat.st_dev == right_stat.st_dev && left_stat.st_ino == right_stat.st_ino)
		return true;
	left_path = canonical_destination(left);
	right_path = canonical_destination(right);
	same = left_path && right_path && !strcmp(left_path, right_path);
	free(left_path);
	free(right_path);
	return same;
}

int main(int argc, char **argv)
{
	const char *output = NULL, *report = NULL, *header = NULL, *digest = NULL;
	char **paths = allocate((size_t)argc * sizeof(*paths));
	unsigned int count = 0;
	for (int index = 1; index < argc; index++) {
		if ((!strcmp(argv[index], "-o") || !strcmp(argv[index], "--report") ||
		     !strcmp(argv[index], "--header") || !strcmp(argv[index], "--sha256")) &&
		    index + 1 < argc) {
			const char *option = argv[index++];
			if (!strcmp(option, "-o"))
				output = argv[index];
			else if (!strcmp(option, "--report"))
				report = argv[index];
			else if (!strcmp(option, "--header"))
				header = argv[index];
			else
				digest = argv[index];
		} else if (argv[index][0] == '-')
			fail("unknown option '%s'", argv[index]);
		else
			paths[count++] = argv[index];
	}
	if (!output || !count)
		fail("usage: secpolc -o POLICY [--report FILE] [--header FILE] [--sha256 FILE] "
		     "SOURCE...");
	const char *outputs[] = {output, report, header, digest};
	for (unsigned int index = 0; index < 4; index++)
		if (outputs[index]) {
			for (unsigned int other = 0; other < index; other++)
				if (outputs[other] && same_file(outputs[index], outputs[other]))
					fail("output paths overlap");
			for (unsigned int source = 0; source < count; source++)
				if (same_file(outputs[index], paths[source]))
					fail("output overlaps source '%s'", paths[source]);
		}
	qsort(paths, count, sizeof(*paths), path_compare);
	for (unsigned int index = 0; index < count; index++)
		parse_file(paths[index]);
	input_file = NULL;
	input_line = 0;
	if (!have_serial)
		fail("missing policy_serial");
	check_neverallow();
	if (report)
		write_report(report);
	if (header)
		write_header(header);
	write_binary(output, digest);
	free(paths);
	return 0;
}
