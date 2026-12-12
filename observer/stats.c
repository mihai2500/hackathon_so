#include <string.h>
#include <stdio.h>
#include <sys/syscall.h>

#include "stats.h"

const char *syscall_name(__u32 id)
{
#define SYSCALL_NAME(name) [SYS_##name] = #name
	static const char *const names[SYSCALL_NR_LIMIT] = {
		SYSCALL_NAME(read), SYSCALL_NAME(write), SYSCALL_NAME(openat),
		SYSCALL_NAME(close), SYSCALL_NAME(futex),
#ifdef SYS_epoll_wait
		SYSCALL_NAME(epoll_wait),
#endif
		SYSCALL_NAME(epoll_pwait), SYSCALL_NAME(epoll_ctl),
		SYSCALL_NAME(recvfrom), SYSCALL_NAME(sendto), SYSCALL_NAME(mmap),
		SYSCALL_NAME(munmap), SYSCALL_NAME(nanosleep),
		SYSCALL_NAME(clock_nanosleep), SYSCALL_NAME(clock_gettime),
		SYSCALL_NAME(rt_sigaction), SYSCALL_NAME(exit_group),
		SYSCALL_NAME(exit), SYSCALL_NAME(getpid), SYSCALL_NAME(gettid),
		SYSCALL_NAME(readv), SYSCALL_NAME(writev), SYSCALL_NAME(pread64),
		SYSCALL_NAME(pwrite64), SYSCALL_NAME(fsync), SYSCALL_NAME(fdatasync),
		SYSCALL_NAME(socket), SYSCALL_NAME(accept), SYSCALL_NAME(accept4),
		SYSCALL_NAME(connect), SYSCALL_NAME(bind), SYSCALL_NAME(listen),
		SYSCALL_NAME(recvmsg), SYSCALL_NAME(sendmsg), SYSCALL_NAME(ioctl),
		SYSCALL_NAME(fcntl), SYSCALL_NAME(lseek), SYSCALL_NAME(brk),
		SYSCALL_NAME(mprotect), SYSCALL_NAME(sched_yield),
	};
#undef SYSCALL_NAME

	return id < SYSCALL_NR_LIMIT && names[id] ? names[id] : "unknown";
}

void io_add(struct transfer_counts *total, const struct transfer_counts *part)
{
	total->read_bytes += part->read_bytes;
	total->write_bytes += part->write_bytes;
	total->reads += part->reads;
	total->writes += part->writes;
	total->errors += part->errors;
}

static struct transfer_counts io_difference(struct transfer_counts cur,
					   struct transfer_counts prev)
{
	cur.read_bytes -= prev.read_bytes;
	cur.write_bytes -= prev.write_bytes;
	cur.reads -= prev.reads;
	cur.writes -= prev.writes;
	cur.errors -= prev.errors;
	return cur;
}

int io_update(struct io_table *previous, struct io_table *interval, int fd,
	      struct transfer_counts total)
{
	size_t i = 0;
	struct descriptor_io item = {.fd = fd, .counts = total};

	while (i < previous->used && previous->entries[i].fd != fd)
		i++;
	if (i >= IO_FD_LIMIT || interval->used >= IO_FD_LIMIT)
		return -1;
	if (i == previous->used)
		previous->used++;
	else
		item.counts = io_difference(total, previous->entries[i].counts);
	previous->entries[i] = (struct descriptor_io){.fd = fd, .counts = total};
	if (item.counts.reads || item.counts.writes)
		interval->entries[interval->used++] = item;
	return 0;
}

struct syscall_stats stats_sum(const struct syscall_stats *values,
			       int num_cpus, __s64 now_ns)
{
	struct syscall_stats total = {0};

	for (int cpu = 0; cpu < num_cpus; cpu++) {
		const struct syscall_stats *s = &values[cpu];

		__s64 balance = s->scheduler.balance_ns;

		/* Resolve a running slice only in the snapshot. */
		if (balance < 0)
			balance += now_ns;
		total.scheduler.balance_ns += balance;
		total.scheduler.switches += s->scheduler.switches;
		for (int b = 0; b < SYSCALL_HIST_BUCKETS; b++)
			total.duration_hist[b] += s->duration_hist[b];
		io_add(&total.io, &s->io);
		total.io_ungrouped += s->io_ungrouped;
		for (int b = 0; b < SYSCALL_HIST_BUCKETS; b++)
			total.io_latency.hist[b] += s->io_latency.hist[b];
		total.faults.minor += s->faults.minor;
		total.faults.major += s->faults.major;
		total.faults.missed += s->faults.missed;
		total.faults.latency.total_ns += s->faults.latency.total_ns;
		for (int b = 0; b < SYSCALL_HIST_BUCKETS; b++)
			total.faults.latency.hist[b] += s->faults.latency.hist[b];
		total.off_cpu.total_ns += s->off_cpu.total_ns;
		total.blocked_ns += s->blocked_ns;
		total.off_runnable_ns += s->off_runnable_ns;
		for (int b = 0; b < SYSCALL_HIST_BUCKETS; b++)
			total.off_cpu.hist[b] += s->off_cpu.hist[b];
		total.runnable.total_ns += s->runnable.total_ns;
		for (int b = 0; b < SYSCALL_HIST_BUCKETS; b++)
			total.runnable.hist[b] += s->runnable.hist[b];
		total.errors += s->errors;
		total.cpu_migrations += s->cpu_migrations;
		total.event_drops += s->event_drops;
		total.unmatched_exits += s->unmatched_exits;
		total.start_failures += s->start_failures;
	}
	return total;
}

struct syscall_interval stats_delta(const struct syscall_stats *current,
				    const struct syscall_stats *previous,
				    __u64 elapsed_ns)
{
	struct syscall_interval delta = {0};
	__s64 cpu_ns = current->scheduler.balance_ns;
	__s64 prev_ns = previous->scheduler.balance_ns;

	for (int b = 0; b < SYSCALL_HIST_BUCKETS; b++) {
		delta.stats.duration_hist[b] =
			current->duration_hist[b] - previous->duration_hist[b];
		delta.syscall_count += delta.stats.duration_hist[b];
	}
	delta.elapsed_ns = elapsed_ns;
	delta.stats.io = io_difference(current->io, previous->io);
	delta.stats.io_ungrouped = current->io_ungrouped - previous->io_ungrouped;
	for (int b = 0; b < SYSCALL_HIST_BUCKETS; b++)
		delta.stats.io_latency.hist[b] =
			current->io_latency.hist[b] - previous->io_latency.hist[b];
	delta.stats.faults.minor = current->faults.minor - previous->faults.minor;
	delta.stats.faults.major = current->faults.major - previous->faults.major;
	delta.stats.faults.missed = current->faults.missed - previous->faults.missed;
	delta.stats.faults.latency.total_ns =
		current->faults.latency.total_ns - previous->faults.latency.total_ns;
	for (int b = 0; b < SYSCALL_HIST_BUCKETS; b++)
		delta.stats.faults.latency.hist[b] =
			current->faults.latency.hist[b] - previous->faults.latency.hist[b];
	delta.stats.off_cpu.total_ns =
		current->off_cpu.total_ns - previous->off_cpu.total_ns;
	delta.stats.blocked_ns = current->blocked_ns - previous->blocked_ns;
	delta.stats.off_runnable_ns =
		current->off_runnable_ns - previous->off_runnable_ns;
	for (int b = 0; b < SYSCALL_HIST_BUCKETS; b++)
		delta.stats.off_cpu.hist[b] =
			current->off_cpu.hist[b] - previous->off_cpu.hist[b];
	delta.stats.runnable.total_ns =
		current->runnable.total_ns - previous->runnable.total_ns;
	for (int b = 0; b < SYSCALL_HIST_BUCKETS; b++)
		delta.stats.runnable.hist[b] =
			current->runnable.hist[b] - previous->runnable.hist[b];
	delta.stats.errors = current->errors - previous->errors;
	delta.stats.cpu_migrations = current->cpu_migrations - previous->cpu_migrations;
	delta.stats.event_drops = current->event_drops - previous->event_drops;
	delta.stats.unmatched_exits =
		current->unmatched_exits - previous->unmatched_exits;
	delta.stats.start_failures =
		current->start_failures - previous->start_failures;
	/* A slice can close between copying its CPU slot and reading the
	 * clock. Keep the last published total until the kernel catches up.
	 */
	if (cpu_ns < prev_ns)
		cpu_ns = prev_ns;
	delta.stats.scheduler.balance_ns = cpu_ns;
	delta.stats.scheduler.switches =
		current->scheduler.switches - previous->scheduler.switches;
	if (elapsed_ns)
		delta.cpu_percent = 100.0 * (cpu_ns - prev_ns) / elapsed_ns;
	return delta;
}

struct syscall_metrics syscall_metrics_sum(const struct syscall_metrics *values,
					   int num_cpus)
{
	struct syscall_metrics total = {0};

	for (int cpu = 0; cpu < num_cpus; cpu++) {
		const struct syscall_metrics *value = &values[cpu];

		total.count += value->count;
		total.total_ns += value->total_ns;
		total.errors += value->errors;
		if (value->max_ns > total.max_ns)
			total.max_ns = value->max_ns;
	}
	return total;
}

void stats_top_add(struct syscall_top *top, __u32 id,
		   const struct syscall_metrics *metrics)
{
	size_t pos = 0;

	if (!metrics->count)
		return;
	while (pos < top->count) {
		const struct syscall_rank *entry = &top->entries[pos];

		if (metrics->total_ns > entry->metrics.total_ns ||
		    (metrics->total_ns == entry->metrics.total_ns && id < entry->id))
			break;
		pos++;
	}
	if (pos == SYSCALL_TOP_COUNT)
		return;
	if (top->count < SYSCALL_TOP_COUNT)
		top->count++;
	for (size_t i = top->count - 1; i > pos; i--)
		top->entries[i] = top->entries[i - 1];
	top->entries[pos] = (struct syscall_rank){.id = id, .metrics = *metrics};
}

int stats_format_json(char *buf, size_t size, time_t timestamp, pid_t pid,
		      const struct syscall_interval *delta)
{
	const struct syscall_stats *s = &delta->stats;
	const struct syscall_top *top = &delta->top;
	const __u64 *hist = s->duration_hist;
	int len;

	_Static_assert(SYSCALL_HIST_BUCKETS == 5, "Update JSON bucket list");
	len = snprintf(
		buf, size,
		"{\"timestamp\":%lld,\"pid\":%d,\"syscall_count\":%llu,"
		"\"syscall_errors\":%llu,\"unmatched_exits\":%llu,"
		"\"start_failures\":%llu,"
		"\"syscall_duration_histogram\":[%llu,%llu,%llu,%llu,%llu],"
		"\"top_syscalls\":[",
		(long long)timestamp, pid, delta->syscall_count, s->errors,
		s->unmatched_exits, s->start_failures, hist[0], hist[1],
		hist[2], hist[3], hist[4]);
	if (len < 0 || (size_t)len >= size || top->count > SYSCALL_TOP_COUNT)
		return -1;
	for (size_t i = 0; i < top->count; i++) {
		const struct syscall_rank *entry = &top->entries[i];
		const struct syscall_metrics *m = &entry->metrics;

		buf += len;
		size -= len;
		len = snprintf(buf, size,
			       "%s{\"name\":\"%s\",\"id\":%u,\"count\":%llu,"
			       "\"total_us\":%llu,\"max_us\":%llu,\"errors\":%llu}",
			       i ? "," : "", syscall_name(entry->id), entry->id,
			       m->count, m->total_ns / 1000, m->max_ns / 1000, m->errors);
		if (len < 0 || (size_t)len >= size)
			return -1;
	}
	buf += len;
	size -= len;
	len = snprintf(buf, size,
		       "],\"cpu_time_ms\":%.6f,\"cpu_percent\":%.6f,"
		       "\"cpu_migrations\":%llu,"
		       "\"event_drops\":%llu,"
		       "\"runnable_delay_ms\":%.6f,"
		       "\"runnable_delay_histogram_us\":[%llu,%llu,%llu,%llu,%llu],"
		       "\"off_cpu_time_ms\":%.6f,\"off_cpu_blocked_ms\":%.6f,"
		       "\"off_cpu_runnable_ms\":%.6f,"
		       "\"off_cpu_histogram_us\":[%llu,%llu,%llu,%llu,%llu],"
		       "\"context_switches\":%llu",
		       s->scheduler.balance_ns / 1000000.0, delta->cpu_percent,
		       s->cpu_migrations,
		       s->event_drops,
		       s->runnable.total_ns / 1000000.0,
		       s->runnable.hist[0], s->runnable.hist[1], s->runnable.hist[2],
		       s->runnable.hist[3], s->runnable.hist[4],
		       s->off_cpu.total_ns / 1000000.0, s->blocked_ns / 1000000.0,
		       s->off_runnable_ns / 1000000.0,
		       s->off_cpu.hist[0], s->off_cpu.hist[1], s->off_cpu.hist[2],
		       s->off_cpu.hist[3], s->off_cpu.hist[4],
		       s->scheduler.switches);
	if (len < 0 || (size_t)len >= size)
		return -1;
	buf += len;
	size -= len;
	if (delta->show_faults) {
		const struct fault_stats *f = &s->faults;
		const __u64 *h = f->latency.hist;

		len = snprintf(buf, size,
			       ",\"page_faults\":%llu,\"minor_page_faults\":%llu,"
			       "\"major_page_faults\":%llu,\"fault_misses\":%llu,"
			       "\"page_fault_duration_histogram_us\":[%llu,%llu,%llu,%llu,%llu],"
			       "\"page_fault_time_ns\":%llu",
			       f->minor + f->major, f->minor, f->major, f->missed,
			       h[0], h[1], h[2], h[3], h[4], f->latency.total_ns);
		if (len < 0 || (size_t)len >= size)
			return -1;
		buf += len;
		size -= len;
	}
	if (delta->show_rss) {
		if (delta->rss_available)
			len = snprintf(buf, size, ",\"rss_bytes\":%llu", delta->rss_bytes);
		else
			len = snprintf(buf, size, ",\"rss_bytes\":null");
		if (len < 0 || (size_t)len >= size)
			return -1;
		buf += len;
		size -= len;
	}
	if (delta->io) {
		const struct transfer_counts *io = &s->io;
		const __u64 *h = s->io_latency.hist;
		double seconds = delta->elapsed_ns / 1e9;

		if (seconds <= 0 || delta->io->used > IO_FD_LIMIT)
			return -1;
		len = snprintf(buf, size,
			       ",\"read_bytes\":%llu,\"write_bytes\":%llu,"
			       "\"read_operations\":%llu,\"write_operations\":%llu,"
			       "\"io_errors\":%llu,\"io_ungrouped\":%llu,"
			       "\"io_duration_histogram_us\":[%llu,%llu,%llu,%llu,%llu],"
			       "\"io_bytes_per_second\":%.3f,\"io_ops_per_second\":%.3f,"
			       "\"io_by_fd\":[",
			       io->read_bytes, io->write_bytes, io->reads, io->writes,
			       io->errors, s->io_ungrouped, h[0], h[1], h[2], h[3], h[4],
			       ((double)io->read_bytes + io->write_bytes) / seconds,
			       ((double)io->reads + io->writes) / seconds);
		if (len < 0 || (size_t)len >= size)
			return -1;
		buf += len;
		size -= len;
		for (size_t i = 0; i < delta->io->used; i++) {
			const struct descriptor_io *fd = &delta->io->entries[i];

			io = &fd->counts;
			len = snprintf(buf, size,
				       "%s{\"fd\":%d,\"read_bytes\":%llu,\"write_bytes\":%llu,"
				       "\"reads\":%llu,\"writes\":%llu,\"errors\":%llu}",
				       i ? "," : "", fd->fd, io->read_bytes, io->write_bytes,
				       io->reads, io->writes, io->errors);
			if (len < 0 || (size_t)len >= size)
				return -1;
			buf += len;
			size -= len;
		}
		if (!size)
			return -1;
		*buf++ = ']';
		size--;
	}
	if (size < 3)
		return -1;
	memcpy(buf, "}\n", 3);
	return 0;
}
