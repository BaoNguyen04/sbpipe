/*
 * sbpipe_test - bo test cho driver sbpipe.   Dung: ./sbpipe_test <ten_test>
 * Moi test tra ve 0 = PASS, 1 = FAIL. run_tests.sh goi tung test sau khi nap module moi.
 * Bien moi truong: SBPIPE_CAP (capacity, mac dinh 4096), STRESS_SECS (60), STRESS_B_SECS (5)
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define DEV0 "/dev/sbpipe0"
#define DEV1 "/dev/sbpipe1"

static unsigned cap = 4096;
static void *volatile badptr = (void *)0x10;	/* con tro user khong hop le */

#define CHECK(cond, ...) do { if (!(cond)) { \
	printf("  [FAIL] line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); return 1; } } while (0)

/* ------------------------------------------------------------ helpers */
static double now(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}
static void msleep(int ms) { usleep((useconds_t)ms * 1000); }
static void W(int fd, const void *b, size_t n) { ssize_t r = write(fd, b, n); (void)r; }
static void setnb(int fd) { fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK); }

static void drain(const char *dev) {
	char b[512];
	int fd = open(dev, O_RDONLY | O_NONBLOCK);
	if (fd < 0)
		return;
	while (read(fd, b, sizeof b) > 0)
		;
	close(fd);
}
static void pattern(unsigned char *b, size_t n, unsigned seed) {
	for (size_t i = 0; i < n; i++)
		b[i] = (unsigned char)(seed + i * 7 + (i >> 8));
}
static ssize_t read_all(int fd, void *buf, size_t n) {
	size_t got = 0;
	while (got < n) {
		ssize_t k = read(fd, (char *)buf + got, n - got);
		if (k <= 0)
			return got ? (ssize_t)got : k;
		got += (size_t)k;
	}
	return (ssize_t)got;
}

struct io_arg {
	int fd; void *buf; size_t len;
	ssize_t ret; int err; double t0, t1; volatile int done;
};
static void *rd_thread(void *p) {
	struct io_arg *a = p;
	a->t0 = now(); a->ret = read(a->fd, a->buf, a->len); a->err = errno; a->t1 = now();
	a->done = 1; return NULL;
}
static void *wr_thread(void *p) {
	struct io_arg *a = p;
	a->t0 = now(); a->ret = write(a->fd, a->buf, a->len); a->err = errno; a->t1 = now();
	a->done = 1; return NULL;
}

/* ------------------------------------------------------------ T01 */
static int t_lseek_espipe(void) {
	int fd = open(DEV0, O_RDWR);
	CHECK(fd >= 0, "open: %s", strerror(errno));
	off_t r = lseek(fd, 0, SEEK_SET);
	CHECK(r == -1 && errno == ESPIPE, "lseek ret=%lld errno=%d", (long long)r, errno);
	r = lseek(fd, 0, SEEK_CUR);
	CHECK(r == -1 && errno == ESPIPE, "lseek(CUR) errno=%d", errno);
	return 0;
}

/* ------------------------------------------------------------ T02 */
static int t_read_order(void) {
	char b[128];
	drain(DEV0);
	int w = open(DEV0, O_WRONLY), r = open(DEV0, O_RDONLY);
	CHECK(w >= 0 && r >= 0, "open: %s", strerror(errno));
	W(w, "abcdefghij", 10);
	ssize_t n = read(r, b, 4);
	CHECK(n == 4 && !memcmp(b, "abcd", 4), "read1 n=%zd", n);
	n = read(r, b, 3);
	CHECK(n == 3 && !memcmp(b, "efg", 3), "read2 n=%zd (byte cu nhat truoc)", n);
	n = read(r, b, 100);
	CHECK(n == 3 && !memcmp(b, "hij", 3), "read3 n=%zd (toi da so byte co)", n);
	setnb(r);
	n = read(r, b, 10);
	CHECK(n == -1 && errno == EAGAIN, "byte da doc phai bi xoa khoi buffer (n=%zd)", n);
	return 0;
}

/* ------------------------------------------------------------ T03 */
static int t_read_blocks(void) {
	char buf[16];
	drain(DEV0);
	int w = open(DEV0, O_WRONLY), r = open(DEV0, O_RDONLY);
	CHECK(w >= 0 && r >= 0, "open");
	struct io_arg a = { .fd = r, .buf = buf, .len = sizeof buf };
	pthread_t th;
	pthread_create(&th, NULL, rd_thread, &a);
	msleep(300);
	CHECK(!a.done, "read tra ve du buffer rong va writer van mo");
	W(w, "x", 1);
	pthread_join(th, NULL);
	CHECK(a.ret == 1 && buf[0] == 'x', "ret=%zd", a.ret);
	CHECK(a.t1 - a.t0 >= 0.25, "reader khong ngu (%.3fs)", a.t1 - a.t0);
	return 0;
}

/* ------------------------------------------------------------ T04 */
static int t_read_eof(void) {
	char b[16];
	drain(DEV0);
	/* a) reader dang ngu, writer cuoi dong lai -> reader duoc danh thuc, tra 0 */
	int w = open(DEV0, O_WRONLY), r = open(DEV0, O_RDONLY);
	CHECK(w >= 0 && r >= 0, "open");
	struct io_arg a = { .fd = r, .buf = b, .len = sizeof b };
	pthread_t th;
	pthread_create(&th, NULL, rd_thread, &a);
	msleep(200);
	CHECK(!a.done, "reader khong ngu");
	close(w);
	pthread_join(th, NULL);
	CHECK(a.ret == 0, "EOF phai tra 0, ret=%zd err=%d", a.ret, a.err);
	/* b) con du lieu thi doc het du lieu truoc, roi moi EOF */
	w = open(DEV0, O_WRONLY);
	W(w, "abc", 3);
	close(w);
	ssize_t n = read(r, b, sizeof b);
	CHECK(n == 3, "phai doc not 3 byte con lai, n=%zd", n);
	n = read(r, b, sizeof b);
	CHECK(n == 0, "EOF: n=%zd", n);
	return 0;
}

/* ------------------------------------------------------------ T05 */
static int t_write_partial(void) {
	CHECK(cap >= 128, "can capacity >= 128");
	unsigned char *big = malloc(cap + 100), *rb = malloc(cap + 100);
	pattern(big, cap + 100, 3);
	drain(DEV0);
	int w = open(DEV0, O_WRONLY), r = open(DEV0, O_RDONLY);
	CHECK(w >= 0 && r >= 0, "open");
	ssize_t n = write(w, big, cap + 100);
	CHECK(n == (ssize_t)cap, "buffer rong, ghi cap+100: phai tra %u, ret=%zd", cap, n);
	CHECK(read_all(r, rb, cap) == (ssize_t)cap && !memcmp(rb, big, cap), "noi dung sai");

	n = write(w, big, cap - 10);
	CHECK(n == (ssize_t)cap - 10, "ret=%zd", n);
	n = write(w, big + 500, 100);			/* >64 byte, con 10 byte trong */
	CHECK(n == 10, "con 10 byte trong: phai tra 10, ret=%zd", n);
	CHECK(read_all(r, rb, cap) == (ssize_t)cap, "doc lai");
	CHECK(!memcmp(rb, big, cap - 10) && !memcmp(rb + cap - 10, big + 500, 10), "noi dung sai (wrap-around)");
	return 0;
}

/* ------------------------------------------------------------ T06 */
static int t_write_blocks(void) {
	CHECK(cap >= 128, "can capacity >= 128");
	unsigned char *big = malloc(cap), *rb = malloc(cap);
	pattern(big, cap, 5);
	drain(DEV0);
	int w = open(DEV0, O_WRONLY), r = open(DEV0, O_RDONLY);
	CHECK(w >= 0 && r >= 0, "open");
	CHECK(write(w, big, cap) == (ssize_t)cap, "fill");

	/* a) ghi 100 byte (>64) vao buffer day: ngu; doc 50 -> luu 50 */
	struct io_arg a = { .fd = w, .buf = big, .len = 100 };
	pthread_t th;
	pthread_create(&th, NULL, wr_thread, &a);
	msleep(300);
	CHECK(!a.done, "writer khong ngu khi buffer day");
	CHECK(read_all(r, rb, 50) == 50, "read 50");
	pthread_join(th, NULL);
	CHECK(a.ret == 50 && a.t1 - a.t0 >= 0.25, "ret=%zd dt=%.3f", a.ret, a.t1 - a.t0);
	CHECK(read_all(r, rb, cap) == (ssize_t)cap, "xa buffer");

	/* b) ghi dung 64 byte: phai cho du 64 byte trong, khong ghi tung phan */
	CHECK(write(w, big, cap) == (ssize_t)cap, "fill 2");
	struct io_arg b = { .fd = w, .buf = big, .len = 64 };
	pthread_create(&th, NULL, wr_thread, &b);
	msleep(300);
	CHECK(read_all(r, rb, 10) == 10, "read 10");
	msleep(200);
	CHECK(!b.done, "write(64) ket thuc khi moi co 10 byte trong (ghi khong nguyen khoi)");
	CHECK(read_all(r, rb, 54) == 54, "read 54");
	pthread_join(th, NULL);
	CHECK(b.ret == 64, "ret=%zd", b.ret);
	return 0;
}

/* ------------------------------------------------------------ T07, T08 */
static int t_nb_read(void) {
	char b[8];
	drain(DEV0);
	int w = open(DEV0, O_WRONLY), r = open(DEV0, O_RDONLY | O_NONBLOCK);
	CHECK(w >= 0 && r >= 0, "open");
	double t = now();
	ssize_t n = read(r, b, sizeof b);
	CHECK(n == -1 && errno == EAGAIN, "n=%zd errno=%d", n, errno);
	CHECK(now() - t < 0.1, "read O_NONBLOCK bi cho");
	return 0;
}
static int t_nb_write(void) {
	CHECK(cap >= 128, "can capacity >= 128");
	unsigned char *big = malloc(cap);
	pattern(big, cap, 1);
	drain(DEV0);
	int w = open(DEV0, O_WRONLY | O_NONBLOCK);
	CHECK(w >= 0, "open");
	CHECK(write(w, big, cap - 3) == (ssize_t)cap - 3, "fill");
	ssize_t n = write(w, big, 64);			/* chi con 3 byte, can 64 */
	CHECK(n == -1 && errno == EAGAIN, "write(64) n=%zd errno=%d", n, errno);
	n = write(w, big, 100);				/* >64: ghi duoc 3 byte */
	CHECK(n == 3, "write(100) n=%zd", n);
	n = write(w, big, 1);
	CHECK(n == -1 && errno == EAGAIN, "buffer day: n=%zd errno=%d", n, errno);
	return 0;
}

/* ------------------------------------------------------------ T09, T10 */
static volatile sig_atomic_t sig_cnt;
static void on_alrm(int s) { 
	(void)s; 
	sig_cnt++; 
}
static void install(int flags) {
	struct sigaction sa;
	memset(&sa, 0, sizeof sa);
	sa.sa_handler = on_alrm; sigemptyset(&sa.sa_mask); sa.sa_flags = flags;
	sigaction(SIGALRM, &sa, NULL);
}
static void arm(int ms) {
	struct itimerval it = { { 0, 0 }, { ms / 1000, (ms % 1000) * 1000 } };
	setitimer(ITIMER_REAL, &it, NULL);
}
struct helper { int fd; int do_write; int delay_ms; };
static void *helper_thread(void *p) {
	struct helper *h = p;
	char b[256];
	msleep(h->delay_ms);
	if (h->do_write) W(h->fd, "Z", 1);
	else { ssize_t r = read(h->fd, b, 100); (void)r; }
	return NULL;
}
static pthread_t start_helper(struct helper *h)	{ /* helper chan SIGALRM de signal toi main */
	sigset_t s, old; pthread_t t;
	sigemptyset(&s); sigaddset(&s, SIGALRM);
	pthread_sigmask(SIG_BLOCK, &s, &old);
	pthread_create(&t, NULL, helper_thread, h);
	pthread_sigmask(SIG_SETMASK, &old, NULL);
	return t;
}

static int t_signal_read(void) {
	char b[16];
	drain(DEV0);
	int w = open(DEV0, O_WRONLY), r = open(DEV0, O_RDONLY), w2 = open(DEV0, O_WRONLY);
	CHECK(w >= 0 && r >= 0 && w2 >= 0, "open");
	/* a) khong SA_RESTART: read dang ngu bi ngat -> EINTR */
	install(0); sig_cnt = 0; arm(200);
	double t = now();
	ssize_t n = read(r, b, sizeof b);
	CHECK(n == -1 && errno == EINTR, "n=%zd errno=%d", n, errno);
	CHECK(sig_cnt == 1 && now() - t >= 0.15, "signal cnt=%d dt=%.3f", (int)sig_cnt, now() - t);
	/* b) SA_RESTART: chi -ERESTARTSYS moi duoc kernel tu dong chay lai syscall */
	install(SA_RESTART); sig_cnt = 0;
	struct helper h = { .fd = w2, .do_write = 1, .delay_ms = 500 };
	pthread_t th = start_helper(&h);
	arm(200);
	n = read(r, b, sizeof b);
	CHECK(n == 1 && b[0] == 'Z', "sau khi restart: n=%zd errno=%d (driver phai tra -ERESTARTSYS)", n, errno);
	CHECK(sig_cnt == 1, "handler chay %d lan", (int)sig_cnt);
	pthread_join(th, NULL);
	return 0;
}
static int t_signal_write(void) {
	CHECK(cap >= 128, "can capacity >= 128");
	unsigned char *big = malloc(cap), rb[256];
	pattern(big, cap, 2);
	drain(DEV0);
	int w = open(DEV0, O_WRONLY), r = open(DEV0, O_RDONLY), r2 = open(DEV0, O_RDONLY);
	CHECK(w >= 0 && r >= 0 && r2 >= 0, "open");
	CHECK(write(w, big, cap) == (ssize_t)cap, "fill");
	install(0); sig_cnt = 0; arm(200);
	ssize_t n = write(w, big, 10);
	CHECK(n == -1 && errno == EINTR, "n=%zd errno=%d", n, errno);
	CHECK(sig_cnt == 1, "signal cnt=%d", (int)sig_cnt);
	install(SA_RESTART); sig_cnt = 0;
	struct helper h = { .fd = r2, .do_write = 0, .delay_ms = 500 };
	pthread_t th = start_helper(&h);
	arm(200);
	n = write(w, big, 10);
	CHECK(n == 10, "sau khi restart: n=%zd errno=%d (driver phai tra -ERESTARTSYS)", n, errno);
	CHECK(sig_cnt == 1, "handler chay %d lan", (int)sig_cnt);
	pthread_join(th, NULL);
	(void)rb;
	return 0;
}

/* ------------------------------------------------------------ T11, T12 */
static unsigned char *two_pages(void) {	/* trang 1 hop le, trang 2 PROT_NONE */
	unsigned char *p = mmap(NULL, 8192, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (p == MAP_FAILED) return NULL;
	memset(p, 0x5a, 4096);
	mprotect(p + 4096, 4096, PROT_NONE);
	return p;
}
static int t_efault_read(void) {
	char b[300]; unsigned char src[200], *p = two_pages();
	CHECK(p, "mmap");
	drain(DEV0);
	int w = open(DEV0, O_WRONLY), r = open(DEV0, O_RDONLY);
	CHECK(w >= 0 && r >= 0, "open");
	W(w, "hello", 5);
	ssize_t n = read(r, badptr, 5);
	CHECK(n == -1 && errno == EFAULT, "n=%zd errno=%d", n, errno);
	n = read(r, b, 10);
	CHECK(n == 5 && !memcmp(b, "hello", 5), "buffer bi doi sau EFAULT (n=%zd)", n);

	pattern(src, sizeof src, 9);			/* con tro hop le mot nua roi het trang */
	W(w, src, sizeof src);
	n = read(r, p + 4096 - 50, sizeof src);
	CHECK(n == -1 && errno == EFAULT, "page-boundary n=%zd errno=%d", n, errno);
	n = read_all(r, b, sizeof src);
	CHECK(n == (ssize_t)sizeof src && !memcmp(b, src, sizeof src), "du lieu bi mat/doi sau EFAULT (n=%zd)", n);
	return 0;
}
static int t_efault_write(void) {
	char b[16]; unsigned char *p = two_pages();
	unsigned char *big = malloc(cap);
	CHECK(p, "mmap");
	pattern(big, cap, 4);
	drain(DEV0);
	int w = open(DEV0, O_WRONLY), r = open(DEV0, O_RDONLY | O_NONBLOCK);
	CHECK(w >= 0 && r >= 0, "open");
	ssize_t n = write(w, badptr, 10);
	CHECK(n == -1 && errno == EFAULT, "bad ptr n=%zd errno=%d", n, errno);
	n = write(w, p + 4096 - 10, 40);		/* <=64, nua dau hop le */
	CHECK(n == -1 && errno == EFAULT, "page-boundary(40) n=%zd errno=%d", n, errno);
	n = write(w, p + 4096 - 50, 200);		/* >64 */
	CHECK(n == -1 && errno == EFAULT, "page-boundary(200) n=%zd errno=%d", n, errno);
	n = read(r, b, sizeof b);
	CHECK(n == -1 && errno == EAGAIN, "buffer phai khong doi sau EFAULT (n=%zd)", n);
	CHECK(write(w, big, cap) == (ssize_t)cap, "count bi sai sau EFAULT");
	return 0;
}

/* ------------------------------------------------------------ T13, T14 */
static short pollone(int fd, short ev) {
	struct pollfd pf = { fd, ev, 0 };
	poll(&pf, 1, 0);
	return pf.revents;
}
static int t_poll_state(void) {
	CHECK(cap >= 128, "can capacity >= 128");
	unsigned char *big = malloc(cap), rb[512];
	pattern(big, cap, 6);
	drain(DEV0);
	int w = open(DEV0, O_WRONLY), r = open(DEV0, O_RDONLY);
	CHECK(w >= 0 && r >= 0, "open");
	CHECK(!(pollone(r, POLLIN) & POLLIN), "rong ma bao POLLIN");
	CHECK(pollone(w, POLLOUT) & POLLOUT, "rong ma khong bao POLLOUT");
	W(w, "0123456789", 10);
	CHECK(pollone(r, POLLIN) & POLLIN, "co du lieu ma khong bao POLLIN");
	CHECK(pollone(w, POLLOUT) & POLLOUT, "con cho ma khong bao POLLOUT");
	CHECK(write(w, big, cap) == (ssize_t)cap - 10, "fill");
	CHECK(!(pollone(w, POLLOUT) & POLLOUT), "day ma bao POLLOUT");
	CHECK(pollone(r, POLLIN) & POLLIN, "day ma khong bao POLLIN");
	CHECK(read(r, rb, 100) == 100, "read 100");
	CHECK(pollone(w, POLLOUT) & POLLOUT, "da giai phong cho ma khong bao POLLOUT");
	return 0;
}
struct poll_arg { int fd; short ev; int timeout; int ret; short rev; double dt; };
static void *poll_thread(void *p) {
	struct poll_arg *a = p;
	struct pollfd pf = { a->fd, a->ev, 0 };
	double t = now();
	a->ret = poll(&pf, 1, a->timeout); a->rev = pf.revents; a->dt = now() - t;
	return NULL;
}
static int t_poll_wakeup(void) {
	unsigned char *big = malloc(cap), rb[512];
	pattern(big, cap, 8);
	drain(DEV0);
	int w = open(DEV0, O_WRONLY), r = open(DEV0, O_RDONLY);
	CHECK(w >= 0 && r >= 0, "open");
	/* poll POLLIN ngu, bi danh thuc khi co du lieu */
	struct poll_arg a = { .fd = r, .ev = POLLIN, .timeout = 3000 };
	pthread_t th;
	pthread_create(&th, NULL, poll_thread, &a);
	msleep(300);
	W(w, "x", 1);
	pthread_join(th, NULL);
	CHECK(a.ret == 1 && (a.rev & POLLIN), "ret=%d rev=0x%x", a.ret, a.rev);
	CHECK(a.dt >= 0.25 && a.dt < 1.5, "poll dt=%.3f (phai bi danh thuc, khong het timeout)", a.dt);
	CHECK(read(r, rb, 8) == 1, "read");
	/* poll POLLOUT ngu khi day, bi danh thuc khi reader giai phong cho */
	CHECK(write(w, big, cap) == (ssize_t)cap, "fill");
	struct poll_arg b = { .fd = w, .ev = POLLOUT, .timeout = 3000 };
	pthread_create(&th, NULL, poll_thread, &b);
	msleep(300);
	CHECK(read(r, rb, 100) == 100, "read 100");
	pthread_join(th, NULL);
	CHECK(b.ret == 1 && (b.rev & POLLOUT), "ret=%d rev=0x%x", b.ret, b.rev);
	CHECK(b.dt >= 0.25 && b.dt < 1.5, "poll dt=%.3f", b.dt);
	return 0;
}

/* ------------------------------------------------------------ T15 */
static int t_independent(void) {
	unsigned char *big = malloc(cap); char b[16];
	pattern(big, cap, 7);
	drain(DEV0); drain(DEV1);
	int w0 = open(DEV0, O_WRONLY), r0 = open(DEV0, O_RDONLY);
	int w1 = open(DEV1, O_WRONLY | O_NONBLOCK), r1 = open(DEV1, O_RDONLY | O_NONBLOCK);
	CHECK(w0 >= 0 && r0 >= 0 && w1 >= 0 && r1 >= 0, "open: %s", strerror(errno));
	W(w0, "AAAA", 4);
	ssize_t n = read(r1, b, sizeof b);
	CHECK(n == -1 && errno == EAGAIN, "du lieu dev0 hien o dev1 (n=%zd)", n);
	CHECK(write(w0, big, cap) == (ssize_t)cap - 4, "fill dev0");
	CHECK(write(w1, "BBBB", 4) == 4, "dev0 day khong duoc anh huong dev1");
	n = read(r1, b, sizeof b);
	CHECK(n == 4 && !memcmp(b, "BBBB", 4), "dev1 doc sai (n=%zd)", n);
	n = read(r0, b, 4);
	CHECK(n == 4 && !memcmp(b, "AAAA", 4), "dev0 doc sai");
	return 0;
}

/* ------------------------------------------------------------ T16: ghi nguyen khoi (do dai bien doi) */
#define NW 4
#define NR 4
static volatile int stop_flag;
struct wctx { int fd, wid, err; uint64_t n, bytes; };

static void *wB(void *p) {
	struct wctx *c = p;
	uint32_t x = 0x9e3779b9u * (uint32_t)(c->wid + 1);
	unsigned char rec[64];
	while (!stop_flag) {
		x ^= x << 13; x ^= x >> 17; x ^= x << 5;
		int len = 3 + (int)(x % 62);			/* 3..64 */
		rec[0] = (unsigned char)len; rec[1] = (unsigned char)c->wid;
		memset(rec + 2, 0x41 + c->wid, (size_t)len - 2);
		ssize_t k = write(c->fd, rec, (size_t)len);
		if (k != len) { c->err++; break; }
		c->n++; c->bytes += (uint64_t)len;
	}
	return NULL;
}
struct rB { int fd; uint64_t recs[NW], bytes[NW]; uint64_t bad; };
static void *rB_thread(void *p) {
	struct rB *c = p;
	unsigned char buf[256];
	uint32_t x = 12345;
	int pos = 0, len = 0, wid = 0;
	for (;;) {
		x ^= x << 13; x ^= x >> 17; x ^= x << 5;
		size_t ask = 1 + x % 200;			/* doc kich thuoc ngau nhien -> cat ngang record */
		ssize_t k = read(c->fd, buf, ask);
		if (k == 0) break;
		if (k < 0) { if (errno == EINTR) continue; c->bad++; break; }
		for (ssize_t i = 0; i < k; i++) {
			unsigned char ch = buf[i];
			if (pos == 0) {
				len = ch;
				if (len < 3 || len > 64) { c->bad++; continue; }
				pos = 1;
			} else if (pos == 1) {
				wid = ch;
				if (wid >= NW) { c->bad++; pos = 0; continue; }
				pos = 2;
			} else {
				if (ch != 0x41 + wid) { c->bad++; pos = 0; continue; }
				pos++;
			}
			if (pos == len) { c->recs[wid]++; c->bytes[wid] += (uint64_t)len; pos = 0; }
		}
	}
	return NULL;
}
static int t_atomic_mixed(void) {
	const char *e = getenv("STRESS_B_SECS");
	int secs = e ? atoi(e) : 5;
	struct wctx wc[NW]; struct rB rc; pthread_t wt[NW], rt;
	int wfd[NW];
	drain(DEV0);
	memset(wc, 0, sizeof wc); memset(&rc, 0, sizeof rc); stop_flag = 0;
	for (int i = 0; i < NW; i++) { wfd[i] = open(DEV0, O_WRONLY); CHECK(wfd[i] >= 0, "open w"); wc[i].fd = wfd[i]; wc[i].wid = i; }
	rc.fd = open(DEV0, O_RDONLY); CHECK(rc.fd >= 0, "open r");
	pthread_create(&rt, NULL, rB_thread, &rc);
	for (int i = 0; i < NW; i++) pthread_create(&wt[i], NULL, wB, &wc[i]);
	sleep((unsigned)secs);
	stop_flag = 1;
	for (int i = 0; i < NW; i++) pthread_join(wt[i], NULL);
	for (int i = 0; i < NW; i++) close(wfd[i]);
	pthread_join(rt, NULL);
	uint64_t total = 0; int bad = 0;
	for (int i = 0; i < NW; i++) {
		total += wc[i].n;
		if (wc[i].err) { printf("  writer %d loi write\n", i); bad = 1; }
		if (rc.recs[i] != wc[i].n || rc.bytes[i] != wc[i].bytes) {
			printf("  writer %d: ghi %llu rec/%llu B, doc %llu rec/%llu B\n", i,
			       (unsigned long long)wc[i].n, (unsigned long long)wc[i].bytes,
			       (unsigned long long)rc.recs[i], (unsigned long long)rc.bytes[i]);
			bad = 1;
		}
	}
	printf("  records=%llu parse_errors=%llu\n", (unsigned long long)total, (unsigned long long)rc.bad);
	CHECK(!bad && rc.bad == 0, "record bi tron/mat (write <=64 byte khong nguyen khoi)");
	return 0;
}

/* ------------------------------------------------------------ T18: stress 4 ghi + 4 doc */
#define MAXSEQ (1ULL << 25)
struct rec { uint32_t magic, wid; uint64_t seq; uint8_t pad[48]; };	/* 64 byte */
static void rec_fill(struct rec *r, uint32_t wid, uint64_t seq) {
	r->magic = 0x53425031; r->wid = wid; r->seq = seq;
	for (int i = 0; i < 48; i++) r->pad[i] = (uint8_t)(wid * 37 + seq * 131 + (uint64_t)i * 17 + 0xA5);
}
static int rec_ok(const struct rec *r) {
	if (r->magic != 0x53425031) return 0;
	for (int i = 0; i < 48; i++)
		if (r->pad[i] != (uint8_t)(r->wid * 37 + r->seq * 131 + (uint64_t)i * 17 + 0xA5)) return 0;
	return 1;
}
static uint64_t *seen[NW];
static unsigned long dup_cnt, bad_cnt, short_cnt;
struct rA { int fd, err; uint64_t n; };

static void *wA(void *p) {
	struct wctx *c = p; struct rec r; uint64_t seq = 0;
	while (!stop_flag && seq < MAXSEQ) {
		rec_fill(&r, (uint32_t)c->wid, seq);
		ssize_t k = write(c->fd, &r, sizeof r);
		if (k != (ssize_t)sizeof r) { c->err++; break; }
		seq++;
	}
	c->n = seq;
	return NULL;
}
static void *rA_thread(void *p) {
	struct rA *c = p; struct rec r;
	for (;;) {
		ssize_t k = read(c->fd, &r, sizeof r);
		if (k == 0) break;
		if (k < 0) { if (errno == EINTR) continue; c->err++; break; }
		if (k != (ssize_t)sizeof r) { __atomic_add_fetch(&short_cnt, 1, __ATOMIC_RELAXED); continue; }
		if (!rec_ok(&r) || r.wid >= NW || r.seq >= MAXSEQ) { __atomic_add_fetch(&bad_cnt, 1, __ATOMIC_RELAXED); continue; }
		uint64_t bit = 1ULL << (r.seq & 63);
		if (__atomic_fetch_or(&seen[r.wid][r.seq >> 6], bit, __ATOMIC_RELAXED) & bit)
			__atomic_add_fetch(&dup_cnt, 1, __ATOMIC_RELAXED);
		c->n++;
	}
	return NULL;
}
static int t_stress(void) {
	const char *e = getenv("STRESS_SECS");
	int secs = e ? atoi(e) : 60;
	struct wctx wc[NW]; struct rA rc[NR]; pthread_t wt[NW], rt[NR]; int wfd[NW];
	CHECK(cap % 64 == 0, "stress can capacity chia het cho 64 (de read(64) luon du 1 record)");
	drain(DEV0);
	memset(wc, 0, sizeof wc); memset(rc, 0, sizeof rc); stop_flag = 0;
	for (int i = 0; i < NW; i++) {
		seen[i] = calloc(MAXSEQ / 64, sizeof(uint64_t));
		CHECK(seen[i], "calloc");
		wfd[i] = open(DEV0, O_WRONLY); CHECK(wfd[i] >= 0, "open w");
		wc[i].fd = wfd[i]; wc[i].wid = i;
	}
	for (int i = 0; i < NR; i++) { rc[i].fd = open(DEV0, O_RDONLY); CHECK(rc[i].fd >= 0, "open r"); }
	double t0 = now();
	for (int i = 0; i < NR; i++) pthread_create(&rt[i], NULL, rA_thread, &rc[i]);
	for (int i = 0; i < NW; i++) pthread_create(&wt[i], NULL, wA, &wc[i]);
	for (int s = 0; s < secs; s++) sleep(1);
	stop_flag = 1;
	for (int i = 0; i < NW; i++) pthread_join(wt[i], NULL);
	for (int i = 0; i < NW; i++) close(wfd[i]);		/* het writer -> reader doc not roi nhan EOF */
	for (int i = 0; i < NR; i++) pthread_join(rt[i], NULL);
	double dt = now() - t0;

	uint64_t written = 0, got = 0, missing = 0; int werr = 0, rerr = 0;
	for (int w = 0; w < NW; w++) {
		written += wc[w].n; werr += wc[w].err;
		for (uint64_t s = 0; s < wc[w].n; s++)
			if (!((seen[w][s >> 6] >> (s & 63)) & 1)) missing++;
	}
	for (int i = 0; i < NR; i++) { got += rc[i].n; rerr += rc[i].err; }
	printf("  %d writers, %d readers, %.1fs: written=%llu read=%llu (%.0f rec/s)\n", NW, NR, dt,
	       (unsigned long long)written, (unsigned long long)got, written / dt);
	printf("  missing=%llu duplicated=%lu corrupted=%lu short_reads=%lu write_err=%d read_err=%d\n",
	       (unsigned long long)missing, dup_cnt, bad_cnt, short_cnt, werr, rerr);
	CHECK(missing == 0, "byte/record bi MAT");
	CHECK(dup_cnt == 0, "byte/record bi DOC HAI LAN");
	CHECK(bad_cnt == 0 && short_cnt == 0, "du lieu bi TRON/hu");
	CHECK(werr == 0 && rerr == 0, "loi I/O");
	CHECK(written == got, "tong ghi != tong doc");
	return 0;
}

/* ------------------------------------------------------------ main */
static const struct { const char *name; int (*fn)(void); } tests[] = {
	{ "lseek_espipe", t_lseek_espipe }, { "read_order", t_read_order },
	{ "read_blocks", t_read_blocks },   { "read_eof", t_read_eof },
	{ "write_partial", t_write_partial }, { "write_blocks", t_write_blocks },
	{ "nb_read", t_nb_read },           { "nb_write", t_nb_write },
	{ "signal_read", t_signal_read },   { "signal_write", t_signal_write },
	{ "efault_read", t_efault_read },   { "efault_write", t_efault_write },
	{ "poll_state", t_poll_state },     { "poll_wakeup", t_poll_wakeup },
	{ "independent", t_independent },   { "atomic_mixed", t_atomic_mixed },
	{ "stress", t_stress },
};

int main(int argc, char **argv) {
	const char *c = getenv("SBPIPE_CAP");
	if (c) cap = (unsigned)atoi(c);
	if (argc < 2) { fprintf(stderr, "usage: %s <test>\n", argv[0]); return 2; }
	for (size_t i = 0; i < sizeof tests / sizeof tests[0]; i++) {
		if (strcmp(argv[1], tests[i].name)) continue;
		int rc = tests[i].fn();
		printf("%s %s\n", rc ? "FAIL" : "PASS", tests[i].name);
		return rc;
	}
	fprintf(stderr, "unknown test %s\n", argv[1]);
	return 2;
}
