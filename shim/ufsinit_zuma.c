/*
 * ufsinit_zuma.c - cold re-init of the zumapro (Tensor G4) UFS host after ABL's
 * shutdown, for the caiman shim. Port of PixOS soc/google/gs101/shim/ufsinit.c
 * (Pixel 6a, gs101), which is itself Linux ufs-exynos.c / ufshcd.c /
 * phy-gs101-ufs.c.
 *
 * Why: PixOS decompiled ABL's ufs_shutdown (gs101 docs/08): before hand-off ABL
 * sends START STOP UNIT POWER DOWN to the device and then DME_HIBERNATE_ENTER.
 * komodo tried only a Hibern8 exit, which can't wake a powered-down device
 * (UPMCRS=5). The fix is the Linux resume-from-PowerDown path: device RST_n
 * pulse + host SW reset + HCE + PHY pre-init + DME_LINKSTARTUP.
 *
 * zumapro addresses: hakios-komodo STATUS-komodo.md (DT ufs@13200000 reg[]),
 * matching caiman's live DT node names. PHY table, cal-done register and the
 * zumapro pre-link differences come from linux-omarchy-mobile (PR #22 phy-zumapro-ufs.c,
 * ufs-exynos.c zumapro_ufs_pre_link). Run 5 with gs101's table: RX cal timeout lane 0.
 *
 * Conservative vs PixOS: never writes the PMU (komodo got an SError there; it only
 * reports the isolation bit), stays in PWM-G1 (no HS switch), and never touches the
 * storage media (no SCSI commands). MMU is off, so all accesses are Device memory.
 */
#include <stdint.h>
#include "console.h"
#include "fb.h"
#include "ufsphy_zumapro.h"

#define HCI	0x13200000UL
#define VS	0x13201100UL
#define UNIPRO	0x13280000UL
#define PMA	0x13204000UL
#define SYSREG	0x13020000UL
/* UFS pads: pinctrl_hsi2ufs @0x13060000, bank gph5 at +0x0 (zumapro DT/pinctrl in
 * linux-omarchy-mobile): gph5-0 = device refclk, gph5-1 = device RST_n, both
 * function 2. Bank regs: CON +0x0, DAT +0x4, PUD +0x8, DRV +0xC (4 bits per pin).
 * Run 6: PHY calibrated, but DME_LINKSTARTUP failed 3x. Linux notes zumapro pads
 * coming back as plain inputs -> "host saw no device however often it reset it". */
#define GPH5	0x13060000UL
/* UFS device VCC: fixed regulator switched by GPIO gpp0-1, active high, always-on
 * (linux-omarchy-mobile zumapro-tegu.dts "UFS VCC, switched by gpp0-1 as on stock";
 * caiman's live DT has fixedregulator@0 and pinctrl@10840000/gpp0). gpp0 = bank 0
 * of pinctrl_peric0 @0x10840000: CON +0x0 (4 bits/pin, 1 = output), DAT +0x4.
 * ABL's UFS shutdown sends POWER DOWN, after which VCC may be cut: then no reset
 * or link startup can reach the device (run 7: pads fixed, link still down). */
#define GPP0	0x10840000UL
#define PMU_UFS_ISO 0x15463EC0UL	/* komodo: ufs-phy-iso bit0, secure (READ ONLY here) */

static inline uint32_t rd(uintptr_t a) { return *(volatile uint32_t *)a; }
static inline void wr(uintptr_t a, uint32_t v) { *(volatile uint32_t *)a = v; }

/* -- console glue: label + value on one log row, then push to the panel -- */
static void say(const char *s) { con_logstr(s, C_WHITE); fb_decon_trigger(); }
static void val(const char *label, uint32_t v, uint32_t color) { con_log(label, v, color); fb_decon_trigger(); }

static uint64_t cntfrq(void) { uint64_t f; __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(f)); return f ? f : 24576000; }
static uint64_t now(void) { uint64_t t; __asm__ volatile("isb; mrs %0, cntpct_el0" : "=r"(t)); return t; }
static void udelay(uint32_t us) { uint64_t e = now() + (uint64_t)us * cntfrq() / 1000000; while (now() < e) ; }

static int poll(uintptr_t a, uint32_t mask, uint32_t want, uint32_t timeout_us)
{
	uint64_t e = now() + (uint64_t)timeout_us * cntfrq() / 1000000;
	while ((rd(a) & mask) != want)
		if (now() > e)
			return -1;
	return 0;
}

/* UIC command; returns result (0 ok) or 0xFFFF on timeout. */
static uint32_t uic(uint32_t op, uint32_t a1, uint32_t a3, uint32_t *out)
{
	if (poll(HCI + 0x30, 0x8, 0x8, 500000))	/* HCS.UCRDY */
		return 0xFFFF;
	wr(HCI + 0x94, a1);
	wr(HCI + 0x98, 0);
	wr(HCI + 0x9C, a3);
	wr(HCI + 0x20, 0x400);				/* clear IS.UCCS */
	__asm__ volatile("dsb sy" ::: "memory");
	wr(HCI + 0x90, op);
	if (poll(HCI + 0x20, 0x400, 0x400, 500000))
		return 0xFFFF;
	uint32_t r = rd(HCI + 0x98) & 0xFF;
	if (out)
		*out = rd(HCI + 0x9C);
	wr(HCI + 0x20, 0x400);
	return r;
}

static int fails;
static void dme_set(uint32_t attr, uint32_t sel, uint32_t v)
{
	uint32_t r = uic(0x02, attr << 16 | sel, v, 0);
	if (r) { val("DMESET FAIL ATTR", attr, C_RED); val("DMESET RES", r, C_RED); fails++; }
}
static uint32_t dme_get(uint32_t attr, uint32_t sel)
{
	uint32_t v = 0, r = uic(0x01, attr << 16 | sel, 0, &v);
	if (r) { val("DMEGET FAIL ATTR", attr, C_RED); val("DMEGET RES", r, C_RED); fails++; }
	return v;
}
#define MIB_RX(l) (4 + (l))

/* stop, host SW reset, device RST_n pulse, HCE=1 */
static int host_enable(void)
{
	for (int t = 0; t < 3; t++) {
		wr(HCI + 0x34, 0);
		poll(HCI + 0x34, 1, 0, 1000);
		uint32_t misc = rd(VS + 0xB4);
		wr(VS + 0xB4, misc & ~0x10u);
		wr(VS + 0x50, 0x3);				/* SW_RST */
		if (poll(VS + 0x50, 0xFFFFFFFF, 0, 1000))
			say("UFS SW_RST NO SELFCLEAR");
		wr(VS + 0xB4, misc);
		wr(VS + 0x70, 0);				/* device RST_n low */
		udelay(5);
		wr(VS + 0x70, 1);
		wr(HCI + 0x34, 1);				/* HCE */
		udelay(1000);
		if (!poll(HCI + 0x34, 1, 1, 50000)) {
			wr(HCI + 0x24, rd(HCI + 0x24) | 0x470);
			wr(VS + 0xB4, rd(VS + 0xB4) | 0x10);
			return 0;
		}
	}
	return -1;
}

static void phy_write(const struct ufsphy_row *t, unsigned n)
{
	for (unsigned i = 0; i < n; i++) {
		wr(PMA + ((uint32_t)t[i].off << 2), t[i].val);
		if (t[i].trsv)
			wr(PMA + (((uint32_t)t[i].off + 0x200) << 2), t[i].val);
	}
}

static int prelink(uint32_t comp_abl)
{
	fails = 0;
	wr(VS + 0x7C, 0x80002020);
	wr(VS + 0x80, 0x80000007);
	wr(VS + 0x84, 0x80000017);
	wr(VS + 0xB0, rd(VS + 0xB0) & ~0x1Fu);
	wr(VS + 0xB4, rd(VS + 0xB4) & ~0xF0u);
	dme_set(0x1564, 0, 0xff);
	dme_set(0x956a, 0, 0x90913C1C);
	dme_set(0x956d, 0, 0xE01C115F);

	uint32_t comp = comp_abl;
	if (comp < 40 || comp > 320) { val("UFS COMP IMPLAUSIBLE", comp, C_RED); return 2; }
	uint64_t mclk = 16000000000ULL / comp;
	/* zumapro: Google rounds ties down (nearest), not up as gs101 */
	uint32_t period = (uint32_t)(1000000000ULL / mclk + ((1000000000ULL % mclk) > (mclk / 2)));
	uint32_t rx_lr = (uint32_t)(1000ULL * mclk / 1000000);
	uint32_t tx_lr = (uint32_t)(3200ULL * mclk / 1000000);
	wr(UNIPRO + 0x44, comp);
	val("UFS MCLK", (uint32_t)mclk, C_CYAN);
	uint32_t lrx = dme_get(0x1540, 0), ltx = dme_get(0x1520, 0);
	val("UFS LANES RX", lrx, C_CYAN);
	val("UFS LANES TX", ltx, C_CYAN);
	if (lrx != 2 || ltx != 2)
		return 3;
	dme_set(0x200, 0, 0x40);
	dme_set(0x202, 0, 0x22);			/* zumapro only */
	for (uint32_t l = 0; l < lrx; l++) {
		dme_set(0x12, MIB_RX(l), period);
		dme_set(0x11, MIB_RX(l), 0);
		dme_set(0x1B, MIB_RX(l), rx_lr >> 16 & 0xFF);
		dme_set(0x1C, MIB_RX(l), rx_lr >> 8 & 0xFF);
		dme_set(0x1D, MIB_RX(l), rx_lr & 0xFF);
		dme_set(0x2f, MIB_RX(l), 0x79);	/* zumapro (gs101: 0x69) */
		dme_set(0x84, MIB_RX(l), 0x1);
		dme_set(0x25, MIB_RX(l), 0xf6);
	}
	for (uint32_t l = 0; l < ltx; l++) {
		dme_set(0xAA, l, period);
		dme_set(0xA9, l, 0x02);
		dme_set(0xAB, l, tx_lr >> 16 & 0xFF);
		dme_set(0xAC, l, tx_lr >> 8 & 0xFF);
		dme_set(0xAD, l, tx_lr & 0xFF);
		dme_set(0x04, l, 1);
		dme_set(0x7F, l, 0);
	}
	dme_set(0x200, 0, 0);
	dme_set(0x155E, 0, 0);
	dme_set(0x3000, 0, 0);
	dme_set(0x3001, 0, 1);
	dme_set(0x4021, 0, 1);
	dme_set(0x4020, 0, 1);
	/* (gs101's 0xA006 = 0x8000 is not in zumapro_ufs_pre_link) */
	if (fails) { val("UFS PRELINK DME FAILS", fails, C_RED); return 4; }

	/* PHY pre-init (gs101 table; komodo saw PMA writes not stick while the link
	 * was in H8 - after SW reset + RST_n they may). Read one back as a check. */
	phy_write(ufsphy_zumapro_pre_init, sizeof ufsphy_zumapro_pre_init / sizeof ufsphy_zumapro_pre_init[0]);
	val("UFS PMA[0x0B] WANT 44", rd(PMA + (0x00b << 2)), C_CYAN);
	for (uint32_t l = 0; l < lrx; l++)
		if (poll(PMA + ZUMAPRO_CAL_DONE + l * ZUMAPRO_LANE_STRIDE, 0x1, 0x1, 40000)) {
			val("UFS PHY CALDONE REG", rd(PMA + ZUMAPRO_CAL_DONE + l * ZUMAPRO_LANE_STRIDE), C_YELLOW);
			val("UFS PHY RXCAL TIMEOUT LANE", l, C_YELLOW);
			return 5;
		}
	return 0;
}

int ufs_cold_init_zuma(void)
{
	say("UFS COLD INIT (ZUMAPRO)");
	/* ABL's request list address, before our host reset clears it (komodo 0091:
	 * the host's DMA may be fenced by the S2MPU to ABL's buffers). */
	{
		extern uint64_t g_abl_utrl;
		g_abl_utrl = ((uint64_t)rd(HCI + 0x54) << 32) | rd(HCI + 0x50);
		val("UFS ABL UTRLBA", g_abl_utrl, C_CYAN);
	}
	uint32_t hcs0 = rd(HCI + 0x30);
	val("UFS HCS BEFORE", hcs0, C_CYAN);
	val("UFS UPMCRS BEFORE", hcs0 >> 8 & 7, C_CYAN);
	uint32_t iso = rd(PMU_UFS_ISO);
	val("UFS PMU ISO (BIT0=1 OK)", iso, (iso & 1) ? C_GREEN : C_RED);
	if (!(iso & 1)) {
		say("UFS PHY ISOLATED - NOT WRITING PMU, STOP");
		return 1;
	}
	uint32_t comp_abl = rd(UNIPRO + 0x44);
	uint32_t shr = rd(SYSREG + 0x710), acg = rd(VS + 0x100);
	val("UFS SYSREG IOCC", shr, C_CYAN);
	if ((shr & 3) != 3)
		wr(SYSREG + 0x710, shr | 3);
	if (acg & 1)
		wr(VS + 0x100, acg & ~1u);

	/* UFS pads: report, then select function 2 for refclk + RST_n if needed */
	{
		uint32_t con = rd(GPH5 + 0x0), dat = rd(GPH5 + 0x4), pud = rd(GPH5 + 0x8), drv = rd(GPH5 + 0xC);
		val("UFS PAD CON (WANT ..22)", con, (con & 0xFF) == 0x22 ? C_GREEN : C_YELLOW);
		val("UFS PAD DAT", dat, C_CYAN);
		val("UFS PAD PUD", pud, C_CYAN);
		val("UFS PAD DRV", drv, C_CYAN);
		if ((con & 0xFF) != 0x22) {
			wr(GPH5 + 0x0, (con & ~0xFFu) | 0x22);		/* func 2 on pins 0,1 */
			wr(GPH5 + 0x8, pud & ~0xFFu);			/* no pull */
			wr(GPH5 + 0xC, (drv & ~0xFu) | 0x2);		/* refclk drive 2 */
			__asm__ volatile("dsb sy" ::: "memory");
			udelay(100);
			val("UFS PAD CON AFTER", rd(GPH5 + 0x0), (rd(GPH5) & 0xFF) == 0x22 ? C_GREEN : C_RED);
		}
	}

	/* UFS VCC (gpp0-1): report, then drive output-high if it is not already */
	{
		uint32_t con = rd(GPP0 + 0x0), dat = rd(GPP0 + 0x4);
		int on = ((con >> 4) & 0xF) == 1 && (dat & 2);
		val("UFS VCC GPP0 CON (PIN1=1)", con, on ? C_GREEN : C_YELLOW);
		val("UFS VCC GPP0 DAT (BIT1=1)", dat, on ? C_GREEN : C_YELLOW);
		if (!on) {
			wr(GPP0 + 0x4, dat | 2);			/* level first, then output */
			wr(GPP0 + 0x0, (con & ~0xF0u) | 0x10);
			__asm__ volatile("dsb sy" ::: "memory");
			udelay(10000);				/* VCC ramp before RST_n */
			val("UFS VCC ON: CON", rd(GPP0 + 0x0), C_GREEN);
			val("UFS VCC ON: DAT", rd(GPP0 + 0x4), C_GREEN);
		}
	}

	if (host_enable()) { say("UFS HCE DID NOT COME UP"); return 2; }
	val("UFS HCE OK HCS", rd(HCI + 0x30), C_GREEN);

	int up = 0;
	for (int t = 0; t < 3 && !up; t++) {
		if (t && host_enable())
			return 6;
		int rc = prelink(comp_abl);
		if (rc) { val("UFS PRELINK RC", rc, C_RED); return 10 + rc; }
		uint32_t r = uic(0x16, 0, 0, 0);		/* DME_LINKSTARTUP */
		uint32_t hcs = rd(HCI + 0x30);
		val("UFS LINKSTARTUP RES", r, r ? C_RED : C_GREEN);
		val("UFS HCS", hcs, C_CYAN);
		if (r) { val("UFS IS", rd(HCI + 0x20), C_CYAN); val("UFS UECPA", rd(HCI + 0x38), C_CYAN); val("UFS UECDL", rd(HCI + 0x3C), C_CYAN); }
		up = r == 0 && (hcs & 1);
	}
	if (!up) { say("UFS LINK DOWN"); return 7; }

	fails = 0;
	uint32_t crx = dme_get(0x1561, 0), ctx = dme_get(0x1581, 0);
	val("UFS CONNECTED RX", crx, crx == 2 ? C_GREEN : C_RED);
	val("UFS CONNECTED TX", ctx, ctx == 2 ? C_GREEN : C_RED);
	uint32_t pr = 0, r = uic(0x03, 0x1587u << 16, 0, &pr);	/* DME_PEER_GET: komodo's failing call */
	val("UFS PEER_GET RES (0=OK)", r, r ? C_RED : C_GREEN);
	val("UFS PEER MAXRXHSGEAR", pr, C_CYAN);
	if (r || crx != 2 || ctx != 2) { say("UFS LINK UP BUT PEER NOT OK"); return 8; }
	say("UFS LINK UP - DEVICE ANSWERS");
	return 0;
}
