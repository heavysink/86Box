# Roland SCC-1

Select **Roland SCC-1** as the MIDI output device on an ISA machine. This
uses the ROM-backed Nuked-SC55 CM-300/SCC-1 core, independently of the
Sound Canvas CLAP backend. It also supports a complete SCC-1A ROM set.

Switch to or from SCC-1 in Sound settings. Applying this change requires a
hardware reset, so the live MIDI menu disables those switches.
Selecting SCC-1 checks and locks **Standalone MPU-401**. Switching to another
MIDI output restores the previous checkbox setting, even after reopening
the VM. Older configurations with the MPU already enabled are treated as
an explicit choice to keep it enabled.

Configure the interface for one of `330h`, `332h`, `334h`, or `336h`, and IRQ 2, 3, 4, 5,
6, or 7. Defaults are `330h` and IRQ 2. The existing intelligent MPU-401
implementation also provides UART mode. IRQ 2 is routed to IRQ 9 on AT
machines by the existing PIC implementation. Avoid assigning another
sound card's MPU-401 to the same ports.

The settings are stored under `[Roland SCC-1 MPU-401]` using `base`, `irq`,
and `receive_input`. Selecting `midi_device = scc1` also enables this
interface when loading a hand-written configuration. Invalid SCC-1 jumper
values fall back to the factory defaults. MCA-only machines cannot use the
SCC-1.

## ROM installation

In **Sound**, select **Roland SCC-1** and click the configure button next to
MIDI output. Set **ROM folder** to the directory containing all five files.
This saves `rom_path` in `[Roland SCC-1]` for that machine. Leave it blank
to search `sound/roland/scc1/` under the usual 86Box ROM roots.

| Filename | Size | Contents |
| --- | ---: | --- |
| `cm300_rom1.bin` | 32,768 bytes | H8/532 internal MCU ROM |
| `cm300_rom2.bin` | 262,144 bytes | External program ROM |
| `cm300_waverom1.bin` | 1,048,576 bytes | R15279806, GS.A |
| `cm300_waverom2.bin` | 1,048,576 bytes | R15279807, GS.B |
| `cm300_waverom3.bin` | 1,048,576 bytes | R15279808, GS.C |

Supported program/MCU pairs:

| Model | Internal MCU | External program |
| --- | --- | --- |
| SCC-1 v1.10 | R15199774 | R15279809 |
| SCC-1 v1.20 | R15199774 | R15279812 |
| SCC-1A | R00128523 | R00128567 |

The synthesizer starts only with a complete recognized set. Sizes and SHA-256
hashes must match the upstream CM-300/SCC-1 definitions. Sample ROMs must
remain in their original physical dump format; the loader decodes their
address/data wiring. ROM images are not distributed with the code.

Internal MCU SHA-256 hashes:

- R15199774: `72ed35481efbf25b3c492b83183655d17a3b266ecb30ffbc6dc977e6a8d261b2`
- R00128523: `9ec66abb5231b6c6f46f48b33d5412703041037d69a6803626ac402f25552af2`

### Supplied archive findings

`Roland SCC1-SCC1A_Roms.zip` contains all three supported external program
ROMs and all three sample ROMs, but neither internal MCU ROM.
`Roland SCC1 Control Rom.zip` contains the SCC-1A external program ROM,
identical to R00128567; it is not an internal MCU dump.
`Roland SCC1-Card.zip` contains a duplicate of the GS.A sample ROM.

`cm300.zip` supplies the same SCC-1 program/sample ROMs plus the 4 KB
R15239182. That 4 KB image cannot replace the 32 KB H8 ROM.
`sc55.zip` contains R15199778 and a complete SC-55 v1.21 set. R15199778
boots and produces note audio with that SC-55 set, but failed to boot with
each of the three supplied SCC-1/SCC-1A program ROMs in the CM-300 model.
It is therefore not accepted as an SCC-1 replacement.

The later `roland_SCC-1A(mcu).rar` contains the correct R00128523 internal
MCU ROM. `roland_scc-1a Rxxx.rar` contains a complete SCC-1A set: R00128523,
R00128567 and all three GS sample ROMs. Every file matches the upstream
SCC-1A hashes. Neither new RAR contains R15199774. `Roland SCC55_IC23.zip`
contains the SC-55 external program ROM R15209363, not an SCC-1 MCU.

`scc1.rar` is the utility disk, including CHKSCC, MPUPLAY, SCMODE and MIDI
demos. These utilities are not ROMs and are not required by the backend.

## Implementation and validation

The core is vendored from jcmoyer/Nuked-SC55 at revision
`b75cfc2e2ccd6b4f4a61c872acc61e7fe3bf24f4`, under GPL-2.0-or-later.
Only the core and SCC-1 adapter require C++23. No plugin installation,
network access during builds, or additional runtime library is needed.

The MIDI adapter streams raw guest bytes into the MCU UART. It advances
the synthesizer to each MPU transmitter deadline (320 µs per byte) at
64 kHz PCM resolution. The MIDI audio stream still receives 640 stereo
frames per 10 ms block. A full UART preserves unread bytes and drops
new guest bytes.

Host resets and All Notes Off wait for a guest message boundary, including
the end of a SysEx transfer. If the guest resumes with running status, the
adapter restores the channel status before the next data byte. Realtime
bytes can pass through at any point. If a guest leaves a message unfinished,
host commands can remain pending until the guest completes a message.
The bounded host queue drops whole MIDI messages on overflow. The first
overflow in either queue is logged once per device start.

The SCC-1 manual's signal diagram (p. 12) shows MPU output feeding the
GS section and external MIDI OUT. Only external MIDI IN feeds the MPU.
The MIDI implementation chart marks System Exclusive transmission with ×.
The H8 can finish an internal GS data request (RQ1) without stalling
playback. Its reply is not routed to the guest.

With external MIDI control enabled, Start and Continue start playback
and Stop ends playback and recording. The MPU forwards each transport
byte once when realtime output is enabled.

If the core stops or PCM output stalls, 86Box logs the error and displays
one alert. Use **Tools > Sound > MIDI output device > Restart device** to
restart the synthesizer while the guest keeps running.

Build and run the focused tests:

```sh
cmake --build build --target scc1_tests 86Box
ctest --test-dir build -R '^SCC1\.' --output-on-failure
```

Tests use synthetic H8 firmware without copyrighted ROMs. They cover ROM
size and identity rejection, PCM ROM wiring, 16-bit stereo output, audio
cadence, raw MIDI, UART overflow, core-fault containment, ISA eligibility,
mandatory independent MPU selection, all 24 jumper combinations,
intelligent-mode version queries, UART note delivery and invalid jumper
fallbacks. The full application was also built on Linux.

An optional real-ROM test exercises the actual backend, independent MPU-401
UART, H8 firmware and PCM output. `SCC1_ROM_DIR` names a directory containing
the five `cm300_*.bin` files listed above; without it this test is skipped.

```sh
SCC1_ROM_DIR=/path/to/roms/sound/roland/scc1 \
    ctest --test-dir build -R '^SCC1\.' --output-on-failure
```

The supplied SCC-1A set passed this test on 2026-12-22. After a master
volume RQ1, the MPU still accepted external MIDI input and the synthesizer
played a sustained organ note at 64 kHz. Measured AC RMS was 0.00000000
at idle, 0.01506605 during the note and 0.00000000 after GS reset.
AC measurements exclude the core's constant idle DAC offset.

### DOS utility compatibility

The supplied utility disk was tested on 2026-10-12 under MS-DOS 6.22 on an
emulated HP Vectra 486N with the SCC-1A ROM set. Guest input used the normal
keyboard path. Audio was captured at the OpenAL submission boundary. This
guest test found and fixed a ROM-loading defect: filenames passed to
`rom_fopen` need the `roms/` prefix to search the configured ROM directories.
The unit-test ROM loader now enforces that requirement.

| Port / IRQ | CHKSCC 2.01 detection | MPUPLAY reset/setup files | SCMODE 1.0 GS / MT32 |
| --- | --- | --- | --- |
| 330h / 2 | Pass | Pass on clean boot | Pass; see cascade caveat below |
| 332h / 3 | Pass | Pass | Pass |
| 334h / 4 | Pass | Pass | IRQ autodetection fails |
| 336h / 5 | Pass | Pass | Pass |
| 330h / 6 | Pass | Pass from RAM disk | IRQ autodetection fails |
| 332h / 7 | Pass | Pass | Pass |

These six guest configurations cover every supported port and IRQ, not all
24 combinations. The device-level tests cover all 24 combinations.
Each CHKSCC run reported the configured IRQ and `MPU check OK!`.
At 330h/IRQ2, CHKSCC's demo and MPUPLAY's `DEMO1.MID` produced nonconstant
PCM audio and stopped with Escape. CHKSCC's GS reset and MT-32 simulation
send screens also completed. That initial run sampled the demos.

MPUPLAY completed `GS_RESET.MID` and `MT32EMUL.MID` using explicit jumper
arguments, for example:

```text
MPUPLAY -I3 -P332 GS_RESET.MID MT32EMUL.MID
MPUPLAY -I3 -P332 DEMO1.MID
SCMODE -p 332 gs
SCMODE -p 332 mt32
```

SCMODE returned errorlevel 0 for both modes at IRQ 2, 3, 5 and 7. Its
documentation lists only those IRQs; autodetection at IRQ 4 and 6 returned
errorlevel 1 with `Could not autodetect IRQ.` Use CHKSCC or MPUPLAY's mode
files at those IRQs. IRQ 6 conflicts with the floppy controller: a
floppy-based MPUPLAY run stalled, while the same files completed from a
DOS RAM disk.

SCMODE also leaves the master PIC's cascade IRQ masked when using IRQ 2
on this AT guest. The measured master/slave masks changed from `00h/99h`
to `04h/99h`. A subsequent MPUPLAY run reported `Interrupt Level is wrong !`.
Restoring only the cascade mask bit to its prior value allowed both MIDI
files to complete without rebooting. Prefer IRQ 3, 5 or 7 when mixing these
utilities, or reboot before MPUPLAY after SCMODE at IRQ 2. The emulator
preserves the guest's PIC writes rather than overriding this utility behavior.

Selecting SCC-1 also normalized `mpu401_standalone = 0` to `1` in the running
guest configuration. No ROMs, DOS images, utility executables or MIDI demo
files are included in the repository.

### Full-song playback on upstream 0a8c8fea6

On 2026-12-22 the Linux build passed 30 SCC-1 tests with SCC-1A firmware
available, plus the MIDI handler and two related MPU regression tests.
The timing and firmware tests advance the actual MIDI transmitter timer.
They cover 320 µs byte deadlines, a full transmit queue and reset with
bytes still pending.

MPUPLAY ran each of the six supplied demos separately to completion on an
AMI 486 CS4031 under MS-DOS 6.22 at 330h/IRQ2. A test build recorded MPU
transmit calls and 64 kHz stereo samples before host mixing. Each song's
note-on count matched its MIDI file (9,952 total). All six captures returned
to silence and none clipped. MPUPLAY returned a nonzero DOS errorlevel
after each song without printing an error, so the exit status alone does
not establish successful playback.

DEMO2.MID (B.Y.T.) originally played at 100 BPM because the MPU interpreted
the opening conductor SysEx payload as timing data and lost the initial
tempo command. The conductor now consumes each DFh payload through EOX
before reading the next timing byte. At 120 ticks per quarter the SCC-1
allows up to 240 BPM so MPUPLAY's 230 BPM command is not capped at 208.
This limit is a compatibility choice, unverified on physical hardware.

The corrected run matched all 1,925 DEMO2 note-on pitches in order. The
first-to-last note-on interval fell from 151.46 to 66.36 seconds, compared
with 66.316 seconds computed from the MIDI tempo map. The complete MIDI
file lasts 81.28 seconds including the introduction and final sustain.
All six demos matched their note-on pitch sequences.

After the transport and byte timing fixes, a full run of all six demos
matched the 19,904 expected note events, including MPU retriggers.
The MCU UART had consumed each timed byte before the next arrived.
MPUPLAY also played a short test file on all 24 port and IRQ combinations,
using a RAM disk for IRQ 6. SCMODE and MPUPLAY completed both mode changes
at 332h/IRQ3.

Original SCC-1 firmware remains unverified because R15199774 is absent
from the supplied archives. PCM measurements do not establish instrument
accuracy. Physical hardware was unavailable for comparison.

See the [Roland SCC-1 Owner's Manual](https://theretroweb.com/expansioncard/documentation/roland-scc-1-6784d7e434969197043274.pdf),
pages 12 and 22 and the MIDI implementation chart.
