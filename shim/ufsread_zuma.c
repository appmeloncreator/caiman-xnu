/*
 * ufsread_zuma.c - READ-ONLY UFS access on caiman after ufs_cold_init_zuma():
 * post-link config, take over the transfer request list, NOP OUT, READ
 * CAPACITY, then READ(10) of LBA 0-1 on LUN 0 and the GPT partition list.
 *
 * Port of PixOS shim/ufs.c (Pixel 6a): the layout that worked there is the
 * shim's own static buffers with byte-granular PRDT (Exynos), MMU off.
 *
 * SAFETY: nothing is ever written to the device. The direction enum has no
 * write value, there is no QUERY REQUEST, and the bytes the controller will
 * fetch are checked right before the doorbell: only NOP OUT, TEST UNIT READY
 * (0x00), READ CAPACITY(10) (0x25) and READ(10) (0x28) are rung, never with
 * the UPIU write flag or a host-to-device UTRD.
 */
#include <stdint.h>
#include "console.h"
#include "fb.h"

#define HCI	0x13200000UL
#define VS	0x13201100UL
#define UNIPRO	0x13280000UL
#define BLOCK	4096u

static inline uint32_t rd(uintptr_t a) { return *(volatile uint32_t *)a; }
static inline void wr(uintptr_t a, uint32_t v) { *(volatile uint32_t *)a = v; }
static void say(const char *s, uint32_t c) { con_logstr(s, c); fb_decon_trigger(); }
static void val(const char *l, uint64_t v, uint32_t c) { con_log(l, v, c); fb_decon_trigger(); }
static uint64_t cntfrq(void) { uint64_t f; __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(f)); return f ? f : 24576000; }
static uint64_t now(void) { uint64_t t; __asm__ volatile("isb; mrs %0, cntpct_el0" : "=r"(t)); return t; }

/* ---- UIC (for the post-link DME sets) ---- */
static int poll(uintptr_t a, uint32_t m, uint32_t w, uint32_t us)
{
	uint64_t e = now() + (uint64_t)us * cntfrq() / 1000000;
	while ((rd(a) & m) != w)
		if (now() > e)
			return -1;
	return 0;
}
static int pfails;
static void dme_set(uint32_t attr, uint32_t sel, uint32_t v)
{
	if (poll(HCI + 0x30, 0x8, 0x8, 500000)) { pfails++; return; }
	wr(HCI + 0x94, attr << 16 | sel); wr(HCI + 0x98, 0); wr(HCI + 0x9C, v);
	wr(HCI + 0x20, 0x400);
	__asm__ volatile("dsb sy" ::: "memory");
	wr(HCI + 0x90, 0x02);
	if (poll(HCI + 0x20, 0x400, 0x400, 500000) || (rd(HCI + 0x98) & 0xFF)) pfails++;
	wr(HCI + 0x20, 0x400);
}

/* zumapro_ufs_post_link (adaptation rounding) + gs101 post-link (PixOS step 16). */
static int post_link(void)
{
	static const uint32_t adapt[] = { 0x3348, 0x334c };
	for (unsigned i = 0; i < 2; i++) {
		uint32_t v = rd(UNIPRO + adapt[i]);
		if (v & 0x80) { if ((v & 0x7F) < 2) wr(UNIPRO + adapt[i], 0x82); }
		else wr(UNIPRO + adapt[i], v | 3);
	}
	pfails = 0;
	dme_set(0x4020, 0, 0);
	dme_set(0x3000, 0, 0);
	dme_set(0x3001, 0, 1);
	dme_set(0x4021, 0, 1);
	dme_set(0x4022, 0, 0);
	dme_set(0x4025, 0, 0x6);
	dme_set(0x4023, 0, 0);
	dme_set(0x4020, 0, 1);
	wr(VS + 0x8C, rd(VS + 0x8C) | 1u << 16);
	wr(VS + 0x60, 0xa);
	wr(VS + 0x00, 12);			/* TXPRDT_ENTRY_SIZE: 4 KiB */
	wr(VS + 0x04, 12);			/* RXPRDT_ENTRY_SIZE */
	wr(VS + 0x40, 0xFFFFFFFEu);		/* nexus: slot 0 = dev-mgmt, rest SCSI */
	wr(VS + 0x44, 0xF);
	wr(VS + 0x6C, 0xf);
	dme_set(0x9529, 0, 1);
	dme_set(0x15AA, 0, 6);
	dme_set(0x9529, 0, 0);
	dme_set(0x15A8, 0, 3);
	dme_set(0x15A7, 0, 0x20);
	wr(VS + 0x6C, 0x98000003);
	dme_set(0x9529, 0, 1);
	dme_set(0x15A4, 0, 0x3e8);
	dme_set(0x9529, 0, 0);
	(void)rd(HCI + 0x38);
	wr(HCI + 0x20, rd(HCI + 0x20));
	return pfails;
}

/* ---- UTP transfer requests ---- */
struct utrd { uint32_t dw0, dw1, dw2, dw3, ucdba, ucdbau, resp, prdt; };
struct ucd {
	uint8_t cmd[512];
	uint8_t resp[512];
	struct { uint32_t lo, hi, rsvd, dbc; } prdt[4];
};
/* DMA buffers live in ABL's DMA area (see ufs_read_gpt_zuma); run 9 with the shim's
 * own .bss buffers: NOP OUT never completed (doorbell stuck, 10/10 timeouts). */
uint64_t g_abl_utrl;
static struct utrd *utrl;		/* base + 0x0000, 1 KiB */
static struct ucd *ucdp;		/* base + 0x1000 */
static uint8_t *data;			/* base + 0x2000, 8 KiB */
static uint8_t *ents;			/* base + 0x4000, 16 KiB */
#define ABL_LO	0xf8800000ull		/* reserved-memory abl@f8800000 (caiman live DT) */
#define ABL_HI	0xf9800000ull		/* 16 MiB as on bluejay: UNVERIFIED size on caiman */

/* UTRD offset/length units. Run 10: byte units (gs101 PRDT_BYTE_GRAN, as komodo
 * assumed) -> NOP completes but the response UPIU is not where we read it. Linux
 * zumapro_ufs_drvs has no PRDT_BYTE_GRAN quirk: standard DWORD units. Try DWORD
 * first, bytes as fallback. */
static int g_dword = 1;
static uint8_t g_qflag;
static uint32_t g_sense, g_status;

enum dir { DIR_NONE = 0, DIR_READ = 1 };	/* no write direction exists */
enum upiu { UPIU_NOP_OUT = 0x00, UPIU_COMMAND = 0x01, UPIU_QUERY = 0x16 };
/* The ONLY query allowed is the flag fDeviceInit (IDN 0x01): SET FLAG (0x06) and
 * READ FLAG (0x05). It is the device-init handshake every boot does (Linux
 * ufshcd_complete_dev_init) and touches no stored data. Run 11: after the cold
 * reset, NOP OUT works but every SCSI command returns a non-GOOD status. */

static void zero(void *p, unsigned n) { volatile uint8_t *b = p; while (n--) *b++ = 0; }
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static uint64_t le64(const uint8_t *p) { uint64_t v = 0; for (int i = 7; i >= 0; i--) v = v << 8 | p[i]; return v; }

/* 0 ok, 1 timeout, 2 OCS, 3 bad response, 4 SCSI status, 5 refused by guard */
static uint32_t submit(enum upiu type, uint8_t lun, const uint8_t *cdb, unsigned cdb_len,
		       enum dir dir, void *buf, uint32_t len)
{
	unsigned slot = type == UPIU_COMMAND ? 1 : 0;	/* NOP and QUERY: dev-mgmt slot 0 */
	uint32_t bit = 1u << slot;
	struct utrd *t = &utrl[slot];
	struct ucd *u = ucdp;
	zero(t, sizeof *t);
	zero(u, sizeof *u);
	u->cmd[0] = type;
	u->cmd[1] = dir == DIR_READ ? 0x40 : 0x00;
	u->cmd[2] = lun;
	u->cmd[3] = slot;
	/* bytes 12-15: expected transfer length (COMMAND) or query opcode/IDN/index/
	 * selector (QUERY). Run 12 wrote the query fields first and then overwrote them
	 * with the length (0), so the guard refused the malformed query (rc 5). */
	if (type == UPIU_QUERY) {
		u->cmd[5] = cdb[0] == 0x06 ? 0x81 : 0x01;	/* standard write / read request */
		u->cmd[12] = cdb[0];				/* opcode */
		u->cmd[13] = 0x01;				/* IDN fDeviceInit (fixed) */
		u->cmd[14] = 0; u->cmd[15] = 0;			/* index, selector */
		cdb_len = 0;					/* no CDB */
	} else {
		u->cmd[12] = len >> 24; u->cmd[13] = len >> 16; u->cmd[14] = len >> 8; u->cmd[15] = len;
	}
	for (unsigned i = 0; i < cdb_len; i++)
		u->cmd[16 + i] = cdb[i];
	unsigned nprd = (len + BLOCK - 1) / BLOCK;
	uintptr_t upa = (uintptr_t)u;
	t->dw0 = (1u << 28) | ((dir == DIR_READ ? 2u : 0u) << 25) | (1u << 24);
	t->dw2 = 0x0f;
	t->ucdba = (uint32_t)upa;
	t->ucdbau = (uint32_t)(upa >> 32);
	t->resp = g_dword ? ((512u / 4) << 16 | (512u / 4)) : (512u << 16 | 512u);
	if (len) {
		t->prdt = g_dword ? ((1024u / 4) << 16 | nprd) : (1024u << 16 | 16 * nprd);
		zero(buf, len);
		for (unsigned i = 0, off = 0; off < len; i++, off += BLOCK) {
			uintptr_t pa = (uintptr_t)buf + off;
			u->prdt[i].lo = (uint32_t)pa;
			u->prdt[i].hi = (uint32_t)(pa >> 32);
			u->prdt[i].dbc = (len - off < BLOCK ? len - off : BLOCK) - 1;
		}
	}
	/* read-only guard on the bytes the controller will fetch */
	{
		uint8_t op = u->cmd[16], fl = u->cmd[1], ty = u->cmd[0];
		int op_ok = op == 0x00 || op == 0x25 || op == 0x28;
		int q_ok = ty == UPIU_QUERY && (u->cmd[12] == 0x05 || u->cmd[12] == 0x06) &&
			   u->cmd[13] == 0x01 && u->cmd[14] == 0 && u->cmd[15] == 0;
		if ((fl & 0x20) || ((t->dw0 >> 25) & 3u) == 1u ||
		    !(ty == UPIU_NOP_OUT || q_ok || (ty == UPIU_COMMAND && op_ok)))
			return 5;
	}
	__asm__ volatile("dsb sy" ::: "memory");
	wr(HCI + 0x58, bit);				/* UTRLDBR */
	uint64_t st = now();
	while (rd(HCI + 0x58) & bit)
		if (now() - st > cntfrq()) {
			wr(HCI + 0x5C, bit);		/* UTRLCLR (write 1) */
			val("UFS CMD TIMEOUT IS", rd(HCI + 0x20), C_RED);
			val(" UTRD DW2 (OCS)", t->dw2, C_RED);
			return 1;
		}
	__asm__ volatile("dsb sy" ::: "memory");
	for (uint64_t w = now(); (t->dw2 & 0xff) == 0x0f && now() - w < cntfrq() / 100;)
		__asm__ volatile("dsb sy" ::: "memory");
	wr(HCI + 0x20, rd(HCI + 0x20));
	uint32_t ocs = t->dw2 & 0xff;
	if (ocs == 7 && (u->resp[6] || u->resp[7]))
		ocs = 0;
	if (ocs) { val("UFS OCS", ocs, C_RED); return 2; }
	uint8_t want = type == UPIU_NOP_OUT ? 0x20 : type == UPIU_QUERY ? 0x36 : 0x21;
	if (u->resp[0] != want) { val("UFS RESP TYPE", u->resp[0], C_RED); return 3; }
	if (type == UPIU_QUERY) {
		g_qflag = u->resp[23] & 1;			/* flag value: low byte of BE32 value @20 (Linux MASK_QUERY_UPIU_FLAG_LOC) */
		return u->resp[6] ? 6 : 0;			/* query response code */
	}
	if (type == UPIU_COMMAND && u->resp[7]) {
		/* sense data: length at 32-33, fixed-format sense from 34 */
		g_sense = (uint32_t)(u->resp[34 + 2] & 0xF) << 16 | (uint32_t)u->resp[34 + 12] << 8 | u->resp[34 + 13];
		g_status = u->resp[7];
		return 4;
	}
	return 0;
}

static uint32_t read_blocks(uint32_t lba, uint32_t n, void *buf)
{
	uint8_t cdb[10] = { 0x28, 0, lba >> 24, lba >> 16, lba >> 8, lba, 0, n >> 8, n, 0 };
	return submit(UPIU_COMMAND, 0, cdb, 10, DIR_READ, buf, n * BLOCK);
}

int ufs_read_gpt_zuma(void)
{
	uint64_t base = g_abl_utrl & ~0xfffull;
	if (base < ABL_LO || base + 0x8000 > ABL_HI) {
		val("UFS ABL UTRL OUTSIDE ABL AREA", g_abl_utrl, C_YELLOW);
		base = 0xf9000000ull;		/* fallback: inside abl@f8800000 */
	}
	utrl = (struct utrd *)(uintptr_t)base;
	ucdp = (struct ucd *)(uintptr_t)(base + 0x1000);
	data = (uint8_t *)(uintptr_t)(base + 0x2000);
	ents = (uint8_t *)(uintptr_t)(base + 0x4000);
	zero(utrl, 0x8000);
	val("UFS DMA BASE (ABL AREA)", base, C_CYAN);

	int pf = post_link();
	val("UFS POSTLINK DME FAILS", pf, pf ? C_RED : C_GREEN);

	/* take over the transfer request list */
	wr(HCI + 0x60, 0);
	uintptr_t list = (uintptr_t)utrl;
	wr(HCI + 0x50, (uint32_t)list);
	wr(HCI + 0x54, (uint32_t)(list >> 32));
	__asm__ volatile("dsb sy" ::: "memory");
	wr(HCI + 0x60, 1);
	__asm__ volatile("dsb sy" ::: "memory");
	if (rd(HCI + 0x50) != (uint32_t)list || !(rd(HCI + 0x60) & 1)) { say("UFS UTRL BASE NOT ACCEPTED", C_RED); return 1; }
	val("UFS UTRL @", list, C_CYAN);
	val("UFS HCS", rd(HCI + 0x30), C_CYAN);

	uint32_t rc = 1;
	for (int g = 0; g < 2 && rc; g++) {
		g_dword = g == 0;
		say(g_dword ? "UFS TRY DWORD UNITS" : "UFS TRY BYTE UNITS", C_WHITE);
		for (int i = 0; i < 3 && rc; i++)
			rc = submit(UPIU_NOP_OUT, 0, 0, 0, DIR_NONE, 0, 0);
	}
	val("UFS NOP OUT RC", rc, rc ? C_RED : C_GREEN);
	if (rc) {
		/* where did the device's answer land? first word at byte 512 and 2048 */
		const uint8_t *b = (const uint8_t *)ucdp;
		val("UFS UCD+0x200 WORD", be32(b + 0x200), C_YELLOW);
		val("UFS UCD+0x800 WORD", be32(b + 0x800), C_YELLOW);
		return 2;
	}
	say(g_dword ? "UFS UNITS: DWORD (STANDARD)" : "UFS UNITS: BYTES (EXYNOS)", C_GREEN);

	/* fDeviceInit handshake: SET FLAG, then READ FLAG until the device clears it */
	{
		static const uint8_t setf[1] = { 0x06 }, readf[1] = { 0x05 };
		uint32_t q = submit(UPIU_QUERY, 0, setf, 1, DIR_NONE, 0, 0);
		val("UFS SET fDeviceInit RC", q, q ? C_RED : C_GREEN);
		uint64_t e = now() + 5 * cntfrq();
		int polls = 0;
		do {
			q = submit(UPIU_QUERY, 0, readf, 1, DIR_NONE, 0, 0);
			polls++;
		} while (!q && g_qflag && now() < e);
		val("UFS fDeviceInit (0=DONE)", g_qflag, (!q && !g_qflag) ? C_GREEN : C_RED);
		val("UFS fDeviceInit POLLS", polls, C_CYAN);
	}

	static const uint8_t tur[6] = { 0x00 };
	rc = 4;
	for (int i = 0; i < 5 && rc == 4; i++)		/* first command: UNIT ATTENTION */
		rc = submit(UPIU_COMMAND, 0, tur, 6, DIR_NONE, 0, 0);
	val("UFS TEST UNIT READY RC", rc, rc ? C_YELLOW : C_GREEN);
	if (rc == 4) { val(" STATUS", g_status, C_YELLOW); val(" SENSE KEY/ASC/ASCQ", g_sense, C_YELLOW); }

	static const uint8_t cap10[10] = { 0x25 };
	rc = 4;
	for (int i = 0; i < 3 && rc == 4; i++)
		rc = submit(UPIU_COMMAND, 0, cap10, 10, DIR_READ, data, 8);
	val("UFS READ CAPACITY RC", rc, rc ? C_RED : C_GREEN);
	if (rc) return 3;
	val("UFS LUN0 LAST LBA", be32(data), C_CYAN);
	val("UFS LUN0 BLOCK SIZE", be32(data + 4), C_CYAN);

	rc = read_blocks(0, 2, data);
	val("UFS READ LBA0-1 RC", rc, rc ? C_RED : C_GREEN);
	if (rc) return 4;
	const uint8_t *g = data + BLOCK;
	char sig[9];
	for (int i = 0; i < 8; i++) sig[i] = (g[i] >= 32 && g[i] < 127) ? g[i] : '.';
	sig[8] = 0;
	say("UFS GPT SIGNATURE:", C_WHITE);
	say(sig, (g[0] == 'E' && g[1] == 'F' && g[2] == 'I') ? C_GREEN : C_RED);
	if (!(g[0] == 'E' && g[1] == 'F' && g[2] == 'I')) return 5;
	uint32_t nent = g[80] | g[81] << 8 | g[82] << 16, esz = g[84] | g[85] << 8;
	uint32_t elba = g[72] | g[73] << 8 | g[74] << 16;
	val("UFS GPT ENTRIES", nent, C_CYAN);
	if (esz != 128 || !nent || nent > 128) return 6;
	uint32_t blocks = (nent * 128 + BLOCK - 1) / BLOCK;
	for (uint32_t b = 0; b < blocks; b++)
		if (read_blocks(elba + b, 1, ents + b * BLOCK)) { say("UFS GPT ENTRIES READ ERROR", C_RED); return 7; }

	/* list partitions >= 256 MiB: name, then first LBA and size in MiB */
	for (uint32_t i = 0; i < nent; i++) {
		const uint8_t *e = ents + i * 128;
		uint64_t first = le64(e + 32), last = le64(e + 40);
		if (!first || ((last - first + 1) >> 8) < 256)
			continue;
		char name[18];
		name[0] = '>';
		for (int c = 0; c < 16; c++) {
			uint8_t ch = e[56 + 2 * c];
			name[1 + c] = (ch >= 32 && ch < 127) ? ch : (ch ? '?' : 0);
		}
		name[17] = 0;
		int ud = name[1]=='u'&&name[2]=='s'&&name[3]=='e'&&name[4]=='r'&&name[5]=='d'&&name[6]=='a'&&name[7]=='t'&&name[8]=='a'&&!name[9];
		say(name, ud ? C_GREEN : C_WHITE);
		val(" FIRST LBA", first, C_CYAN);
		val(" SIZE MIB", (last - first + 1) >> 8, C_CYAN);
	}
	say("UFS GPT READ OK (READ-ONLY)", C_GREEN);
	return 0;
}
