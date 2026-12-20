// read-only mmio dump through /dev/mem, freestanding aarch64, no libc.
//   peek <phys_addr> [count_words]   prints 32-bit words, count default 1, max 256
// build: clang --target=aarch64-linux-gnu -ffreestanding -fno-builtin -nostdlib -static -O2 -fuse-ld=lld

#define SYS_OPENAT 56
#define SYS_WRITE 64
#define SYS_EXIT 93
#define SYS_MMAP 222
#define AT_FDCWD -100
#define O_RDONLY 0
#define O_SYNC 0x101000
#define PROT_READ 1
#define MAP_SHARED 1

static long sc(long n, long a, long b, long c, long d, long e, long f)
{
	register long x8 __asm__("x8") = n;
	register long x0 __asm__("x0") = a;
	register long x1 __asm__("x1") = b;
	register long x2 __asm__("x2") = c;
	register long x3 __asm__("x3") = d;
	register long x4 __asm__("x4") = e;
	register long x5 __asm__("x5") = f;
	__asm__ volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5) : "memory");
	return x0;
}

static void out(const char *s, long n) { sc(SYS_WRITE, 1, (long)s, n, 0, 0, 0); }

static void die(const char *s)
{
	long n = 0;
	while (s[n])
		n++;
	sc(SYS_WRITE, 2, (long)s, n, 0, 0, 0);
	sc(SYS_EXIT, 1, 0, 0, 0, 0, 0);
	__builtin_unreachable();
}

static unsigned long num(const char *s)
{
	unsigned long v = 0;
	int base = 10;
	if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
		base = 16, s += 2;
	if (!*s)
		die("bad number\n");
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

static void hex(char *p, unsigned long v, int digits)
{
	static const char h[] = "0123456789abcdef";
	for (int i = digits - 1; i >= 0; i--, v >>= 4)
		p[i] = h[v & 15];
}

__attribute__((used)) void start(long *sp)
{
	long argc = sp[0];
	char **argv = (char **)(sp + 1);
	if (argc != 2 && argc != 3)
		die("usage: peek <phys_addr> [count_words]\n");
	unsigned long addr = num(argv[1]) & ~3UL;
	unsigned long n = argc == 3 ? num(argv[2]) : 1;
	if (n < 1 || n > 256)
		die("count must be 1-256\n");
	long fd = sc(SYS_OPENAT, AT_FDCWD, (long)"/dev/mem", O_RDONLY | O_SYNC, 0, 0, 0);
	if (fd < 0)
		die("cannot open /dev/mem\n");
	unsigned long base = addr & ~0xfffUL, off = addr - base;
	unsigned long len = (off + n * 4 + 0xfff) & ~0xfffUL;
	long m = sc(SYS_MMAP, 0, len, PROT_READ, MAP_SHARED, fd, base);
	if (m < 0 && m > -4096)
		die("mmap failed\n");
	volatile unsigned int *p = (volatile unsigned int *)(m + off);
	for (unsigned long i = 0; i < n; i++) {
		char line[20];
		hex(line, addr + i * 4, 8);
		line[8] = ':';
		line[9] = ' ';
		hex(line + 10, p[i], 8);
		line[18] = '\n';
		out(line, 19);
	}
	sc(SYS_EXIT, 0, 0, 0, 0, 0, 0);
}

__asm__(".global _start\n_start:\n\tmov x0, sp\n\tbl start\n");
