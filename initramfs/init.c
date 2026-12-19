/* N90AP bring-up init: configure every network interface, then serve a root
 * shell over TCP so the phone can be driven from the host without DFU cycles.
 * Freestanding, raw ARM EABI syscalls, no libc.
 *
 * Two ports are opened on purpose: 2323 runs the shell, 2324 only listens and
 * is never accepted, so the host can tell "init ran" (2324 accepts) from
 * "the shell could not be spawned" (2323 refuses). */

#define SYS_exit 1
#define SYS_fork 2
#define SYS_read 3
#define SYS_write 4
#define SYS_open 5
#define SYS_close 6
#define SYS_execve 11
#define SYS_mount 21
#define SYS_ioctl 54
#define SYS_dup2 63
#define SYS_setsid 66
#define SYS_wait4 114
#define SYS_rt_sigaction 174
#define SYS_getdents64 217
#define SYS_socket 281
#define SYS_bind 282
#define SYS_listen 284
#define SYS_accept 285

#define AF_INET 2
#define SOCK_STREAM 1
#define SIOCSIFADDR 0x8916
#define SIOCSIFNETMASK 0x891C
#define SIOCGIFFLAGS 0x8913
#define SIOCSIFFLAGS 0x8914
#define SIOCSIFHWADDR 0x8924
#define IFF_UP 0x1
#define IFF_RUNNING 0x40

#define PHONE_IP 0x0200000A    /* 10.0.0.2, network byte order */
#define SHELL_PORT 2323
#define MARKER_PORT 2324

void *memset(void *target, int value, unsigned long length)
{
	unsigned char *at = target;
	while (length--)
		*at++ = (unsigned char)value;
	return target;
}

struct ifreq {
	char name[16];
	union {
		struct {
			unsigned short family;
			unsigned short port;
			unsigned int addr;
			char zero[8];
		} in;
		struct {
			unsigned short family;
			unsigned char data[14];
		} hw;
		short flags;
		char pad[14];
	} u;
};

struct dirent64 {
	unsigned long long inode;
	long long offset;
	unsigned short length;
	unsigned char type;
	char name[];
};

static long sc(long number, long a, long b, long c, long d, long e)
{
	register long r0 asm("r0") = a;
	register long r1 asm("r1") = b;
	register long r2 asm("r2") = c;
	register long r3 asm("r3") = d;
	register long r4 asm("r4") = e;
	register long r7 asm("r7") = number;
	asm volatile("svc 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r7) : "memory");
	return r0;
}

static void say(const char *text)
{
	long n = 0;
	while (text[n])
		n++;
	sc(SYS_write, 1, (long)text, n, 0, 0);
}

static void say_name(const char *prefix, const char *name, const char *suffix)
{
	say(prefix);
	say(name);
	say(suffix);
}

static int same(const char *a, const char *b)
{
	while (*a && *a == *b)
		a++, b++;
	return *a == *b;
}

static void copy_name(char target[16], const char *name)
{
	int i;
	for (i = 0; i < 15 && name[i]; i++)
		target[i] = name[i];
	target[i] = 0;
}

static void configure(const char *name)
{
	long fd = sc(SYS_socket, AF_INET, 2 /* SOCK_DGRAM */, 0, 0, 0);
	if (fd < 0) {
		say("init: cannot open a socket for the network setup\n");
		return;
	}
	struct ifreq req;

	/* A fixed MAC is visible on the host even when the link stays down: it
	 * proves this init ran and reached the interface. */
	memset(&req, 0, sizeof(req));
	copy_name(req.name, name);
	req.u.hw.family = 1;  /* ARPHRD_ETHER */
	req.u.hw.data[0] = 0x02;
	req.u.hw.data[1] = 0x4E;
	req.u.hw.data[2] = 0x39;
	req.u.hw.data[3] = 0x30;
	req.u.hw.data[4] = 0x00;
	req.u.hw.data[5] = 0x01;
	sc(SYS_ioctl, fd, SIOCSIFHWADDR, (long)&req, 0, 0);

	memset(&req, 0, sizeof(req));
	copy_name(req.name, name);
	req.u.in.family = AF_INET;
	req.u.in.addr = PHONE_IP;
	sc(SYS_ioctl, fd, SIOCSIFADDR, (long)&req, 0, 0);

	memset(&req, 0, sizeof(req));
	copy_name(req.name, name);
	req.u.in.family = AF_INET;
	req.u.in.addr = 0x00FFFFFF;  /* 255.255.255.0 */
	sc(SYS_ioctl, fd, SIOCSIFNETMASK, (long)&req, 0, 0);

	memset(&req, 0, sizeof(req));
	copy_name(req.name, name);
	sc(SYS_ioctl, fd, SIOCGIFFLAGS, (long)&req, 0, 0);
	req.u.flags |= IFF_UP | IFF_RUNNING;
	sc(SYS_ioctl, fd, SIOCSIFFLAGS, (long)&req, 0, 0);

	sc(SYS_close, fd, 0, 0, 0, 0);
	say_name("init: configured ", name, "\n");
}

static void configure_all(void)
{
	long fd = sc(SYS_open, (long)"/sys/class/net", 0, 0, 0, 0);
	if (fd < 0) {
		say("init: /sys/class/net is not readable\n");
		return;
	}
	char buffer[1024];
	long got;
	int found = 0;
	while ((got = sc(SYS_getdents64, fd, (long)buffer, sizeof(buffer), 0, 0)) > 0) {
		for (long at = 0; at < got;) {
			struct dirent64 *entry = (struct dirent64 *)(buffer + at);
			at += entry->length;
			if (same(entry->name, ".") || same(entry->name, "..") || same(entry->name, "lo"))
				continue;
			configure(entry->name);
			found++;
		}
	}
	sc(SYS_close, fd, 0, 0, 0, 0);
	if (!found)
		say("init: no network interface in /sys/class/net\n");
}

static long listen_on(int port)
{
	long server = sc(SYS_socket, AF_INET, SOCK_STREAM, 0, 0, 0);
	struct {
		unsigned short family;
		unsigned short port;
		unsigned int addr;
		char zero[8];
	} address = { AF_INET, ((port & 0xFF) << 8) | (port >> 8), 0, { 0 } };
	if (server < 0 || sc(SYS_bind, server, (long)&address, 16, 0, 0) < 0 ||
	    sc(SYS_listen, server, 4, 0, 0, 0) < 0)
		return -1;
	return server;
}

static void serve(long server)
{
	for (;;) {
		long client = sc(SYS_accept, server, 0, 0, 0, 0);
		if (client < 0)
			continue;
		long child = sc(SYS_fork, 0, 0, 0, 0, 0);
		if (child == 0) {
			sc(SYS_setsid, 0, 0, 0, 0, 0);
			sc(SYS_dup2, client, 0, 0, 0, 0);
			sc(SYS_dup2, client, 1, 0, 0, 0);
			sc(SYS_dup2, client, 2, 0, 0, 0);
			char *argv[] = { "/bin/sh", "-i", 0 };
			char *envp[] = { "PATH=/sbin:/usr/sbin:/bin:/usr/bin", "HOME=/root", "TERM=xterm", 0 };
			sc(SYS_execve, (long)"/bin/sh", (long)argv, (long)envp, 0, 0);
			sc(SYS_exit, 127, 0, 0, 0, 0);
		}
		sc(SYS_close, client, 0, 0, 0, 0);
		sc(SYS_wait4, -1, 0, 1 /* WNOHANG */, 0, 0);
	}
}

/* Orphaned children are reparented to init (pid 1); with SIGCHLD ignored the
 * kernel reaps them itself, instead of zombies waiting for the next accept. */
static void ignore_sigchld(void)
{
	struct {
		void (*handler)(int);
		unsigned long flags;
		void (*restorer)(void);
		unsigned long mask[2];
	} sa = { (void (*)(int))1 /* SIG_IGN */, 0, 0, { 0, 0 } };

	sc(SYS_rt_sigaction, 17 /* SIGCHLD */, (long)&sa, 0, 8 /* sigset size */, 0);
}

void _start(void)
{
	sc(SYS_mount, (long)"proc", (long)"/proc", (long)"proc", 0, 0);
	sc(SYS_mount, (long)"sysfs", (long)"/sys", (long)"sysfs", 0, 0);
	/* The initramfs /dev is a plain directory: without devtmpfs there is no
	 * /dev/mem for the SGX probe (and no /dev/null for the shell). */
	sc(SYS_mount, (long)"devtmpfs", (long)"/dev", (long)"devtmpfs", 0, 0);

	say("init: starting\n");
	ignore_sigchld();
	configure_all();

	long marker = listen_on(MARKER_PORT);
	if (marker < 0)
		say("init: cannot listen on the marker port\n");
	else
		say("init: marker port 2324 is open\n");

	long server = listen_on(SHELL_PORT);
	if (server < 0) {
		say("init: cannot listen on port 2323\n");
		struct timespec { long seconds, nanos; } wait = { 3600, 0 };
		for (;;)
			sc(162 /* nanosleep */, (long)&wait, 0, 0, 0, 0);
	}
	say("init: listening on port 2323\n");
	serve(server);
}
