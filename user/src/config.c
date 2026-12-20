#include "session.h"
#include "client.h"
#include "resolve.h"
#include "snaprules.h"
#include "io.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

static uint64_t host_page_size(void) {
	long ps = sysconf(_SC_PAGESIZE);
	return ps > 0 ? (uint64_t)ps : 4096ULL;
}

static int range_contains(const struct ktrace_config_req *cfg, uint64_t va) {
	for (uint32_t i = 0; i < cfg->range_count; i++) {
		if (va >= cfg->ranges[i].start && va < cfg->ranges[i].end)
			return 1;
	}
	return 0;
}

static int add_range(struct ktrace_config_req *cfg, uint64_t start, uint64_t end) {
	if (end <= start)
		return -1;
	for (uint32_t i = 0; i < cfg->range_count; i++) {
		if (cfg->ranges[i].start == start && cfg->ranges[i].end == end)
			return 0;
	}
	if (cfg->range_count >= KTRACE_MAX_RANGES)
		return -1;
	cfg->ranges[cfg->range_count].start = start;
	cfg->ranges[cfg->range_count].end = end;
	cfg->range_count++;
	return 0;
}

static const char *entry_symbol_name(const char *spec, const char *so_name) {
	const char *bang;
	char lib[256];
	size_t n;

	if (!spec || !spec[0])
		return NULL;
	bang = strchr(spec, '!');
	if (!bang)
		return spec;
	if (bang == spec || !bang[1])
		return NULL;
	n = (size_t)(bang - spec);
	if (n >= sizeof(lib))
		return NULL;
	memcpy(lib, spec, n);
	lib[n] = '\0';
	if (strcmp(kt_path_basename(lib), kt_path_basename(so_name)) != 0)
		return NULL;
	return bang + 1;
}

int kt_prepare(struct kt_session *session, const struct kt_options *o) {
	struct ktrace_config_req *cfg = &session->cfg;
	struct kt_trace_file_header *fhdr = &session->header;
	struct kt_elf_info elf_info = {0};
	const char *name = kt_path_basename(o->so_name);
	const char *sym_name = NULL;
	const char *so_path = o->so_path;
	char auto_so_path[512];
	uint64_t sym_va = 0;
	uint32_t target_uid = o->uid;
	int has_elf = 0;
	int rc;

	if (o->entry_sym) {
		sym_name = entry_symbol_name(o->entry_sym, o->so_name);
		if (!sym_name) {
			fprintf(stderr, "invalid entry symbol: %s\n", o->entry_sym);
			return 1;
		}
	}

	cfg->cfg_flags = o->flags;
	cfg->max_steps = o->max_steps;
	cfg->loop_limit = o->loop_limit;
	cfg->max_calls = o->max_calls;
	cfg->module_base = 0;
	cfg->watch_count = o->watch_count;
	cfg->watch_dump_bytes = o->watch_count ? o->watch_dump_bytes : 0;
	cfg->cond_count = o->cond_count;
	cfg->cond_max_hits = o->cond_max_hits;
	cfg->bp_count = o->bp_count;
	cfg->dump_count = 0;
	cfg->ptr_chain_count = 0;
	cfg->alt_entry_count = 0;
	for (uint32_t i = 0; i < o->watch_count && i < KTRACE_MAX_WATCH_RULES; i++) {
		cfg->watch_rules[i].va = o->watch_specs[i].va;
		cfg->watch_rules[i].len = o->watch_specs[i].len;
		cfg->watch_rules[i].type = o->watch_specs[i].type;
	}
	for (uint32_t i = 0; i < o->bp_count && i < KTRACE_MAX_BREAKPOINTS; i++) {
		cfg->bp_rules[i].va = o->bp_specs[i].value;
		cfg->bp_rules[i].flags = o->bp_specs[i].flags;
		cfg->bp_rules[i].reserved = 0;
	}
	for (uint32_t i = 0; i < o->cond_count && i < KTRACE_MAX_COND_RULES; i++) {
		cfg->cond_rules[i].value = o->cond_specs[i].value;
		cfg->cond_rules[i].addr = o->cond_specs[i].addr;
		cfg->cond_rules[i].kind = o->cond_specs[i].kind;
		cfg->cond_rules[i].op = o->cond_specs[i].op;
		cfg->cond_rules[i].reg = o->cond_specs[i].reg;
		cfg->cond_rules[i].flags = o->cond_specs[i].flags;
		cfg->cond_rules[i].reserved = 0;
	}
	fhdr->magic = KTRACE_FILE_MAGIC;
	fhdr->version = KTRACE_FILE_VERSION;
	if (strlen(name) >= sizeof(fhdr->module_name)) {
		fprintf(stderr, "module name too long\n");
		return 1;
	}
	strcpy(fhdr->module_name, name);
	if (o->has_mem_elf) {
		struct kt_mem_elf_info minfo;

		if (!sym_name) {
			fprintf(stderr, "--mem-elf requires --entry-sym\n");
			return 1;
		}
		if (kt_resolve_mem_elf_symbol(o->pid, o->mem_elf, sym_name, &minfo) != 0) {
			fprintf(stderr, "resolve memory ELF symbol %s at 0x%llx failed\n",
				sym_name, (unsigned long long)o->mem_elf);
			return 1;
		}
		cfg->target_pid = o->pid;
		cfg->module_base = o->mem_elf;
		cfg->entry_pc = minfo.sym_va;
		for (uint32_t i = 0; i < minfo.range_count; i++)
			if (add_range(cfg, minfo.ranges[i].start, minfo.ranges[i].end))
				goto invalid_range;
		for (uint32_t i = 0; i < o->extra_count; i++)
			if (add_range(cfg, o->extra_ranges[i].start, o->extra_ranges[i].end))
				goto invalid_range;
		fhdr->target_pid = o->pid;
		fhdr->module_base = o->mem_elf;
		fhdr->entry_pc = cfg->entry_pc;
		fhdr->range_count = cfg->range_count;
		for (uint32_t i = 0; i < cfg->range_count; i++)
			fhdr->ranges[i] = cfg->ranges[i];
		kt_capture_proc_maps(o->pid, &session->maps);
	} else if (o->flags & KTRACE_CFG_DEFERRED_MMAP) {
		uint64_t page_size = host_page_size();
		if (o->pkg) {
			rc = kt_resolve_pkg_uid(o->pkg, &target_uid);
			if (rc != 0) {
				fprintf(stderr, "resolve_pkg_uid(%s) failed: %d\n", o->pkg, rc);
				return 1;
			}
		}
		if (so_path) {
			if (sym_name)
				rc = kt_resolve_file_so_symbol(so_path, o->so_name, page_size,
					sym_name, &elf_info, &sym_va);
			else
				rc = kt_resolve_file_so(so_path, o->so_name, page_size, &elf_info);
			if (rc != 0) {
				fprintf(stderr, "resolve_file_so(%s) failed: %d\n", so_path, rc);
				return 1;
			}
			has_elf = 1;
		} else if (o->pkg) {
			if (sym_name)
				rc = kt_resolve_pkg_so_symbol(o->pkg, o->so_name, page_size,
					sym_name, &elf_info, &sym_va);
			else
				rc = kt_resolve_pkg_so(o->pkg, o->so_name, page_size, &elf_info);
			if (rc != 0) {
				fprintf(stderr, "resolve_pkg_so(%s, %s) failed: %d\n", o->pkg, o->so_name, rc);
				return 1;
			}
			has_elf = 1;
		} else if (kt_find_so_path(o->so_name, auto_so_path, sizeof(auto_so_path)) == 0) {
			so_path = auto_so_path;
			if (sym_name)
				rc = kt_resolve_file_so_symbol(so_path, o->so_name, page_size,
					sym_name, &elf_info, &sym_va);
			else
				rc = kt_resolve_file_so(so_path, o->so_name, page_size, &elf_info);
			if (rc != 0) {
				fprintf(stderr, "resolve_file_so(%s) failed: %d\n", so_path, rc);
				return 1;
			}
			has_elf = 1;
		} else if (sym_name) {
			fprintf(stderr, "resolve entry symbol requires --so-path or --pkg\n");
			return 1;
		} else {
			fprintf(stderr, "warning: no ELF file found for %s; use --so-path for accurate deferred base\n",
				o->so_name);
		}

		cfg->target_uid = target_uid;

		if (has_elf) {
			cfg->cfg_flags |= KTRACE_CFG_MATCH_FILE_OFF;
			cfg->match_file_off = elf_info.trigger_file_off;
			cfg->match_seg_vaddr = elf_info.trigger_seg_vaddr;
			snprintf(cfg->match_name, sizeof(cfg->match_name), "%s", elf_info.match_name);
			for (uint32_t i = 0; i < elf_info.range_count; i++)
				if (add_range(cfg, elf_info.rel_ranges[i].start, elf_info.rel_ranges[i].end))
					goto invalid_range;
		} else {
			snprintf(cfg->match_name, sizeof(cfg->match_name), "%s", name);
		}

		if (sym_name && has_elf)
			cfg->deferred_entry_off = sym_va;
		else if (o->has_entry)
			cfg->deferred_entry_off = o->entry;
	} else if (o->watch_count && !o->has_entry && !o->entry_sym) {
		cfg->target_pid = o->pid;
		fhdr->target_pid = o->pid;
		kt_capture_proc_maps(o->pid, &session->maps);
	} else {
		struct kt_module_maps maps;
		rc = kt_resolve_module_maps(o->pid, o->so_name, &maps);
		if (rc != 0 && o->absolute && o->entry) {
			struct ktrace_va_range vma;
			if (kt_resolve_va_vma(o->pid, o->entry, &vma) == 0) {
				memset(&maps, 0, sizeof(maps));
				maps.base_addr = vma.start;
				maps.range_count = 1;
				maps.exec_ranges[0] = vma;
				rc = 0;
			}
		}
		if (rc != 0) {
			fprintf(stderr, "resolve_module_maps(%d, %s) failed: %d\n", o->pid, o->so_name, rc);
			return 1;
		}
		cfg->module_base = maps.base_addr;

		cfg->target_pid = o->pid;
		if (o->entry_sym) {
			if (!sym_name || kt_resolve_pid_so_symbol(o->pid, o->so_name, sym_name, &sym_va) != 0) {
				fprintf(stderr, "resolve entry symbol %s in %s failed\n", o->entry_sym, o->so_name);
				return 1;
			}
			if (sym_va > UINT64_MAX - maps.base_addr)
				goto invalid_range;
			cfg->entry_pc = maps.base_addr + sym_va;
		} else if (o->absolute)
			cfg->entry_pc = o->entry;
		else if (o->has_entry) {
			if (o->entry > UINT64_MAX - maps.base_addr)
				goto invalid_range;
			cfg->entry_pc = maps.base_addr + o->entry;
		}

		for (uint32_t i = 0; i < maps.range_count; i++)
			if (add_range(cfg, maps.exec_ranges[i].start, maps.exec_ranges[i].end))
				goto invalid_range;
		for (uint32_t i = 0; i < o->extra_count; i++)
			if (add_range(cfg, o->extra_ranges[i].start, o->extra_ranges[i].end))
				goto invalid_range;

		for (uint32_t i = 0; i < o->alt_entry_count && i < KTRACE_MAX_ALT_ENTRIES; i++) {
			const struct kt_alt_spec *alt = &o->alt_entries[i];
			uint64_t ava = 0;

			if (alt->kind == 1)
				ava = alt->value;
			else if (alt->kind == 0) {
				if (alt->value > UINT64_MAX - maps.base_addr)
					goto invalid_range;
				ava = maps.base_addr + alt->value;
			} else {
				uint64_t alt_sym = 0;
				if (kt_resolve_pid_so_symbol(o->pid, o->so_name, alt->sym, &alt_sym) != 0) {
					fprintf(stderr, "resolve extra entry symbol %s in %s failed\n",
						alt->sym, o->so_name);
					return 1;
				}
				if (alt_sym > UINT64_MAX - maps.base_addr)
					goto invalid_range;
				ava = maps.base_addr + alt_sym;
			}
			if (!ava)
				goto invalid_range;
			cfg->alt_entry_pc[i] = ava;
			if (!range_contains(cfg, ava)) {
				struct ktrace_va_range vma;
				if (kt_resolve_va_vma(o->pid, ava, &vma) != 0 ||
				    add_range(cfg, vma.start, vma.end))
					goto invalid_range;
			}
		}
		cfg->alt_entry_count = o->alt_entry_count;

		if (o->absolute && !cfg->entry_pc) {
			fprintf(stderr, "--entry-va requires a nonzero address\n");
			return 1;
		}
		if (o->absolute && cfg->entry_pc) {
			struct ktrace_va_range evma;
			if (kt_resolve_va_vma(o->pid, cfg->entry_pc, &evma) != 0) {
				fprintf(stderr, "entry VA 0x%llx is not in an executable mapping\n",
					(unsigned long long)cfg->entry_pc);
				return 1;
			}
		}
		if (cfg->entry_pc) {
			uint64_t target_va = 0;
			if (kt_probe_trampoline_target(o->pid, cfg->entry_pc, &target_va) == 0 &&
			    !range_contains(cfg, target_va)) {
				struct ktrace_va_range vma;
				if (kt_resolve_va_vma(o->pid, target_va, &vma) == 0 &&
				    add_range(cfg, vma.start, vma.end) == 0) {
					printf("auto-added trampoline target vma: 0x%llx-0x%llx (target=0x%llx)\n",
						(unsigned long long)vma.start,
						(unsigned long long)vma.end,
						(unsigned long long)target_va);
				}
			}
		}

		fhdr->target_pid = o->pid;
		fhdr->module_base = maps.base_addr;
		fhdr->entry_pc = cfg->entry_pc;
		fhdr->range_count = cfg->range_count;
		for (uint32_t i = 0; i < cfg->range_count; i++)
			fhdr->ranges[i] = cfg->ranges[i];
		kt_capture_proc_maps(o->pid, &session->maps);
	}
	if (kt_snaprules_populate(cfg, o, session->maps.data) != 0) {
		fprintf(stderr, "snap rules or pointer chains exceed limits\n");
		return 1;
	}
	return 0;

invalid_range:
	fprintf(stderr, "invalid range or more than %u ranges\n", KTRACE_MAX_RANGES);
	return 1;
}

static void update_deferred_header(struct kt_trace_file_header *fhdr,
	const struct ktrace_config_req *cfg, const struct ktrace_status_rsp *st) {
	fhdr->target_pid = st->resolved_pid;
	fhdr->module_base = st->resolved_base;
	fhdr->entry_pc = st->resolved_entry_pc;
	if (cfg->range_count > 0) {
		fhdr->range_count = cfg->range_count;
		for (uint32_t i = 0; i < cfg->range_count && i < KTRACE_MAX_RANGES; i++) {
			fhdr->ranges[i].start = cfg->ranges[i].start + st->resolved_base;
			fhdr->ranges[i].end = cfg->ranges[i].end + st->resolved_base;
		}
	} else if (st->resolved_pid > 0) {
		struct kt_module_maps maps;
		if (kt_resolve_module_maps(st->resolved_pid, fhdr->module_name, &maps) == 0) {
			fhdr->range_count = maps.range_count;
			for (uint32_t i = 0; i < maps.range_count && i < KTRACE_MAX_RANGES; i++)
				fhdr->ranges[i] = maps.exec_ranges[i];
		}
	}
}

void kt_attached(struct kt_session *s, const struct ktrace_status_rsp *st, int final) {
	int first = !s->header.target_pid;

	update_deferred_header(&s->header, &s->cfg, st);
	if (!first)
		return;
	if (!final) {
		if (st->running && s->target_mask &&
		    kt_affinity_apply(&s->affinity, st->resolved_pid, s->target_mask))
			fprintf(stderr, "warning: could not apply all requested CPU masks\n");
		kt_maps_async_start(&s->maps_bg, st->resolved_pid);
	}
	printf("attached pid=%d base=0x%llx entry=0x%llx\n", st->resolved_pid,
		(unsigned long long)st->resolved_base,
		(unsigned long long)st->resolved_entry_pc);
	fflush(stdout);
}
