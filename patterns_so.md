# Modele C11/POSIX și eBPF pentru Linux

Coada și memoria partajată au fiecare propriul `main`. Pentru exemplul de I/O, copiază blocurile din secțiunile 2 și 4, în această ordine, în același fișier `.c`. Compilează câte un exemplu lângă `utils.h` cu `wsl make`. Pentru teste cu `epoll`, dă-i aplicației un pipe la intrarea standard.

## 1. Coadă mărginită cu producători și consumatori

Același mutex protejează indicii, numărul de elemente și starea de închidere. `queue_shutdown` trezește ambele categorii de fire. Din acel moment, `push` refuză inserările, iar `pop` livrează tot ce a rămas. Pentru oprirea normală cu mai mulți producători, coordonatorul așteaptă toți producătorii, închide coada, apoi așteaptă consumatorii.

```c
#include "utils.h"
#include <pthread.h>
#include <stdbool.h>

#define PT(call) DIE((errno = (call)) != 0, #call)
enum { CAP = 8 };
typedef struct {
    pthread_mutex_t lock;
    pthread_cond_t not_empty, not_full;
    size_t read_at, write_at, count;
    bool closed;
    int data[CAP];
} Queue;

static bool push(Queue *q, int value)
{
    PT(pthread_mutex_lock(&q->lock));
    while (q->count == CAP && !q->closed)
        PT(pthread_cond_wait(&q->not_full, &q->lock));
    bool accepted = !q->closed;
    if (accepted) {
        q->data[q->write_at] = value;
        q->write_at = (q->write_at + 1) % CAP;
        ++q->count;
        PT(pthread_cond_signal(&q->not_empty));
    }
    PT(pthread_mutex_unlock(&q->lock));
    return accepted;
}

static bool pop(Queue *q, int *out)
{
    PT(pthread_mutex_lock(&q->lock));
    while (q->count == 0 && !q->closed)
        PT(pthread_cond_wait(&q->not_empty, &q->lock));
    bool available = q->count != 0;
    if (available) {
        *out = q->data[q->read_at];
        q->read_at = (q->read_at + 1) % CAP;
        --q->count;
        PT(pthread_cond_signal(&q->not_full));
    }
    PT(pthread_mutex_unlock(&q->lock));
    return available;
}

static void queue_shutdown(Queue *q)
{
    PT(pthread_mutex_lock(&q->lock));
    q->closed = true;
    PT(pthread_cond_broadcast(&q->not_empty));
    PT(pthread_cond_broadcast(&q->not_full));
    PT(pthread_mutex_unlock(&q->lock));
}

static void *consumer(void *arg)
{
    int value, sum = 0;
    while (pop(arg, &value))
        sum += value;
    log_msg("Suma = %d", sum);
    return NULL;
}

int main(void)
{
    Queue q = { .lock = PTHREAD_MUTEX_INITIALIZER,
                .not_empty = PTHREAD_COND_INITIALIZER,
                .not_full = PTHREAD_COND_INITIALIZER };
    pthread_t thread;
    PT(pthread_create(&thread, NULL, consumer, &q));
    for (int i = 1; i <= 100; ++i)
        if (!push(&q, i)) break;
    queue_shutdown(&q);
    PT(pthread_join(thread, NULL));            /* suma așteptată: 5050 */
    PT(pthread_cond_destroy(&q.not_empty));
    PT(pthread_cond_destroy(&q.not_full));
    PT(pthread_mutex_destroy(&q.lock));
    return 0;
}
```

## 2. Buclă de evenimente cu epoll și citire non-blocking

`read_loop` numără octeții dintr-un pipe până la EOF sau până devine lizibil descriptorul de oprire. Poți transmite `-1` dacă vrei să te oprești doar la EOF. Modul *level-triggered* permite o citire pe eveniment, astfel încât o intrare continuă lasă loc și opririi. La `EPOLLHUP`, citește în continuare datele deja în pipe. `read` întoarce zero după ce le-ai consumat. [epoll(7)](https://man7.org/linux/man-pages/man7/epoll.7.html)

```c
#include "utils.h"
#include <fcntl.h>
#include <sys/epoll.h>
#include <unistd.h>

static void watch(int ep, int fd)
{
    struct epoll_event ev = { .events = EPOLLIN, .data.fd = fd };
    DIE(epoll_ctl(ep, EPOLL_CTL_ADD, fd, &ev) == -1, "epoll_ctl");
}

static uintmax_t read_loop(int input, int stop_fd)
{
    int ep = epoll_create1(EPOLL_CLOEXEC);
    DIE(ep == -1, "epoll_create1");
    watch(ep, input);
    if (stop_fd >= 0) watch(ep, stop_fd);
    int flags = fcntl(input, F_GETFL);
    DIE(flags == -1, "fcntl F_GETFL");
    DIE(fcntl(input, F_SETFL, flags | O_NONBLOCK) == -1, "fcntl F_SETFL");

    uintmax_t total = 0;
    char buf[4096];
    log_msg("Bucla este pregătită");
    for (;;) {
        struct epoll_event ev;
        int ready = epoll_wait(ep, &ev, 1, -1);
        if (ready == -1 && errno == EINTR) continue;
        DIE(ready == -1, "epoll_wait");
        if (ev.data.fd == stop_fd) break;

        ssize_t n = read(input, buf, sizeof buf);
        if (n == -1 && errno == EINTR) continue;
        if (n == -1 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            if (ev.events & EPOLLERR) { errno = EIO; DIE(1, "epoll input"); }
            continue;                         /* așteaptă din nou în epoll */
        }
        DIE(n == -1, "read");
        if (n == 0) break;
        total += (uintmax_t)n;
    }
    DIE(fcntl(input, F_SETFL, flags) == -1, "fcntl restore");
    DIE(close(ep) == -1, "close epoll");
    return total;
}
```

## 3. Memorie partajată între părinte și copil

O celulă și două semafoare locuiesc în aceeași mapare `MAP_SHARED`. Producătorul așteaptă `free_slot` înainte să scrie. Consumatorul așteaptă `ready`, copiază valoarea și abia apoi eliberează celula. Ambii cunosc numărul de mesaje. Părintele șterge numele după deschidere, iar copilul moștenește maparea la `fork`. Pentru procese pornite independent, păstrează numele până când ambele au deschis obiectul și coordonează terminarea inițializării înainte de primul acces.

```c
#include "utils.h"
#include <fcntl.h>
#include <semaphore.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

typedef struct { sem_t free_slot, ready; int value; } Cell;
enum { MESSAGES = 3 };

static void take(sem_t *s)
{
    int rc;
    do { rc = sem_wait(s); } while (rc == -1 && errno == EINTR);
    DIE(rc == -1, "sem_wait");
}

int main(void)
{
    char name[64];
    int len = snprintf(name, sizeof name, "/so-cell-%jd", (intmax_t)getpid());
    DIE(len < 0, "snprintf");
    if ((size_t)len >= sizeof name) { errno = ENAMETOOLONG; DIE(1, "shm name"); }
    int fd = shm_open(name, O_CREAT | O_EXCL | O_RDWR, 0600);
    DIE(fd == -1, "shm_open");
    DIE(shm_unlink(name) == -1, "shm_unlink");
    DIE(ftruncate(fd, sizeof(Cell)) == -1, "ftruncate");
    Cell *c = mmap(NULL, sizeof *c, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    DIE(c == MAP_FAILED, "mmap");
    DIE(close(fd) == -1, "close shm");
    DIE(sem_init(&c->free_slot, 1, 1) == -1, "sem_init free_slot");
    DIE(sem_init(&c->ready, 1, 0) == -1, "sem_init ready");

    pid_t pid = fork();                        /* părintele are un singur fir */
    DIE(pid == -1, "fork");
    if (pid == 0) {
        for (int i = 0; i < MESSAGES; ++i) {
            take(&c->ready);
            int value = c->value;
            DIE(sem_post(&c->free_slot) == -1, "sem_post free_slot");
            log_msg("Mesaj %d", value);
        }
        DIE(munmap(c, sizeof *c) == -1, "munmap child");
        _exit(EXIT_SUCCESS);
    }
    for (int i = 0; i < MESSAGES; ++i) {
        take(&c->free_slot);
        c->value = i + 1;
        DIE(sem_post(&c->ready) == -1, "sem_post ready");
    }
    int status;
    pid_t done;
    do { done = waitpid(pid, &status, 0); } while (done == -1 && errno == EINTR);
    DIE(done == -1, "waitpid");
    DIE(sem_destroy(&c->ready) == -1, "sem_destroy ready");
    DIE(sem_destroy(&c->free_slot) == -1, "sem_destroy free_slot");
    DIE(munmap(c, sizeof *c) == -1, "munmap parent");
    return WIFEXITED(status) ? WEXITSTATUS(status) : EXIT_FAILURE;
}
```

## 4. Oprire la SIGINT și SIGTERM cu sigaction și eventfd

Adaugă acest bloc după secțiunea 2. Handlerul păstrează `errno` și scrie un contor de 8 octeți în `eventfd`. Dacă descriptorul este plin, notificarea este deja în așteptare. Bucla se oprește la prima notificare, așa că poate închide descriptorul fără să golească acel contor. [eventfd(2)](https://man7.org/linux/man-pages/man2/eventfd.2.html) · [signal-safety(7)](https://man7.org/linux/man-pages/man7/signal-safety.7.html)

```c
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <sys/eventfd.h>

_Static_assert(ATOMIC_INT_LOCK_FREE == 2, "handler requires lock-free int");
static _Atomic int wake_fd;

static void notify_stop(int signo)
{
    int saved = errno;
    (void)signo;
    const uint64_t one = 1;
    ssize_t n;
    do { n = write(wake_fd, &one, sizeof one); } while (n == -1 && errno == EINTR);
    if (n != (ssize_t)sizeof one && !(n == -1 && errno == EAGAIN))
        _exit(EXIT_FAILURE);
    errno = saved;
}

int main(void)
{
    sigset_t stops;
    DIE(sigemptyset(&stops) == -1, "sigemptyset");
    DIE(sigaddset(&stops, SIGINT) == -1, "sigaddset SIGINT");
    DIE(sigaddset(&stops, SIGTERM) == -1, "sigaddset SIGTERM");
    DIE((errno = pthread_sigmask(SIG_BLOCK, &stops, NULL)) != 0, "block signals");
    int fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    DIE(fd == -1, "eventfd");
    wake_fd = fd;
    struct sigaction sa = { .sa_handler = notify_stop, .sa_mask = stops };
    DIE(sigaction(SIGINT, &sa, NULL) == -1, "sigaction SIGINT");
    DIE(sigaction(SIGTERM, &sa, NULL) == -1, "sigaction SIGTERM");
    DIE((errno = pthread_sigmask(SIG_UNBLOCK, &stops, NULL)) != 0, "unblock signals");

    uintmax_t total = read_loop(STDIN_FILENO, fd);
    DIE((errno = pthread_sigmask(SIG_BLOCK, &stops, NULL)) != 0, "block signals");
    DIE(close(fd) == -1, "close eventfd");
    log_msg("Octeți citiți: %ju", total);
    return 0;
}
```

Dacă aplicația are fire de lucru, creează-le cât semnalele sunt blocate, ca să moștenească masca. Deblochează-le doar în coordonator. După `read_loop`, coordonatorul blochează din nou semnalele, apelează `queue_shutdown`, face `pthread_join` pentru toate firele și abia apoi distruge resursele.

## 5. libbpf CO-RE cu o hartă hash și un ring buffer

Loaderul înscrie propriul PID în harta `watched`, atașează un program la intrarea în `getpid` și face el însuși acel apel. Programul BPF acceptă doar evenimentele procesului înscris, citește TID-ul cu CO-RE și îl trimite către loader. Exemplul rulează o singură măsurare, în namespace-ul PID inițial al distribuției WSL. Relocările CO-RE folosesc BTF-ul kernelului la încărcare. [Documentația libbpf](https://docs.kernel.org/bpf/libbpf/libbpf_overview.html)

**`observe.bpf.c`** — obiectul încărcat în kernel

```c
#include "vmlinux.h"
#include <bpf/bpf_helpers.h>
#include <bpf/bpf_core_read.h>

struct {
    __uint(type, BPF_MAP_TYPE_HASH);
    __uint(max_entries, 1);
    __type(key, __u32);        /* TGID */
    __type(value, __u8);       /* prezența cheii activează observarea */
} watched SEC(".maps");

struct {
    __uint(type, BPF_MAP_TYPE_RINGBUF);
    __uint(max_entries, 65536);
} events SEC(".maps");

SEC("tp/syscalls/sys_enter_getpid")
int observe(void *ctx)
{
    (void)ctx;
    __u64 id = bpf_get_current_pid_tgid();
    __u32 tgid = id >> 32;
    if ((__u32)id != tgid)    /* doar firul principal declanșează măsurarea */
        return 0;
    __u8 *enabled = bpf_map_lookup_elem(&watched, &tgid);
    if (!enabled)
        return 0;

    struct task_struct *task = (struct task_struct *)bpf_get_current_task();
    __u32 tid = BPF_CORE_READ(task, pid);
    __u32 *sample = bpf_ringbuf_reserve(&events, sizeof(tid), 0);
    if (!sample)
        return 0;
    *sample = tid;
    bpf_ringbuf_submit(sample, 0);
    return 0;
}

char LICENSE[] SEC("license") = "GPL";
```

**`loader.c`** — aplicația user-space pentru libbpf 1.x

```c
#define _GNU_SOURCE
#include "utils.h"
#include <bpf/bpf.h>
#include <bpf/libbpf.h>
#include <stdint.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

static int on_event(void *ctx, void *data, size_t size)
{
    uint32_t *tid = ctx;
    if (size != sizeof *tid)
        return -EBADMSG;
    memcpy(tid, data, size);
    return 0;
}

int main(void)
{
    struct bpf_object *obj = bpf_object__open_file("observe.bpf.o", NULL);
    DIE(!obj, "bpf_object__open_file");
    struct ring_buffer *ring = NULL;
    struct bpf_link *link = NULL;
    uint32_t pid = (uint32_t)getpid(), tid = 0;
    const uint8_t enabled = 1;
    const char *step = "bpf_object__load";
    int rc = bpf_object__load(obj);
    if (rc < 0) goto cleanup;

    step = "find map watched";
    int watched_fd = bpf_object__find_map_fd_by_name(obj, "watched");
    if (watched_fd < 0) { rc = watched_fd; goto cleanup; }
    step = "bpf_map_update_elem";
    rc = bpf_map_update_elem(watched_fd, &pid, &enabled, BPF_ANY);
    if (rc < 0) { rc = -errno; goto cleanup; }

    step = "find map events";
    int events_fd = bpf_object__find_map_fd_by_name(obj, "events");
    if (events_fd < 0) { rc = events_fd; goto cleanup; }
    step = "ring_buffer__new";
    ring = ring_buffer__new(events_fd, on_event, &tid, NULL);
    if (!ring) { rc = -errno; goto cleanup; }
    step = "find program observe";
    struct bpf_program *prog = bpf_object__find_program_by_name(obj, "observe");
    if (!prog) { rc = -ENOENT; goto cleanup; }
    step = "bpf_program__attach";
    link = bpf_program__attach(prog);
    if (!link) { rc = -errno; goto cleanup; }

    step = "syscall getpid";
    if (syscall(SYS_getpid) == -1) { rc = -errno; goto cleanup; }
    step = "ring_buffer__poll";
    do { rc = ring_buffer__poll(ring, 1500); } while (rc == -EINTR);
    if (rc < 0) goto cleanup;
    if (rc == 0) { rc = -ETIMEDOUT; goto cleanup; }
    step = "TID primit";
    if (tid != pid) { rc = -EBADMSG; goto cleanup; }
    log_msg("TID confirmat: %" PRIu32, tid);
    rc = 0;

cleanup:
    if (link) {
        int err = bpf_link__destroy(link);
        if (rc == 0 && err < 0) { rc = err; step = "bpf_link__destroy"; }
    }
    ring_buffer__free(ring);
    bpf_object__close(obj);
    if (rc < 0) { errno = -rc; DIE(1, step); }
    return 0;
}
```

Pune cele două surse lângă `Makefile`, `utils.h` și `vmlinux.h`. Ai nevoie de Clang cu backend BPF, antetele și bibliotecile de dezvoltare libbpf, libelf și zlib, precum și de tracepoint-ul `syscalls/sys_enter_getpid` în kernelul WSL. Rulează din acel folder:

```powershell
wsl make
wsl sudo ./app
```

La succes apare `TID confirmat`, apoi loaderul detașează programul și închide hărțile. Pentru a construi numai obiectele BPF folosește `wsl make bpf`. Pentru a verifica loaderul folosește `wsl make tsan` sau `wsl make asan`.
