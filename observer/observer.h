/* Types shared by observer.bpf.c and main.c. */
#ifndef OBSERVER_H
#define OBSERVER_H

/* <10us, <100us, <1ms, <10ms, >=10ms */
#define SYSCALL_HIST_BUCKETS 5
#define SYSCALL_NR_LIMIT 1024

struct syscall_start_record {
	__u64 start_ns;
	__u32 syscall_nr;
	__u32 reserved;
};

struct syscall_metrics {
	__u64 count;
	__u64 total_ns;
	__u64 max_ns;
	__u64 errors;
};

struct syscall_stats {
	/* Completed syscalls, bucketed by duration. */
	__u64 duration_hist[SYSCALL_HIST_BUCKETS];
	/* Negative return values. */
	__u64 errors;
	/* Exits without a recorded entry. */
	__u64 unmatched_exits;
	/* Entry timestamps that could not be stored. */
	__u64 start_failures;
};

#endif /* OBSERVER_H */
