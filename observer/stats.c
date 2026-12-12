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
		SYSCALL_NAME(preadv), SYSCALL_NAME(pwritev),
		SYSCALL_NAME(preadv2), SYSCALL_NAME(pwritev2),
		SYSCALL_NAME(getppid), SYSCALL_NAME(getuid), SYSCALL_NAME(geteuid),
		SYSCALL_NAME(getgid), SYSCALL_NAME(getegid), SYSCALL_NAME(pipe2),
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

static void duration_add(struct duration_stats *sum, const struct duration_stats *part)
{
	sum->total_ns += part->total_ns;
	for (int b = 0; b < SYSCALL_HIST_BUCKETS; b++)
		sum->hist[b] += part->hist[b];
}

static struct duration_stats duration_delta(struct duration_stats cur,
					    const struct duration_stats *prev)
{
	cur.total_ns -= prev->total_ns;
	for (int b = 0; b < SYSCALL_HIST_BUCKETS; b++)
		cur.hist[b] -= prev->hist[b];
	return cur;
}

static __u64 duration_count(const struct duration_stats *duration)
{
	__u64 count = 0;

	for (int b = 0; b < SYSCALL_HIST_BUCKETS; b++)
		count += duration->hist[b];
	return count;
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
		duration_add(&total.disk.device, &s->disk.device);
		duration_add(&total.disk.target, &s->disk.target);
		total.disk.requeues += s->disk.requeues;
		total.disk.dropped += s->disk.dropped;
		io_add(&total.io, &s->io);
		total.io_ungrouped += s->io_ungrouped;
		duration_add(&total.io_latency, &s->io_latency);
		total.faults.minor += s->faults.minor;
		total.faults.major += s->faults.major;
		total.faults.missed += s->faults.missed;
		duration_add(&total.faults.latency, &s->faults.latency);
		total.blocked_ns += s->blocked_ns;
		total.off_runnable_ns += s->off_runnable_ns;
		duration_add(&total.off_cpu, &s->off_cpu);
		duration_add(&total.runnable, &s->runnable);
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
	delta.stats.disk.device = duration_delta(current->disk.device, &previous->disk.device);
	delta.stats.disk.target = duration_delta(current->disk.target, &previous->disk.target);
	delta.stats.disk.requeues = current->disk.requeues - previous->disk.requeues;
	delta.stats.disk.dropped = current->disk.dropped - previous->disk.dropped;
	delta.elapsed_ns = elapsed_ns;
	delta.stats.io = io_difference(current->io, previous->io);
	delta.stats.io_ungrouped = current->io_ungrouped - previous->io_ungrouped;
	delta.stats.io_latency =
		duration_delta(current->io_latency, &previous->io_latency);
	delta.stats.faults.minor = current->faults.minor - previous->faults.minor;
	delta.stats.faults.major = current->faults.major - previous->faults.major;
	delta.stats.faults.missed = current->faults.missed - previous->faults.missed;
	delta.stats.faults.latency =
		duration_delta(current->faults.latency, &previous->faults.latency);
	delta.stats.blocked_ns = current->blocked_ns - previous->blocked_ns;
	delta.stats.off_runnable_ns =
		current->off_runnable_ns - previous->off_runnable_ns;
	delta.stats.off_cpu =
		duration_delta(current->off_cpu, &previous->off_cpu);
	delta.stats.runnable =
		duration_delta(current->runnable, &previous->runnable);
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

/* Maintain descending time, keeping delivery order for equal durations. */
void slow_add(struct slow_calls *list, const struct trace_event_record *call,
	      size_t limit)
{
	size_t i = 0;

	if (!limit || limit > SLOW_CALL_LIMIT || list->used > limit)
		return;
	while (i < list->used && list->calls[i].duration_ns >= call->duration_ns)
		i++;
	if (i == limit)
		return;
	if (list->used < limit)
		list->used++;
	memmove(&list->calls[i + 1], &list->calls[i],
		(list->used - i - 1) * sizeof(*call));
	list->calls[i] = *call;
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

static int format_type(char **buf, size_t *size, int comma, __u32 id,
		       const struct syscall_metrics *m)
{
	int len = snprintf(*buf, *size,
			   "%s{\"name\":\"%s\",\"id\":%u,\"count\":%llu,"
			   "\"total_us\":%llu,\"max_us\":%llu,\"errors\":%llu}",
			   comma ? "," : "", syscall_name(id), id, m->count,
			   m->total_ns / 1000, m->max_ns / 1000, m->errors);

	if (len < 0 || (size_t)len >= *size)
		return -1;
	*buf += len;
	*size -= len;
	return 0;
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
	buf += len;
	size -= len;
	for (size_t i = 0; i < top->count; i++) {
		const struct syscall_rank *entry = &top->entries[i];

		if (format_type(&buf, &size, i != 0, entry->id, &entry->metrics))
			return -1;
	}
	if (delta->by_id) {
		int comma = 0;

		len = snprintf(buf, size, "],\"syscalls_by_id\":[");
		if (len < 0 || (size_t)len >= size)
			return -1;
		buf += len;
		size -= len;
		for (__u32 id = 0; id < SYSCALL_NR_LIMIT; id++) {
			if (!delta->by_id[id].count)
				continue;
			if (format_type(&buf, &size, comma, id, &delta->by_id[id]))
				return -1;
			comma = 1;
		}
	}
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
	if (delta->slowest) {
		const struct slow_calls *list = delta->slowest;

		if (list->used > SLOW_CALL_LIMIT)
			return -1;
		len = snprintf(buf, size, ",\"slowest_calls\":[");
		if (len < 0 || (size_t)len >= size)
			return -1;
		buf += len;
		size -= len;
		for (size_t i = 0; i < list->used; i++) {
			const struct trace_event_record *call = &list->calls[i];

			len = snprintf(buf, size,
				       "%s{\"name\":\"%s\",\"id\":%u,\"tid\":%u,"
				       "\"time_ns\":%llu,\"duration_ns\":%llu}",
				       i ? "," : "", syscall_name(call->nr), call->nr,
				       call->tid, call->time_ns, call->duration_ns);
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
	if (delta->show_disk) {
		const struct disk_stats_observed *d = &s->disk;
		const __u64 *dev = d->device.hist, *own = d->target.hist;

		len = snprintf(buf, size,
			       ",\"block_io_requests\":%llu,"
			       "\"block_io_latency_histogram_us\":[%llu,%llu,%llu,%llu,%llu],"
			       "\"block_io_device\":{\"id\":\"%u:%u\",\"requests\":%llu,"
			       "\"latency_histogram_us\":[%llu,%llu,%llu,%llu,%llu],"
			       "\"requeues\":%llu,\"dropped_issues\":%llu}",
			       duration_count(&d->target), own[0], own[1], own[2], own[3],
			       own[4], delta->disk_major, delta->disk_minor,
			       duration_count(&d->device), dev[0], dev[1], dev[2], dev[3],
			       dev[4], d->requeues, d->dropped);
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
