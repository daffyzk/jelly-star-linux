// read-only i2c probe for bring-up, freestanding aarch64, no libc.
//   i2cprobe scan <bus>                    one-byte read at 0x08-0x77, like `i2cdetect -r`
//   i2cprobe dump <bus> <addr> <reg> <n>   write register index, then read n bytes (repeated start)
//   i2cprobe dump16 <bus> <addr> <reg> <n> same with a 16-bit big-endian register index (goodix style)
//   i2cprobe set <bus> <addr> <reg> <val>  write one byte to one register (the only write path)
// numbers accept decimal or 0x hex. scan and dump never write register contents.
// build: clang --target=aarch64-linux-gnu -ffreestanding -nostdlib -static -O2 -fuse-ld=lld

#define SYS_OPENAT 56
#define SYS_CLOSE 57
#define SYS_IOCTL 29
#define SYS_WRITE 64
#define SYS_EXIT 93
#define AT_FDCWD -100
#define O_RDWR 2
#define I2C_RDWR 0x0707
#define I2C_M_RD 0x0001

struct i2c_msg {
	unsigned short addr;
	unsigned short flags;
	unsigned short len;
	unsigned char *buf;
};

struct i2c_rdwr_ioctl_data {
	struct i2c_msg *msgs;
	unsigned int nmsgs;
};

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

static char obuf[8192];
static int olen;

static void flush(void)
{
	sc(SYS_WRITE, 1, (long)obuf, olen, 0);
	olen = 0;
}

static void puts_(const char *s)
{
	while (*s) {
		if (olen == sizeof(obuf))
			flush();
		obuf[olen++] = *s++;
	}
}

static void hex2(unsigned v)
{
	static const char h[] = "0123456789abcdef";
	char s[3] = { h[(v >> 4) & 15], h[v & 15], 0 };
	puts_(s);
}

static void die(const char *s)
{
	puts_(s);
	flush();
	sc(SYS_EXIT, 1, 0, 0, 0);
	__builtin_unreachable();
}

static int streq(const char *a, const char *b)
{
	while (*a && *a == *b)
		a++, b++;
	return *a == *b;
}

static long num(const char *s)
{
	long v = 0;
	int base = 10;
	if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
		base = 16, s += 2;
	for (; *s; s++) {
		int d;
		if (*s >= '0' && *s <= '9')
			d = *s - '0';
		else if (base == 16 && *s >= 'a' && *s <= 'f')
			d = *s - 'a' + 10;
		else if (base == 16 && *s >= 'A' && *s <= 'F')
			d = *s - 'A' + 10;
		else
			die("bad number\n");
		v = v * base + d;
	}
	return v;
}

static int open_bus(long bus)
{
	char path[] = "/dev/i2c-\0\0\0";
	if (bus >= 10) {
		path[9] = '0' + bus / 10;
		path[10] = '0' + bus % 10;
	} else {
		path[9] = '0' + bus;
	}
	long fd = sc(SYS_OPENAT, AT_FDCWD, (long)path, O_RDWR, 0);
	if (fd < 0)
		die("cannot open i2c bus\n");
	return fd;
}

static long xfer(int fd, struct i2c_msg *m, unsigned n)
{
	struct i2c_rdwr_ioctl_data d = { m, n };
	return sc(SYS_IOCTL, fd, I2C_RDWR, (long)&d, 0);
}

static void scan(long bus)
{
	int fd = open_bus(bus);
	puts_("     0  1  2  3  4  5  6  7  8  9  a  b  c  d  e  f\n");
	for (int row = 0; row < 0x80; row += 16) {
		hex2(row);
		puts_(":");
		for (int a = row; a < row + 16; a++) {
			if (a < 0x08 || a > 0x77) {
				puts_("   ");
				continue;
			}
			unsigned char b;
			struct i2c_msg m = { a, I2C_M_RD, 1, &b };
			if (xfer(fd, &m, 1) >= 0) {
				puts_(" ");
				hex2(a);
			} else {
				puts_(" --");
			}
		}
		puts_("\n");
	}
	sc(SYS_CLOSE, fd, 0, 0, 0);
}

static void dump(long bus, long addr, long reg, long n, int wide)
{
	static unsigned char buf[256];
	if (n < 1 || n > 256)
		die("count must be 1-256\n");
	int fd = open_bus(bus);
	unsigned char r[2] = { wide ? reg >> 8 : reg, reg };
	struct i2c_msg m[2] = {
		{ addr, 0, wide ? 2 : 1, r },
		{ addr, I2C_M_RD, n, buf },
	};
	if (xfer(fd, m, 2) < 0)
		die("transfer failed\n");
	for (long i = 0; i < n; i++) {
		if (i % 16 == 0) {
			if (wide)
				hex2((reg + i) >> 8);
			hex2(reg + i);
			puts_(":");
		}
		puts_(" ");
		hex2(buf[i]);
		if (i % 16 == 15 || i == n - 1)
			puts_("\n");
	}
	sc(SYS_CLOSE, fd, 0, 0, 0);
}

static void set(long bus, long addr, long reg, long val)
{
	if (reg < 0 || reg > 0xff || val < 0 || val > 0xff)
		die("reg and val must be 0-0xff\n");
	int fd = open_bus(bus);
	unsigned char b[2] = { reg, val };
	struct i2c_msg m = { addr, 0, 2, b };
	if (xfer(fd, &m, 1) < 0)
		die("transfer failed\n");
	sc(SYS_CLOSE, fd, 0, 0, 0);
}

__attribute__((used)) void start(long *sp)
{
	long argc = sp[0];
	char **argv = (char **)(sp + 1);
	if (argc == 3 && streq(argv[1], "scan"))
		scan(num(argv[2]));
	else if (argc == 6 && streq(argv[1], "dump"))
		dump(num(argv[2]), num(argv[3]), num(argv[4]), num(argv[5]), 0);
	else if (argc == 6 && streq(argv[1], "dump16"))
		dump(num(argv[2]), num(argv[3]), num(argv[4]), num(argv[5]), 1);
	else if (argc == 6 && streq(argv[1], "set"))
		set(num(argv[2]), num(argv[3]), num(argv[4]), num(argv[5]));
	else
		die("usage: i2cprobe scan <bus> | dump|dump16 <bus> <addr> <reg> <n> | set <bus> <addr> <reg> <val>\n");
	flush();
	sc(SYS_EXIT, 0, 0, 0, 0);
}

__asm__(".global _start\n_start:\n\tmov x0, sp\n\tbl start\n");
