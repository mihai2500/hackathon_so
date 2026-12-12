#include <stdio.h>
#include <string.h>
#include <sys/syscall.h>

#include "stats.h"

static const char *syscall_name(__u32 id)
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

struct syscall_stats stats_sum(const struct syscall_stats *values, int num_cpus)
{
	struct syscall_stats total = {0};

	for (int cpu = 0; cpu < num_cpus; cpu++) {
		const struct syscall_stats *s = &values[cpu];

		for (int b = 0; b < SYSCALL_HIST_BUCKETS; b++)
			total.duration_hist[b] += s->duration_hist[b];
		total.errors += s->errors;
		total.unmatched_exits += s->unmatched_exits;
		total.start_failures += s->start_failures;
	}
	return total;
}

struct syscall_interval stats_delta(const struct syscall_stats *current,
				    const struct syscall_stats *previous)
{
	struct syscall_interval delta = {0};

	for (int b = 0; b < SYSCALL_HIST_BUCKETS; b++) {
		delta.stats.duration_hist[b] =
			current->duration_hist[b] - previous->duration_hist[b];
		delta.syscall_count += delta.stats.duration_hist[b];
	}
	delta.stats.errors = current->errors - previous->errors;
	delta.stats.unmatched_exits =
		current->unmatched_exits - previous->unmatched_exits;
	delta.stats.start_failures =
		current->start_failures - previous->start_failures;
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
	if (size - len < sizeof("]}\n"))
		return -1;
	memcpy(buf + len, "]}\n", sizeof("]}\n"));
	return 0;
}
