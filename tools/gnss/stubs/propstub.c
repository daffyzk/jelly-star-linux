// SPDX-License-Identifier: MIT
/*
 * android system properties for a daemon running in a chroot without android's init.
 * loaded with LD_PRELOAD, it answers the bionic property calls from /etc/props
 * (key=value lines) and keeps values the daemon sets in memory.
 * built without headers: bionic's libc provides the few functions used here.
 */
typedef unsigned long size_t;

int open(const char *path, int flags, ...);
long read(int fd, void *buf, size_t n);
int close(int fd);

#define PROP_NAME_MAX	96
#define PROP_VALUE_MAX	92
#define MAX_PROPS	128

struct prop {
	char name[PROP_NAME_MAX];
	char value[PROP_VALUE_MAX];
};

static struct prop props[MAX_PROPS];
static int nprops = -1;

static int str_eq(const char *a, const char *b)
{
	while (*a && *a == *b) {
		a++;
		b++;
	}
	return *a == *b;
}

static int str_copy(char *dst, const char *src, int max)
{
	int i;

	for (i = 0; i < max - 1 && src[i]; i++)
		dst[i] = src[i];
	dst[i] = 0;
	return i;
}

static void load(void)
{
	static char buf[8192];
	long n;
	int fd, i = 0, k, v;

	nprops = 0;
	fd = open("/etc/props", 0);
	if (fd < 0)
		return;
	n = read(fd, buf, sizeof(buf) - 1);
	close(fd);
	if (n <= 0)
		return;
	buf[n] = 0;
	while (buf[i] && nprops < MAX_PROPS) {
		/* one line: name=value, '#' starts a comment line */
		if (buf[i] == '#' || buf[i] == '\n') {
			while (buf[i] && buf[i] != '\n')
				i++;
			if (buf[i])
				i++;
			continue;
		}
		k = 0;
		while (buf[i] && buf[i] != '=' && buf[i] != '\n' && k < PROP_NAME_MAX - 1)
			props[nprops].name[k++] = buf[i++];
		props[nprops].name[k] = 0;
		if (buf[i] == '=')
			i++;
		v = 0;
		while (buf[i] && buf[i] != '\n' && v < PROP_VALUE_MAX - 1)
			props[nprops].value[v++] = buf[i++];
		props[nprops].value[v] = 0;
		if (buf[i])
			i++;
		if (k)
			nprops++;
	}
}

static struct prop *lookup(const char *name)
{
	int i;

	if (nprops < 0)
		load();
	for (i = 0; i < nprops; i++)
		if (str_eq(props[i].name, name))
			return &props[i];
	return 0;
}

int __system_property_get(const char *name, char *value)
{
	struct prop *p = lookup(name);

	if (!p) {
		value[0] = 0;
		return 0;
	}
	return str_copy(value, p->value, PROP_VALUE_MAX);
}

const void *__system_property_find(const char *name)
{
	return lookup(name);
}

int __system_property_read(const void *pi, char *name, char *value)
{
	const struct prop *p = pi;

	if (name)
		str_copy(name, p->name, PROP_NAME_MAX);
	return str_copy(value, p->value, PROP_VALUE_MAX);
}

void __system_property_read_callback(const void *pi,
	void (*cb)(void *cookie, const char *name, const char *value, unsigned serial),
	void *cookie)
{
	const struct prop *p = pi;

	cb(cookie, p->name, p->value, 0);
}

unsigned __system_property_serial(const void *pi)
{
	(void)pi;
	return 0;
}

int __system_property_set(const char *name, const char *value)
{
	struct prop *p = lookup(name);

	if (!p) {
		if (nprops >= MAX_PROPS)
			return -1;
		p = &props[nprops++];
		str_copy(p->name, name, PROP_NAME_MAX);
	}
	str_copy(p->value, value, PROP_VALUE_MAX);
	return 0;
}

int __system_property_foreach(void (*fn)(const void *pi, void *cookie), void *cookie)
{
	int i;

	if (nprops < 0)
		load();
	for (i = 0; i < nprops; i++)
		fn(&props[i], cookie);
	return 0;
}
