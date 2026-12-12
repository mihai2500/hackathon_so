#ifndef OBSERVER_STATS_H
#define OBSERVER_STATS_H

#include <stddef.h>
#include <sys/types.h>
#include <time.h>
#include <linux/types.h>

#include "observer.h"

#define SLOW_CALL_LIMIT 16
#define SYSCALL_TOP_COUNT 5

struct syscall_rank {
	__u32 id;
	struct syscall_metrics metrics;
};

struct syscall_top {
	struct syscall_rank entries[SYSCALL_TOP_COUNT];
	size_t count;
};

struct descriptor_io {
	int fd;
	struct transfer_counts counts;
};

struct io_table {
	size_t used;
	struct descriptor_io entries[IO_FD_LIMIT];
};

void io_add(struct transfer_counts *total, const struct transfer_counts *part);
int io_update(struct io_table *previous, struct io_table *interval, int fd,
	      struct transfer_counts total);

struct slow_calls {
	size_t used;
	struct trace_event_record calls[SLOW_CALL_LIMIT];
};

void slow_add(struct slow_calls *list, const struct trace_event_record *call,
	      size_t limit);

struct syscall_interval {
	struct syscall_stats stats;
	__u64 syscall_count;
	double cpu_percent;
	const struct syscall_metrics *by_id;
	const struct slow_calls *slowest;
	const struct io_table *io;
	__u64 elapsed_ns;
	int show_disk;
	unsigned int disk_major;
	unsigned int disk_minor;
	int show_rss;
	int rss_available;
	__u64 rss_bytes;
	int show_faults;
	struct syscall_top top;
};

const char *syscall_name(__u32 id);
struct syscall_stats stats_sum(const struct syscall_stats *values,
			       int num_cpus, __s64 now_ns);
struct syscall_interval stats_delta(const struct syscall_stats *current,
				    const struct syscall_stats *previous,
				    __u64 elapsed_ns);
struct syscall_metrics syscall_metrics_sum(const struct syscall_metrics *values,
					   int num_cpus);
void stats_top_add(struct syscall_top *top, __u32 id,
		   const struct syscall_metrics *metrics);

/* Format one newline-terminated sample, returning -1 on error or truncation. */
int stats_format_json(char *buf, size_t size, time_t timestamp, pid_t pid,
		      const struct syscall_interval *delta);

#endif /* OBSERVER_STATS_H */
