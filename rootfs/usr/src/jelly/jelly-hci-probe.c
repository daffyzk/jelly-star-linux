// SPDX-License-Identifier: GPL-2.0
/* send hci commands to /dev/stpbt (mediatek connsys bt) and dump what comes back */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void dump(const char *tag, const unsigned char *b, ssize_t n)
{
	printf("%s %zd:", tag, n);
	for (ssize_t i = 0; i < n; i++)
		printf(" %02x", b[i]);
	printf("\n");
	fflush(stdout);
}

static int xfer(int fd, const unsigned char *cmd, size_t len, int ms)
{
	unsigned char buf[512];
	struct pollfd p = { .fd = fd, .events = POLLIN };
	ssize_t n;

	dump("tx", cmd, len);
	n = write(fd, cmd, len);
	if (n != (ssize_t)len) {
		printf("write: %zd (%s)\n", n, strerror(errno));
		return -1;
	}
	while (poll(&p, 1, ms) > 0) {
		n = read(fd, buf, sizeof(buf));
		if (n <= 0) {
			printf("read: %zd (%s)\n", n, strerror(errno));
			return -1;
		}
		dump("rx", buf, n);
		ms = 300;
	}
	return 0;
}

int main(int argc, char **argv)
{
	static const unsigned char reset[] = { 0x01, 0x03, 0x0c, 0x00 };
	static const unsigned char version[] = { 0x01, 0x01, 0x10, 0x00 };
	static const unsigned char bdaddr[] = { 0x01, 0x09, 0x10, 0x00 };
	const char *dev = argc > 1 ? argv[1] : "/dev/stpbt";
	int fd = open(dev, O_RDWR | O_NOCTTY);

	if (fd < 0) {
		printf("open %s: %s\n", dev, strerror(errno));
		return 1;
	}
	printf("opened %s\n", dev);
	xfer(fd, reset, sizeof(reset), 3000);
	xfer(fd, version, sizeof(version), 2000);
	xfer(fd, bdaddr, sizeof(bdaddr), 2000);
	close(fd);
	return 0;
}
