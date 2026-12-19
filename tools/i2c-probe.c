/* N90AP I2C bring-up probe: read and write physical registers through
 * /dev/mem and run one polled transaction on the A4's I2C controller, before
 * any kernel driver exists. Freestanding, raw ARM EABI syscalls, no libc -
 * built like init.c.
 *
 *   i2c-probe peek <addr> [words]             read 32-bit registers
 *   i2c-probe poke <addr> <value>             write one 32-bit register
 *   i2c-probe dump <addr> <bytes>             raw physical memory to stdout
 *   i2c-probe read <bus> <addr7> <reg> <len>  polled register read
 *   i2c-probe write <bus> <addr7> <reg> <byte>...
 *
 * The controller layout comes from openiBoot's plat-a4/i2c.c: +0x00 slave
 * address (7-bit), +0x0c status (write back to clear, bit 5 = error), +0x10
 * register pointer, +0x14 zero, +0x18 length, +0x20 data FIFO, +0x24 start
 * (4 | is_write). openiBoot waits for the interrupt; with no driver here the
 * interrupt stays masked, so the probe polls the status register and prints
 * every value it sees change, which is how the done bit gets identified.
 *
 * Reading a block whose clock gate is off can hang the bus, so `read` and
 * `write` refuse unless the bus's PMGR gate reports on. */

#define SYS_exit 1
#define SYS_write 4
#define SYS_open 5
#define SYS_mmap2 192

#define O_RDWR 2
#define O_SYNC 0x101000
#define PROT_READ 1
#define PROT_WRITE 2
#define MAP_SHARED 1

#define PMGR_GATE_BASE 0xbf101010UL
#define I2C_MAX 0x80

static const unsigned long bus_base[3] = { 0x83200000UL, 0x83300000UL, 0x83400000UL };
static const unsigned bus_gate[3] = { 0x39, 0x3a, 0x3b };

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

static void say(const char *text)
{
	unsigned long n = 0;

	while (text[n])
		n++;
	sc(SYS_write, 1, (long)text, (long)n, 0, 0, 0);
}

static void say_hex(unsigned long value, int digits)
{
	char out[9];
	int i;

	for (i = 0; i < digits; i++)
		out[i] = "0123456789abcdef"[(value >> (4 * (digits - 1 - i))) & 0xf];
	out[digits] = 0;
	say(out);
}

static void die(const char *text)
{
	say("i2c-probe: ");
	say(text);
	say("\n");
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

/* Hex with or without 0x; decimal is not accepted, to keep one rule. */
static unsigned long number(const char *text)
{
	unsigned long value = 0;

	if (text[0] == '0' && (text[1] == 'x' || text[1] == 'X'))
		text += 2;
	if (!*text)
		die("empty number");
	for (; *text; text++) {
		char c = *text;

		value <<= 4;
		if (c >= '0' && c <= '9')
			value |= (unsigned long)(c - '0');
		else if (c >= 'a' && c <= 'f')
			value |= (unsigned long)(c - 'a' + 10);
		else if (c >= 'A' && c <= 'F')
			value |= (unsigned long)(c - 'A' + 10);
		else
			die("numbers are hex");
	}
	return value;
}

static long mem_fd = -1;

/* Map the 4 KiB page holding addr; returns a pointer to addr itself. */
static volatile unsigned *map(unsigned long addr)
{
	unsigned long page = addr & ~0xfffUL;
	char *base;

	if (mem_fd < 0) {
		mem_fd = sc(SYS_open, (long)"/dev/mem", O_RDWR | O_SYNC, 0, 0, 0, 0);
		if (mem_fd < 0)
			die("cannot open /dev/mem");
	}
	base = (char *)sc(SYS_mmap2, 0, 0x1000, PROT_READ | PROT_WRITE, MAP_SHARED, mem_fd,
			  (long)(page >> 12));
	if ((unsigned long)base >= (unsigned long)-4095)
		die("mmap failed");
	return (volatile unsigned *)(base + (addr & 0xfff));
}

static void spin(unsigned loops)
{
	while (loops--)
		asm volatile("" ::: "memory");
}

static int gate_on(unsigned gate)
{
	unsigned v = *map(PMGR_GATE_BASE + gate * 4);

	say("gate ");
	say_hex(gate, 2);
	say(" = ");
	say_hex(v, 8);
	say("\n");
	return (v & 0xf) == 0xf && ((v >> 4) & 0xf) == 0xf;
}

static void peek(unsigned long addr, unsigned long words)
{
	unsigned long i;

	for (i = 0; i < words; i++) {
		say_hex(addr + 4 * i, 8);
		say(": ");
		say_hex(*map(addr + 4 * i), 8);
		say("\n");
	}
}

/* Write a physical range to stdout as raw bytes. read() on /dev/mem refuses
 * addresses below PHYS_OFFSET (the scanout buffer at 0x0f700000 sits there),
 * mmap() does not - so this is how the display's real contents are read. */
static void dump(unsigned long addr, unsigned long bytes)
{
	unsigned long page = addr & ~0xfffUL;
	unsigned long span = (addr - page + bytes + 0xfff) & ~0xfffUL;
	char *base;
	long n;

	if (mem_fd < 0) {
		mem_fd = sc(SYS_open, (long)"/dev/mem", O_RDWR | O_SYNC, 0, 0, 0, 0);
		if (mem_fd < 0)
			die("cannot open /dev/mem");
	}
	base = (char *)sc(SYS_mmap2, 0, (long)span, PROT_READ, MAP_SHARED, mem_fd, (long)(page >> 12));
	if ((unsigned long)base >= (unsigned long)-4095)
		die("mmap failed");
	base += addr - page;
	while (bytes) {
		n = sc(SYS_write, 1, (long)base, (long)bytes, 0, 0, 0);
		if (n <= 0)
			die("write failed");
		base += n;
		bytes -= (unsigned long)n;
	}
}

/* One transaction, polled. Returns 0 on success. */
static int transfer(unsigned bus, unsigned addr7, unsigned reg, unsigned char *data,
		    unsigned len, int is_write)
{
	volatile unsigned *r = map(bus_base[bus]);
	unsigned status, last, i, t;

	if (!gate_on(bus_gate[bus]))
		die("the bus's clock gate is off; refusing to touch the controller");
	last = r[0x0c / 4];
	say("status before ");
	say_hex(last, 8);
	say("\n");
	r[0x0c / 4] = last;		/* clear anything stale */
	r[0x00 / 4] = addr7;
	r[0x14 / 4] = 0;
	r[0x10 / 4] = reg;
	r[0x18 / 4] = len;
	if (is_write)
		for (i = 0; i < len; i++)
			r[0x20 / 4] = data[i];
	last = r[0x0c / 4];
	r[0x24 / 4] = 4 | (is_write ? 1 : 0);
	status = last;
	for (t = 0; t < 200000; t++) {
		status = r[0x0c / 4];
		if (status != last) {
			say("  t=");
			say_hex(t, 6);
			say(" status ");
			say_hex(status, 8);
			say("\n");
			last = status;
		}
		spin(20);
	}
	if (!(status & 0x20) && !is_write)
		for (i = 0; i < len; i++)
			data[i] = (unsigned char)r[0x20 / 4];
	r[0x0c / 4] = status;
	return (status & 0x20) ? 1 : 0;
}

static void run(int argc, char **argv)
{
	unsigned char data[I2C_MAX];
	unsigned bus, len, i;
	int err;

	if (argc >= 3 && same(argv[1], "peek")) {
		peek(number(argv[2]), argc > 3 ? number(argv[3]) : 1);
		return;
	}
	if (argc == 4 && same(argv[1], "dump")) {
		dump(number(argv[2]), number(argv[3]));
		return;
	}
	if (argc == 4 && same(argv[1], "poke")) {
		*map(number(argv[2])) = (unsigned)number(argv[3]);
		peek(number(argv[2]), 1);
		return;
	}
	if (argc == 6 && same(argv[1], "read")) {
		bus = (unsigned)number(argv[2]);
		len = (unsigned)number(argv[5]);
		if (bus > 2 || !len || len > I2C_MAX)
			die("bus is 0..2, len 1..80");
		for (i = 0; i < len; i++)
			data[i] = 0;
		err = transfer(bus, (unsigned)number(argv[3]), (unsigned)number(argv[4]), data, len, 0);
		say(err ? "error (status bit 5)\n" : "data");
		if (!err) {
			for (i = 0; i < len; i++) {
				say(" ");
				say_hex(data[i], 2);
			}
			say("\n");
		}
		sc(SYS_exit, err, 0, 0, 0, 0, 0);
	}
	if (argc >= 6 && same(argv[1], "write")) {
		bus = (unsigned)number(argv[2]);
		len = (unsigned)(argc - 5);
		if (bus > 2 || len > I2C_MAX)
			die("bus is 0..2, at most 80 bytes");
		for (i = 0; i < len; i++)
			data[i] = (unsigned char)number(argv[5 + i]);
		err = transfer(bus, (unsigned)number(argv[3]), (unsigned)number(argv[4]), data, len, 1);
		say(err ? "error (status bit 5)\n" : "written\n");
		sc(SYS_exit, err, 0, 0, 0, 0, 0);
	}
	say("usage: i2c-probe peek <addr> [words] | poke <addr> <value>\n"
	    "       i2c-probe dump <addr> <bytes>       raw bytes to stdout\n"
	    "       i2c-probe read <bus> <addr7> <reg> <len>\n"
	    "       i2c-probe write <bus> <addr7> <reg> <byte>...\n"
	    "all numbers hex\n");
	sc(SYS_exit, 2, 0, 0, 0, 0, 0);
}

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
