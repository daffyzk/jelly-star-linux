// reboot into lk fastboot: reboot(LINUX_REBOOT_CMD_RESTART2, "bootloader").
// the kernel's syscon-reboot-mode (toprgu offset 0x24, mode-bootloader 3) turns
// the argument into the flag lk reads, same as `adb reboot bootloader` on android.
// freestanding aarch64, no libc: build with clang --target=aarch64-linux-gnu.

#define SYS_SYNC 81
#define SYS_REBOOT 142
#define SYS_WRITE 64
#define SYS_EXIT 93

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

void _start(void)
{
	static const char msg[] = "rebooting to bootloader (lk fastboot)\n";
	const char *mode = "bootloader";

	sc(SYS_WRITE, 1, (long)msg, sizeof(msg) - 1, 0);
	sc(SYS_SYNC, 0, 0, 0, 0);
	// magic1, magic2, LINUX_REBOOT_CMD_RESTART2, arg
	sc(SYS_REBOOT, 0xfee1dead, 0x28121969, 0xa1b2c3d4, (long)mode);
	sc(SYS_EXIT, 1, 0, 0, 0);
}
