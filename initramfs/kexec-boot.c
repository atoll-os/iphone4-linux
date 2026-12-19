/* N90AP kexec loader: boot a new zImage + DTB from the running kernel, so a
 * kernel change needs no DFU cycle and nobody at the buttons.
 * Freestanding, raw ARM EABI syscalls, no libc - built like init.c and
 * shipped in the initramfs as /sbin/kexec-boot.
 *
 *   kexec-boot <zImage> <dtb>            load both, then jump
 *   kexec-boot --load-only <zImage> <dtb>  load, report, stay in this kernel
 *
 * The addresses mirror boot-linux.sh and stub.S: the decompressor derives
 * PHYS_OFFSET from where the zImage sits (rounded down to 128 MiB) and the
 * new kernel ignores all RAM below it, so the zImage goes below 0x08000000
 * and the DTB 128 MiB above, clear of the decompressed kernel and of the
 * decompressor's own copy. A running kernel that started at 0x10000000 does
 * not know the low RAM and refuses those addresses; then both move up by
 * 0x10000000 and the new kernel again sees only the upper half - one more DFU
 * boot fixes that. ARM's machine_kexec finds the DTB by its magic and passes
 * it in r2. */

#define SYS_exit 1
#define SYS_read 3
#define SYS_write 4
#define SYS_open 5
#define SYS_close 6
#define SYS_sync 36
#define SYS_reboot 88
#define SYS_mmap2 192
#define SYS_kexec_load 347

#define O_RDONLY 0
#define PROT_READ 1
#define PROT_WRITE 2
#define MAP_PRIVATE 2
#define MAP_ANONYMOUS 0x20

#define REBOOT_MAGIC1 0xfee1dead
#define REBOOT_MAGIC2 672274793
#define REBOOT_CMD_KEXEC 0x45584543

#define ZIMAGE_ADDR 0x04000000UL
#define DTB_ADDR 0x0c000000UL
#define UPPER_HALF 0x10000000UL
#define EINVAL 22
#define ZIMAGE_MAX (32UL << 20)
#define DTB_MAX (1UL << 20)
#define PAGE 4096UL

struct kexec_segment {
	const void *buf;
	unsigned long bufsz;
	unsigned long mem;
	unsigned long memsz;
};

static long sc(long number, long a, long b, long c, long d, long e, long f)
{
	register long r0 asm("r0") = a;
	register long r1 asm("r1") = b;
	register long r2 asm("r2") = c;
	register long r3 asm("r3") = d;
	register long r4 asm("r4") = e;
	register long r5 asm("r5") = f;
	register long r7 asm("r7") = number;
	asm volatile("svc 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r5), "r"(r7) : "memory");
	return r0;
}

static unsigned long length(const char *text)
{
	unsigned long n = 0;
	while (text[n])
		n++;
	return n;
}

static void say(const char *text)
{
	sc(SYS_write, 1, (long)text, (long)length(text), 0, 0, 0);
}

/* Hex, so no division helper from libgcc is needed. */
static void say_number(const char *prefix, unsigned long value, const char *suffix)
{
	char digits[11];
	int at;

	digits[0] = '0';
	digits[1] = 'x';
	for (at = 0; at < 8; at++)
		digits[2 + at] = "0123456789abcdef"[(value >> (28 - 4 * at)) & 0xf];
	digits[10] = 0;
	say(prefix);
	say(digits);
	say(suffix);
}

static void fail(const char *what, long error)
{
	say("kexec-boot: ");
	say(what);
	say_number(" failed, errno ", (unsigned long)-error, "\n");
	sc(SYS_exit, 1, 0, 0, 0, 0, 0);
}

static int same(const char *a, const char *b)
{
	while (*a && *a == *b) {
		a++;
		b++;
	}
	return *a == *b;
}

/* Read a whole file into fresh anonymous memory; returns its size. */
static unsigned long slurp(const char *path, unsigned long max, void **out)
{
	long fd, got;
	unsigned long size = 0;
	char *buffer;

	buffer = (char *)sc(SYS_mmap2, 0, (long)max, PROT_READ | PROT_WRITE,
			    MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if ((unsigned long)buffer >= (unsigned long)-4095)
		fail("mmap", (long)buffer);
	fd = sc(SYS_open, (long)path, O_RDONLY, 0, 0, 0, 0);
	if (fd < 0)
		fail(path, fd);
	for (;;) {
		if (size == max) {
			say("kexec-boot: ");
			say(path);
			say(" is too large\n");
			sc(SYS_exit, 1, 0, 0, 0, 0, 0);
		}
		got = sc(SYS_read, fd, (long)(buffer + size), (long)(max - size), 0, 0, 0);
		if (got < 0)
			fail("read", got);
		if (got == 0)
			break;
		size += (unsigned long)got;
	}
	sc(SYS_close, fd, 0, 0, 0, 0, 0);
	*out = buffer;
	return size;
}

static unsigned long page_up(unsigned long value)
{
	return (value + PAGE - 1) & ~(PAGE - 1);
}

static void run(int argc, char **argv)
{
	struct kexec_segment segments[2];
	int load_only = 0, first = 1;
	void *zimage, *dtb;
	unsigned long zsize, dsize;
	long result;

	if (argc > 1 && same(argv[1], "--load-only")) {
		load_only = 1;
		first = 2;
	}
	if (argc - first != 2) {
		say("usage: kexec-boot [--load-only] <zImage> <dtb>\n");
		sc(SYS_exit, 2, 0, 0, 0, 0, 0);
	}
	zsize = slurp(argv[first], ZIMAGE_MAX, &zimage);
	dsize = slurp(argv[first + 1], DTB_MAX, &dtb);
	if (dsize < 4 || ((unsigned char *)dtb)[0] != 0xd0 || ((unsigned char *)dtb)[1] != 0x0d ||
	    ((unsigned char *)dtb)[2] != 0xfe || ((unsigned char *)dtb)[3] != 0xed) {
		say("kexec-boot: the second file is not a device tree blob\n");
		sc(SYS_exit, 1, 0, 0, 0, 0, 0);
	}
	segments[0].buf = zimage;
	segments[0].bufsz = zsize;
	segments[0].mem = ZIMAGE_ADDR;
	segments[0].memsz = page_up(zsize);
	segments[1].buf = dtb;
	segments[1].bufsz = dsize;
	segments[1].mem = DTB_ADDR;
	segments[1].memsz = page_up(dsize);
	result = sc(SYS_kexec_load, (long)ZIMAGE_ADDR, 2, (long)segments, 0, 0, 0);
	if (result == -EINVAL) {
		say("kexec-boot: low RAM unknown to this kernel, loading at +0x10000000"
		    " (the new kernel sees 256 MiB; boot from DFU for all 512)\n");
		segments[0].mem += UPPER_HALF;
		segments[1].mem += UPPER_HALF;
		result = sc(SYS_kexec_load, (long)(ZIMAGE_ADDR + UPPER_HALF), 2, (long)segments, 0, 0, 0);
	}
	if (result < 0)
		fail("kexec_load", result);
	say_number("kexec-boot: loaded zImage (", zsize, " bytes)");
	say_number(" and dtb (", dsize, " bytes)\n");
	if (load_only)
		sc(SYS_exit, 0, 0, 0, 0, 0, 0);
	say("kexec-boot: jumping\n");
	sc(SYS_sync, 0, 0, 0, 0, 0, 0);
	result = sc(SYS_reboot, (long)REBOOT_MAGIC1, REBOOT_MAGIC2, REBOOT_CMD_KEXEC, 0, 0, 0);
	fail("reboot", result);
}

/* The kernel enters with sp at argc, argv[] right above it. */
__attribute__((naked)) void _start(void)
{
	asm volatile("ldr r0, [sp]\n"
		     "add r1, sp, #4\n"
		     "bl run_entry\n");
}

void run_entry(int argc, char **argv)
{
	run(argc, argv);
	sc(SYS_exit, 0, 0, 0, 0, 0, 0);
}
