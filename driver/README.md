# BD DPI mouse driver (our own)

A small KMDF mouse filter driver that scales every relative mouse move at the
driver level, so the DPI stages and X/Y sensitivity of BD DPI also work inside
games and Android emulators (BlueStacks, MSI App Player) that read raw input.

Status: **source only, not signed yet.** Until it is signed by Microsoft, BD DPI
uses the signed Raw Accel driver for Game mode. When this driver is signed, it
replaces Raw Accel behind the same Game mode switch in the app.

## Files

| File | What it is |
| --- | --- |
| `bddpi-mouse/bddpi_mouse.c` | the driver: mouse class upper filter + control device `\\.\BDDpiMouse` |
| `../src/bd_driver_io.h` | what the app and the driver share: device name, IOCTLs, the scale packet |
| `../src/bd_driver_install.h` | install / remove from the app (admin): copy the .sys, create the service, add the class filter |
| `build-driver.bat` | builds `out\bddpi_mouse.sys` with the Windows Driver Kit |

## How it works

1. Installed as an upper filter of the mouse class, before `mouclass`.
2. When the class driver connects to a mouse (`IOCTL_INTERNAL_MOUSE_CONNECT`),
   the filter keeps the class driver's callback and puts its own in between.
3. Each batch of packets goes through `BdServiceCallback`: every relative move
   is multiplied by the scale (16.16 fixed point, remainder carried so slow
   movement stays smooth). Absolute moves (tablets, touch, remote desktop) are
   left alone. Then the packets go on to the class driver.
4. The app sends a new scale with `IOCTL_BDDPI_SET_SCALE`. It applies to the
   next packet, with no delay (Raw Accel waits one second per change).
   Values are clamped to 0.05x - 20x, so the mouse can never become unusable.
   Until the app sends a scale, and when it sends "disabled", moves pass
   through unchanged.

## Build

1. Install Visual Studio Build Tools (C++ x64) and the Windows Driver Kit
   matching the installed Windows SDK.
2. Run `driver\build-driver.bat` -> `driver\out\bddpi_mouse.sys`.

## Test (only on a test PC or a virtual machine)

An unsigned driver loads only with test signing on:
`bcdedit /set testsigning on` (admin), restart (Secure Boot may need to be off).
Then install it from the app or with the functions in `bd_driver_install.h`,
restart, and check the pointer and a game.

**Important:** a mouse class filter that fails to load can stop the mouse from
working after a restart. Always test on a machine you can fix with the
keyboard (remove `bddpimouse` from `UpperFilters` of the mouse class key
`HKLM\SYSTEM\CurrentControlSet\Control\Class\{4d36e96f-e325-11ce-bfc1-08002be10318}`).
Never ship an unsigned or untested build.

## Sign for everyone

Windows 10 and 11 load only drivers signed through Microsoft:

1. Buy an EV code-signing certificate (about 250-400 USD a year).
2. Register in Microsoft Partner Center (Hardware Dev Center) with it.
3. Package `bddpi_mouse.sys` (+ an INF and catalog) as a CAB, sign the CAB with
   the EV certificate, and submit it for attestation signing.
4. Microsoft returns the signed driver; ship that file with BD DPI.

Copyright (c) 2026 Jamil Hussain (JH Farhan), BDCoder AI. All rights reserved.
