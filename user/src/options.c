#include "options.h"
#include "io.h"
#include "resolve.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void kt_print_usage(const char *prog) {
	fprintf(stderr,
		"Usage:\n"
		"  %s ping\n"
		"  %s status\n"
		"  %s stop\n"
		"  %s drain-stop\n"
		"  %s unload-prep\n"
		"  %s sym-init\n"
		"  %s trace <pid> <so_name> [--entry <hex_off>|--entry-sym <sym>|--entry-va <hex_va>]\n"
		"        [--no-follow] [--module] [--range <start_hex>-<end_hex>] [--once|--count <N>]\n"
		"        [--no-snap] [--snap-raw] [--snap-cap <bytes>]\n"
		"        [--snap-fn <lib!sym:when:<ptr_expr>:<len|str>[:max]>]\n"
		"        [--entry-sym <sym>] [--so-path <path>]\n"
		"        [--no-syms] [--no-lossless] [--pin-big] [--buf-mb <MB>]\n"
		"        [--max-steps <N>] [--loop-limit <N>] [--duration <sec>] [--out <file.ktr>]\n"
		"  %s trace --pkg <package> <so_name> [--entry <hex_off>|--entry-sym <sym>] [--no-follow] [--module]\n"
		"        [--launch] [--once|--count <N>] [--no-snap] [--snap-raw] [--snap-cap <bytes>]\n"
		"        [--snap-fn <spec>] [--no-syms] [--no-lossless] [--pin-big]\n"
		"        [--so-path <path>] [--buf-mb <MB>] [--max-steps <N>]\n"
		"        [--loop-limit <N>] [--duration <sec>] [--out <file.ktr>]\n"
		"  %s trace --uid <uid> <so_name> [--so-path <path>] [--entry <hex_off>|--entry-sym <sym>]\n"
		"        [--no-follow] [--module] [--once|--count <N>] [--no-snap] [--snap-raw]\n"
		"        [--snap-cap <bytes>] [--snap-fn <spec>] [--no-syms] [--no-lossless]\n"
		"        [--pin-big] [--buf-mb <MB>] [--max-steps <N>] [--loop-limit <N>]\n"
		"        [--duration <sec>] [--out <file.ktr>]\n"
		"  %s trace <pid> <so_name> --watch <va>:<len>[:r|w|rw] [--watch <spec> ...]\n"
		"        [--watch-dump <bytes>] [--dump <ptr_expr>:<len|str>[:max]] [--no-snap]\n"
		"        [--buf-mb <MB>] [--duration <sec>] [--out <file.ktr>]\n",
		prog, prog, prog, prog, prog, prog, prog, prog, prog, prog);
	fprintf(stderr,
		"Filter/trigger options for trace:\n"
		"  --bp <hex_off>[:dump|stop|dump+stop]     breakpoint relative to module base (default stop)\n"
		"  --bp-va <hex_va>[:dump|stop|dump+stop]   absolute address breakpoint\n"
		"  --cond <lhs><op><rhs>                    condition trigger, ANDed when repeated\n"
		"       lhs: x0..x30|sp|lr|pc|mem32[reg+off]|mem64[reg+off]|mem32[abs]; op: == != < <= > >=\n"
		"  --cond-max <N>                           max condition hits/dumps (0 unlimited)\n"
		"  --cond-stop                              stop when the condition matches (no --dump needed)\n"
		"  --shard-mb <1..1024>                    roll output into new .ktr files after N MB\n"
		"  --gzip | --compress                      gzip-compress each output file\n"
		"  --gzip-level <1..9>                      gzip compression level (default 6)\n"
		"  --entry-extra <hex_off>                  extra entry point (up to 2 entries total, PID mode)\n"
		"  --entry-extra-va <hex_va>                extra absolute entry VMA\n"
		"  --entry-extra-sym <sym>                  extra entry symbol in so_name\n"
		"  --mem-elf <hex_va>                       resolve --entry-sym in in-memory ELF header VA\n"
		"  --dump <ptr_expr>:<len|str>[:max]        memory dump used on cond/bp/watch hits\n"
		"  --launch-activity <pkg/act>              launch specific activity with --pkg --launch\n"
		"  --launch-retries <N>                     launch attempts for --launch (1..10)\n"
		"  --snap-fn ptr_expr: x0..x7 or ret (+offset), brackets dereference 64-bit pointers;\n"
		"       [expr], [[expr]+off], u32[expr] for 32-bit dereference; length: reg, ret, *reg,\n"
		"       *64reg, reg*reg, ret*reg, str. dump literal length is bytes (e.g. 64).\n");
}

static int number(const char *s, int base, uint64_t limit, uint64_t *out, char **end) {
	char *p;
	uint64_t value;

	if (!isxdigit((unsigned char)*s))
		return 0;
	errno = 0;
	value = strtoull(s, &p, base);
	if (errno || p == s || (!end && *p) || value > limit)
		return 0;
	if (end)
		*end = p;
	*out = value;
	return 1;
}

static int invalid(const char *option) {
	fprintf(stderr, "invalid or incompatible option: %s\n", option);
	return 1;
}

static int parse_reg_arg(const char *s, uint8_t *out) {
	if (!s || (s[0] != 'x' && s[0] != 'X') || s[1] < '0' || s[1] > '7' || s[2] != '\0')
		return 0;
	*out = (uint8_t)(s[1] - '0');
	return 1;
}

static int parse_reg_any_n(const char *s, size_t n, uint8_t *out) {
	char buf[16];

	if (!s || !n || n >= sizeof(buf))
		return 0;
	memcpy(buf, s, n);
	buf[n] = '\0';
	if (!strcmp(buf, "sp"))
		*out = 31u;
	else if (!strcmp(buf, "lr"))
		*out = 30u;
	else if (!strcmp(buf, "pstate") || !strcmp(buf, "nzcv"))
		*out = 32u;
	else if ((buf[0] == 'x' || buf[0] == 'X') && buf[1] >= '0' && buf[1] <= '9') {
		char *end = NULL;
		unsigned long v = strtoul(buf + 1, &end, 10);
		if (!end || *end || v > 30u)
			return 0;
		*out = (uint8_t)v;
	} else {
		return 0;
	}
	return 1;
}

static int parse_imm_u64(const char *s, uint64_t *out) {
	char *end = NULL;
	unsigned long long v;

	if (!s || !*s)
		return 0;
	errno = 0;
	v = strtoull(s, &end, 0);
	if (errno || end == s || !end || *end)
		return 0;
	*out = (uint64_t)v;
	return 1;
}

static int i32_accum(int32_t *dst, int32_t delta) {
	int64_t v = (int64_t)*dst + (int64_t)delta;

	if (v > INT32_MAX || v < INT32_MIN)
		return 0;
	*dst = (int32_t)v;
	return 1;
}

static int parse_offset_advance(const char **pp, int32_t *out) {
	const char *s = *pp;
	char *end = NULL;
	long long v;

	if (!s || (*s != '+' && *s != '-') || !s[1])
		return 0;
	errno = 0;
	v = strtoll(s, &end, 0);
	if (errno || !end || end == s || v > INT32_MAX || v < INT32_MIN)
		return 0;
	if (*end && *end != ']' && *end != '+' && *end != '-' && *end != ':' && *end != ',')
		return 0;
	*pp = end;
	*out = (int32_t)v;
	return 1;
}

static int ptr_apply_offset(struct kt_ptr_spec *p, int32_t off) {
	if (p->depth) {
		if (!i32_accum(&p->steps[p->depth - 1u], off))
			return 0;
	} else {
		if (!i32_accum(&p->add, off))
			return 0;
	}
	if (p->add)
		p->flags |= KTRACE_SNAP_PTR_ADD;
	return 1;
}

static int parse_ptr_node(const char **pp, int allow_ret, struct kt_ptr_spec *out) {
	const char *p = *pp;
	struct kt_ptr_spec child;
	int w32 = 0;
	int32_t off = 0;

	memset(out, 0, sizeof(*out));
	if (!strncmp(p, "u32[", 4)) {
		w32 = 1;
		p += 4;
	} else if (*p == '[') {
		p++;
	} else {
		if (!strncmp(p, "ret", 3) &&
		    (!p[3] || p[3] == ']' || p[3] == '+' || p[3] == '-' || p[3] == ':')) {
			if (!allow_ret)
				return 0;
			out->flags |= KTRACE_SNAP_PTR_RET;
			p += 3;
		} else if ((p[0] == 'x' || p[0] == 'X') && p[1] >= '0' && p[1] <= '7' &&
		    !isalnum((unsigned char)p[2]) && p[2] != '_') {
			out->reg = (uint8_t)(p[1] - '0');
			p += 2;
		} else {
			return 0;
		}
		goto postfix;
	}

	if (!parse_ptr_node(&p, allow_ret, &child))
		return 0;
	if (*p != ']')
		return 0;
	p++;
	if (child.depth >= KTRACE_PTR_MAX_DEPTH)
		return 0;
	child.steps[child.depth] = 0;
	if (w32)
		child.widths |= (uint8_t)(1u << child.depth);
	child.depth++;
	*out = child;

postfix:
	while (*p == '+' || *p == '-') {
		if (!parse_offset_advance(&p, &off))
			return 0;
		if (!ptr_apply_offset(out, off))
			return 0;
	}
	*pp = p;
	return 1;
}

static int parse_ptr_expr(const char *s, struct kt_ptr_spec *out, int allow_ret) {
	const char *p;

	if (!s || !s[0] || !out)
		return 0;
	p = s;
	if (!parse_ptr_node(&p, allow_ret, out))
		return 0;
	if (*p)
		return 0;
	if (out->depth > KTRACE_PTR_MAX_DEPTH)
		return 0;
	return 1;
}

static int parse_snap_len(const char *s, uint8_t *len_reg, uint8_t *mul_reg,
	uint32_t *flags) {
	const char *star;

	if (!s || !s[0])
		return 0;
	if (!strcmp(s, "str") || !strcmp(s, "cstr")) {
		*flags |= KTRACE_SNAP_LEN_STR;
		return 1;
	}
	if (!strcmp(s, "ret")) {
		*flags |= KTRACE_SNAP_LEN_RET;
		return 1;
	}
	if (!strncmp(s, "ret*", 4)) {
		if (!parse_reg_arg(s + 4, mul_reg))
			return 0;
		*flags |= KTRACE_SNAP_LEN_RET | KTRACE_SNAP_LEN_MUL;
		return 1;
	}
	if (!strncmp(s, "*64", 3)) {
		if (!parse_reg_arg(s + 3, len_reg))
			return 0;
		*flags |= KTRACE_SNAP_LEN_DEREF64;
		return 1;
	}
	if (s[0] == '*') {
		if (!parse_reg_arg(s + 1, len_reg))
			return 0;
		*flags |= KTRACE_SNAP_LEN_DEREF32;
		return 1;
	}
	star = strchr(s, '*');
	if (star) {
		char lhs[8];
		size_t n = (size_t)(star - s);
		if (n == 0 || n >= sizeof(lhs))
			return 0;
		memcpy(lhs, s, n);
		lhs[n] = '\0';
		if (!parse_reg_arg(lhs, len_reg) || !parse_reg_arg(star + 1, mul_reg))
			return 0;
		*flags |= KTRACE_SNAP_LEN_MUL;
		return 1;
	}
	return parse_reg_arg(s, len_reg);
}

static int parse_snap_spec(const char *arg, struct kt_snap_spec *spec) {
	char buf[256];
	char *bang;
	char *c1;
	char *c2;
	char *c3;
	char *c4;
	uint64_t cap = 0;

	if (!arg || strlen(arg) >= sizeof(buf))
		return 0;
	memset(spec, 0, sizeof(*spec));
	strcpy(buf, arg);
	bang = strchr(buf, '!');
	if (!bang || bang == buf)
		return 0;
	*bang = '\0';
	c1 = strchr(bang + 1, ':');
	if (!c1 || c1 == bang + 1)
		return 0;
	*c1 = '\0';
	c2 = strchr(c1 + 1, ':');
	if (!c2 || c2 == c1 + 1)
		return 0;
	*c2 = '\0';
	c3 = strchr(c2 + 1, ':');
	if (!c3 || c3 == c2 + 1)
		return 0;
	*c3 = '\0';
	c4 = strchr(c3 + 1, ':');
	if (c4)
		*c4 = '\0';

	if (strlen(buf) >= sizeof(spec->lib_name) || strlen(bang + 1) >= sizeof(spec->sym_name))
		return 0;
	strcpy(spec->lib_name, buf);
	strcpy(spec->sym_name, bang + 1);

	if (!strcmp(c1 + 1, "enter"))
		spec->when = KTRACE_SNAP_ENTER;
	else if (!strcmp(c1 + 1, "exit"))
		spec->when = KTRACE_SNAP_EXIT;
	else if (!strcmp(c1 + 1, "both"))
		spec->when = KTRACE_SNAP_ENTER | KTRACE_SNAP_EXIT;
	else
		return 0;

	if (!parse_ptr_expr(c2 + 1, &spec->ptr, (spec->when & KTRACE_SNAP_EXIT) != 0))
		return 0;
	if (!parse_snap_len(c3 + 1, &spec->len_reg, &spec->mul_reg, &spec->len_flags))
		return 0;
	spec->len_flags |= KTRACE_SNAP_HEAD_TAIL;

	if (c4) {
		if (!number(c4 + 1, 10, KT_SNAP_CAP_MAX, &cap, NULL) || cap < KT_SNAP_CAP_MIN)
			return 0;
		spec->max_bytes = (uint32_t)cap;
	}
	return 1;
}

static int parse_dump_len(const char *s, struct kt_dump_spec *spec) {
	uint64_t len = 0;

	if (!s || !s[0])
		return 0;
	if (isdigit((unsigned char)s[0])) {
		if (!parse_imm_u64(s, &len) || !len || len > KT_SNAP_CAP_MAX)
			return 0;
		spec->max_bytes = (uint32_t)len;
		spec->len_flags |= KTRACE_SNAP_LEN_IMM;
		return 1;
	}
	return parse_snap_len(s, &spec->len_reg, &spec->mul_reg, &spec->len_flags);
}

static int parse_dump_spec(const char *arg, struct kt_dump_spec *spec) {
	char buf[256];
	char *c1;
	char *c2;
	uint64_t cap = 0;

	if (!arg || strlen(arg) >= sizeof(buf))
		return 0;
	memset(spec, 0, sizeof(*spec));
	strcpy(buf, arg);
	c1 = strchr(buf, ':');
	if (!c1 || c1 == buf)
		return 0;
	*c1 = '\0';
	c2 = strchr(c1 + 1, ':');
	if (c2)
		*c2 = '\0';
	if (!parse_ptr_expr(buf, &spec->ptr, 1))
		return 0;
	if (!parse_dump_len(c1 + 1, spec))
		return 0;
	if (c2) {
		if (!number(c2 + 1, 10, KT_SNAP_CAP_MAX, &cap, NULL) || cap < KT_SNAP_CAP_MIN)
			return 0;
		if (!(spec->len_flags & KTRACE_SNAP_LEN_IMM))
			spec->max_bytes = (uint32_t)cap;
	}
	spec->len_flags |= KTRACE_SNAP_HEAD_TAIL;
	return 1;
}

static int parse_cond_op(const char *s, uint8_t *op) {
	if (!strcmp(s, "=="))
		*op = KTRACE_COND_EQ;
	else if (!strcmp(s, "!="))
		*op = KTRACE_COND_NE;
	else if (!strcmp(s, "<"))
		*op = KTRACE_COND_LT;
	else if (!strcmp(s, "<="))
		*op = KTRACE_COND_LE;
	else if (!strcmp(s, ">"))
		*op = KTRACE_COND_GT;
	else if (!strcmp(s, ">="))
		*op = KTRACE_COND_GE;
	else
		return 0;
	return 1;
}

static void trim_inplace(char *s) {
	char *p = s;
	size_t n;

	while (*p && isspace((unsigned char)*p))
		p++;
	n = strlen(p);
	while (n > 0 && isspace((unsigned char)p[n - 1]))
		p[--n] = '\0';
	if (p != s)
		memmove(s, p, n + 1u);
}

static int parse_cond_operand(const char *left, struct kt_cond_spec *spec) {
	if (!strcmp(left, "pc")) {
		spec->kind = KTRACE_COND_PC;
		return 1;
	}
	if (!strncmp(left, "mem32[", 6) || !strncmp(left, "mem64[", 6)) {
		char inner[128];
		const char *inside;
		const char *end;
		size_t n;
		int is32 = left[3] == '3';
		uint8_t reg = 0;
		int32_t off = 0;

		inside = left + 6;
		end = strchr(inside, ']');
		if (!end)
			return 0;
		n = (size_t)(end - inside);
		if (!n || n >= sizeof(inner))
			return 0;
		memcpy(inner, inside, n);
		inner[n] = '\0';
		trim_inplace(inner);
		if (end[1])
			return 0;
		spec->kind = is32 ? KTRACE_COND_MEM32 : KTRACE_COND_MEM64;
		if (inner[0] == 'x' || inner[0] == 'X' ||
		    !strncmp(inner, "sp", 2) || !strncmp(inner, "lr", 2)) {
			const char *q = inner;
			size_t rn = 0;
			while (isalnum((unsigned char)q[rn]) || q[rn] == '_')
				rn++;
			if (!parse_reg_any_n(q, rn, &reg))
				return 0;
			q += rn;
			if (*q) {
				if (!parse_offset_advance(&q, &off) || *q)
					return 0;
			}
			spec->reg = reg;
			spec->addr = (uint64_t)(int64_t)off;
			spec->flags |= KTRACE_COND_FLAG_ADDR_REG;
			return 1;
		}
		{
			uint64_t abs = 0;
			if (!parse_imm_u64(inner, &abs))
				return 0;
			spec->addr = abs;
			spec->flags &= (uint8_t)~KTRACE_COND_FLAG_ADDR_REG;
			return 1;
		}
	}
	{
		const char *q = left;
		uint8_t reg = 0;
		size_t rn = 0;
		while (isalnum((unsigned char)q[rn]) || q[rn] == '_')
			rn++;
		if (!rn || q[rn])
			return 0;
		if (!parse_reg_any_n(q, rn, &reg))
			return 0;
		spec->kind = KTRACE_COND_REG;
		spec->reg = reg;
		return 1;
	}
}

static int parse_cond_spec(const char *arg, struct kt_cond_spec *spec) {
	char buf[256];
	char left[128];
	char right[128];
	char opbuf[4];
	const char *p;
	const char *op_pos = NULL;
	size_t llen;
	size_t rlen;
	uint64_t value = 0;

	if (!arg || strlen(arg) >= sizeof(buf))
		return 0;
	memset(spec, 0, sizeof(*spec));
	strcpy(buf, arg);
	p = buf;
	for (; *p; p++) {
		if ((p[0] == '=' && p[1] == '=') || (p[0] == '!' && p[1] == '=') ||
		    (p[0] == '<' && p[1] == '=') || (p[0] == '>' && p[1] == '=')) {
			op_pos = p;
			opbuf[0] = p[0];
			opbuf[1] = p[1];
			opbuf[2] = '\0';
			break;
		}
		if (p[0] == '<' || p[0] == '>') {
			op_pos = p;
			opbuf[0] = p[0];
			opbuf[1] = '\0';
			break;
		}
	}
	if (!op_pos)
		return 0;
	llen = (size_t)(op_pos - buf);
	rlen = strlen(op_pos + (opbuf[1] ? 2 : 1));
	if (llen >= sizeof(left) || rlen >= sizeof(right))
		return 0;
	memcpy(left, buf, llen);
	left[llen] = '\0';
	memcpy(right, op_pos + (opbuf[1] ? 2 : 1), rlen + 1u);
	trim_inplace(left);
	trim_inplace(right);
	if (!parse_cond_op(opbuf, &spec->op))
		return 0;
	if (!parse_imm_u64(right, &value))
		return 0;
	spec->value = value;
	return parse_cond_operand(left, spec);
}

static int parse_watch_spec(const char *arg, struct kt_watch_spec *spec) {
	char buf[128];
	char *c1;
	char *c2;
	uint64_t va = 0;
	uint64_t len = 0;
	uint32_t type = KTRACE_WATCH_WRITE;

	if (!arg || strlen(arg) >= sizeof(buf))
		return 0;
	memset(spec, 0, sizeof(*spec));
	strcpy(buf, arg);
	c1 = strchr(buf, ':');
	if (!c1 || c1 == buf)
		return 0;
	*c1 = '\0';
	c2 = strchr(c1 + 1, ':');
	if (c2)
		*c2 = '\0';
	if (!number(buf, 16, UINT64_MAX, &va, NULL) || !va)
		return 0;
	if (!number(c1 + 1, 10, 8, &len, NULL) || !len)
		return 0;
	if (len != 1u && len != 2u && len != 4u && len != 8u)
		return 0;
	if (len == 8u && (va & 7u))
		return 0;
	if (len < 8u && ((va & 7u) + len) > 8u)
		return 0;
	if (c2) {
		const char *m = c2 + 1;
		if (!strcmp(m, "r") || !strcmp(m, "read"))
			type = KTRACE_WATCH_READ;
		else if (!strcmp(m, "w") || !strcmp(m, "write"))
			type = KTRACE_WATCH_WRITE;
		else if (!strcmp(m, "rw") || !strcmp(m, "wr") || !strcmp(m, "readwrite"))
			type = KTRACE_WATCH_RW;
		else
			return 0;
	}
	spec->va = va;
	spec->len = (uint32_t)len;
	spec->type = type;
	return 1;
}

static int parse_bp_actions(const char *s, uint32_t *flags) {
	char buf[64];
	char *tok;
	char *save = NULL;
	uint32_t actions = 0;

	if (!s || !s[0]) {
		*flags |= KTRACE_BP_FLAG_STOP;
		return 1;
	}
	if (strlen(s) >= sizeof(buf))
		return 0;
	strcpy(buf, s);
	for (tok = strtok_r(buf, "+", &save); tok; tok = strtok_r(NULL, "+", &save)) {
		if (!strcmp(tok, "dump"))
			actions |= KTRACE_BP_FLAG_DUMP;
		else if (!strcmp(tok, "stop"))
			actions |= KTRACE_BP_FLAG_STOP;
		else if (!strcmp(tok, "dumpstop"))
			actions |= KTRACE_BP_FLAG_DUMP | KTRACE_BP_FLAG_STOP;
		else
			return 0;
	}
	if (!actions)
		return 0;
	*flags |= actions;
	return 1;
}

static int parse_bp_spec(const char *arg, int absolute, struct kt_bp_spec *spec) {
	char buf[128];
	char *c1;
	uint64_t va = 0;

	if (!arg || strlen(arg) >= sizeof(buf))
		return 0;
	memset(spec, 0, sizeof(*spec));
	strcpy(buf, arg);
	c1 = strchr(buf, ':');
	if (c1)
		*c1 = '\0';
	if (!number(buf, 16, UINT64_MAX, &va, NULL) || !va)
		return 0;
	spec->value = va;
	spec->flags = absolute ? KTRACE_BP_FLAG_ABS : 0;
	if (c1 && !parse_bp_actions(c1 + 1, &spec->flags))
		return 0;
	if (!c1 && !parse_bp_actions(NULL, &spec->flags))
		return 0;
	if (!(spec->flags & (KTRACE_BP_FLAG_DUMP | KTRACE_BP_FLAG_STOP)))
		return 0;
	return 1;
}

static int has_bp_dump(const struct kt_options *o) {
	uint32_t i;

	for (i = 0; i < o->bp_count; i++)
		if (o->bp_specs[i].flags & KTRACE_BP_FLAG_DUMP)
			return 1;
	return 0;
}

int kt_parse_options(int argc, char **argv, struct kt_options *o) {
	int i = 2;
	uint64_t value;

	*o = (struct kt_options){
		.buf_mb = 128,
		.loop_limit = 500000,
		.out_path = "trace.ktr",
		.shard_mb = 0,
		.gzip_level = 6,
		.include_syms = 1,
		.watch_dump_bytes = 64,
		.launch_retries = 1,
	};
	if (argc < 4) {
		kt_print_usage(argv[0]);
		return 1;
	}
	if (!strcmp(argv[i], "--pkg") || !strcmp(argv[i], "--uid")) {
		if (argc < 5)
			return invalid(argv[i]);
		o->flags |= KTRACE_CFG_DEFERRED_MMAP;
		if (!strcmp(argv[i++], "--pkg")) {
			o->pkg = argv[i++];
			if (!kt_valid_pkg_name(o->pkg))
				return invalid("--pkg");
		} else {
			if (!number(argv[i++], 10, UINT32_MAX, &value, NULL))
				return invalid("--uid");
			o->uid = (uint32_t)value;
		}
	} else {
		if (!number(argv[i++], 10, INT32_MAX, &value, NULL) || !value)
			return invalid("pid");
		o->pid = (int32_t)value;
	}
	o->so_name = argv[i++];
	if (!strncmp(o->so_name, "--", 2) || !*kt_path_basename(o->so_name))
		return invalid("so_name");

	while (i < argc) {
		const char *arg = argv[i++];

		if (!strcmp(arg, "--once"))
			o->flags |= KTRACE_CFG_ONCE;
		else if (!strcmp(arg, "--module"))
			o->flags |= KTRACE_CFG_MODULE_MODE;
		else if (!strcmp(arg, "--no-follow"))
			o->flags |= KTRACE_CFG_NO_FOLLOW;
		else if (!strcmp(arg, "--no-snap"))
			o->flags |= KTRACE_CFG_NO_SNAP;
		else if (!strcmp(arg, "--snap-raw"))
			o->flags |= KTRACE_CFG_SNAP_RAW;
		else if (!strcmp(arg, "--no-syms"))
			o->include_syms = 0;
		else if (!strcmp(arg, "--no-lossless"))
			o->flags |= KTRACE_CFG_NO_LOSSLESS;
		else if (!strcmp(arg, "--pin-big"))
			o->pin_big = 1;
		else if (!strcmp(arg, "--launch"))
			o->auto_launch = 1;
		else if (!strcmp(arg, "--cond-stop"))
			o->flags |= KTRACE_CFG_COND_STOP;
		else if (!strcmp(arg, "--gzip") || !strcmp(arg, "--compress"))
			o->gzip = 1;
		else if (i >= argc || !argv[i][0] || !strncmp(argv[i], "--", 2))
			return invalid(arg);
		else if (!strcmp(arg, "--out"))
			o->out_path = argv[i++];
		else if (!strcmp(arg, "--launch-activity"))
			o->launch_activity = argv[i++];
		else if (!strcmp(arg, "--snap-cap")) {
			if (!number(argv[i++], 10, KT_SNAP_CAP_MAX, &value, NULL) || value < KT_SNAP_CAP_MIN)
				return invalid("--snap-cap");
			o->snap_cap = (uint32_t)value;
		} else if (!strcmp(arg, "--snap-fn")) {
			if (o->snap_spec_count >= KT_MAX_CUSTOM_SNAPS ||
			    !parse_snap_spec(argv[i++], &o->snap_specs[o->snap_spec_count]))
				return invalid("--snap-fn");
			o->snap_spec_count++;
		} else if (!strcmp(arg, "--so-path"))
			o->so_path = argv[i++];
		else if (!strcmp(arg, "--entry-sym")) {
			const char *sym = argv[i++];
			if (o->entry_sym || !sym[0] || !strncmp(sym, "--", 2) || strlen(sym) > 250u)
				return invalid(arg);
			o->entry_sym = sym;
		} else if (!strcmp(arg, "--mem-elf")) {
			if (o->has_mem_elf || !number(argv[i++], 16, UINT64_MAX, &o->mem_elf, NULL) ||
			    !o->mem_elf)
				return invalid(arg);
			o->has_mem_elf = 1;
		} else if (!strcmp(arg, "--entry") || !strcmp(arg, "--entry-va")) {
			if (o->has_entry || !number(argv[i++], 16, UINT64_MAX, &o->entry, NULL))
				return invalid(arg);
			o->absolute = !strcmp(arg, "--entry-va");
			if (o->absolute && !o->entry)
				return invalid(arg);
			o->has_entry = 1;
		} else if (!strcmp(arg, "--range")) {
			char *sep;
			struct ktrace_va_range range;

			if (o->extra_count == KTRACE_MAX_RANGES ||
			    !number(argv[i++], 16, UINT64_MAX, &range.start, &sep) || *sep != '-' ||
			    !number(sep + 1, 16, UINT64_MAX, &range.end, NULL) || range.end <= range.start)
				return invalid(arg);
			o->extra_ranges[o->extra_count++] = range;
		} else if (!strcmp(arg, "--watch")) {
			if (o->watch_count >= KTRACE_MAX_WATCH_RULES ||
			    !parse_watch_spec(argv[i++], &o->watch_specs[o->watch_count]))
				return invalid("--watch");
			o->watch_count++;
		} else if (!strcmp(arg, "--watch-dump")) {
			if (!number(argv[i++], 10, KT_SNAP_CAP_MAX, &value, NULL))
				return invalid("--watch-dump");
			o->watch_dump_bytes = (uint32_t)value;
			o->watch_dump_set = 1;
		} else if (!strcmp(arg, "--entry-extra") || !strcmp(arg, "--entry-extra-va")) {
			struct kt_alt_spec *alt;
			if (o->alt_entry_count >= KTRACE_MAX_ALT_ENTRIES)
				return invalid(arg);
			alt = &o->alt_entries[o->alt_entry_count];
			memset(alt, 0, sizeof(*alt));
			if (!number(argv[i++], 16, UINT64_MAX, &alt->value, NULL) || !alt->value)
				return invalid(arg);
			alt->kind = !strcmp(arg, "--entry-extra-va") ? 1 : 0;
			o->alt_entry_count++;
		} else if (!strcmp(arg, "--entry-extra-sym")) {
			struct kt_alt_spec *alt;
			const char *sym = argv[i++];
			if (o->alt_entry_count >= KTRACE_MAX_ALT_ENTRIES ||
			    !sym[0] || !strncmp(sym, "--", 2) || strlen(sym) > 250u)
				return invalid(arg);
			alt = &o->alt_entries[o->alt_entry_count];
			memset(alt, 0, sizeof(*alt));
			alt->kind = 2;
			alt->sym = sym;
			o->alt_entry_count++;
		} else if (!strcmp(arg, "--cond")) {
			if (o->cond_count >= KTRACE_MAX_COND_RULES ||
			    !parse_cond_spec(argv[i++], &o->cond_specs[o->cond_count]))
				return invalid("--cond");
			o->cond_count++;
		} else if (!strcmp(arg, "--cond-max")) {
			if (!number(argv[i++], 10, UINT32_MAX, &value, NULL))
				return invalid("--cond-max");
			o->cond_max_hits = (uint32_t)value;
		} else if (!strcmp(arg, "--dump")) {
			if (o->dump_count >= KTRACE_MAX_DUMP_RULES ||
			    !parse_dump_spec(argv[i++], &o->dump_specs[o->dump_count]))
				return invalid("--dump");
			o->dump_count++;
		} else if (!strcmp(arg, "--bp") || !strcmp(arg, "--bp-va")) {
			if (o->bp_count >= KTRACE_MAX_BREAKPOINTS ||
			    !parse_bp_spec(argv[i++], !strcmp(arg, "--bp-va"),
				&o->bp_specs[o->bp_count]))
				return invalid(arg);
			o->bp_count++;
		} else if (!strcmp(arg, "--max-steps")) {
			if (!number(argv[i++], 10, UINT64_MAX, &o->max_steps, NULL))
				return invalid(arg);
		} else {
			if (!number(argv[i++], 10, UINT32_MAX, &value, NULL))
				return invalid(arg);
			if (!strcmp(arg, "--buf-mb")) {
				if (value < 8 || value > 512)
					return invalid(arg);
				o->buf_mb = (uint32_t)value;
			} else if (!strcmp(arg, "--shard-mb")) {
				if (value < 1 || value > 1024)
					return invalid(arg);
				o->shard_mb = (uint32_t)value;
			} else if (!strcmp(arg, "--gzip-level")) {
				if (value < 1 || value > 9)
					return invalid(arg);
				o->gzip_level = (uint32_t)value;
			} else if (!strcmp(arg, "--loop-limit")) {
				o->loop_limit = (uint32_t)value;
			} else if (!strcmp(arg, "--count")) {
				if (!value || o->max_calls)
					return invalid(arg);
				o->max_calls = (uint32_t)value;
			} else if (!strcmp(arg, "--duration")) {
				o->duration_ms = value * 1000;
			} else if (!strcmp(arg, "--launch-retries")) {
				if (value < 1 || value > 10)
					return invalid(arg);
				o->launch_retries = (uint32_t)value;
			} else {
				return invalid(arg);
			}
		}
	}
	if (o->auto_launch && !o->pkg)
		return invalid("--launch");
	if (o->launch_activity && !o->auto_launch)
		return invalid("--launch-activity");
	if (o->so_path && o->pid)
		return invalid("--so-path");
	if (!o->pid && !o->pkg && !o->so_path &&
	    strlen(kt_path_basename(o->so_name)) >= KTRACE_MAX_MATCH_NAME)
		return invalid("so_name");
	if (o->extra_count && !o->pid)
		return invalid("--range");
	if (o->absolute && (!o->pid || !o->entry))
		return invalid("--entry-va");
	if (o->entry_sym && o->has_entry)
		return invalid("--entry-sym");
	if ((o->flags & KTRACE_CFG_MODULE_MODE) && !o->has_entry && !o->entry_sym) {
		fprintf(stderr, "--module requires --entry or --entry-sym\n");
		return 1;
	}
	if (!o->pid && o->has_entry && !o->entry)
		return invalid("--entry");
	if ((o->flags & KTRACE_CFG_NO_FOLLOW) &&
	    (!(o->has_entry || o->entry_sym) || (o->flags & KTRACE_CFG_MODULE_MODE)))
		return invalid("--no-follow");
	if (o->max_calls && ((o->flags & KTRACE_CFG_ONCE) ||
	    !(o->has_entry || o->entry_sym) || (o->flags & KTRACE_CFG_MODULE_MODE)))
		return invalid("--count");
	if (o->watch_count) {
		int has_entry = (o->has_entry || o->entry_sym) ? 1 : 0;

		if (!has_entry) {
			if (!o->pid || (o->flags & (KTRACE_CFG_DEFERRED_MMAP |
			    KTRACE_CFG_MODULE_MODE | KTRACE_CFG_ONCE | KTRACE_CFG_NO_FOLLOW)) ||
			    o->max_calls || o->max_steps || o->cond_count || o->bp_count)
				return invalid("--watch");
		}
	} else if (o->watch_dump_set) {
		return invalid("--watch-dump");
	}
	{
		int has_entry = (o->has_entry || o->entry_sym) ? 1 : 0;

		if (!has_entry && o->bp_count && !o->watch_count) {
			if (o->flags & (KTRACE_CFG_DEFERRED_MMAP | KTRACE_CFG_MODULE_MODE |
			    KTRACE_CFG_ONCE | KTRACE_CFG_NO_FOLLOW))
				return invalid("--bp");
			if (!o->pid || o->max_calls)
				return invalid("--bp");
		}
	}
	if (o->gzip_level != 6 && !o->gzip)
		return invalid("--gzip-level");
	if (o->has_mem_elf) {
		if (!o->pid || !o->entry_sym || o->has_entry ||
		    (o->flags & (KTRACE_CFG_DEFERRED_MMAP | KTRACE_CFG_MODULE_MODE |
		    KTRACE_CFG_ONCE | KTRACE_CFG_NO_FOLLOW)) || o->alt_entry_count)
			return invalid("--mem-elf");
	}
	if (o->alt_entry_count) {
		if (!o->pid || !(o->has_entry || o->entry_sym))
			return invalid("--entry-extra");
		if (o->flags & (KTRACE_CFG_DEFERRED_MMAP | KTRACE_CFG_MODULE_MODE | KTRACE_CFG_ONCE |
		    KTRACE_CFG_NO_FOLLOW))
			return invalid("--entry-extra");
	}
	if (o->cond_count && !o->dump_count &&
	    !(o->flags & KTRACE_CFG_COND_STOP)) {
		fprintf(stderr, "--cond requires --dump or --cond-stop\n");
		return 1;
	}
	if ((o->flags & KTRACE_CFG_COND_STOP) && !o->cond_count)
		return invalid("--cond-stop");
	if (has_bp_dump(o) && !o->dump_count) {
		fprintf(stderr, "--bp dump requires --dump\n");
		return 1;
	}
	if (o->cond_max_hits && !o->cond_count)
		return invalid("--cond-max");
	if ((o->flags & KTRACE_CFG_NO_SNAP) &&
	    ((o->flags & KTRACE_CFG_SNAP_RAW) || o->snap_cap || o->snap_spec_count ||
	     o->dump_count || (o->cond_count && !(o->flags & KTRACE_CFG_COND_STOP)) ||
	     (o->watch_count && o->watch_dump_bytes)))
		return invalid("--no-snap");
	return 0;
}
