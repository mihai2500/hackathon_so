#include "vmlinux.h"
#include <bpf/bpf_helpers.h>
#include <bpf/bpf_core_read.h>
#include <bpf/bpf_tracing.h>
#include "observer.h"

#define NSEC_PER_USEC 1000ULL
#define NSEC_PER_MSEC 1000000ULL

char LICENSE[] SEC("license") = "Dual BSD/GPL";

const volatile __u32 target_tgid;
volatile __u64 observation_start_ns;
const volatile __u32 rank_calls;
const volatile __u32 stream_events;
const volatile __u8 io_direction[SYSCALL_NR_LIMIT];
const volatile __u32 disk_major;
const volatile __u32 disk_minor;
const volatile __u32 want_io;
const volatile __u32 want_stacks;
const volatile __u64 threshold_ns;

/* A CO-RE flavor keeps scheduler accounting optional on other kernels. */
struct task_struct___delay {
	struct {
		__u64 run_delay;
	} sched_info;
} __attribute__((preserve_access_index));

static __always_inline __u64 run_delay(void)
{
	struct task_struct___delay *task = (void *)bpf_get_current_task();
	__u64 ns;

	if (!bpf_core_field_exists(task->sched_info.run_delay) ||
	    BPF_CORE_READ_INTO(&ns, task, sched_info.run_delay))
		return ~0ULL;
	return ns;
}

struct {
	__uint(type, BPF_MAP_TYPE_RINGBUF);
	__uint(max_entries, 1 << 20);
} events SEC(".maps");

/* Syscall entry state per thread */
struct {
	__uint(type, BPF_MAP_TYPE_HASH);
	__uint(max_entries, 16384);
	__type(key, __u64);   /* pid_tgid */
	__type(value, struct syscall_start_record);
} syscall_start SEC(".maps");

struct {
	__uint(type, BPF_MAP_TYPE_PERCPU_ARRAY);
	__uint(max_entries, 1);
	__type(key, __u32);
	__type(value, struct syscall_stats);
} stats SEC(".maps");

struct syscall_metrics_map {
	__uint(type, BPF_MAP_TYPE_PERCPU_HASH);
	__uint(max_entries, SYSCALL_NR_LIMIT);
	__type(key, __u32);
	__type(value, struct syscall_metrics);
} syscall_metrics_a SEC(".maps"), syscall_metrics_b SEC(".maps");

/* User space switches the active map before draining the previous interval. */
struct {
	__uint(type, BPF_MAP_TYPE_ARRAY_OF_MAPS);
	__uint(max_entries, 1);
	__type(key, __u32);
	__array(values, struct syscall_metrics_map);
} active_syscall_metrics SEC(".maps") = {
	.values = {&syscall_metrics_a},
};

static __always_inline bool is_target(__u64 pid_tgid)
{
	return (pid_tgid >> 32) == target_tgid;
}

static __always_inline struct syscall_stats *this_cpu_stats(void)
{
	__u32 zero = 0;

	return bpf_map_lookup_elem(&stats, &zero);
}

static __always_inline __u32 duration_bucket(__u64 ns)
{
	if (ns < 10 * NSEC_PER_USEC)
		return 0;
	if (ns < 100 * NSEC_PER_USEC)
		return 1;
	if (ns < NSEC_PER_MSEC)
		return 2;
	if (ns < 10 * NSEC_PER_MSEC)
		return 3;
	return 4;
}

/* One record per address space. The mm counters already cover all threads. */
SEC("iter/task")
int rss_snapshot(struct bpf_iter__task *ctx)
{
	struct task_struct *task = ctx->task;
	struct mm_struct *mm;
	__s64 anon, file, shared, pages;

	if (!task || BPF_CORE_READ(task, pid) != target_tgid ||
	    BPF_CORE_READ(task, tgid) != target_tgid)
		return 0;
	mm = BPF_CORE_READ(task, mm);
	if (!mm || BPF_CORE_READ_INTO(&anon, mm, rss_stat[MM_ANONPAGES].count) ||
	    BPF_CORE_READ_INTO(&file, mm, rss_stat[MM_FILEPAGES].count) ||
	    BPF_CORE_READ_INTO(&shared, mm, rss_stat[MM_SHMEMPAGES].count))
		return 0;

	/* Linux batches updates locally. The global counts may briefly be negative. */
	pages = (anon > 0 ? anon : 0) + (file > 0 ? file : 0) +
		(shared > 0 ? shared : 0);
	bpf_seq_write(ctx->meta->seq, &pages, sizeof(pages));
	return 0;
}

struct wait_start {
	__u64 off_ns;
	__u64 ready_ns;
};

struct {
	__uint(type, BPF_MAP_TYPE_HASH);
	__uint(max_entries, 16384);
	__type(key, __u32);
	__type(value, struct wait_start);
} thread_waits SEC(".maps");

static __always_inline void add_duration(struct duration_stats *stats, __u64 ns)
{
	__u32 bucket = duration_bucket(ns);

	if (bucket < SYSCALL_HIST_BUCKETS) {
		stats->total_ns += ns;
		stats->hist[bucket]++;
	}
}

/* Only credit a fault when Linux accounts it to the calling thread. */
struct fault_start {
	__u64 ns;
	__u64 minor;
	__u64 major;
};

struct {
	__uint(type, BPF_MAP_TYPE_HASH);
	__uint(max_entries, 4096);
	__type(key, __u64);
	__type(value, struct fault_start);
} fault_starts SEC(".maps");

SEC("fentry/handle_mm_fault")
int fault_enter(void *ctx)
{
	__u64 key = bpf_get_current_pid_tgid();
	struct fault_start start = {};
	struct task_struct *task;

	(void)ctx;
	if (!is_target(key))
		return 0;
	task = (void *)bpf_get_current_task();
	start.ns = bpf_ktime_get_ns();
	if (BPF_CORE_READ_INTO(&start.minor, task, min_flt) ||
	    BPF_CORE_READ_INTO(&start.major, task, maj_flt))
		return 0;
	bpf_map_update_elem(&fault_starts, &key, &start, BPF_ANY);
	return 0;
}

SEC("fexit/handle_mm_fault")
int fault_exit(void *ctx)
{
	__u64 key = bpf_get_current_pid_tgid();
	struct fault_start *entry, start;
	struct syscall_stats *cpu;
	struct task_struct *task;
	__u64 now, minor, major;

	(void)ctx;
	if (!is_target(key))
		return 0;
	now = bpf_ktime_get_ns();
	cpu = this_cpu_stats();
	if (!cpu)
		return 0;
	entry = bpf_map_lookup_elem(&fault_starts, &key);
	if (!entry) {
		cpu->faults.missed++;
		return 0;
	}
	start = *entry;
	bpf_map_delete_elem(&fault_starts, &key);
	task = (void *)bpf_get_current_task();
	if (BPF_CORE_READ_INTO(&minor, task, min_flt) ||
	    BPF_CORE_READ_INTO(&major, task, maj_flt)) {
		cpu->faults.missed++;
		return 0;
	}
	if (major > start.major)
		cpu->faults.major++;
	else if (minor > start.minor)
		cpu->faults.minor++;
	else
		return 0;
	add_duration(&cpu->faults.latency, now - start.ns);
	return 0;
}

static __always_inline int record_ready(struct task_struct *task)
{
	if (observation_start_ns && BPF_CORE_READ(task, tgid) == target_tgid) {
		__u32 tid = BPF_CORE_READ(task, pid);
		struct wait_start *wait = bpf_map_lookup_elem(&thread_waits, &tid);
		struct wait_start wake = {.ready_ns = bpf_ktime_get_ns()};

		if (wait)
			wait->ready_ns = wake.ready_ns;
		else
			bpf_map_update_elem(&thread_waits, &tid, &wake, BPF_NOEXIST);
	}
	return 0;
}

SEC("tp_btf/sched_wakeup")
int BPF_PROG(on_wakeup, struct task_struct *task)
{
	(void)ctx;
	return record_ready(task);
}

SEC("tp_btf/sched_wakeup_new")
int BPF_PROG(on_wakeup_new, struct task_struct *task)
{
	(void)ctx;
	return record_ready(task);
}

static __always_inline void record_syscall(__u32 nr, __u64 duration_ns,
					   bool failed)
{
	struct syscall_metrics *metrics;
	__u32 zero = 0;
	void *active;

	if (nr >= SYSCALL_NR_LIMIT)
		return;

	active = bpf_map_lookup_elem(&active_syscall_metrics, &zero);
	if (!active)
		return;

	metrics = bpf_map_lookup_elem(active, &nr);
	if (!metrics) {
		struct syscall_metrics initial = {};

		/* Another CPU may have inserted this ID after the lookup. */
		bpf_map_update_elem(active, &nr, &initial, BPF_NOEXIST);
		metrics = bpf_map_lookup_elem(active, &nr);
		if (!metrics)
			return;
	}
	metrics->count++;
	metrics->total_ns += duration_ns;
	if (duration_ns > metrics->max_ns)
		metrics->max_ns = duration_ns;
	if (failed)
		metrics->errors++;
}

static __always_inline void emit_event(__u32 kind, __u32 tid, __u32 nr,
				       __u64 time_ns, __u64 duration_ns,
				       __u64 delay)
{
	struct trace_event_record *event;

	if (!stream_events && kind != EVENT_SYSCALL)
		return;
	event = bpf_ringbuf_reserve(&events, sizeof(*event), 0);
	if (!event) {
		struct syscall_stats *cpu = this_cpu_stats();

		if (cpu)
			cpu->event_drops++;
		return;
	}
	event->run_delay_ns = delay;
	event->tgid = target_tgid;
	event->kind = kind;
	event->tid = tid;
	event->nr = nr;
	event->time_ns = time_ns;
	event->duration_ns = duration_ns;
	bpf_ringbuf_submit(event, 0);
}

struct {
	__uint(type, BPF_MAP_TYPE_PERCPU_HASH);
	__uint(max_entries, IO_FD_LIMIT);
	__type(key, __s32);
	__type(value, struct transfer_counts);
} transfers SEC(".maps");

static __always_inline void count_io(struct transfer_counts *counts,
				     __u8 kind, long result)
{
	if (kind == IO_READ) {
		counts->reads++;
		if (result > 0)
			counts->read_bytes += result;
	} else {
		counts->writes++;
		if (result > 0)
			counts->write_bytes += result;
	}
	if (result < 0)
		counts->errors++;
}

static __always_inline void record_io(struct syscall_stats *cpu,
				      const struct syscall_start_record *start,
				      long result, __u64 ns)
{
	struct transfer_counts *fd;
	__u32 nr = start->syscall_nr;
	__u8 kind;

	if (nr >= SYSCALL_NR_LIMIT)
		return;
	/* A reloaded syscall number needs a verifier-visible index bound. */
	barrier_var(nr);
	nr &= SYSCALL_NR_LIMIT - 1;
	kind = io_direction[nr];
	if (!kind)
		return;
	count_io(&cpu->io, kind, result);
	add_duration(&cpu->io_latency, ns);
	fd = bpf_map_lookup_elem(&transfers, &start->fd);
	if (!fd) {
		struct transfer_counts zero = {};

		bpf_map_update_elem(&transfers, &start->fd, &zero, BPF_NOEXIST);
		fd = bpf_map_lookup_elem(&transfers, &start->fd);
	}
	if (fd)
		count_io(fd, kind, result);
	else
		cpu->io_ungrouped++;
}

SEC("tracepoint/raw_syscalls/sys_enter")
int on_sys_enter(struct trace_event_raw_sys_enter *ctx)
{
	__u64 pid_tgid = bpf_get_current_pid_tgid();
	struct syscall_start_record start = {.syscall_nr = SYSCALL_NR_LIMIT};
	struct syscall_stats *cpu_stats;
	long nr;

	if (!is_target(pid_tgid))
		return 0;

	start.start_ns = bpf_ktime_get_ns();
	if (threshold_ns)
		start.run_delay_ns = run_delay();
	if (want_io)
		start.fd = (__s32)ctx->args[0];
	nr = ctx->id;
	if (nr >= 0 && nr < SYSCALL_NR_LIMIT)
		start.syscall_nr = nr;
	if (bpf_map_update_elem(&syscall_start, &pid_tgid, &start, BPF_ANY)) {
		cpu_stats = this_cpu_stats();
		if (cpu_stats)
			cpu_stats->start_failures++;
	}
	return 0;
}

static __always_inline void emit_stack(struct trace_event_raw_sys_exit *ctx,
				       __u32 tid, __u32 nr, __u64 end, __u64 duration)
{
	struct observer_stack_record *stack;

	stack = bpf_ringbuf_reserve(&events, sizeof(*stack), 0);
	if (!stack) {
		struct syscall_stats *cpu = this_cpu_stats();

		if (cpu)
			cpu->event_drops++;
		return;
	}
	__builtin_memset(stack, 0, sizeof(*stack));
	stack->call.kind = EVENT_USER_STACK;
	stack->call.tgid = target_tgid;
	stack->call.tid = tid;
	stack->call.nr = nr;
	stack->call.time_ns = end;
	stack->call.duration_ns = duration;
	stack->bytes = bpf_get_stack(ctx, stack->ips, sizeof(stack->ips),
				     BPF_F_USER_STACK);
	bpf_ringbuf_submit(stack, 0);
}

SEC("tracepoint/raw_syscalls/sys_exit")
int on_sys_exit(struct trace_event_raw_sys_exit *ctx)
{
	__u64 pid_tgid = bpf_get_current_pid_tgid();
	struct syscall_start_record *entry, start;
	struct syscall_stats *cpu_stats;
	__u64 end_ns, duration_ns;
	__u32 bucket;
	bool failed;

	if (!is_target(pid_tgid))
		return 0;

	end_ns = bpf_ktime_get_ns();
	entry = bpf_map_lookup_elem(&syscall_start, &pid_tgid);
	cpu_stats = this_cpu_stats();
	if (!entry) {
		if (cpu_stats)
			cpu_stats->unmatched_exits++;
		return 0;
	}

	start = *entry;
	bpf_map_delete_elem(&syscall_start, &pid_tgid);
	duration_ns = end_ns - start.start_ns;
	failed = ctx->ret < 0;
	record_syscall(start.syscall_nr, duration_ns, failed);
	if (stream_events || rank_calls || (threshold_ns && duration_ns >= threshold_ns)) {
		__u64 delay = ~0ULL;

		if (threshold_ns && duration_ns >= threshold_ns) {
			__u64 end_delay = run_delay();

			if (end_delay != ~0ULL && end_delay >= start.run_delay_ns)
				delay = end_delay - start.run_delay_ns;
		}
		emit_event(EVENT_SYSCALL, (__u32)pid_tgid, start.syscall_nr,
			   end_ns, duration_ns, delay);
	}
	if (want_stacks && threshold_ns && duration_ns >= threshold_ns)
		emit_stack(ctx, (__u32)pid_tgid, start.syscall_nr, end_ns, duration_ns);
	if (!cpu_stats)
		return 0;

	if (want_io)
		record_io(cpu_stats, &start, ctx->ret, duration_ns);
	bucket = duration_bucket(duration_ns);
	if (bucket < SYSCALL_HIST_BUCKETS)
		cpu_stats->duration_hist[bucket]++;
	if (failed)
		cpu_stats->errors++;
	return 0;
}

SEC("tp_btf/sched_process_fork")
int BPF_PROG(on_thread_start, struct task_struct *parent, struct task_struct *child)
{
	(void)ctx;
	(void)parent;
	if (stream_events && BPF_CORE_READ(child, tgid) == target_tgid)
		emit_event(EVENT_THREAD_START, BPF_CORE_READ(child, pid), 0,
			   bpf_ktime_get_ns(), 0, 0);
	return 0;
}

SEC("tracepoint/sched/sched_process_exit")
int on_thread_exit(void *ctx)
{
	__u64 pid_tgid = bpf_get_current_pid_tgid();

	(void)ctx;
	if (is_target(pid_tgid)) {
		bpf_map_delete_elem(&syscall_start, &pid_tgid);
		__u32 tid = (__u32)pid_tgid;

		bpf_map_delete_elem(&thread_waits, &tid);
		emit_event(EVENT_THREAD_EXIT, (__u32)pid_tgid, 0,
			   bpf_ktime_get_ns(), 0, 0);
	}
	return 0;
}

SEC("tp_btf/sched_switch")
int BPF_PROG(on_sched_switch, bool preempt, struct task_struct *prev,
	     struct task_struct *next, unsigned int prev_state)
{
	__u64 start = observation_start_ns;
	struct syscall_stats *cpu;
	bool outgoing, incoming;

	__u64 now;

	(void)ctx;
	if (!start)
		return 0;
	outgoing = BPF_CORE_READ(prev, tgid) == target_tgid;
	incoming = BPF_CORE_READ(next, tgid) == target_tgid;
	if (!outgoing && !incoming)
		return 0;

	cpu = this_cpu_stats();
	if (!cpu)
		return 0;
	now = bpf_ktime_get_ns();
	scheduler_switch(&cpu->scheduler, outgoing, incoming, now, start);
	/* Exit cleanup precedes the final switch. Never reopen a dead task. */
	if (outgoing && !BPF_CORE_READ(prev, exit_state)) {
		__u32 tid = BPF_CORE_READ(prev, pid);
		struct wait_start wait = {
			.off_ns = now,
			.ready_ns = (preempt || prev_state == 0) ? now : 0,
		};

		bpf_map_update_elem(&thread_waits, &tid, &wait, BPF_ANY);
	}
	if (incoming) {
		__u32 tid = BPF_CORE_READ(next, pid);
		struct wait_start *entry = bpf_map_lookup_elem(&thread_waits, &tid);

		if (entry) {
			struct wait_start wait = *entry;

			bpf_map_delete_elem(&thread_waits, &tid);
			if (wait.ready_ns && wait.ready_ns <= now)
				add_duration(&cpu->runnable, now - wait.ready_ns);
			if (wait.off_ns && wait.off_ns <= now) {
				add_duration(&cpu->off_cpu, now - wait.off_ns);
				if (wait.ready_ns >= wait.off_ns && wait.ready_ns <= now) {
					cpu->blocked_ns += wait.ready_ns - wait.off_ns;
					cpu->off_runnable_ns += now - wait.ready_ns;
				}
			}
		}
	}
	return 0;
}

SEC("tp_btf/sched_migrate_task")
int BPF_PROG(on_migration, struct task_struct *task, int destination)
{
	struct syscall_stats *cpu;

	(void)ctx;
	(void)destination;
	if (BPF_CORE_READ(task, tgid) != target_tgid)
		return 0;
	cpu = this_cpu_stats();
	if (cpu)
		cpu->cpu_migrations++;
	return 0;
}

/* Track the submitting context only for single-bio requests. */
struct {
	__uint(type, BPF_MAP_TYPE_LRU_HASH);
	__uint(max_entries, 4096);
	__type(key, __u64);
	__type(value, __u32);
} bio_owners SEC(".maps");

struct observer_issue {
	__u64 start_ns;
	__u64 target_bio;
};

struct {
	__uint(type, BPF_MAP_TYPE_HASH);
	__uint(max_entries, 4096);
	__type(key, __u64);
	__type(value, struct observer_issue);
} requests SEC(".maps");

SEC("tp_btf/block_bio_queue")
int BPF_PROG(on_bio_queue, struct bio *bio)
{
	__u64 key = (__u64)bio;
	__u32 owner = target_tgid;

	(void)ctx;
	if (is_target(bpf_get_current_pid_tgid()))
		bpf_map_update_elem(&bio_owners, &key, &owner, BPF_ANY);
	else if (bpf_map_lookup_elem(&bio_owners, &key))
		bpf_map_delete_elem(&bio_owners, &key);
	return 0;
}

SEC("tp_btf/block_bio_complete")
int BPF_PROG(on_bio_done, struct request_queue *queue, struct bio *bio)
{
	__u64 key = (__u64)bio;

	(void)ctx;
	(void)queue;
	if (bpf_map_lookup_elem(&bio_owners, &key))
		bpf_map_delete_elem(&bio_owners, &key);
	return 0;
}

SEC("tp_btf/block_rq_issue")
int BPF_PROG(on_issue, struct request *rq)
{
	struct gendisk *disk = BPF_CORE_READ(rq, q, disk);
	struct observer_issue issue = {};
	__u64 key = (__u64)rq;
	struct bio *bio;
	__u64 bio_key;

	(void)ctx;
	if (!disk || BPF_CORE_READ(disk, major) != disk_major ||
	    BPF_CORE_READ(disk, first_minor) != disk_minor)
		return 0;
	issue.start_ns = bpf_ktime_get_ns();
	bio = BPF_CORE_READ(rq, bio);
	bio_key = (__u64)bio;
	if (bio && bio == BPF_CORE_READ(rq, biotail) &&
	    bpf_map_lookup_elem(&bio_owners, &bio_key))
		issue.target_bio = bio_key;
	/* Reissues restart the clock even if a requeue event was missed. */
	if (bpf_map_update_elem(&requests, &key, &issue, BPF_ANY)) {
		struct syscall_stats *cpu = this_cpu_stats();

		if (cpu)
			cpu->disk.dropped++;
	}
	return 0;
}

SEC("tp_btf/block_rq_requeue")
int BPF_PROG(on_requeue, struct request *rq)
{
	__u64 key = (__u64)rq;

	(void)ctx;
	if (!bpf_map_delete_elem(&requests, &key)) {
		struct syscall_stats *cpu = this_cpu_stats();

		if (cpu)
			cpu->disk.requeues++;
	}
	return 0;
}

SEC("tp_btf/block_rq_complete")
int BPF_PROG(on_complete, struct request *rq, blk_status_t status, unsigned int bytes)
{
	__u64 now = bpf_ktime_get_ns(), key = (__u64)rq;
	struct observer_issue *entry, issue;
	struct syscall_stats *cpu;
	__u32 remaining;

	(void)ctx;
	(void)status;
	entry = bpf_map_lookup_elem(&requests, &key);
	if (!entry || BPF_CORE_READ_INTO(&remaining, rq, __data_len) ||
	    !request_finished(remaining, bytes))
		return 0;
	issue = *entry;
	bpf_map_delete_elem(&requests, &key);
	cpu = this_cpu_stats();
	if (cpu) {
		add_duration(&cpu->disk.device, now - issue.start_ns);
		if (issue.target_bio)
			add_duration(&cpu->disk.target, now - issue.start_ns);
	}
	return 0;
}
