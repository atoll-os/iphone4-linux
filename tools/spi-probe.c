/* N90AP SPI bring-up probe: read and write physical registers through
 * /dev/mem and clock bytes out of an A4 SPI controller, before any kernel
 * driver exists. Freestanding, raw ARM EABI syscalls, no libc - built like
 * init.c.
 *
 *   spi-probe peek <addr> [words]            read 32-bit registers
 *   spi-probe poke <addr> <value>            write one 32-bit register
 *   spi-probe init <bus> <khz> [mode]        configure a bus as master
 *   spi-probe xfer <bus> <txbyte>...         send bytes, print the bytes read
 *   spi-probe dev <txbyte>...               the same through /dev/spidev0.0,
 *                                           i.e. through the kernel driver
 *
 * Register layout from openiBoot's plat-a4/spi.c: control 0x00, config
 * 0x04 (master | 0x10 ENS CK | CPOL bit 2 | CPHA bit 1 | word size << 15),
 * status 0x08 (bit 0 = rx ready, tx space in bits 6-10, rx count in bits
 * 11-15), pin 0x0c, txData 0x10, rxData 0x20, clkDiv 0x30, rxCount 0x34,
 * txCount 0x4c. Bases: SPI0..4 at 0x82000000 + 0x100000 * bus (spi.h);
 * the bootloader leaves the clock gates on. */

#define SYS_exit 1
#define SYS_read 3
#define SYS_write 4
#define SYS_open 5
#define SYS_close 6
#define SYS_ioctl 54
#define SYS_mmap2 192

#define O_RDONLY 0
#define O_RDWR 2
#define O_SYNC 0x101000
#define PROT_READ 1
#define PROT_WRITE 2
#define MAP_SHARED 1

#define SPI_BASE 0x82000000UL
#define SPI_BUSES 5
#define SPI_CTRL 0x00
#define SPI_CFG 0x04
#define SPI_STATUS 0x08
#define SPI_PIN 0x0c
#define SPI_TX 0x10
#define SPI_RX 0x20
#define SPI_CLKDIV 0x30
#define SPI_RXCNT 0x34
#define SPI_TXCNT 0x4c

#define CFG_MASTER 0x18		/* ENS CK | MASTER */
#define CFG_INT 0x20
#define STATUS_RX 1
#define STATUS_TX_LEFT(s) (((s) >> 6) & 0x1f)
#define PERIPHERAL_HZ 12000000UL	/* NCLK; openiBoot uses it for the divider */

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
	say("spi-probe: ");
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

static volatile unsigned *bus_regs(unsigned bus)
{
	if (bus >= SPI_BUSES)
		die("bus is 0..4");
	return map(SPI_BASE + 0x100000UL * bus);
}

static void init(unsigned bus, unsigned khz, unsigned mode)
{
	volatile unsigned *r = bus_regs(bus);
	unsigned rate = khz * 1000, left = PERIPHERAL_HZ, div = 1;

	/* No libgcc here: the divider by repeated subtraction. */
	while (rate && left >= rate) {
		left -= rate;
		div++;
	}
	div--;

	r[SPI_CTRL / 4] = 0;
	r[SPI_CLKDIV / 4] = div ? div : 1;
	r[SPI_CFG / 4] = CFG_MASTER | CFG_INT | ((mode & 3) << 1);
	r[SPI_PIN / 4] = 2;
	r[SPI_CTRL / 4] = 1;
	say("init: clkDiv ");
	say_hex(div, 4);
	say(", cfg ");
	say_hex(r[SPI_CFG / 4], 8);
	say("\n");
}

/* One byte out, one byte in, polled - the synchronous core of openiBoot's
 * interrupt-driven transfer. */
static unsigned char xfer_byte(volatile unsigned *r, unsigned char tx)
{
	unsigned t;

	for (t = 0; t < 100000 && !STATUS_TX_LEFT(r[SPI_STATUS / 4]); t++)
		spin(10);
	r[SPI_TX / 4] = tx;
	for (t = 0; t < 100000 && !(r[SPI_STATUS / 4] & STATUS_RX); t++)
		spin(10);
	return (unsigned char)r[SPI_RX / 4];
}

static void xfer(int argc, char **argv)
{
	volatile unsigned *r = bus_regs((unsigned)number(argv[2]));
	unsigned i;

	say("status before ");
	say_hex(r[SPI_STATUS / 4], 8);
	say("\n");
	r[SPI_CTRL / 4] = 1;
	for (i = 3; i < (unsigned)argc; i++) {
		unsigned char got = xfer_byte(r, (unsigned char)number(argv[i]));

		say(" ");
		say_hex(got, 2);
	}
	say("\nstatus after ");
	say_hex(r[SPI_STATUS / 4], 8);
	say("\n");
}

/* spidev ioctls (include/uapi/linux/spi/spidev.h), built with the _IOC rule. */
struct spi_ioc_transfer {
	unsigned long long tx_buf;
	unsigned long long rx_buf;
	unsigned len;
	unsigned speed_hz;
	unsigned short delay_usecs;
	unsigned char bits_per_word;
	unsigned char cs_change;
	unsigned char tx_nbits;
	unsigned char rx_nbits;
	unsigned char word_delay_usecs;
	unsigned char pad;
};

#define IOC(dir, type, nr, size) \
	((unsigned)((dir) << 30) | ((size) << 16) | ((type) << 8) | (nr))
#define SPI_IOC_MAGIC 0x6b
#define SPI_IOC_WR_MODE IOC(1, SPI_IOC_MAGIC, 1, 1)
#define SPI_IOC_WR_MAX_SPEED_HZ IOC(1, SPI_IOC_MAGIC, 4, 4)
#define SPI_IOC_MESSAGE(n) IOC(1, SPI_IOC_MAGIC, 0, (unsigned)sizeof(struct spi_ioc_transfer) * (n))

static void dev(int argc, char **argv)
{
	unsigned char tx[64], rx[64];
	struct spi_ioc_transfer t;
	unsigned char mode = 3;
	unsigned speed = 500000;
	long fd = sc(SYS_open, (long)"/dev/spidev0.0", O_RDWR, 0, 0, 0, 0);
	int n = 0, i;

	if (fd < 0)
		die("cannot open /dev/spidev0.0");
	if (sc(SYS_ioctl, fd, SPI_IOC_WR_MODE, (long)&mode, 0, 0, 0) < 0)
		die("setting the SPI mode failed");
	if (sc(SYS_ioctl, fd, SPI_IOC_WR_MAX_SPEED_HZ, (long)&speed, 0, 0, 0) < 0)
		die("setting the SPI speed failed");
	for (i = 2; i < argc && n < 64; i++)
		tx[n++] = (unsigned char)number(argv[i]);
	for (i = 0; i < 64; i++)
		rx[i] = 0;
	t.tx_buf = (unsigned long long)(unsigned long)tx;
	t.rx_buf = (unsigned long long)(unsigned long)rx;
	t.len = n;
	t.speed_hz = speed;
	t.delay_usecs = 0;
	t.bits_per_word = 8;
	t.cs_change = 0;
	t.tx_nbits = 0;
	t.rx_nbits = 0;
	t.word_delay_usecs = 0;
	t.pad = 0;
	if (sc(SYS_ioctl, fd, SPI_IOC_MESSAGE(1), (long)&t, 0, 0, 0) < 0)
		die("the SPI message failed");
	say("rx:");
	for (i = 0; i < n; i++) {
		say(" ");
		say_hex(rx[i], 2);
	}
	say("\n");
}

/*
 * devfile <path> [trailing] [mode] [khz] [txonly]
 *
 * Sends a whole file through /dev/spidev0.0 in ONE message (chip select
 * stays asserted) plus `trailing` zero bytes, and prints the tail of what
 * came back - the way to feed the touch controller's firmware without a
 * driver. Numbers are hex.
 */
#define DEVF_MAX 66000
static unsigned char devf_tx[DEVF_MAX + 64];
static unsigned char devf_rx[DEVF_MAX + 64];

static void devfile(int argc, char **argv)
{
	struct spi_ioc_transfer t;
	unsigned char mode = argc > 4 ? (unsigned char)number(argv[4]) : 3;
	unsigned speed = argc > 5 ? (unsigned)number(argv[5]) : 4500000;
	unsigned trailing = argc > 3 ? (unsigned)number(argv[3]) : 2;
	long fd = sc(SYS_open, (long)"/dev/spidev0.0", O_RDWR, 0, 0, 0, 0);
	long ffd = sc(SYS_open, (long)argv[2], O_RDONLY, 0, 0, 0, 0);
	unsigned len = 0, total, i;
	long got;

	if (fd < 0)
		die("cannot open /dev/spidev0.0");
	if (ffd < 0)
		die("cannot open the file");
	while (len < DEVF_MAX &&
	       (got = sc(SYS_read, ffd, (long)(devf_tx + len), DEVF_MAX - len, 0, 0, 0)) > 0)
		len += got;
	sc(SYS_close, ffd, 0, 0, 0, 0, 0);
	if (got < 0)
		die("reading the file failed");
	total = len + trailing;
	if (total > DEVF_MAX + 64)
		die("file too long");
	for (i = len; i < total; i++)
		devf_tx[i] = 0;
	for (i = 0; i < total; i++)
		devf_rx[i] = 0;
	if (sc(SYS_ioctl, fd, SPI_IOC_WR_MODE, (long)&mode, 0, 0, 0) < 0)
		die("setting the SPI mode failed");
	if (sc(SYS_ioctl, fd, SPI_IOC_WR_MAX_SPEED_HZ, (long)&speed, 0, 0, 0) < 0)
		die("setting the SPI speed failed");
	t.tx_buf = (unsigned long long)(unsigned long)devf_tx;
	t.rx_buf = argc > 6 && number(argv[6]) ?
		(unsigned long long)(unsigned long)devf_rx : 0;
	t.len = total;
	t.speed_hz = speed;
	t.delay_usecs = 0;
	t.bits_per_word = 8;
	t.cs_change = 0;
	t.tx_nbits = 0;
	t.rx_nbits = 0;
	t.word_delay_usecs = 0;
	t.pad = 0;
	say("sent ");
	say_hex(len, 4);
	say(" + ");
	say_hex(trailing, 2);
	say(" bytes, mode ");
	say_hex(mode, 1);
	say(": ");
	if (sc(SYS_ioctl, fd, SPI_IOC_MESSAGE(1), (long)&t, 0, 0, 0) < 0)
		die("the SPI message failed");
	for (i = (total > 16 ? total - 16 : 0); i < total; i++) {
		say_hex(devf_rx[i], 2);
		say(" ");
	}
	say("\n");
}

/*
 * devack <mode> [khz] [delay-us]: the ATN-ACK handshake of the touch
 * bootloader as two transfers in one message (chip select stays low):
 * send 1a a1, wait, then clock two more bytes in and print what came back.
 */
static void devack(int argc, char **argv)
{
	struct spi_ioc_transfer t[2];
	unsigned char cmd[2] = { 0x1a, 0xa1 };
	unsigned char reply[2] = { 0, 0 };
	unsigned char mode = argc > 2 ? (unsigned char)number(argv[2]) : 3;
	unsigned speed = argc > 3 ? (unsigned)number(argv[3]) : 0x14438;
	unsigned delay = argc > 4 ? (unsigned)number(argv[4]) : 10000;
	long fd = sc(SYS_open, (long)"/dev/spidev0.0", O_RDWR, 0, 0, 0, 0);

	if (fd < 0)
		die("cannot open /dev/spidev0.0");
	if (sc(SYS_ioctl, fd, SPI_IOC_WR_MODE, (long)&mode, 0, 0, 0) < 0)
		die("setting the SPI mode failed");
	if (sc(SYS_ioctl, fd, SPI_IOC_WR_MAX_SPEED_HZ, (long)&speed, 0, 0, 0) < 0)
		die("setting the SPI speed failed");
	for (unsigned i = 0; i < sizeof(t); i++)
		((unsigned char *)t)[i] = 0;
	/* No buffers: the SPI core turns this into a plain delay with the
	 * chip select still asserted - the reference's 10 ms before clocking. */
	t[0].len = 0;
	t[0].delay_usecs = delay;
	t[1].tx_buf = (unsigned long long)(unsigned long)cmd;
	t[1].rx_buf = (unsigned long long)(unsigned long)reply;
	t[1].len = 2;
	t[1].speed_hz = speed;
	t[1].bits_per_word = 8;
	say("ack mode ");
	say_hex(mode, 1);
	say(": ");
	if (sc(SYS_ioctl, fd, SPI_IOC_MESSAGE(2), (long)t, 0, 0, 0) < 0)
		die("the SPI message failed");
	say_hex(reply[0], 2);
	say(" ");
	say_hex(reply[1], 2);
	say("\n");
}

static void run(int argc, char **argv)
{
	if (argc >= 3 && same(argv[1], "peek")) {		peek(number(argv[2]), argc > 3 ? number(argv[3]) : 1);
		return;
	}
	if (argc == 4 && same(argv[1], "poke")) {
		*map(number(argv[2])) = (unsigned)number(argv[3]);
		peek(number(argv[2]), 1);
		return;
	}
	if (argc >= 4 && same(argv[1], "init")) {
		init((unsigned)number(argv[2]), (unsigned)number(argv[3]),
		     argc > 4 ? (unsigned)number(argv[4]) : 0);
		return;
	}
	if (argc >= 4 && same(argv[1], "xfer")) {
		xfer(argc, argv);
		return;
	}
	if (argc >= 3 && same(argv[1], "dev")) {
		dev(argc, argv);
		return;
	}
	if (same(argv[1], "devack")) {
		devack(argc, argv);
		return;
	}
	if (argc >= 3 && same(argv[1], "devfile")) {
		devfile(argc, argv);
		return;
	}
	say("usage: spi-probe peek <addr> [words] | poke <addr> <value>\n"
	    "       spi-probe init <bus> <khz> [mode] | xfer <bus> <txbyte>...\n"
	    "       spi-probe dev <txbyte>...   (through /dev/spidev0.0)\n"
	    "       spi-probe devfile <path> [trailing] [mode] [khz] [txonly]\n"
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
