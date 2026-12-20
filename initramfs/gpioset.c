// drive one gpio line as an output, freestanding aarch64, no libc.
//   gpioset <chip> <line> <0|1> [hold_ms]
// uses the gpio character device (v1 GPIOHANDLE_REQUEST). the line keeps its level
// after exit on mediatek (gpiolib does not reset direction on release).
// build: clang --target=aarch64-linux-gnu -ffreestanding -fno-builtin -nostdlib -static -O2 -fuse-ld=lld

#define SYS_OPENAT 56
#define SYS_CLOSE 57
#define SYS_IOCTL 29
#define SYS_WRITE 64
#define SYS_EXIT 93
#define SYS_NANOSLEEP 101
#define AT_FDCWD -100
#define O_RDWR 2
#define GPIOHANDLE_REQUEST_OUTPUT (1 << 1)

struct gpiohandle_request {
	unsigned int lineoffsets[64];
	unsigned int flags;
	unsigned char default_values[64];
	char consumer_label[32];
	unsigned int lines;
	int fd;
};

// _IOWR(0xb4, 0x03, struct gpiohandle_request)
#define GPIO_GET_LINEHANDLE_IOCTL (0xc0000000UL | (sizeof(struct gpiohandle_request) << 16) | (0xb4 << 8) | 0x03)

static long sc(long n, long a, long b, long c, long d)
{
	register long x8 __asm__("x8") = n;
	register long x0 __asm__("x0") = a;
	register long x1 __asm__("x1") = b;
	register long x2 __asm__("x2") = c;
	register long x3 __asm__("x3") = d;
	__asm__ volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2), "r"(x3) : "memory");
	return x0;
}

static void die(const char *s)
{
	long n = 0;
	while (s[n])
		n++;
	sc(SYS_WRITE, 2, (long)s, n, 0);
	sc(SYS_EXIT, 1, 0, 0, 0);
	__builtin_unreachable();
}

static long num(const char *s)
{
	long v = 0;
	if (!*s)
		die("bad number\n");
	for (; *s; s++) {
		if (*s < '0' || *s > '9')
			die("bad number\n");
		v = v * 10 + (*s - '0');
	}
	return v;
}

__attribute__((used)) void start(long *sp)
{
	long argc = sp[0];
	char **argv = (char **)(sp + 1);
	if (argc != 4 && argc != 5)
		die("usage: gpioset <chip> <line> <0|1> [hold_ms]\n");
	long chip = num(argv[1]), line = num(argv[2]), val = num(argv[3]);
	char path[] = "/dev/gpiochip\0\0";
	if (chip > 9)
		die("chip must be 0-9\n");
	path[13] = '0' + chip;
	long fd = sc(SYS_OPENAT, AT_FDCWD, (long)path, O_RDWR, 0);
	if (fd < 0)
		die("cannot open gpiochip\n");
	static struct gpiohandle_request req;
	req.lineoffsets[0] = line;
	req.flags = GPIOHANDLE_REQUEST_OUTPUT;
	req.default_values[0] = val ? 1 : 0;
	const char *label = "gpioset";
	for (int i = 0; label[i]; i++)
		req.consumer_label[i] = label[i];
	req.lines = 1;
	if (sc(SYS_IOCTL, fd, GPIO_GET_LINEHANDLE_IOCTL, (long)&req, 0) < 0)
		die("line request failed (in use or bad offset)\n");
	if (argc == 5) {
		long ms = num(argv[4]);
		long ts[2] = { ms / 1000, (ms % 1000) * 1000000 };
		sc(SYS_NANOSLEEP, (long)ts, 0, 0, 0);
	}
	sc(SYS_CLOSE, req.fd, 0, 0, 0);
	sc(SYS_CLOSE, fd, 0, 0, 0);
	sc(SYS_EXIT, 0, 0, 0, 0);
}

__asm__(".global _start\n_start:\n\tmov x0, sp\n\tbl start\n");
