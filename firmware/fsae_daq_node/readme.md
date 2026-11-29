# fsae_daq_node — LAN8651 10BASE-T1S DAQ node firmware

Firmware for the Formula SAE DAQ node on the **NXP FRDM-MCXN947** (Cortex-M33 core 0, FreeRTOS).
The node talks to a **Microchip LAN8651** 10BASE-T1S MAC-PHY over SPI, using Microchip's
[OA-TC6 library](https://github.com/MicrochipTech/oa-tc6-lib) (included as a Git submodule).

## Status

| Milestone | State |
|---|---|
| LPSPI6 bring-up, OA-TC6 integration | Working on hardware |
| Read `OA_ID`, `OA_PHYID`, `DEVID`; identify LAN8651 rev 2 | Working on hardware |
| TC6 register init (`TC6Regs_Init`), PLCA, Ethernet frame TX/RX | Not started |
| lwIP network interface + UDP telemetry | Not started |

The project was created from the NXP `lwip_ping_freertos` SDK example. lwIP and the
on-board ENET/LAN8741 support are still enabled in the configuration (they will be
replaced by a LAN8651 network interface); the application does not use them yet.

## Hardware connections

| Signal | MCXN947 pin | Function | Notes |
|---|---|---|---|
| SPI SDO (MOSI) | P3_20 | FC6_P0 / LPSPI6 | |
| SPI SCK | P3_21 | FC6_P1 / LPSPI6 | |
| SPI SDI (MISO) | P3_22 | FC6_P2 / LPSPI6 | |
| SPI CS_N | P3_23 | FC6_P3 / LPSPI6 PCS0 | Held asserted for the whole TC6 transaction |
| RESET_N | P1_3 | GPIO1_3 output | Driven high (released) at start-up |
| IRQ_N | P5_7 | GPIO5_7 input | Polled (no interrupt yet) |

SPI settings: 1 MHz, mode 0 (CPOL=0, CPHA=0), 8-bit frames, PCS0 active low,
clocked from FRO 12 MHz.

Pin muxing is defined in `fsae_daq_node.mex` (MCUXpresso Config Tools, Pins v17) and
generated into `frdmmcxn947_cm33_core0/freertos/pin_mux.c/.h`. Edit the `.mex` with the
Pins tool and regenerate, rather than hand-editing `pin_mux.c`.

## Source layout

| Path | Purpose |
|---|---|
| `lwip_ping_freertos.c` | `main()`: board init, LPSPI6 + GPIO init, creates the LAN8651 FreeRTOS task |
| `lan8651/lan8651_port.c` | OA-TC6 platform callbacks (SPI transfer, ticks, events) and the ID probe |
| `lan8651/tc6-conf.h` | OA-TC6 configuration (copy of `libtc6/cfg-example/tc6-conf.h`, with `TC6_ASSERT` mapped to `assert`) |
| `third_party/oa-tc6-lib/` | Microchip OA-TC6 library (Git submodule — do not edit) |
| `frdmmcxn947_cm33_core0/` | Board files: clocks, pin mux, `hardware_init.c`, board-level `prj.conf` |
| `CMakeLists.txt`, `Kconfig`, `prj.conf` | MCUXpresso SDK CMake/Kconfig project files |
| `CMakePresets.json` | `debug` / `release` presets (loads your local `mcux_include.json`) |
| `*.example` | Templates for the machine-specific files listed below |

Important SPI detail: `TC6_CB_OnSpiTransaction()` uses
`kLPSPI_MasterPcs0 | kLPSPI_MasterPcsContinuous` so chip select stays asserted for
the entire TC6 transaction. Register reads failed without `PcsContinuous`.

## Required tools

| Tool | Version used |
|---|---|
| MCUXpresso SDK for FRDM-MCXN947 (west-based `mcuxsdk`) | 26.09 (`26.9.0`) |
| Arm GNU Toolchain (`arm-none-eabi`) | 14.2.rel1 |
| CMake / Ninja | 3.30.0 / 1.13.2 (installed by MCUXpresso Installer) |
| MCUXpresso for VS Code extension | 26.9.x (project file format 25.3) |
| Python venv with `west` | from MCUXpresso Installer (`~/.mcuxpressotools/.mcux-venv-3.12`) |
| Debug probe | On-board MCU-Link (LinkServer) |

The MCUXpresso Installer puts the toolchain, CMake, Ninja and the Python venv under
`~/.mcuxpressotools/`. Folder names include the host platform (for example
`darwin-arm64`). On Windows or Linux, adjust the paths below to match your machine.

## Getting started on a fresh clone

### 1. Clone with the submodule

```sh
git clone --recurse-submodules <repo-url>
# or, if already cloned:
git submodule update --init --recursive
```

If the submodule is missing, CMake stops with
`OA-TC6 library not found ... git submodule update --init --recursive`.

### 2. Install the SDK and tools

Install the tools above with the MCUXpresso Installer, and install the FRDM-MCXN947
SDK 26.09 (for example through the MCUXpresso for VS Code extension). Note the
**SDK workspace folder**, which is the folder that *contains* `mcuxsdk/` (and `manifests/`).

### 3. Create the local configuration files

These files contain absolute paths for your machine, so they are git-ignored and **not**
in the repository. Create them from the templates:

```sh
cd firmware/fsae_daq_node
cp mcux_include.json.example mcux_include.json
cp .vscode/mcuxpresso-tools.json.example .vscode/mcuxpresso-tools.json
```

Then edit both files:

- **`mcux_include.json`** (required: `CMakePresets.json` includes it, so CMake fails without it)
  - Replace both `<ABSOLUTE PATH TO SDK WORKSPACE ...>` placeholders with your SDK workspace
    path, e.g. `/Users/<you>/Developer/NXP/SDKs/frdm_mcxn947`.
  - Check that `ARMGCC_DIR`, `MCUX_VENV_PATH` and `POSTPROCESS_UTILITY` point to folders
    that exist on your machine. `$penv{HOME}` expands to your home directory.
- **`.vscode/mcuxpresso-tools.json`** (used by the VS Code extension to recognize the project)
  - Set `sdk.path` to the same SDK workspace path (`${userHome}/...` is allowed).
  - Check `toolchainPath`.

The MCUXpresso for VS Code extension also reads and updates these files. It has
not been verified to generate correct versions on a fresh clone, so create them
manually as above.

Other machine-specific items are created locally by the tools and are also git-ignored:
`__repo__` (a symlink to the SDK), `cfg_tools/`, `svd/`, and the `debug/` / `release/`
build folders.

### 4. Build

From VS Code: open `firmware/fsae_daq_node`, select the `debug` preset, and run
**CMake: build**.

From a terminal (the MCUXpresso venv must be on `PATH` for `west`, `cmake` and `ninja`):

```sh
cd firmware/fsae_daq_node
export PATH="$HOME/.mcuxpressotools/.mcux-venv-3.12/bin:$PATH"
cmake --preset debug
cmake --build --preset debug
```

Use `--build --preset debug`, not `cmake --build debug`. Only the preset form applies
the environment from `mcux_include.json` (for example `ARMGCC_DIR`).

Output: `debug/fsae_daq_node_cm33_core0.elf` and `.bin`.

### 5. Flash and run

Flash and debug with the MCUXpresso for VS Code extension (LinkServer, MCU-Link).
Open the MCU-Link serial port at **115200 8N1**. Expected output:

```
LAN8651 SPI initialized

LAN8651 ID: OA_ID=0x........ OA_PHYID=0x........ DEVID=0x........
LAN8651 identified (model 0x8651, rev 2)
```

On failure the firmware prints `LAN8651 identification FAILED (last TC6 error: N)`.
`N` is a `TC6_Error_t` value from `tc6.h`, for example `8` = `TC6Error_SpiError`.
Note that when an SPI transfer fails, the TC6 library can still complete the register
read with value `0`. The error code is the reliable indicator.
