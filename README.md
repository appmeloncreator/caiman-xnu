# caiman-port: iOS/XNU bring-up for the Pixel 9 Pro (caiman, Tensor G4 / zumapro)

Based on [hakios-komodo](https://github.com/plusminusios/hakios-komodo) (Pixel 9 Pro XL, same SoC).
The approach for later stages (UFS cold re-init, lock screen) comes from PixOS (Pixel 6a).

## Observed on this phone (adb, read-only, 2026-11-13)
- Build `ZP11.260918.007` (Android canary), bootloader `ripcurrentpro-17.0-16268957`
- `ro.boot.flash.locked=0`: the bootloader is **already unlocked**
- CPUs: 4x A520 (0xd80), 3x A720 (0xd81), 1x X4 (0xd82); MPIDRs 0x000..0x700
- Panel: native 1280x2856 (Android currently renders at 960x2142)
- DT node addresses (from `/proc/device-tree` names, see `dt-nodes.txt`):
  GIC `0x10400000`, UFS `0x13200000`, USB `0x11210000`, DECON `0x19470000`,
  DPP `0x19900000`, WDT `0x10060000`/`0x10070000`, `abl@f8800000` reserved,
  DRAM banks 0x80000000 + 0x880000000..0xb80000000 (2 GiB each, 16 GiB total)
- Touch: Synaptics (`syna_touch`) on `spi@111D0000`; PMIC S2MPG14/15. These match komodo.

## Changes from komodo
- `shim/console.h`: panel 1280x2856 (komodo is 1344x2992)
- `shim/Makefile`, `shim/test.sh`: macOS toolchain (`brew install aarch64-elf-gcc`)

## Build
    cd shim && make && make diag      # -> shim-boot-diag.img
    bash test.sh                      # offline checks

## Gate 0 (RAM-only, writes nothing to the phone)
    adb reboot bootloader
    fastboot getvar product           # must say caiman
    fastboot boot shim-boot-diag.img

Expected: a black screen with text lines STAGE / FDT / MEM / GICD / CPUS / FB,
then "no KOMOXNU payload" and the PROBES lines. The shim then halts.
Hold Power (+ Vol Down) to force a reboot back to Android or fastboot.

## Boot log
- 2026-11-13 run 1: `shim-boot-diag.img` (plain v4, no AVB footer). fastboot "Booting OKAY",
  but the phone stayed in fastboot. ABL refused it, same as komodo.
- 2026-11-13 run 2: `out/a_fmt_avbnone.img` (MZ/flags 0xa header, unsigned AVB footer from
  `mkavbvariants.py`). Phone left fastboot within 2 s, and neither adb nor fastboot came back
  for 70+ s. This fits the shim running and parking (it doesn't use USB). The screen hasn't been checked yet.
- 2026-11-13 run 2 result (reported by the user): **text on a black screen**. The shim runs on caiman:
  the framebuffer console draws, and ABL accepts the MZ/flags 0xa + unsigned AVB footer format.
  The on-screen values (STAGE/FDT/MEM/GICD/CPUS/FB/PROBES) haven't been transcribed yet.

## XNU kernel build (GitHub Actions)
`.github/workflows/xnu.yml` builds xnu-8796 (macOS 13.5 sources) on a macos-14 runner with
blacktop/darwin-xnu-build and `xnu/patches/`:
- 0001-0081: the ios-sweet/ios-tegu series (MIT, dipa-studio/ios-sweet lineage)
- 0082, 0083, 0085-0089: komodo zumapro patches (plusminusios/hakios-komodo)
- 0084-caiman-runtime-early-fb: komodo's 0084 with the caiman panel size (1280x2856)

The `bootimg` job packs kernel + `mkadt_caiman.py` ADT into `a_fmt_avbnone.img`, the format
caiman's ABL accepted at Gate 0. Boot it RAM-only: `fastboot boot a_fmt_avbnone.img`.

## XNU boot log
- 2026-11-13 run 3: CI kernel (run 43536482508, all 90 patches incl. 0093) as
  `a_fmt_avbnone.img` with an embedded KOMOXNU payload. ABL accepted it and left fastboot.
  No reset, no adb/fastboot and no USB device for 70+ s. The screen hasn't been checked yet.
- 2026-11-13 run 3 result (reported by the user): **XNU kernel log text on screen**. XNU runs on
  caiman. Where it stops hasn't been transcribed yet (komodo stops at UFS / root device).
- 2026-11-13 run 3 screen (user photo): the fb console wrapped, so the newest lines are at the top.
  Early lines: `Initializing serial KDP`, `TEGU PRNG: HMAC-SHA256 registered`, `TEGU pthread:
  libpthread-514.100.2 registered`, `TEGU AMFI: built-in init for vnguard`, `TEGU: trust caches
  unavailable`, `starting device-tree platform expert`, `platform expert registered`.
  Latest lines: `ifnet_attach: All kernel threads created for interface lo0/gif0/stf0 ...`, then
  `Waiting on <dict><key>IOProviderClass</key><string>IOMedia</string><key>Content</key>
  <string>Apple_HFS</string></dict>` and `Failed to write boot-picker-bringup-reason to NVRAM.`
  **Kernel reaches BSD init and waits for the root device** (no Apple_HFS IOMedia), as expected:
  no UFS driver is attached and no iOS root exists yet.
- 2026-11-13 run 4: UFS cold-init diag (`make UFSINIT=1`, out-ufs/a_fmt_avbnone.img,
  sha256 b702470d...). ABL accepted it and left fastboot. Result on screen not read yet.
- 2026-11-13 run 5: same UFS diag image again, from a clean Android -> adb reboot bootloader path. ABL accepted it and left fastboot. Result on screen not read yet.
- 2026-11-13 run 5 result (user photo): CAP 1383FF1F, HCS 10F (UPMCRS 1), WDTs 0. Cold init: PMU ISO bit0=1 (ok, no write), HCE back after RST_n + SW reset, lanes RX/TX = 2/2, no DME failures. **Stopped at PHY RX calibration timeout, lane 0** (rc 0xF): the gs101 PHY pre-init table doesn't fit zumapro.
- 2026-11-13 run 6: zumapro PHY table + cal-done + pre-link (out-ufs2, sha256 f8e47bc5...). ABL accepted it. Result on screen not read yet.
- 2026-11-13 run 6 result (user photo): PMA[0x0B] reads 44 (PHY writes stick), **no RX cal timeout**. DME_LINKSTARTUP fails on all 3 tries (red, value unreadable), UFS LINK DOWN, rc 7.
- 2026-11-13 run 7: + UFS pad setup and link error dump (out-ufs3, sha256 0a3de1a6...). ABL accepted it. Result on screen not read yet.
- 2026-11-13 run 7 result (user photo): UFS PAD CON was **0x21**: refclk pad gph5-0 in func 1 (GPIO), not UFS. Fixed to 0x22 (AFTER reads 22, green). LINKSTARTUP still fails 3x, rc 7; IS/UECPA/UECDL unreadable.
- 2026-11-13 run 8: + UFS VCC gpp0-1 enable (out-ufs4, sha256 7aede1d4...). ABL accepted it. Result on screen not read yet.
- 2026-11-13 run 8 result (user photo): **UFS LINK UP - DEVICE ANSWERS, COLD INIT RC 0.**
  gpp0 CON 0x2011 / DAT 0x1: **UFS VCC (gpp0-1) was driven LOW by ABL** -> set high (DAT 0x3).
  Refclk pad 0x21 -> 0x22. MCLK 0x7F28155 (133.33 MHz), lanes 2/2, PMA[0x0B]=44,
  LINKSTARTUP res 0 on the first try, connected 2/2, DME_PEER_GET res 0, peer max RX HS gear 4.

## UFS on zumapro: what ABL leaves behind, and the fix (verified on caiman)
ABL's UFS shutdown leaves the device unreachable in three ways. All three have to be undone
before anything else:
1. **Device VCC off:** gpp0-1 (pinctrl_peric0 @0x10840000) output low. Drive it high, wait 10 ms.
2. **Refclk pad as GPIO:** gph5-0 (pinctrl_hsi2ufs @0x13060000) func 1. Set func 2 (CON low byte 0x22).
3. **Device in POWER DOWN, link in Hibern8:** Hibern8 exit can't recover this (komodo). Do a cold re-init
   instead: RST_n pulse + host SW reset + HCE, zumapro pre-link, zumapro PHY table, CAL_DONE
   at PMA+0xC74 (+lane*0x800) bit 0, then DME_LINKSTARTUP.
PMU isolation is already lifted by ABL (no secure write needed). Code: `shim/ufsinit_zuma.c`.
- 2026-11-13 run 9: read-only GPT read (out-gpt, sha256 065b20cc...). Phone was put in fastboot by hand. Result on screen not read yet.
- 2026-11-13 run 9 result (user photo): cold init RC 0, POSTLINK DME FAILS 0, UTRL base accepted. **NOP OUT timed out on all 10 tries** (doorbell never clears), GPT RC 2.
- 2026-11-13 run 10: GPT read with DMA buffers in ABL's area (out-gpt2, sha256 7b925faa...). Result on screen not read yet.
- 2026-11-13 run 10 result (user photo): ABL UTRLBA = 0xF8CA8000 (inside abl@f8800000), DMA base set there. **NOP now completes** (no timeouts) but every try reports UFS RESP TYPE (not NOP IN), GPT RC 2. => **UFS DMA is fenced to ABL's area** (run 9 timed out with .bss buffers). Wrong response: suspect PRDT/response field granularity (byte vs DWORD).
- 2026-11-13 run 11: DWORD units + byte fallback (out-gpt3, sha256 33feb058...). Result on screen not read yet.
- 2026-11-13 run 11 result (user photo): **NOP OUT RC 0 with DWORD units** (UNITS: DWORD (STANDARD)). TEST UNIT READY rc 4, READ CAPACITY rc 4 (SCSI status != GOOD), GPT RC 3. => DWORD units confirmed. SCSI not ready: suspect fDeviceInit not done after the cold reset.
- 2026-11-13 run 12: + fDeviceInit handshake, sense report (out-gpt4, sha256 2a72795d...). Result on screen not read yet.
- 2026-11-13 run 12 result (user photo): SET fDeviceInit rc 5 (refused by the guard: a bug wrote the length over the query opcode/IDN). TUR status 0x02, **sense 02/04/02 = NOT READY, initializing command required**, which confirms fDeviceInit is the missing step. Fix committed but not run (the user paused testing here).
- 2026-11-13 run 13: XNU + shim UFS bring-up + patch 0094 (CI run 43546362373, sha256 009a492f...), rd=ufsroot0 read-only, panicreset=0. Result on screen not read yet.
- 2026-11-13 run 13 result (user photo): **the kernel reads UFS.** It loops on `BSD root: ufsroot0, major 1, minor 0` ->
  `hfs_ValidateHFSPlusVolumeHeader: unknown Volume Signature : 5951` -> `hfs_mountfs returned error=22` ->
  `cannot mount root, errno = 19` -> `mount(N) failed`. tegu_ufs took the host over in ABL's DMA area, found
  userdata in the GPT, and read the block at userdata+1024 (Android's metadata-encrypted data: same bytes on every
  try). Expected failure: userdata is not the iOS HFS+ root yet.
- 2026-11-13: **userdata flashed with the iOS 16.7.16 root** (ios-root-20H392.simg, 46/46 chunks OKAY,
  379 s; Android's data erased, approved by the user). userdata is 0x1b5e215000 bytes, type raw.
- 2026-11-13 run 14: full-boot kernel (CI run 43547559197, sha256 e1bbc429...): rd=ufsroot0 ufsrw=1 rootrw=1
  launchd_unsecure_cache=1 ignition_level=1 unentitled_ios_sim_launch=1 wdt_test=no_user_checkin cpus=1
  panicreset=0. Result on screen not read yet.
- 2026-11-13 run 14 result (user photo): **iOS root mounted read-write from UFS.** `TEGU UFS: DMA in the bootloader's
  area 0xf8ca8000-0xf8db8000 (non-cacheable)`, `taken over: IS 0x0 HCS 0xf ... BA 0x0:f8ca8000`, UIC errors all 0,
  `TEST UNIT READY ok with mode 0x6`, `"userdata" on LUN 0: first block 0x2561e6, 112098 MiB, read-write`,
  `BSD root: ufsroot0`, `TEGU LOG: console log to the last 4100 KiB of the partition`, `hfs: iOSRoot:
  hfs_recording_init: creating the hotfile btree`, `hfs: created HFBT on iOSRoot`, `SMP --- sample 0`. Next: launchd.
- 2026-11-13: **boot_a and boot_b flashed with the full-boot image** (CI run 43547559197, sha256 e1bbc429...)
  at the user's request, so the phone starts the port without a computer (ABL -> shim -> XNU -> iOS root on
  userdata). The bootloader and other partitions are untouched, and fastboot (Power + Vol Down) still works.
- 2026-11-13 run 14/15 (user photo, boot from flash): **launchd runs its boot tasks**: usermanagerd, dirs_cleaner,
  `launchd logging initialized`, xpcroleaccountd, init_featureflags, auearlyboot (`No Early Boot Accessories ...
  Exiting Early Boot`), tzinit (`Bad zoneinfo link: No such file or directory`, first-boot noise), FinishRestoreFromBackup,
  finish_demo_restore, systemstats, prng_seedctl (`failed to load kernel prng seed: ... No such file or directory`,
  first-boot noise), launchd_cache_loader (`Found valid port: 7683 Valid: 1`). The stall comes after that, cause unknown.
- 2026-11-13: boot_a/boot_b reflashed (sha256 d6dbdde9...): same CI kernel (sha256 139ce076...), boot-args plus
  tegusample=launchd,launchd_cache_lo,backboardd,SpringBoard to see where startup stalls after launchd_cache_loader.
  The shim is the local aarch64-elf build. From now on the user wants flashed boot images, not RAM boots.
- 2026-11-13 run (sampler build, flashed): **SMP SpringBoard shows**: SpringBoard runs. Left on overnight: still only
  kernel text, no iOS screen visible (the console draws over any GUI in that build).
- 2026-11-14: boot_a/boot_b reflashed (sha256 93e73894...): same kernel + tegufb_noconsole=1, so the console stops
  drawing at the first GUI swap and an iOS frame would show cleanly.
- 2026-11-14 run (tegufb_noconsole=1 build, flashed): backboardd ran its IOKit lookups (IOK lines), then the
  **kernel console stopped drawing and the screen went black**. With tegufb_noconsole=1 that only happens on the
  first GUI swap, so **backboardd presented its first frame on caiman** (black). Waiting to see if a logo or
  progress UI follows.
- 2026-11-14: after the black frame, the console showed Skywalk lines (`nexus register ... identityservicesd[52] ...
  nxprov create`): daemons keep running, no panic.
- 2026-11-14: boot_a/boot_b flashed with CI run 43590221176 (sha256 9e90845b...): patch 0095 = iPhone X logical size
  (1125x2436) on the 1280x2856 panel + status overlay band (SW/PR/surface + last 10 console lines).
- 2026-11-14: **🍎 MILESTONE: APPLE LOGO ON THE PIXEL 9 PRO.** With 0095 (iPhone X logical size 1125x2436 centred
  on the 1280x2856 panel) backboardd renders and presents the Apple logo, the first iOS-drawn image on caiman.
  The earlier black frame came from iOS being told the panel was 1280x2856, a size no iPhone has.
- 2026-11-14: after the Apple logo the screen faded in dark steps to black: iOS auto-locked the display
  (RequestPowerChange 0 -> 0079 fade). Patch 0096 keeps the panel on by default (tegufb_keepon=1) and counts
  the requests (OFF n on the status line).
- 2026-11-14: boot_a/boot_b flashed with CI run 43593729341 (sha256 ede60bdc...): 0096 keep display on +
  0097 GPIO keys (power gpa4-0, vol- gpa4-1, vol+ gpa6-2, active low, ADT /tegu-keys).
- 2026-11-14: stuck on the Apple logo for over an hour; SpringBoard and others crash-loop; clock reads 1969-12-31
  (no RTC driver). boot_a/boot_b flashed with CI run 43598687340 (sha256 fe12c593...): 0098 crash summary
  (per-process counts, last crash and signal, last exit reason) on the status band.
- 2026-11-14 crash-summary run (user photo): `SW 5 PR 3 S3 1125x2436 OFF 1`, `CRASH 11 SpringBoard x9 driverkitd x1 s...`,
  `LAST searchd sig 6`, `searchd: (none)`. **SpringBoard crash-loops** (9x) after backboardd drew the logo (5 swaps).
  Its signal and reason are not shown yet (the band showed only the last crash, searchd).
- 2026-11-14: boot_a/boot_b flashed with CI run 43603082354 (sha256 4c11d0be...): 0099 per-process crash signal + heap-scan exception text.
- 2026-11-14: **SpringBoard fix batch flashed.** userdata = image with caiman-springboard-tweaks.py (PixOS fixes:
  BSUIVibrancyEffectViewDisabled, 48 HEIC wallpapers -> PNG + 18 main.caml, ExtensionKit
  enforce_xpc_cache_code_signing off, 32 staged apps -> /Applications, device name), 46/46 OKAY, 356 s.
  boot_a/boot_b = local pack (sha256 b071af83...): CI kernel run 43603082354 + ADT with the real D22AP /product
  node (iPhone X identity, from the IPSW DeviceTree.d22ap.im4p; not in git) + shim UFSINIT.
- 2026-11-14: **🎉 MILESTONE: iOS BOOTS PAST THE APPLE LOGO ON THE PIXEL 9 PRO** (user report), with the SpringBoard
  fix batch: real D22AP /product (iPhone X identity) + PixOS tweaks (vibrancy off, PNG wallpapers, ExtensionKit
  flag, stock apps). Boots standalone from boot_a/boot_b + userdata.
- 2026-11-14: boot_a/boot_b flashed with the clean boot (local pack sha256 cfb22ae6..., CI kernel run 43615454284):
  0100 tegufb_quiet + tegutime=1794673808 + IORTC published (no 30 s wait), shim QUIET=1, status band and sampler
  off, kprintf spam off. ADT with D22AP /product.
- 2026-11-14: boot_a/boot_b flashed with the 8-core build (sha256 faa92cf6...; same as the clean boot but cpus=8).
  Fallback if it hangs: out-clean (cpus=1, sha256 cfb22ae6...).

## 2026-12-06: full screen, 60 fps cap lifted, no log overlay, touch driver (branch `fullscreen-touch`)
Reported on the 8-core clean-boot build: slow, logs covering the screen, no touch, weak graphics,
wrong screen size, low fps. Causes found in the code and the fixes:
- **Low fps:** AppleCLCD copied frames to the panel on a timer whose default (`tegufb_hz`) was **10 Hz**.
  0101 makes it 60 Hz.
- **Screen size:** iOS draws the iPhone X canvas (1125x2436), which was copied 1:1 into the middle of the
  1280x2856 panel (77 px bars at the sides, 210 px top and bottom). 0101 scales it to 1280x2772, leaving
  42 px bars top and bottom (`tegufb_scale=0` restores the old copy).
- **Logs on screen:** `tegufb_quiet` only muted `printf` (`_cnputs`). `kprintf` goes `PE_kputc` -> the
  `tegu-fbcon` serial device and was still drawn over iOS, since `debug=0xc` has DB_KPRT (0x8). 0101
  mutes fbcon too, and CI now uses `debug=0x4`.
- **Slow:** besides the above, CI drops the per-boot diagnostics (`teguiolog=- teguscan=- tegusample=-`).
- **No touch:** the only touch driver was the Xiaomi phone's Qualcomm one. 0102 adds the Synaptics S3908TG
  on USI20 SPI (0x111d0000), reset gpp1-1, attention gpn0-0, ADT `/tegu-touch`. **Untested on hardware.**
  Its known risk: the touch rails (S2MPG14 LDO25M/LDO4M) sit behind ACPM, which we can't drive yet, so
  touch only works if ABL leaves them on. The log (`TEGU TOUCH:` lines) says which step failed.
  Boot-args for quick fixes without rebuilding the kernel: `tegutouchflip=` (1 mirror x, 2 mirror y,
  4 swap), `tegutouchblind=1`, `tegutouchcfg=0`, `tegutouch=0`.
- **GPU:** there is no GPU driver; CoreAnimation renders on the CPU. Not changed here (see the
  Pixel 7 Pro port's Mali-G710 + panfrost work for the route).

CI now builds `caiman-fast.img` (cpus=8, touch) and `caiman-safe.img` (cpus=1, touch off). The
`/product` node needs `research/d22ap.adt`, packed locally only (no Apple software on GitHub); the CI images lack it.

### 2026-12-07: first boot of this branch, iOS root built on Linux
userdata flashed with the Linux-built root (48/48 chunks, 440 s). The full-screen 8-core boot
panicked: `panic(cpu 1 ...): Kernel data abort`, shortly after `TEGU FB` started the scaled
1280x2772 output. ("handshake structure not initialized" after it is only the shmem coredump stage.)
The user recalls the same panic from earlier 8-core runs: **cpus=8 panics; use cpus=1.** The CI
fast image is now cpus=1. Multi-core needs its own investigation.

**Cause (same day):** a 4x panic font made pc readable: `pe_init_fiq+0x14c`, the GICR_TYPER read in
`find_gicr_pe_base`, at GICR + 0x1c0000. TEGU.h steps redistributors by 0x40000, but zumapro's frames
are 0x20000 (no vLPIs), so a secondary core only saw cores 0/2/4/6 and ran off the end. cpus=1 never
walks the list. Patch 0103 takes the stride from GICR_TYPER.VLPIS (as Linux); CI fast is cpus=8 again.
Verified on the phone 2026-12-07: cpus=8 boots past the old panic point (no panic).

### BLOCKER (2026-12-07): backboardd stops early, no Apple logo (3 boots, then route switched)
The Linux-built root boots on 8 cores past the GIC fix, launchd starts the usual daemons, then nothing
changes: no Apple logo, SpringBoard is never exec'd, and `TEGU HID ... (0 clients)` shows nobody
listens to the keys. Boots, all RAM-only:
1. **Logs until the logo** (`tegufb_noconsole=1`): the log never stops, so backboardd never presented.
2. **Exit trace** (0104): no `exit` lines at all. Nothing crashes or restarts.
3. **Touch off, 1:1 copy** (`tegutouch=0 tegufb_scale=0`, 4x text): same stop. Not touch, not scaling.
4. **IOKit trace** (`teguiolog=backboardd`): **no IOK lines**. In November backboardd's IOKit lookups came
   first; now it stops before any of them.

Ruled out offline: HID/UFS diffs (coordinates only), root file owners (/var/mobile 501, 9,275 files of
501), tweak scripts (unchanged since November except the HEIC converter). The November macOS-built root
is not on this PC. Remaining difference: the root's files were written by Linux hfsplus.

**Route now:** 0105 makes `tegusample=backboardd` print, 90 s after start, what each backboardd thread
waits on (pid, name, launchd service) with library+offset frames, readable off the screen. Longer term,
the Pixel 8a port boots Apple's untouched APFS volume with its own XNU APFS driver
(oosexgang/hakios-xnu-kernel `fs/apfs`), which would remove the HFS+ rebuild altogether.

**2026-12-08: not stopped, very slow (sampler boots, Pixel 9 Pro caiman, cpus=8, RAM-only).**
The first two sampler boots ended in the sampler's own panic (`turnstile_is_send_turnstile() called
outside of kernel debugger context`, turnstile.c:214, from `kdp_turnstile_fill_tsinfo`); 0105 no longer
uses it and also reads user stacks only after `task_unlock`. 0106 lists processes and says when a name
is not running. The third boot ran 12+ minutes without a panic and showed:
- at 45 s only `launchd` and `kernel_task` exist (`SMP backboardd: not running`);
- launchd runs its boot tasks one at a time and slowly: `data-protection` at 05:06:22 execs `seputil`,
  the next tasks (`dirs_cleaner`, `xpcroleaccountd`, `init_featureflags`) follow at 05:07:41..44
  (about 80 s in seputil, presumably waiting for a SEP that is not there);
- after them launchd execs the daemons, `backboardd` and `SpringBoard` among them (sample 4, about 4.5 min);
- `SMP backboardd[56] 1 threads` in samples 4 and 5, still in dyld (`dyld+0x5bd34 ...`), wait `kmutex`,
  different frames each time: moving, but slowly. No Apple logo seen.

So the earlier "stop" was the boot being slow everywhere. Suspect: `tegu_ufs.c` serves one command at a
time under one mutex, polled, through an uncached bounce buffer, while dozens of daemons start (the Pixel 8a
port keeps up to 32 commands in flight and serves read-ahead from worker threads). 0107 prints per sampler
pass the UFS command count and times, the wait for the driver's lock, and how long a 1 ms sleep takes, to
tell storage from timers on 8 cores. Not booted yet.

### BLOCKER (2026-12-07): touch SPI has no clock. 3 attempts, parked
RAM-only probes (`fastboot boot`, read-only cmdline, `tegutouchdelay=3`) on the phone:
1. **Probe 1, driver as written:** `SPI timeout, 0 of 4 bytes (status 0xc0)`. The TX FIFO holds 3 and never
   drains, RX 0, so the SPI bit clock isn't running. The keys still started.
2. **Probe 2, ungate USI2 in CMU_HSI0** (MUX 0x1100101c, DIV 0x1100181c, QCH 0x110030cc, USER
   0x11000680, from the stock `cmupmucal.ko` register table at .data 0x11c8, 80-byte entries):
   `USER 0x10->0x10 MUX 0x0->0x0 DIV 0x0->0x0 QCH 0x2->0x6`. The manual/CG bits (20/21/28) don't exist
   there; only QCH took the write, so CMU_HSI0 is powered and writable. **Attention reads 0 as found:
   the S3908 is powered** (the rails are not the problem). Same SPI timeout.
3. **Probe 3, USER mux to OSCCLK** (MUX_SEL bit 4 = 0, so CMU_TOP is no longer in the path):
   `chip silent after reset`. No change.

Android side: `/sys/kernel/debug/clk` names the chain (GATE_HSI0_USI2_USI, VDOUT_CLK_HSI0_USI2_USI,
UMUX_CLKCMU_HSI0_*), but all enable counts are 0 when idle (the driver enables them per transfer).
**Reading `clk_summary` reboots the phone** (it reads powered-down CMUs); don't.

Next routes, not tried: (a) dump the live CMU_HSI0/USI2 registers in Android *during* a touch, e.g.
from a kernel module (needs a module-signing route on GKI) or with a scope-free `clk_prepare_enable`
on GATE_HSI0_USI2_USI followed by register reads through a debug path; (b) check whether the USI2
IP is held in reset by a SYSREG_HSI0 or PMU bit (the USI_CON reset bit reads back, but a block-level
reset would look the same as no clock); (c) the HSI0 power domain may need its PMU/ACPM handshake
before the IP clock gates open. `tegutouch=1` stays in the fast image: the driver gives up quietly
after its log lines and costs nothing.

**Probe 4 (2026-12-07), from the Pixel 8a port** ([Martinvlba/hakios-devices-akita](https://github.com/Martinvlba/hakios-devices-akita),
`drivers/input/hakios.akita_touch.c`, zuma; its touch works): the manual-gate bits are in CMU_HSI0's GATE bank, not in
MUX/DIV, and the stock cmupmucal tables list no gate registers for any block. akita holds RSTNSYNC/IPCLK/PCLK/USI2 gates
(0x110020bc, 0x110020fc, 0x11002100, 0x11002120) at MANUAL|CG_VAL and sets MUX_USI2 = 1 (crystal), DIV = 0. Our MUX/DIV
addresses are identical to zuma's, so patch 0102 now does the same and logs the gates' values before and after.
