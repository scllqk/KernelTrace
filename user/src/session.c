#include "session.h"
#include "client.h"
#include "resolve.h"

#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <sys/resource.h>
#include <time.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static volatile sig_atomic_t stop_signal;
static volatile sig_atomic_t drain_signal;

static void on_signal(int sig) {
	if (sig == SIGUSR1)
		drain_signal = 1;
	else
		stop_signal = sig;
}

static uint64_t monotonic_ms(void) {
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

static void print_start(const struct kt_session *s, const struct kt_options *o) {
	const struct ktrace_config_req *cfg = &s->cfg;

	if (o->watch_count && !o->has_entry && !o->entry_sym) {
		uint32_t i;
		printf("watching pid=%d rules=%u dump=%u", o->pid, o->watch_count,
			o->watch_dump_bytes);
		for (i = 0; i < o->watch_count; i++)
			printf(" watch%u=0x%llx/%u/%u", i,
				(unsigned long long)o->watch_specs[i].va,
				o->watch_specs[i].len, o->watch_specs[i].type);
		printf(" lossless=%d buf=%uMB -> %s%s\n",
			!(o->flags & KTRACE_CFG_NO_LOSSLESS),
			s->output.writer.chunk_count * KT_CHUNK_MB,
			s->shard_mb ? s->shard_path : o->out_path,
			s->shard_mb ? " (sharded)" : "");
		fflush(stdout);
		return;
	}
	if (!o->has_entry && !o->entry_sym && o->bp_count && !o->watch_count) {
		uint32_t i;
		printf("breakpoints pid=%d module=%s base=0x%llx rules=%u",
			o->pid, o->so_name, (unsigned long long)s->header.module_base,
			o->bp_count);
		for (i = 0; i < o->bp_count; i++)
			printf(" bp%u=0x%llx%s", i,
				(unsigned long long)o->bp_specs[i].value,
				(o->bp_specs[i].flags & KTRACE_BP_FLAG_ABS) ? "/abs" : "");
		printf(" lossless=%d buf=%uMB -> %s%s\n",
			!(o->flags & KTRACE_CFG_NO_LOSSLESS),
			s->output.writer.chunk_count * KT_CHUNK_MB,
			s->shard_mb ? s->shard_path : o->out_path,
			s->shard_mb ? " (sharded)" : "");
		fflush(stdout);
		return;
	}
	if (o->flags & KTRACE_CFG_DEFERRED_MMAP) {
		printf("armed deferred uid=%u match=%s file_off=0x%llx seg_va=0x%llx entry_off=0x%llx ",
			cfg->target_uid, cfg->match_name,
			(unsigned long long)cfg->match_file_off,
			(unsigned long long)cfg->match_seg_vaddr,
			(unsigned long long)cfg->deferred_entry_off);
	} else {
		printf("tracing pid=%d module=%s base=0x%llx ", o->pid, o->so_name,
			(unsigned long long)s->header.module_base);
	}
	printf("ranges=%u entry=0x%llx once=%d count=%u lossless=%d buf=%uMB -> %s%s\n", cfg->range_count,
		(unsigned long long)cfg->entry_pc, !!(o->flags & KTRACE_CFG_ONCE),
		cfg->max_calls ? cfg->max_calls : ((o->flags & KTRACE_CFG_ONCE) ? 1u : 0u),
		!(o->flags & KTRACE_CFG_NO_LOSSLESS),
		s->output.writer.chunk_count * KT_CHUNK_MB,
		s->shard_mb ? s->shard_path : o->out_path,
		s->shard_mb ? " (sharded)" : "");
	fflush(stdout);
}

static int poll_status(struct kt_session *s, int *running) {
	struct ktrace_status_rsp st;
	int rc = kt_client_status(&st);

	if (rc) {
		fprintf(stderr, "status failed: %d\n", rc);
		return rc;
	}
	if (!s->header.target_pid && st.resolved_pid > 0)
		kt_attached(s, &st, 0);
	*running = st.running;
	return 0;
}

static int make_shard_path(const char *base, uint32_t index, char *out, size_t size) {
	const char *slash;
	const char *dot;
	int n;

	if (index <= 1) {
		n = snprintf(out, size, "%s", base);
		return n < 0 || (size_t)n >= size ? -ENAMETOOLONG : 0;
	}
	slash = strrchr(base, '/');
	dot = strrchr(base, '.');
	if (dot && (!slash || dot > slash))
		n = snprintf(out, size, "%.*s.p%04u%s", (int)(dot - base), base, index, dot);
	else
		n = snprintf(out, size, "%s.p%04u", base, index);
	return n < 0 || (size_t)n >= size ? -ENAMETOOLONG : 0;
}

static int rotate_shard(struct kt_session *s, const struct kt_options *o) {
	struct ktrace_status_rsp st;
	struct kt_trailer_stats stats;
	struct kt_trailer_meta meta;
	uint64_t shard_bytes = s->received - s->shard_start;
	int have;
	int rc;

	if (!shard_bytes)
		return 0;
	kt_maps_async_join(&s->maps_bg, &s->maps);
	if (!s->maps.data && s->header.target_pid > 0)
		kt_capture_proc_maps(s->header.target_pid, &s->maps);
	memset(&meta, 0, sizeof(meta));
	meta.cntfrq = kt_read_cntfrq();
	meta.cfg_flags = s->cfg.cfg_flags;
	meta.result_flags = s->flags | KT_RESULT_STATUS | KT_RESULT_ACCOUNTING;
	have = kt_client_status(&st) == 0;
	if (have) {
		meta.total_steps = st.total_steps >= s->shard_steps ? st.total_steps - s->shard_steps : 0;
		meta.dropped_records = st.dropped_records >= s->shard_dropped ? st.dropped_records - s->shard_dropped : 0;
		meta.dropped_snap = st.dropped_snap;
		meta.atomic_skips = st.atomic_skips;
		meta.ext_skips = st.ext_skips;
	}
	meta.produced_bytes = shard_bytes;
	meta.stop_reason = KTRACE_STOP_SHARD;
	rc = kt_output_finish(&s->output, &s->header, &meta, &s->maps, o->include_syms,
		shard_bytes, &stats, o->gzip, o->gzip_level);
	if (rc)
		return rc;
	s->shard_count++;
	printf("shard %u: bytes=%llu -> %s\n", s->shard_count,
		(unsigned long long)shard_bytes, s->shard_path);
	fflush(stdout);
	if (have) {
		s->shard_steps = st.total_steps;
		s->shard_dropped = st.dropped_records;
	}
	s->shard_start = s->received;
	if (make_shard_path(o->out_path, s->shard_count + 1, s->shard_path, sizeof(s->shard_path)))
		return -ENAMETOOLONG;
	return kt_output_open(&s->output, s->shard_path, &s->header, o->buf_mb);
}

static void boost_consumer_sched(void) {
	struct sched_param sp;

	sp.sched_priority = 1;
	(void)pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
}

static void consume(struct kt_session *s, const struct kt_options *o) {
	struct kt_async_writer *writer = &s->output.writer;
	uint64_t start = monotonic_ms();
	uint64_t last = 0;
	uint32_t idx;
	uint32_t filled = 0;
	uint32_t idle = 0;
	uint32_t flushes = 0;
	uint32_t commit_limit = KT_CHUNK_BYTES - 1024u * 1024u;
	uint8_t *buf = kt_writer_acquire(writer, &idx);
	int running = 1;
	int draining = 0;
	int stopped = 0;

	if (s->shard_mb) {
		uint64_t shard_limit = (uint64_t)s->shard_mb * 1024u * 1024u;
		if (shard_limit < commit_limit)
			commit_limit = (uint32_t)shard_limit;
	}
	boost_consumer_sched();

	while (buf) {
		uint32_t written = 0;
		uint32_t dropped = 0;
		uint32_t space = KT_CHUNK_BYTES - filled;
		int rc;

		if (!stopped && !draining && drain_signal) {
			draining = 1;
			rc = kt_client_drain_stop();
			if (rc) {
				fprintf(stderr, "drain-stop failed: %d\n", rc);
				s->failed = 1;
			} else if (poll_status(s, &running)) {
				s->failed = 1;
				break;
			}
		}
		if (!stopped && (stop_signal || !running || s->failed ||
		    (o->duration_ms && monotonic_ms() - start >= o->duration_ms))) {
			if (stop_signal)
				s->flags |= KT_RESULT_SIGNAL;
			else if (running && !s->failed)
				s->flags |= KT_RESULT_DURATION;
			stopped = 1;
			rc = kt_client_stop();
			if (rc) {
				fprintf(stderr, "stop failed: %d\n", rc);
				s->failed = 1;
				break;
			}
		}
		rc = kt_client_drain(buf + filled, space, &written, &dropped);
		if (written > space) {
			rc = -EPROTO;
			written = 0;
		}
		if (!stopped && (written || dropped)) {
			uint64_t now = monotonic_ms();
			uint64_t gap = last ? now - last : 0;
			if (gap > s->max_gap_ms)
				s->max_gap_ms = gap;
			last = now;
			if (dropped && !s->dropped) {
				printf("warn: drop started elapsed=%llus bytes=%llu delta=%u gap=%llums\n",
					(unsigned long long)((now - start) / 1000),
					(unsigned long long)s->received, dropped, (unsigned long long)gap);
				fflush(stdout);
			}
		}
		if (written && !filled && !stopped && s->shard_mb &&
		    s->received - s->shard_start >= (uint64_t)s->shard_mb * 1024u * 1024u) {
			uint8_t *tmp = malloc(written);

			if (!tmp) {
				fprintf(stderr, "shard buffer allocation failed\n");
				s->failed = 1;
				break;
			}
			memcpy(tmp, buf, written);
			kt_writer_recycle(writer, idx);
			if (rotate_shard(s, o)) {
				free(tmp);
				s->failed = 1;
				break;
			}
			buf = kt_writer_acquire(writer, &idx);
			if (!buf) {
				free(tmp);
				s->failed = 1;
				break;
			}
			memcpy(buf, tmp, written);
			free(tmp);
			filled = 0;
		}
		s->dropped += dropped;
		s->received += written;
		filled += written;
		if (rc) {
			fprintf(stderr, "drain failed: %d (returned=%u)\n", rc, written);
			s->failed = 1;
			break;
		}
		if (stopped && !written)
			break;

		idle = written ? 0 : idle + 1;
		if (!stopped && ((written && !s->header.target_pid) || idle == 25)) {
			if (poll_status(s, &running)) {
				s->failed = 1;
				break;
			}
		}
		if (stopped && ++flushes == 64) {
			if (poll_status(s, &running) || running) {
				fprintf(stderr, "cannot verify stopped session\n");
				s->failed = 1;
				break;
			}
			flushes = 0;
		}
		if (filled >= commit_limit || (filled && idle == 25)) {
			kt_writer_commit(writer, idx, filled);
			filled = 0;
			buf = kt_writer_acquire(writer, &idx);
			if (!buf)
				break;
		}
		if (idle == 25)
			idle = 0;
		if (stopped)
			continue;
		if (!written)
			usleep(200);
		else if (written < 256u * 1024u && written + 4096u < space)
			usleep(500);
	}
	if (!buf) {
		fprintf(stderr, "writer buffer unavailable: %d\n", errno);
		s->failed = 1;
	}
	if (!stopped && kt_client_stop() != 0) {
		fprintf(stderr, "stop failed\n");
		s->failed = 1;
	}
	if (filled)
		kt_writer_commit(writer, idx, filled);
	else if (buf)
		kt_writer_recycle(writer, idx);
}

static const char *rpc_hint(int rc) {
	switch (rc) {
	case -ENOSYS:
		return "required kernel hook unsupported";
	case -ENOSPC:
		return "hardware breakpoint/watchpoint slots unavailable";
	case -EINVAL:
		return "invalid configuration";
	case -EBUSY:
		return "tracer busy";
	case -ENODEV:
		return "kernel module not loaded";
	default:
		return "error";
	}
}

int kt_run(const struct kt_options *o) {
	struct kt_session s = {0};
	struct kt_cpu_topo topo;
	struct ktrace_status_rsp hwst;
	int rc;

	rc = kt_client_ping();
	if (rc) {
		fprintf(stderr, "ABI check failed: %d\n", rc);
		return 1;
	}
	if (kt_client_status(&hwst) == 0 &&
	    hwst.hdr.abi_minor >= KTRACE_ABI_HW_CAPS_MINOR) {
		if (o->watch_count && o->watch_count > hwst.wrp_slots) {
			fprintf(stderr, "watch rules %u exceed hardware WRP slots %u\n",
				o->watch_count, hwst.wrp_slots);
			return 1;
		}
		if (!(o->has_entry || o->entry_sym) && o->bp_count &&
		    !o->watch_count && o->bp_count > hwst.brp_slots) {
			fprintf(stderr, "breakpoints %u exceed hardware BRP slots %u\n",
				o->bp_count, hwst.brp_slots);
			return 1;
		}
		if (o->alt_entry_count) {
			uint32_t usable = hwst.brp_slots > 1u ? hwst.brp_slots - 1u : 0u;
			if (1u + o->alt_entry_count > usable) {
				fprintf(stderr, "entries %u exceed usable hardware BRP slots %u (1 reserved for trace)\n",
					1u + o->alt_entry_count, usable);
				return 1;
			}
		}
	}
	if (kt_prepare(&s, o))
		return 1;
	stop_signal = 0;
	drain_signal = 0;
	signal(SIGINT, on_signal);
	signal(SIGTERM, on_signal);
	signal(SIGUSR1, on_signal);
	setpriority(PRIO_PROCESS, 0, -20);
	s.shard_mb = o->shard_mb;
	if (make_shard_path(o->out_path, 1, s.shard_path, sizeof(s.shard_path))) {
		fprintf(stderr, "output path too long\n");
		kt_maps_buf_free(&s.maps);
		return 1;
	}
	rc = kt_output_open(&s.output, s.shard_mb ? s.shard_path : o->out_path, &s.header, o->buf_mb);
	if (rc) {
		fprintf(stderr, "open %s failed: %d\n", s.shard_mb ? s.shard_path : o->out_path, rc);
		kt_maps_buf_free(&s.maps);
		return 1;
	}
	if (o->pin_big) {
		if (!kt_detect_cpu_topo(&topo))
			s.target_mask = topo.big_mask;
		else
			fprintf(stderr, "warning: CPU topology unavailable\n");
	}
	if (stop_signal)
		goto abort;
	if (o->auto_launch && kt_force_stop_pkg(o->pkg)) {
		fprintf(stderr, "package stop failed\n");
		goto abort;
	}
	rc = kt_client_configure(&s.cfg);
	if (rc) {
		fprintf(stderr, "configure failed: %d (%s)\n", rc, rpc_hint(rc));
		goto abort;
	}
	if (stop_signal)
		goto abort;
	rc = kt_client_start();
	if (rc) {
		fprintf(stderr, "start failed: %d (%s)\n", rc, rpc_hint(rc));
		goto abort;
	}
	if (o->pid && s.target_mask && kt_affinity_apply(&s.affinity, o->pid, s.target_mask))
		fprintf(stderr, "warning: could not apply all requested CPU masks\n");
	print_start(&s, o);
	if (o->auto_launch &&
	    kt_launch_pkg_activity(o->pkg, o->launch_activity, o->launch_retries)) {
		fprintf(stderr, "package launch failed\n");
		s.failed = 1;
	}
	consume(&s, o);
	return kt_finish(&s, o);

abort:
	kt_output_abort(&s.output);
	kt_maps_buf_free(&s.maps);
	return 1;
}
