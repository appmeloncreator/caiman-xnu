# iOS 16 on caiman: Mali GPU acceleration and Android/iOS dual boot

Base: this repository's `main` (xnu-8796 + patches 0001-0100): boots to past the Apple logo on the Pixel 9 Pro,
UFS root, Synaptics S3908 touch and keys. Only published methods and code are used; nothing is bypassed.

## 1. GPU: Mali-G715 (Tensor G4) with Metal

The Pixel 9 Pro's GPU is a Mali-G715 (Valhall v11, CSF command-stream front end). Published pieces:

| Piece | Source | Notes |
|---|---|---|
| CSF kernel driver for XNU | [Ken-u/Mali](https://github.com/Ken-u/Mali) | Mali-G610 (v10.8) on RK3588: power, CSF firmware/MCU, MMU, command-stream groups, Panthor-style user client. Port to G715 (v11): register differences follow Linux panthor's Gx15 support (Arm, 2025). |
| Metal over Vulkan | [Ken-u/MaliMetal](https://github.com/Ken-u/MaliMetal) + [steelbrain/metal2vulkan](https://github.com/steelbrain/metal2vulkan) | PanVK (Mesa) cross-built for arm64-apple-ios, libdrm stand-in, backboardd Metal plug-in. Mesa lists Mali-G715 (v11) with Vulkan 1.4. |
| GL fallback / reference stack | [N1709/z3sios](https://github.com/N1709/z3sios) (MIT) | Working Metal on Mali-G77 (job-manager, Panfrost UAPI): RedwoodMetal plug-in, AIR->NIR, EAGL over OSMesa. |
| Mali-G715 MMIO, IRQs, power on Tensor | [x-eon-max/hackios-shiba-lab](https://github.com/x-eon-max/hackios-shiba-lab) `zuma-gpu.dtsi` (Tensor G3, same GPU family); Google's zumapro device tree | caiman values must be read from the phone's own DTB. |

Firmware `mali_csffw.bin` is read from the phone's own vendor partition at build time; it is never committed.

Steps: (a) G715 GPU_ID + power (`mali=1`), (b) CSF firmware + MCU (`mali=2`), (c) command streams and a
compute job, (d) PanVK + MaliMetal, (e) backboardd on Metal.

## 2. Dual boot: Android stays, iOS beside it

Published layout (z3sios, Galaxy S20 Ultra): the iOS boot image in a spare boot partition, the iOS read-only root
in the unused tail of `super`, iOS `/private/var` in its own region; Android keeps its partitions and data.

caiman plan:
- Android on slot A (`boot_a`, `init_boot_a`, `vendor_boot_a`), untouched.
- iOS shim + payload in `boot_b`. Switching: `fastboot --set-active=b` / `=a`, or from rooted Android
  `bootctl set-active-boot-slot`. A small chooser (volume key at shim start: up = iOS, else jump back to slot A)
  is the target interface.
- iOS root: the unused tail of `super` if large enough (measure: `lpdump` end of the last extent vs partition
  size); otherwise a slimmed read-only APFS root as z3sios does (2.3 GiB). iOS `/private/var`: needs its own
  region; userdata stays Android's.

Needs from the phone (stock Android, root): `lpdump`, the `super` size, `/sys/firmware/devicetree/base/gpu*`, and
`/vendor/firmware/mali_csffw.bin`.

## 3. Apple services

Not planned. Every published port that discusses it (HackiOS, z3sios) reports that activation, Apple ID, iCloud,
the App Store and FairPlay need a genuine Apple device identity and a Secure Enclave; making them work would mean
impersonating an Apple device, which this project does not do. Open alternatives (Sileo, open-protocol mail/
calendar accounts) are fine.
