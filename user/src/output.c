#include "output.h"
#include "io.h"
#include "symbols.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

static void discard(struct kt_output *out, int fd) {
	close(fd);
	if (unlink(out->temporary) != 0)
		fprintf(stderr, "cannot remove %s: %s\n", out->temporary, strerror(errno));
	free(out->temporary);
}

int kt_output_open(struct kt_output *out, const char *path,
	const struct kt_trace_file_header *header, uint32_t buf_mb) {
	const char suffix[] = ".partial.XXXXXX";
	size_t size = strlen(path) + sizeof(suffix);
	struct stat st;
	int fd;
	int rc;

	if (!lstat(path, &st)) {
		if (!S_ISREG(st.st_mode))
			return -EINVAL;
	} else if (errno != ENOENT) {
		return -errno;
	}
	out->path = path;
	out->temporary = malloc(size);
	if (!out->temporary)
		return -ENOMEM;
	snprintf(out->temporary, size, "%s%s", path, suffix);
	fd = mkstemp(out->temporary);
	if (fd < 0) {
		rc = -errno;
		free(out->temporary);
		return rc;
	}
	rc = fcntl(fd, F_SETFD, FD_CLOEXEC) < 0 ? -errno : kt_write_all(fd, header, sizeof(*header));
	if (!rc)
		rc = kt_writer_start(&out->writer, fd, KT_CHUNK_BYTES,
			(buf_mb + KT_CHUNK_MB - 1u) / KT_CHUNK_MB);
	if (rc)
		discard(out, fd);
	return rc;
}

void kt_output_abort(struct kt_output *out) {
	kt_writer_finish(&out->writer);
	discard(out, out->writer.fd);
}

static int compress_output(const char *raw_path, const char *dst_path, uint32_t level) {
	size_t size = strlen(dst_path) + sizeof(".gzpartial.XXXXXX");
	char *tmp = malloc(size);
	char mode[16];
	unsigned char *buf = NULL;
	int src = -1;
	int fd = -1;
	gzFile gz = NULL;
	int rc = 0;

	if (!tmp)
		return -ENOMEM;
	snprintf(tmp, size, "%s.gzpartial.XXXXXX", dst_path);
	fd = mkstemp(tmp);
	if (fd < 0) {
		rc = -errno;
		goto out;
	}
	snprintf(mode, sizeof(mode), "wb%u", level);
	gz = gzdopen(fd, mode);
	if (!gz) {
		rc = -ENOMEM;
		close(fd);
		fd = -1;
		goto out;
	}
	fd = -1;
	gzbuffer(gz, 1u << 20);
	buf = malloc(1u << 18);
	if (!buf) {
		rc = -ENOMEM;
		goto out;
	}
	src = open(raw_path, O_RDONLY);
	if (src < 0) {
		rc = -errno;
		goto out;
	}
	for (;;) {
		ssize_t n = read(src, buf, 1u << 18);

		if (n < 0) {
			if (errno == EINTR)
				continue;
			rc = -errno;
			break;
		}
		if (!n)
			break;
		if (gzwrite(gz, buf, (unsigned int)n) != (int)n) {
			rc = -EIO;
			break;
		}
	}
	if (src >= 0) {
		close(src);
		src = -1;
	}
	if (!rc && gzclose(gz) != Z_OK)
		rc = -EIO;
	else if (gz) {
		gz = NULL;
	}
	if (!rc) {
		int gfd = open(tmp, O_RDONLY);
		if (gfd >= 0) {
			if (fsync(gfd) != 0)
				rc = -errno;
			close(gfd);
		}
	}
	if (!rc && rename(tmp, dst_path) != 0)
		rc = -errno;
	if (!rc && unlink(raw_path) != 0)
		rc = -errno;
out:
	if (gz) {
		int gerr = Z_OK;
		(void)gzerror(gz, &gerr);
		gzclose(gz);
	}
	if (src >= 0)
		close(src);
	if (rc && tmp)
		unlink(tmp);
	free(buf);
	free(tmp);
	return rc;
}

int kt_output_finish(struct kt_output *out, struct kt_trace_file_header *header,
	struct kt_trailer_meta *meta, const struct kt_maps_buf *maps, int include_syms,
	uint64_t received, struct kt_trailer_stats *stats, int gzip, uint32_t gzip_level) {
	struct kt_async_writer *w = &out->writer;
	char sym_dir[KT_KSYM_MAX_PATH] = {0};
	struct stat st;
	int rc = kt_writer_finish(w);

	meta->written_bytes = w->written_bytes;
	if (fstat(w->fd, &st) < 0) {
		if (!rc)
			rc = -errno;
	} else if (st.st_size < (off_t)sizeof(*header)) {
		rc = -EIO;
	} else {
		meta->written_bytes = (uint64_t)st.st_size - sizeof(*header);
		if (!rc && (w->written_bytes != received || meta->written_bytes != received))
			rc = -EIO;
	}
	if ((meta->cfg_flags & KTRACE_CFG_DEFERRED_MMAP) && header->target_pid > 0) {
		int update = kt_pwrite_all(w->fd, header, sizeof(*header), 0);
		if (update && !rc)
			rc = update;
	}
	if (rc) {
		fprintf(stderr, "writer io error: %d (received=%llu written=%llu)\n", rc,
			(unsigned long long)received, (unsigned long long)meta->written_bytes);
	} else {
		if (include_syms && kt_symbols_default_dir(sym_dir, sizeof(sym_dir)) != 0)
			fprintf(stderr, "warning: symbol directory unavailable\n");
		rc = kt_trailer_append(w->fd, header, meta, maps, sym_dir, include_syms, stats);
		if (rc)
			fprintf(stderr, "trailer append failed: %d\n", rc);
	}
	if (!rc && fsync(w->fd) != 0)
		rc = -errno;
	if (close(w->fd) != 0 && !rc)
		rc = -errno;
	if (!rc && !(meta->result_flags & KT_RESULT_PARTIAL)) {
		if (gzip)
			rc = compress_output(out->temporary, out->path, gzip_level);
		else if (rename(out->temporary, out->path) != 0)
			rc = -errno;
	}
	if (rc)
		fprintf(stderr, "output failed: %s\n", strerror(-rc));
	if (rc || (meta->result_flags & KT_RESULT_PARTIAL)) {
		if (meta->written_bytes || received)
			fprintf(stderr, "incomplete output retained: %s\n", out->temporary);
		else if (unlink(out->temporary) != 0)
			fprintf(stderr, "cannot remove %s: %s\n", out->temporary, strerror(errno));
	}
	free(out->temporary);
	return rc;
}
