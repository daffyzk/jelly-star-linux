// SPDX-License-Identifier: MIT
/*
 * jelly-gnss: run the phone's stock gps hal module (gps.default.so) without android and serve
 * its nmea sentences on a unix socket, for geoclue (nmea-socket) or gpsd.
 *
 * runs in the gnss android root next to the stock mnld daemon, which the hal module talks to.
 * the module uses android's legacy gps hal interface (hardware/gps.h, aosp, apache 2.0); the
 * mediatek build extends the callback table to 14 entries. built without headers: bionic's
 * libc and libdl provide the functions declared below.
 *
 * navigation runs only while a reader is connected to the socket (geoclue connects when an
 * app asks for a precise location), so the receiver stays off otherwise.
 *
 *   jelly-gnss <socket path> [-v]     -v: navigate from the start, print nmea to stdout
 */
typedef unsigned long size_t;
typedef long ssize_t;
typedef long pthread_t;
typedef long long int64_t;
typedef unsigned short uint16_t;
typedef unsigned int uint32_t;

struct timespec { long tv_sec; long tv_nsec; };
struct sockaddr_un { unsigned short sun_family; char sun_path[108]; };
struct pollfd { int fd; short events; short revents; };

void *dlopen(const char *path, int flags);
void *dlsym(void *h, const char *name);
char *dlerror(void);
int pthread_create(pthread_t *t, const void *attr, void *(*fn)(void *), void *arg);
ssize_t write(int fd, const void *buf, size_t n);
int close(int fd);
int unlink(const char *path);
int chmod(const char *path, unsigned mode);
int socket(int domain, int type, int proto);
int bind(int fd, const void *addr, unsigned len);
int listen(int fd, int backlog);
int accept(int fd, void *addr, void *len);
ssize_t send(int fd, const void *buf, size_t n, int flags);
ssize_t recv(int fd, void *buf, size_t n, int flags);
int poll(struct pollfd *fds, unsigned long n, int timeout_ms);
int clock_gettime(int clk, struct timespec *ts);
unsigned sleep(unsigned s);
int snprintf(char *buf, size_t n, const char *fmt, ...);
void *malloc(size_t n);

#define RTLD_NOW		2
#define AF_UNIX			1
#define SOCK_STREAM		1
#define MSG_DONTWAIT		0x40
#define MSG_NOSIGNAL		0x4000
#define CLOCK_REALTIME		0
#define CLOCK_BOOTTIME		7
#define HAL_PATH		"/vendor/lib64/hw/gps.default.so"
#define MAX_CLIENTS		8
#define POLLIN			1
#define STOP_DELAY_S		10	/* keep navigating this long after the last reader */

/* hardware/hardware.h, lp64 */
struct hw_module_t;
struct hw_device_t {
	uint32_t tag;
	uint32_t version;
	struct hw_module_t *module;
	unsigned long reserved[12];
	int (*close)(struct hw_device_t *dev);
};
struct hw_module_methods_t {
	int (*open)(const struct hw_module_t *m, const char *id, struct hw_device_t **dev);
};
struct hw_module_t {
	uint32_t tag;
	uint16_t module_api_version;
	uint16_t hal_api_version;
	const char *id;
	const char *name;
	const char *author;
	struct hw_module_methods_t *methods;
	void *dso;
	unsigned long reserved[25];
};

/* hardware/gps.h */
struct gps_interface {
	size_t size;
	int (*init)(void *callbacks);
	int (*start)(void);
	int (*stop)(void);
	void (*cleanup)(void);
	int (*inject_time)(int64_t utc_ms, int64_t ref_ms, int uncertainty);
	int (*inject_location)(double lat, double lon, float acc);
	void (*delete_aiding_data)(uint16_t flags);
	int (*set_position_mode)(uint32_t mode, uint32_t recurrence, uint32_t min_interval,
				 uint32_t preferred_accuracy, uint32_t preferred_time);
	const void *(*get_extension)(const char *name);
};
struct gps_device_t {
	struct hw_device_t common;
	const struct gps_interface *(*get_gps_interface)(struct gps_device_t *dev);
};

/* mediatek's gps location: aosp layout widened to 104 bytes */
struct gps_location {
	size_t size;
	uint16_t flags;
	double latitude;
	double longitude;
	double altitude;
};

/* the callback table: aosp's 12 entries plus two mediatek ones, 112 bytes */
struct gps_callbacks {
	size_t size;
	void (*location_cb)(struct gps_location *loc);
	void (*status_cb)(void *status);
	void (*sv_status_cb)(void *sv);
	void (*nmea_cb)(int64_t ts, const char *nmea, int len);
	void (*set_capabilities_cb)(uint32_t caps);
	void (*acquire_wakelock_cb)(void);
	void (*release_wakelock_cb)(void);
	pthread_t (*create_thread_cb)(const char *name, void (*start)(void *), void *arg);
	void (*request_utc_time_cb)(void);
	void (*set_system_info_cb)(void *info);
	void (*gnss_sv_status_cb)(void *sv);
	void (*gnss_name_cb)(const char *name, int len);	/* mediatek */
	void (*extra_cb)(void);				/* mediatek, unknown use */
};

static const struct gps_interface *gps;
static int clients[MAX_CLIENTS];
static int verbose;

static int slen(const char *s)
{
	int n = 0;

	while (s[n])
		n++;
	return n;
}

static void say(const char *s)
{
	write(2, s, slen(s));
}

static int64_t now_ms(int clk)
{
	struct timespec ts;

	clock_gettime(clk, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void on_location(struct gps_location *l)
{
	char b[128];

	if (!verbose)
		return;
	snprintf(b, sizeof(b), "fix: %.6f %.6f alt %.1f flags 0x%x\n",
		 l->latitude, l->longitude, l->altitude, l->flags);
	say(b);
}

static void on_nmea(int64_t ts, const char *nmea, int len)
{
	int i;

	(void)ts;
	/* standard sentences only ($GP, $GN, $GL, ...): $PMTK ones are mediatek debug output */
	if (len < 3 || nmea[0] != '$' || nmea[1] != 'G')
		return;
	if (verbose)
		write(1, nmea, len);
	for (i = 0; i < MAX_CLIENTS; i++)
		if (clients[i] > 0 && send(clients[i], nmea, len, MSG_DONTWAIT | MSG_NOSIGNAL) < 0)
			clients[i] = -clients[i];	/* closed by the main loop */
}

static void on_status(void *s) { (void)s; }
/*
 * satellite status, for the log only: aosp GnssSvStatus is { size_t size; int num_svs;
 * GnssSvInfo list[] } and each GnssSvInfo starts with its own size_t size, then int16 svid,
 * uint8 constellation and float c_n0_dbhz at +12
 */
static void on_gnss_sv(void *p)
{
	static int64_t last;
	static int last_n = -1;
	const char *s = p;
	int n = *(const int *)(s + 8), i, best = 0;
	size_t step = n > 0 ? *(const size_t *)(s + 16) : 0;
	char b[96];

	/* log when the count changes, else once a minute */
	if (n == last_n && now_ms(1) - last < 60000)
		return;
	last = now_ms(1);
	last_n = n;
	for (i = 0; i < n && i < 64 && step >= 16 && step <= 64; i++) {
		float c = *(const float *)(s + 16 + i * step + 12);
		if (c > best)
			best = (int)c;
	}
	snprintf(b, sizeof(b), "satellites: %d in view, best %d dB-Hz\n", n, best);
	say(b);
}
static void on_sv(void *s) { (void)s; }
static void on_caps(uint32_t c) { (void)c; }
static void on_nothing(void) { }
static void on_info(void *i) { (void)i; }
static void on_name(const char *n, int len) { (void)n; (void)len; }

static void on_utc_request(void)
{
	/* the system clock is set from the network: hand it over to speed up the first fix */
	gps->inject_time(now_ms(CLOCK_REALTIME), now_ms(CLOCK_BOOTTIME), 1000);
}

struct thread_start {
	void (*fn)(void *);
	void *arg;
};

static void *thread_tramp(void *p)
{
	struct thread_start *t = p;

	t->fn(t->arg);
	return 0;
}

static pthread_t on_create_thread(const char *name, void (*fn)(void *), void *arg)
{
	struct thread_start *t = malloc(sizeof(*t));
	pthread_t th = 0;

	(void)name;
	t->fn = fn;
	t->arg = arg;
	pthread_create(&th, 0, thread_tramp, t);
	return th;
}

static struct gps_callbacks cbs = {
	.size = sizeof(struct gps_callbacks),
	.location_cb = on_location,
	.status_cb = on_status,
	.sv_status_cb = on_sv,
	.nmea_cb = on_nmea,
	.set_capabilities_cb = on_caps,
	.acquire_wakelock_cb = on_nothing,
	.release_wakelock_cb = on_nothing,
	.create_thread_cb = on_create_thread,
	.request_utc_time_cb = on_utc_request,
	.set_system_info_cb = on_info,
	.gnss_sv_status_cb = on_gnss_sv,
	.gnss_name_cb = on_name,
	.extra_cb = on_nothing,
};

static int running;
static int64_t idle_since;

static void set_running(int on)
{
	if (on) {
		gps->inject_time(now_ms(CLOCK_REALTIME), now_ms(CLOCK_BOOTTIME), 1000);
		if (gps->start()) {
			say("gps hal: start failed\n");
			return;
		}
		say("navigation started\n");
	} else {
		gps->stop();
		say("navigation stopped\n");
	}
	running = on;
	idle_since = 0;
}

int main(int argc, char **argv)
{
	struct sockaddr_un sa = { .sun_family = AF_UNIX };
	struct hw_module_t *mod;
	struct gps_device_t *dev;
	void *h;
	int fd, c, i;

	if (argc < 2) {
		say("usage: jelly-gnss <socket path> [-v]\n");
		return 2;
	}
	verbose = argc > 2;
	h = dlopen(HAL_PATH, RTLD_NOW);
	if (!h) {
		say(dlerror());
		say("\n");
		return 1;
	}
	mod = dlsym(h, "HMI");
	if (!mod || mod->methods->open(mod, "gps", (struct hw_device_t **)&dev) || !dev) {
		say("gps hal: no module or device\n");
		return 1;
	}
	gps = dev->get_gps_interface(dev);
	if (!gps || gps->init(&cbs)) {
		say("gps hal: init failed\n");
		return 1;
	}
	gps->set_position_mode(0, 0, 1000, 0, 0);	/* standalone, periodic, 1 s */

	for (i = 0; argv[1][i] && i < (int)sizeof(sa.sun_path) - 1; i++)
		sa.sun_path[i] = argv[1][i];
	unlink(sa.sun_path);
	fd = socket(AF_UNIX, SOCK_STREAM, 0);
	if (fd < 0 || bind(fd, &sa, sizeof(sa)) || listen(fd, 4)) {
		say("nmea socket: cannot listen\n");
		return 1;
	}
	chmod(sa.sun_path, 0666);
	if (verbose)
		set_running(1);

	for (;;) {
		struct pollfd p[MAX_CLIENTS + 1];
		int n = 1, readers = 0;
		char buf[64];

		p[0].fd = fd;
		p[0].events = POLLIN;
		for (i = 0; i < MAX_CLIENTS; i++) {
			if (clients[i] < 0) {
				close(-clients[i]);
				clients[i] = 0;
			}
			if (clients[i] > 0) {
				p[n].fd = clients[i];
				p[n++].events = POLLIN;
				readers++;
			}
		}
		/* start with the first reader, stop a while after the last one left */
		if (readers)
			idle_since = 0;
		else if (running && !verbose && !idle_since)
			idle_since = now_ms(CLOCK_BOOTTIME);
		if (readers && !running)
			set_running(1);
		if (!readers && running && idle_since &&
		    now_ms(CLOCK_BOOTTIME) - idle_since > STOP_DELAY_S * 1000)
			set_running(0);

		if (poll(p, n, 2000) <= 0)
			continue;
		if (p[0].revents) {
			c = accept(fd, 0, 0);
			for (i = 0; c >= 0 && i < MAX_CLIENTS && clients[i]; i++)
				;
			if (c >= 0 && i == MAX_CLIENTS)
				close(c);
			else if (c >= 0)
				clients[i] = c;
		}
		/* readers never send: readable means closed (or junk to drop) */
		for (i = 1; i < n; i++)
			if (p[i].revents && recv(p[i].fd, buf, sizeof(buf), MSG_DONTWAIT) <= 0) {
				int k;

				for (k = 0; k < MAX_CLIENTS; k++)
					if (clients[k] == p[i].fd)
						clients[k] = -p[i].fd;
			}
	}
}

/*
 * program entry without the ndk's crtbegin: hand the initial stack to bionic's __libc_init,
 * which sets up libc and calls main.
 */
struct structors {
	void (**preinit_array)(void);
	void (**init_array)(void);
	void (**fini_array)(void);
	size_t counts[3];
};
const struct structors structors __attribute__((used));
void __libc_init(void *raw_args, void (*onexit)(void), int (*m)(int, char **, char **),
		 const struct structors *s);

__asm__(".text\n"
	".global _start\n"
	".type _start, %function\n"
	"_start:\n"
	"	mov x0, sp\n"
	"	mov x1, xzr\n"
	"	adrp x2, main\n"
	"	add x2, x2, :lo12:main\n"
	"	adrp x3, structors\n"
	"	add x3, x3, :lo12:structors\n"
	"	b __libc_init\n");
