# Fan controls and telemetry

**English** · [Português (Brasil)](fan-protocol.pt-BR.md)

The [PNSense Driver source](../drivers/pnsense/src/pnsense.c) includes
the fan control and telemetry changes by Enthony Araujo. Its upstream
copyright and license notices remain in the packaged source.

## What the driver reports

- `fan_speed` holds the last CPU/GPU request acknowledged by the firmware.
  It is a pair of settings, with 0 meaning Auto. It cannot confirm physical
  RPM or detect later changes made independently by firmware. Before a known
  setting, or after an incomplete update, reading the pair returns `ENODATA`.
  Selecting a mode sends a fresh request.
- The driver serializes fan requests, checks the low status byte at each step,
  and stops on a missing acknowledgement or failure. Earlier steps may have
  taken effect. There is no automatic retry or speculative rollback.
- `hwmon` supplies measured RPM. The original CPU and GPU indices stay fixed.
  On the standard V4 map the driver exposes optional read-only channels
  according to the supported-sensor mask. The PHN14-51 retains its two EC fans.

| hwmon | Label | V4 read command | Supported mask bit |
| --- | --- | --- | --- |
| fan1 | CPU | 0x0201 | 1 |
| fan2 | GPU | 0x0601 | 5 |
| fan3 | SYS2 | 0x0801 | 7 |
| fan4 | GPU2 | 0x0901 | 8 |

Settings → Driver samples the optional channels on diagnostic refresh. A label
must match and the value must be between 0 and 15000 RPM. The dashboard keeps
its two original controls. A missing channel adds no extra firmware polling.

## Evidence and limits

Static inspection on 2026-12-17 used the supplied Windows x64 packages.
These are build-specific observations. No Acer binaries, assets or decompiled
code are required to build or test PNSense.

| Package | Observation | Reference |
| --- | --- | --- |
| NitroSense 5.2.84 | The agent checks the low byte after mode and speed changes. It sends a group index and percentage for a manual fan. | AcerAgentService.exe, 0x14003d120, REA `ev_77e93091b2c81257c4593f12a85691ba8c6f0a139cb2374331f3756984d6b7ce` |
| NitroSense 5.2.84 | The telemetry dispatcher maps CPU and SYS1 to the same request. SYS2 uses sensor 8 and the two GPU channels use 6 and 9. Successful replies carry a 16-bit reading above the status byte. | REA `ev_c68d4e20e59fc5a634a155f10225d0f9d56c6b1f3e073a6283a7657a425f2fe5`, `ev_5023ba78f7f2f4bf2269d87dca91b9910270640d53b59fcdaa868a19207b675f`, `ev_14b5f44fa55ff51d59885c52987a8a01063689dfd140b4d2a693cd90b9c56d67` |
| PredatorSense 5.2.109 | The hardware service returns a 32-bit result to its caller. The agent has the same sensor 8 and 6/9 read patterns. | AcerHardwareService.exe, REA `ev_d6097a651e6af434a78f9eb020983169e791d579565ba4609f44d0cc5668d3c2`. AcerAgentService.exe, local disassembly at 0x14003cfa9 and 0x14003cfd0 |
| Nitro Control Center 7.088 | FanSpeedSetting 7.87.0.0 includes WPF controls for CPU, GPU, fan 3 and fan 4. Their presence alone does not establish a shared firmware protocol or installed fans. | REA BAML `ev_331ac19f2852c0e753ae5aaa4729a4f8297454cc5155cdd55f7c9ffafa2954da` |

The Linux mapping derives from the V4 sensor IDs and the existing driver's
support mask. SYS1 is omitted to avoid duplicating CPU RPM. Manual control
of extra fans and custom fan curves remain unverified and disabled. A separate
[GPU service](gpu-profiles.md) handles graphics offsets on verified hardware.
A hardware check still needs a compatible machine with each optional channel
and the PNSense Driver module loaded.

## Reproduce without installing

Run from a checkout with sed, Meson, GTK4 development files and matching
kernel headers.

```sh
meson setup build-driver -Dpackage_driver=true -Dwerror=true --prefix=/usr
meson compile -C build-driver
meson test -C build-driver --print-errorlogs
meson install -C build-driver --destdir "$PWD/build-driver/stage"
make -C build-driver/stage/usr/src/pnsense-driver-*
```

The driver tests compile selected functions from the driver source with a
simulated ACPI transport. They check command order, failure at every step,
invalid responses, and channel visibility. They do not exercise the kernel
locking implementation or physical cooling response.
