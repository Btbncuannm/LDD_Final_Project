/* sbtest - bo test userspace cho sbpipe.
 * Cach dung: ./sbtest <ID>   (moi test chay trong tien trinh con, co timeout)
 * Module phai duoc nap san (run_tests.sh nap moi truoc moi test).
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define DEV0 "/dev/sbpipe0"
#define DEV1 "/dev/sbpipe1"

#define CHECK(c, ...) do { if (!(c)) {                                   \
	int e_ = errno;                                                   \
	printf("    FAIL sbtest.c:%d: (%s) ", __LINE__, #c);              \
	printf(__VA_ARGS__);                                              \
	printf(" [errno=%d %s]\n", e_, strerror(e_));                     \
	fflush(stdout); _exit(1); } } while (0)

/* Goi he thong phai that bai voi dung errno. */
#define CHECK_ERR(call, err) do { errno = 0; long r_ = (long)(call);      \
	CHECK(r_ == -1 && errno == (err), "tra ve %ld, mong doi %s",      \
	      r_, #err); } while (0)

static size_t cap;

static void msleep(int ms)
{
	struct timespec t = { ms / 1000, (ms % 1000) * 1000000L };

	while (nanosleep(&t, &t) && errno == EINTR)
		;
}

static double now(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec + t.tv_nsec / 1e9;
}

static int xopen(const char *p, int flags)
{
	int fd = open(p, flags);

	CHECK(fd >= 0, "open %s", p);
	return fd;
}

static void pattern(unsigned char *b, size_t n, unsigned seed)
{
	for (size_t i = 0; i < n; i++)
		b[i] = (unsigned char)((seed + i) % 251);
}

/* Ghi dung n byte (fd O_NONBLOCK, buffer con du cho). */
static void put(int fd, const void *b, size_t n)
{
	ssize_t r = write(fd, b, n);

	CHECK(r == (ssize_t)n, "write(%zu) = %zd", n, r);
}

/* Doc dung n byte va so sanh. */
static void expect(int fd, const void *want, size_t n)
{
	unsigned char *b = malloc(n + 1);
	size_t got = 0;

	CHECK(b, "malloc");
	while (got < n) {
		ssize_t r = read(fd, b + got, n - got);

		CHECK(r > 0, "read = %zd, da co %zu/%zu", r, got, n);
		got += r;
	}
	CHECK(!memcmp(b, want, n), "du lieu doc ra khac du lieu da ghi");
	free(b);
}

static void expect_empty(int nonblock_rfd)
{
	char c;

	CHECK_ERR(read(nonblock_rfd, &c, 1), EAGAIN);
}

/* ---------- Mot loi goi co the ngu, chay trong thread rieng ---------- */
struct op {
	pthread_t th;
	int fd, is_read, err;
	void *buf;
	size_t len;
	ssize_t ret;
	atomic_int done;
};

static void *op_main(void *p)
{
	struct op *o = p;

	o->ret = o->is_read ? read(o->fd, o->buf, o->len)
			    : write(o->fd, o->buf, o->len);
	o->err = errno;
	atomic_store(&o->done, 1);
	return NULL;
}

static void op_start(struct op *o, int fd, int is_read, void *buf, size_t len)
{
	memset(o, 0, sizeof(*o));
	o->fd = fd;
	o->is_read = is_read;
	o->buf = buf;
	o->len = len;
	CHECK(!pthread_create(&o->th, NULL, op_main, o), "pthread_create");
}

static int op_done_within(struct op *o, int ms)
{
	for (int i = 0; i < ms / 10; i++) {
		if (atomic_load(&o->done))
			return 1;
		msleep(10);
	}
	return atomic_load(&o->done);
}

#define MUST_SLEEP(o) CHECK(!op_done_within((o), 300), \
	"loi goi phai ngu nhung da tra ve %zd (errno %d)", (o)->ret, (o)->err)

static void op_join(struct op *o)
{
	CHECK(op_done_within(o, 3000), "loi goi khong duoc danh thuc");
	pthread_join(o->th, NULL);
}

/* ---------- Test chuc nang ---------- */

/* F01: stream => lseek/pread/pwrite tra ve ESPIPE */
static void t_stream(void)
{
	const char *d[] = { DEV0, DEV1 };
	char c = 'x';

	for (int i = 0; i < 2; i++) {
		int fd = xopen(d[i], O_RDWR);

		CHECK_ERR(lseek(fd, 0, SEEK_SET), ESPIPE);
		CHECK_ERR(lseek(fd, 0, SEEK_CUR), ESPIPE);
		CHECK_ERR(lseek(fd, 10, SEEK_END), ESPIPE);
		CHECK_ERR(pread(fd, &c, 1, 0), ESPIPE);
		CHECK_ERR(pwrite(fd, &c, 1, 0), ESPIPE);
		close(fd);
	}
}

/* F02: hai thiet bi khong dung chung trang thai */
static void t_independent(void)
{
	int a = xopen(DEV0, O_RDWR | O_NONBLOCK);
	int b = xopen(DEV1, O_RDWR | O_NONBLOCK);
	unsigned char *x = malloc(cap), *y = malloc(cap);

	pattern(x, cap, 1);
	pattern(y, cap, 101);
	put(a, x, cap);
	expect_empty(b);
	put(b, y, cap);		/* sbpipe0 day khong anh huong sbpipe1 */
	expect(b, y, cap);
	expect(a, x, cap);
	expect_empty(a);
	expect_empty(b);
}

/* F03: doc toi da so byte yeu cau, FIFO, doc xong thi xoa */
static void t_fifo(void)
{
	int w = xopen(DEV0, O_WRONLY | O_NONBLOCK);
	int r = xopen(DEV0, O_RDONLY | O_NONBLOCK);
	char b[64] = { 0 };

	put(w, "abcdef", 6);
	put(w, "ghij", 4);
	CHECK(read(r, b, 3) == 3 && !memcmp(b, "abc", 3), "lan doc 1");
	CHECK(read(r, b, 5) == 5 && !memcmp(b, "defgh", 5), "lan doc 2");
	CHECK(read(r, b, sizeof(b)) == 2 && !memcmp(b, "ij", 2), "lan doc 3");
	expect_empty(r);
	CHECK(read(r, b, 0) == 0, "read 0 byte");
	CHECK(write(w, b, 0) == 0, "write 0 byte");
}

/* F04: giu FIFO khi head/tail quay vong nhieu lan */
static void t_wrap(void)
{
	int fd = xopen(DEV0, O_RDWR | O_NONBLOCK);
	unsigned char b[64];
	size_t max = cap < 61 ? cap : 61;

	pattern(b, 7, 9);
	put(fd, b, 7);		/* de du 7 byte, lech chu ky */
	for (unsigned i = 0; i < 2000; i++) {
		unsigned char next[64], prev[7];
		size_t n = 1 + i % (max - 7);

		pattern(prev, 7, i ? i - 1 + 1000 : 9);
		pattern(next, n, 2000 + i);
		put(fd, next, n);
		expect(fd, prev, 7);
		expect(fd, next, n);
		pattern(prev, 7, i + 1000);
		put(fd, prev, 7);
	}
}

/* R02: buffer rong + con writer => ngu; khong giu lock khi ngu */
static void t_read_blocks(void)
{
	int w = xopen(DEV0, O_WRONLY);
	int r = xopen(DEV0, O_RDONLY);
	char b[16];
	struct pollfd p = { .fd = w, .events = POLLOUT };
	struct op o;

	op_start(&o, r, 1, b, sizeof(b));
	MUST_SLEEP(&o);
	CHECK(poll(&p, 1, 0) == 1, "poll bi chan khi reader dang ngu");
	put(w, "hello", 5);
	op_join(&o);
	CHECK(o.ret == 5 && !memcmp(b, "hello", 5), "ret=%zd", o.ret);
}

/* R03: buffer rong + khong con writer => 0 */
static void t_eof(void)
{
	int r = xopen(DEV0, O_RDONLY);
	int rn = xopen(DEV0, O_RDONLY | O_NONBLOCK);
	int w1, w2;
	char b[16];
	struct op o;

	CHECK(read(r, b, sizeof(b)) == 0, "chua tung co writer");
	CHECK(read(rn, b, sizeof(b)) == 0, "nonblock, khong writer");

	w1 = xopen(DEV0, O_WRONLY);
	put(w1, "tail", 4);
	close(w1);
	expect(r, "tail", 4);	/* du lieu con lai phai doc duoc truoc EOF */
	CHECK(read(r, b, sizeof(b)) == 0, "EOF sau khi doc het");

	w1 = xopen(DEV0, O_WRONLY);
	w2 = xopen(DEV0, O_RDWR);
	op_start(&o, r, 1, b, sizeof(b));
	MUST_SLEEP(&o);
	close(w1);
	MUST_SLEEP(&o);		/* van con 1 writer */
	close(w2);
	op_join(&o);
	CHECK(o.ret == 0, "writer cuoi dong: ret=%zd", o.ret);
}

/* W01: con cho => luu nhieu nhat co the, tra ve so byte da luu */
static void t_partial(void)
{
	int fd = xopen(DEV0, O_RDWR | O_NONBLOCK);
	unsigned char *x = malloc(cap + 200), skip[10];
	ssize_t r;

	pattern(x, cap + 200, 3);
	r = write(fd, x, cap + 100);
	CHECK(r == (ssize_t)cap, "write(cap+100) = %zd", r);
	CHECK_ERR(write(fd, x, 100), EAGAIN);
	CHECK(read(fd, skip, 10) == 10 && !memcmp(skip, x, 10), "doc 10");
	r = write(fd, x + cap, 100);
	CHECK(r == 10, "con 10 byte trong, write(100) = %zd", r);
	expect(fd, x + 10, cap);
	expect_empty(fd);
}

/* W02: yeu cau ghi rat lon van phai luu phan vua cho */
static void t_huge(void)
{
	size_t n = 8 * 1024 * 1024;
	int fd = xopen(DEV0, O_RDWR | O_NONBLOCK);
	unsigned char *x = malloc(n);
	ssize_t r;

	CHECK(x, "malloc");
	pattern(x, n, 5);
	r = write(fd, x, n);
	CHECK(r == (ssize_t)cap, "write(8 MiB) = %zd, mong doi %zu", r, cap);
	expect(fd, x, cap);
}

/* W03: buffer day => writer ngu den khi reader giai phong cho */
static void t_write_blocks(void)
{
	int w = xopen(DEV0, O_WRONLY);
	int r = xopen(DEV0, O_RDONLY | O_NONBLOCK);
	unsigned char *x = malloc(cap), y[10];
	struct op o;

	pattern(x, cap, 7);
	pattern(y, sizeof(y), 200);
	CHECK(write(w, x, cap) == (ssize_t)cap, "lam day");
	op_start(&o, w, 0, y, sizeof(y));
	MUST_SLEEP(&o);
	expect(r, x, 10);
	op_join(&o);
	CHECK(o.ret == 10, "ret=%zd", o.ret);
	expect(r, x + 10, cap - 10);
	expect(r, y, 10);
}

struct wr_all { int fd; const unsigned char *p; size_t n; };

static void *write_all(void *arg)
{
	struct wr_all *a = arg;
	size_t done = 0;

	while (done < a->n) {
		ssize_t r = write(a->fd, a->p + done, a->n - done);

		CHECK(r > 0, "write = %zd", r);
		done += r;
	}
	return NULL;
}

/* W04: ghi blocking lon hon capacity, khong mat byte */
static void t_big_blocking(void)
{
	size_t n = cap * 20 + 7;
	unsigned char *x = malloc(n);
	struct wr_all a = { xopen(DEV0, O_WRONLY), x, n };
	int r = xopen(DEV0, O_RDONLY);
	pthread_t th;

	pattern(x, n, 11);
	pthread_create(&th, NULL, write_all, &a);
	expect(r, x, n);
	pthread_join(th, NULL);
}

/* A01: <=64 byte, khong du cho, O_NONBLOCK => EAGAIN, khong ghi mot phan */
static void t_atomic_nb(void)
{
	int fd = xopen(DEV0, O_RDWR | O_NONBLOCK);
	unsigned char *x = malloc(cap), y[64];

	pattern(x, cap, 13);
	pattern(y, sizeof(y), 99);
	put(fd, x, cap - 10);
	CHECK_ERR(write(fd, y, 64), EAGAIN);
	CHECK_ERR(write(fd, y, 11), EAGAIN);
	put(fd, y, 10);		/* vua khit */
	expect(fd, x, cap - 10);
	expect(fd, y, 10);
	expect_empty(fd);
}

/* A02: <=64 byte, blocking: cho du cho roi moi ghi ca khoi */
static void t_atomic_block(void)
{
	int w = xopen(DEV0, O_WRONLY);
	int r = xopen(DEV0, O_RDONLY | O_NONBLOCK);
	unsigned char *x = malloc(cap), y[64], c[64];
	size_t fill = cap - 10;
	struct op o;

	pattern(x, cap, 17);
	pattern(y, sizeof(y), 150);
	CHECK(write(w, x, fill) == (ssize_t)fill, "fill");
	op_start(&o, w, 0, y, 64);
	MUST_SLEEP(&o);
	CHECK(read(r, c, 20) == 20 && !memcmp(c, x, 20), "doc 20");
	MUST_SLEEP(&o);		/* moi co 30 byte trong */
	expect(r, x + 20, fill - 20);	/* khong duoc lan byte cua y */
	op_join(&o);
	CHECK(o.ret == 64, "ret=%zd", o.ret);
	expect(r, y, 64);
	expect_empty(r);
}

/* N01: O_NONBLOCK, ke ca khi bat bang fcntl */
static void t_nonblock(void)
{
	int w = xopen(DEV0, O_WRONLY);
	int r = xopen(DEV0, O_RDONLY);
	unsigned char *x = malloc(cap);

	CHECK(!fcntl(r, F_SETFL, O_NONBLOCK), "fcntl");
	CHECK(!fcntl(w, F_SETFL, O_NONBLOCK), "fcntl");
	expect_empty(r);
	pattern(x, cap, 19);
	put(w, x, cap);
	CHECK_ERR(write(w, x, 1), EAGAIN);
	CHECK_ERR(write(w, x, 64), EAGAIN);
	CHECK_ERR(write(w, x, 65), EAGAIN);
	expect(r, x, cap);
}

/* ---------- Tin hieu ---------- */
static atomic_int nsig;

static void on_sig(int s)
{
	(void)s;
	atomic_fetch_add(&nsig, 1);
}

static void set_handler(int flags)
{
	struct sigaction sa;

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_sig;
	sa.sa_flags = flags;
	CHECK(!sigaction(SIGUSR1, &sa, NULL), "sigaction");
}

static void interrupt_op(struct op *o)
{
	for (int i = 0; i < 40 && !atomic_load(&o->done); i++) {
		pthread_kill(o->th, SIGUSR1);
		msleep(50);
	}
	op_join(o);
	CHECK(o->ret == -1 && o->err == EINTR, "ret=%zd err=%d", o->ret, o->err);
}

/* G01: khong SA_RESTART => EINTR, buffer khong doi */
static void t_signal_eintr(void)
{
	int w = xopen(DEV0, O_WRONLY);
	int r = xopen(DEV0, O_RDONLY);
	unsigned char *x = malloc(cap), y[200], c;
	struct op o;

	set_handler(0);
	op_start(&o, r, 1, &c, 1);
	MUST_SLEEP(&o);
	interrupt_op(&o);

	pattern(x, cap, 23);
	pattern(y, sizeof(y), 24);
	CHECK(write(w, x, cap) == (ssize_t)cap, "fill");
	for (int i = 0; i < 2; i++) {	/* duong ghi nho va duong ghi lon */
		op_start(&o, w, 0, y, i ? 200 : 10);
		MUST_SLEEP(&o);
		interrupt_op(&o);
	}
	expect(r, x, cap);
	CHECK(!fcntl(r, F_SETFL, O_NONBLOCK), "fcntl");
	expect_empty(r);
}

/* G02: SA_RESTART => kernel tu goi lai (chung to driver tra -ERESTARTSYS) */
static void t_signal_restart(void)
{
	int w = xopen(DEV0, O_WRONLY);
	int r = xopen(DEV0, O_RDONLY);
	unsigned char *x = malloc(cap), y[10];
	char c[4];
	struct op o;

	set_handler(SA_RESTART);
	op_start(&o, r, 1, c, sizeof(c));
	MUST_SLEEP(&o);
	pthread_kill(o.th, SIGUSR1);
	MUST_SLEEP(&o);
	CHECK(atomic_load(&nsig) > 0, "handler chua chay");
	put(w, "ok", 2);
	op_join(&o);
	CHECK(o.ret == 2, "read ret=%zd err=%d", o.ret, o.err);

	pattern(x, cap, 29);
	pattern(y, sizeof(y), 30);
	CHECK(write(w, x, cap) == (ssize_t)cap, "fill");
	op_start(&o, w, 0, y, sizeof(y));
	MUST_SLEEP(&o);
	pthread_kill(o.th, SIGUSR1);
	MUST_SLEEP(&o);
	expect(r, x, cap);
	op_join(&o);
	CHECK(o.ret == 10, "write ret=%zd err=%d", o.ret, o.err);
	expect(r, y, 10);
}

/* E01: con tro user khong hop le => EFAULT, buffer khong doi */
static void t_efault(void)
{
	size_t pg = sysconf(_SC_PAGESIZE);
	unsigned char *m = mmap(NULL, 2 * pg, PROT_READ | PROT_WRITE,
				MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	int fd = xopen(DEV0, O_RDWR | O_NONBLOCK);
	unsigned char *x = malloc(cap), *edge, *bad;

	CHECK(m != MAP_FAILED, "mmap");
	CHECK(!mprotect(m + pg, pg, PROT_NONE), "mprotect");
	bad = m + pg;
	edge = m + pg - 8;	/* 8 byte hop le, sau do loi */
	pattern(x, cap, 31);

	CHECK_ERR(write(fd, bad, 10), EFAULT);
	CHECK_ERR(write(fd, edge, 40), EFAULT);
	CHECK_ERR(write(fd, edge, 200), EFAULT);
	expect_empty(fd);

	/* dat du lieu vat qua cuoi ring: tail = cap-12, count = 40 */
	put(fd, x, cap - 12);
	expect(fd, x, cap - 12);
	put(fd, x, 40);
	CHECK_ERR(read(fd, bad, 40), EFAULT);
	CHECK_ERR(read(fd, edge, 40), EFAULT);		/* loi o doan 1 */
	CHECK_ERR(read(fd, m + pg - 20, 40), EFAULT);	/* loi o doan 2 */
	expect(fd, x, 40);
	expect_empty(fd);

	put(fd, x, cap);	/* buffer day van phai bao EFAULT */
	CHECK_ERR(write(fd, bad, 10), EFAULT);
	expect(fd, x, cap);
}

static short events(int fd)
{
	struct pollfd p = { .fd = fd, .events = POLLIN | POLLOUT };

	CHECK(poll(&p, 1, 0) >= 0, "poll");
	return p.revents & (POLLIN | POLLOUT);
}

/* P01: co du lieu <=> POLLIN, con cho <=> POLLOUT */
static void t_poll_state(void)
{
	int fd = xopen(DEV0, O_RDWR | O_NONBLOCK);
	unsigned char *x = malloc(cap);

	pattern(x, cap, 37);
	CHECK(events(fd) == POLLOUT, "rong: %#x", events(fd));
	put(fd, x, 1);
	CHECK(events(fd) == (POLLIN | POLLOUT), "mot phan: %#x", events(fd));
	put(fd, x + 1, cap - 1);
	CHECK(events(fd) == POLLIN, "day: %#x", events(fd));
	expect(fd, x, 1);
	CHECK(events(fd) == (POLLIN | POLLOUT), "sau doc: %#x", events(fd));
	expect(fd, x + 1, cap - 1);
	CHECK(events(fd) == POLLOUT, "rong lai: %#x", events(fd));
}

struct pw { pthread_t th; struct pollfd p; atomic_int done; int ret; };

static void *poll_main(void *a)
{
	struct pw *w = a;

	w->ret = poll(&w->p, 1, 3000);
	atomic_store(&w->done, 1);
	return NULL;
}

static void poll_wake(int pfd, short ev, int actfd, int do_read)
{
	struct pw w = { .p = { .fd = pfd, .events = ev } };
	char c[8] = "z";

	pthread_create(&w.th, NULL, poll_main, &w);
	msleep(300);
	CHECK(!atomic_load(&w.done), "poll %#x khong ngu", ev);
	if (do_read)
		CHECK(read(actfd, c, 1) == 1, "read");
	else
		put(actfd, c, 1);
	pthread_join(w.th, NULL);
	CHECK(w.ret == 1 && (w.p.revents & ev), "poll khong duoc danh thuc");
}

/* P02: poll dang ngu duoc danh thuc boi write/read */
static void t_poll_wake(void)
{
	int w = xopen(DEV0, O_WRONLY | O_NONBLOCK);
	int r = xopen(DEV0, O_RDONLY | O_NONBLOCK);
	unsigned char *x = malloc(cap);

	poll_wake(r, POLLIN, w, 0);
	pattern(x, cap, 41);
	put(w, x, cap - 1);	/* 1 byte da co tu buoc tren => day */
	poll_wake(w, POLLOUT, r, 1);
}

/* ---------- Stress ---------- */
#define MAXW 4
#define MAXR 4
#define MAXSEQ (1u << 27)
#define MAGIC 0x53425031u

struct rec {
	uint32_t magic;
	uint16_t writer, dev;
	uint64_t seq;
	uint8_t pad[44];
	uint32_t sum;
};
_Static_assert(sizeof(struct rec) == 64, "record phai dung 64 byte");

struct sdev {
	const char *path;
	int id, wfd[MAXW], rfd[MAXR];
	_Atomic uint64_t *seen[MAXW];
	uint64_t sent[MAXW];
	_Atomic uint64_t got[MAXW];
};

struct sarg { struct sdev *d; int idx; };

static atomic_int stop, finished;

static uint32_t checksum(const void *p, size_t n)
{
	const unsigned char *b = p;
	uint32_t h = 2166136261u;

	while (n--)
		h = (h ^ *b++) * 16777619u;
	return h;
}

static void *s_writer(void *arg)
{
	struct sarg *a = arg;
	struct rec r = { .magic = MAGIC, .writer = a->idx, .dev = a->d->id };
	uint64_t s;

	for (s = 0; s < MAXSEQ && !atomic_load(&stop); s++) {
		ssize_t n;

		r.seq = s;
		for (int i = 0; i < 44; i++)
			r.pad[i] = a->idx * 31 + s + i;
		r.sum = checksum(&r, 60);
		n = write(a->d->wfd[a->idx], &r, 64);
		CHECK(n == 64, "write 64 byte = %zd", n);
	}
	a->d->sent[a->idx] = s;
	close(a->d->wfd[a->idx]);
	atomic_fetch_add(&finished, 1);
	return NULL;
}

static void *s_reader(void *arg)
{
	struct sarg *a = arg;
	struct sdev *d = a->d;
	int64_t last[MAXW] = { -1, -1, -1, -1 };
	struct rec r[4];
	ssize_t n;

	/* Moi write va read la boi cua 64 => read luon tra ve tron record */
	while ((n = read(d->rfd[a->idx], r, 64 * (1 + a->idx))) > 0) {
		CHECK(n % 64 == 0, "read = %zd, record bi cat", n);
		for (int i = 0; i < n / 64; i++) {
			struct rec *x = &r[i];
			uint64_t bit, old;

			CHECK(x->magic == MAGIC && x->sum == checksum(x, 60) &&
			      x->writer < MAXW && x->dev == d->id &&
			      x->seq < MAXSEQ, "record hong hoac bi tron");
			bit = 1ull << (x->seq % 64);
			old = atomic_fetch_or(&d->seen[x->writer][x->seq / 64], bit);
			CHECK(!(old & bit), "doc 2 lan: writer %u seq %llu",
			      x->writer, (unsigned long long)x->seq);
			CHECK((int64_t)x->seq > last[x->writer], "sai thu tu FIFO");
			last[x->writer] = x->seq;
			atomic_fetch_add(&d->got[x->writer], 1);
		}
	}
	CHECK(n == 0, "read = %zd", n);
	atomic_fetch_add(&finished, 1);
	return NULL;
}

static void wait_finished(int want, int sec)
{
	double end = now() + sec;

	while (atomic_load(&finished) < want) {
		CHECK(now() < end, "thread bi treo: %d/%d ket thuc",
		      atomic_load(&finished), want);
		msleep(50);
	}
}

static void stress(int ndev, int sec)
{
	static struct sdev d[2] = { { .path = DEV0, .id = 0 },
				    { .path = DEV1, .id = 1 } };
	static struct sarg a[2][MAXW];
	pthread_t th;

	for (int k = 0; k < ndev; k++) {
		/* mo het truoc khi chay de reader khong thay EOF som */
		for (int i = 0; i < MAXW; i++) {
			d[k].wfd[i] = xopen(d[k].path, O_WRONLY);
			d[k].seen[i] = calloc(MAXSEQ / 64, 8);
			CHECK(d[k].seen[i], "calloc");
		}
		for (int i = 0; i < MAXR; i++)
			d[k].rfd[i] = xopen(d[k].path, O_RDONLY);
	}
	for (int k = 0; k < ndev; k++)
		for (int i = 0; i < MAXW; i++) {
			a[k][i] = (struct sarg){ &d[k], i };
			pthread_create(&th, NULL, s_writer, &a[k][i]);
			pthread_create(&th, NULL, s_reader, &a[k][i]);
		}
	for (double end = now() + sec; now() < end; )
		msleep(100);
	atomic_store(&stop, 1);
	wait_finished(ndev * (MAXW + MAXR), 20);

	for (int k = 0; k < ndev; k++)
		for (int i = 0; i < MAXW; i++) {
			uint64_t got = atomic_load(&d[k].got[i]);

			printf("    dev%d writer%d: gui %llu, nhan %llu record\n",
			       k, i, (unsigned long long)d[k].sent[i],
			       (unsigned long long)got);
			/* khong trung + du so luong => nhan du moi seq */
			CHECK(got == d[k].sent[i] && got > 0, "mat du lieu");
		}
}

static int env_sec(const char *name, int def)
{
	const char *s = getenv(name);

	return s ? atoi(s) : def;
}

static void t_stress(void)      { stress(1, env_sec("STRESS_SEC", 60)); }
static void t_stress_2dev(void) { stress(2, env_sec("STRESS2_SEC", 10)); }

/* A03: record 4..64 byte tu 4 writer + 1 writer ghi khoi lon chen ngang */
static uint32_t small_sent[4];
static atomic_int small_done;

static void *a_small(void *arg)
{
	int id = (intptr_t)arg, fd = xopen(DEV0, O_WRONLY);
	unsigned char b[64];
	unsigned seed = id + 1;
	uint32_t s;

	for (s = 0; !atomic_load(&stop); s++) {
		int len = 4 + rand_r(&seed) % 61;

		b[0] = 0xA5;
		b[1] = len;
		b[2] = id;
		b[3] = s;
		for (int i = 4; i < len; i++)
			b[i] = (id * 40 + s + i) & 0x7f;
		CHECK(write(fd, b, len) == len, "write nho bi ngan");
	}
	small_sent[id] = s;
	close(fd);
	atomic_fetch_add(&small_done, 1);
	return NULL;
}

static void *a_big(void *arg)
{
	int fd = *(int *)arg;
	static unsigned char b[3000];
	unsigned seed = 77;

	memset(b, 0xEE, sizeof(b));
	while (!atomic_load(&stop)) {
		struct wr_all w = { fd, b, 65 + rand_r(&seed) % 2900 };

		write_all(&w);
	}
	close(fd);
	atomic_fetch_add(&small_done, 1);
	return NULL;
}

static uint32_t small_seen[4];

static void *a_reader(void *arg)
{
	int fd = *(int *)arg;
	unsigned char in[300], rec[64];
	unsigned seed = 5;
	int have = 0;
	ssize_t n;

	while ((n = read(fd, in, 1 + rand_r(&seed) % sizeof(in))) > 0)
		for (int k = 0; k < n; k++) {
			if (!have && in[k] == 0xEE)
				continue;
			CHECK(have || in[k] == 0xA5, "lech bien record");
			rec[have++] = in[k];
			if (have < 2)
				continue;
			CHECK(rec[1] >= 4 && rec[1] <= 64, "len=%u", rec[1]);
			if (have < rec[1])
				continue;
			int id = rec[2];

			CHECK(id < 4 && rec[3] == (small_seen[id] & 0xff),
			      "mat/trung/sai thu tu record");
			for (int i = 4; i < have; i++)
				CHECK(rec[i] == ((id * 40 + small_seen[id] + i) & 0x7f),
				      "record bi xen byte cua writer khac");
			small_seen[id]++;
			have = 0;
		}
	CHECK(n == 0 && !have, "read=%zd, con %d byte le", n, have);
	atomic_store(&finished, 1);
	return NULL;
}

static void t_atomic_mt(void)
{
	static int bfd, rfd;
	pthread_t th;

	bfd = xopen(DEV0, O_WRONLY);	/* giu 1 writer truoc khi reader chay */
	rfd = xopen(DEV0, O_RDONLY);
	int keep = xopen(DEV0, O_WRONLY);

	pthread_create(&th, NULL, a_reader, &rfd);
	for (intptr_t i = 0; i < 4; i++)
		pthread_create(&th, NULL, a_small, (void *)i);
	pthread_create(&th, NULL, a_big, &bfd);
	msleep(env_sec("ATOMIC_SEC", 10) * 1000);
	atomic_store(&stop, 1);
	for (double end = now() + 20; atomic_load(&small_done) < 5; msleep(50))
		CHECK(now() < end, "writer bi treo");
	close(keep);
	wait_finished(1, 20);
	for (int i = 0; i < 4; i++)
		CHECK(small_seen[i] == small_sent[i] && small_sent[i],
		      "writer %d: gui %u nhan %u", i, small_sent[i], small_seen[i]);
}

/* C03: nhieu writer khoi lon + nhieu reader: bao toan so byte tung writer */
#define C3_BYTES (2u << 20)
static _Atomic uint64_t c3_got[4];

static void *c3_writer(void *arg)
{
	struct wr_all *w = arg;
	unsigned seed = w->p[0];
	size_t left = C3_BYTES;

	while (left) {
		struct wr_all part = *w;

		part.n = 65 + rand_r(&seed) % 8000;
		if (part.n > left)
			part.n = left;
		write_all(&part);
		left -= part.n;
	}
	close(w->fd);
	return NULL;
}

static void *c3_reader(void *arg)
{
	int fd = (intptr_t)arg;
	unsigned char b[777];
	ssize_t n;

	while ((n = read(fd, b, sizeof(b))) > 0)
		for (int i = 0; i < n; i++) {
			CHECK(b[i] >= 1 && b[i] <= 4, "byte la %u", b[i]);
			atomic_fetch_add(&c3_got[b[i] - 1], 1);
		}
	CHECK(n == 0, "read=%zd", n);
	atomic_fetch_add(&finished, 1);
	return NULL;
}

static void t_conserve(void)
{
	static unsigned char src[4][8192];
	static struct wr_all w[4];
	int rfd[4];
	pthread_t th;

	for (int i = 0; i < 4; i++) {
		memset(src[i], i + 1, sizeof(src[i]));
		w[i] = (struct wr_all){ xopen(DEV0, O_WRONLY), src[i], 0 };
	}
	for (int i = 0; i < 4; i++)
		rfd[i] = xopen(DEV0, O_RDONLY);
	for (int i = 0; i < 4; i++) {
		pthread_create(&th, NULL, c3_writer, &w[i]);
		pthread_create(&th, NULL, c3_reader, (void *)(intptr_t)rfd[i]);
	}
	wait_finished(4, 90);
	for (int i = 0; i < 4; i++)
		CHECK(c3_got[i] == C3_BYTES, "writer %d: %llu/%u byte", i,
		      (unsigned long long)c3_got[i], C3_BYTES);
}

static const struct { const char *id; void (*fn)(void); int timeout; } tests[] = {
	{ "F01", t_stream, 20 },	{ "F02", t_independent, 20 },
	{ "F03", t_fifo, 20 },		{ "F04", t_wrap, 30 },
	{ "R02", t_read_blocks, 20 },	{ "R03", t_eof, 20 },
	{ "W01", t_partial, 20 },	{ "W02", t_huge, 20 },
	{ "W03", t_write_blocks, 20 },	{ "W04", t_big_blocking, 30 },
	{ "A01", t_atomic_nb, 20 },	{ "A02", t_atomic_block, 20 },
	{ "A03", t_atomic_mt, 90 },	{ "N01", t_nonblock, 20 },
	{ "G01", t_signal_eintr, 30 },	{ "G02", t_signal_restart, 30 },
	{ "E01", t_efault, 20 },	{ "P01", t_poll_state, 20 },
	{ "P02", t_poll_wake, 20 },	{ "C01", t_stress, 0 },
	{ "C02", t_stress_2dev, 0 },	{ "C03", t_conserve, 120 },
};

int main(int argc, char **argv)
{
	FILE *f = fopen("/sys/module/sbpipe/parameters/capacity", "r");

	if (!f || fscanf(f, "%zu", &cap) != 1) {
		fprintf(stderr, "module sbpipe chua nap\n");
		return 2;
	}
	fclose(f);

	for (size_t i = 0; argc == 2 && i < sizeof(tests) / sizeof(tests[0]); i++) {
		if (strcmp(argv[1], tests[i].id))
			continue;

		int limit = tests[i].timeout, st;

		if (!limit)
			limit = env_sec("STRESS_SEC", 60) +
				env_sec("STRESS2_SEC", 10) + 60;
		pid_t pid = fork();

		if (pid < 0)
			return 2;
		if (!pid) {
			tests[i].fn();
			fflush(stdout);
			_exit(0);
		}
		for (double end = now() + limit; now() < end; msleep(20))
			if (waitpid(pid, &st, WNOHANG) == pid)
				return !(WIFEXITED(st) && !WEXITSTATUS(st));
		/* khong waitpid chan: tien trinh ket o trang thai D se khong chet */
		kill(pid, SIGKILL);
		printf("    FAIL: qua thoi gian %d s (treo/deadlock?)\n", limit);
		return 1;
	}
	fprintf(stderr, "dung: %s <ID test>\n", argv[0]);
	return 2;
}
