/* Types shared by observer.bpf.c and main.c. */
#ifndef OBSERVER_H
#define OBSERVER_H

/* <10us, <100us, <1ms, <10ms, >=10ms */
#define SYSCALL_HIST_BUCKETS 5
#define SYSCALL_NR_LIMIT 1024

enum event_kind {
	EVENT_SYSCALL,
	EVENT_USER_STACK,
	EVENT_THREAD_START,
	EVENT_THREAD_EXIT,
};

struct trace_event_record {
	__u32 kind;
	__u32 tgid;
	__u64 run_delay_ns;
	__u64 time_ns;
	__u64 duration_ns;
	__u32 tid;
	__u32 nr;
};

#define USER_FRAMES 16

struct observer_stack_record {
	struct trace_event_record call;
	__s64 bytes;
	__u64 ips[USER_FRAMES];
};

struct syscall_start_record {
	__u64 run_delay_ns;
	__u64 start_ns;
	__u32 syscall_nr;
	__s32 fd;
};

struct syscall_metrics {
	__u64 count;
	__u64 total_ns;
	__u64 max_ns;
	__u64 errors;
};

struct scheduler_stats {
	/* Closed CPU ns, minus the switch-in timestamp while running.
	 * One aligned word keeps a live read from mixing two slice states.
	 */
	__s64 balance_ns;
	__u64 switches;
};

static inline void scheduler_switch(struct scheduler_stats *cpu, int outgoing,
				    int incoming, __s64 now, __s64 start)
{
	__s64 balance = cpu->balance_ns;

	if (outgoing) {
		/* A first switch-out can belong to a task running at attach. */
		if (balance >= 0)
			balance = -start;
		balance += now;
		cpu->switches++;
	}
	if (incoming)
		balance -= now;
	cpu->balance_ns = balance;
}

struct duration_stats {
	__u64 total_ns;
	__u64 hist[SYSCALL_HIST_BUCKETS];
};

struct fault_stats {
	__u64 minor;
	__u64 major;
	struct duration_stats latency;
	__u64 missed;
};

#define IO_FD_LIMIT 64
enum transfer_kind { IO_NONE, IO_READ, IO_WRITE };

struct transfer_counts {
	__u64 read_bytes;
	__u64 write_bytes;
	__u64 reads;
	__u64 writes;
	__u64 errors;
};

struct disk_stats_observed {
	struct duration_stats device;
	struct duration_stats target;
	__u64 requeues;
	__u64 dropped;
};

static inline int request_finished(__u32 remaining, __u32 completed)
{
	return completed >= remaining;
}

struct syscall_stats {
	struct disk_stats_observed disk;
	struct transfer_counts io;
	struct duration_stats io_latency;
	__u64 io_ungrouped;
	struct fault_stats faults;
	struct duration_stats runnable;
	struct duration_stats off_cpu;
	__u64 blocked_ns;
	__u64 off_runnable_ns;
	struct scheduler_stats scheduler;
	/* Completed syscalls, bucketed by duration. */
	__u64 duration_hist[SYSCALL_HIST_BUCKETS];
	/* Negative return values. */
	__u64 errors;
	__u64 event_drops;
	__u64 cpu_migrations;
	/* Exits without a recorded entry. */
	__u64 unmatched_exits;
	/* Entry timestamps that could not be stored. */
	__u64 start_failures;
};

#endif /* OBSERVER_H */
