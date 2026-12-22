# Linux power and NVIDIA adjustments by thermal profile

**English** · [Português (Brasil)](gpu-profiles.pt-BR.md)

The verified combination is **Acer Nitro ANV15-51**, NVIDIA PCI ID
`10de:25ac`, subsystem `1025:171e` (RTX 3050 Laptop 6 GB). Other boards,
including other GPUs sold under this laptop name, keep their normal thermal
profiles. Missing identification, multiple NVIDIA display devices or a
missing PNSense platform profile disable these adjustments.

| Display name | Kernel profile | Additional behavior |
| --- | --- | --- |
| Performance | `balanced-performance` | On AC, request a +100 MHz GPU core offset |
| Balanced | `balanced` | Release PNSense adjustments |
| Quiet | `quiet` | Request WhisperMode on AC when supported |
| Eco | `low-power` | Request WhisperMode when supported. On battery, reduce screen brightness and volume and turn off supported keyboard lighting |

## Acer Performance and CPU frequency

To test on AC, select **Balanced** in Linux first, then **AC → Performance**
in PNSense. The firmware should report `balanced-performance`. GNOME may
still show Balanced. CPU frequency follows the Linux policy, workload and
thermal limits. PNSense leaves CPU turbo, minimum frequency and power
limits unchanged.

On the tested Fedora system, releasing a temporary Linux Performance hold
also caused TuneD to restore the Acer thermal profile to Balanced. This
removed the +100 MHz graphics offset during gameplay. PNSense no longer
requests that hold. Changes in CPU temperature or load no longer trigger
profile changes in the session service.

The service restores the saved plan on startup, resume and AC/battery
transitions. If a hotkey or another application changes the thermal profile,
PNSense respects the change. The GPU offset follows the actual firmware
profile and power source.

Check the three layers separately while plugged in.

```sh
cat /sys/firmware/acpi/platform_profile
busctl --system get-property org.freedesktop.UPower.PowerProfiles /org/freedesktop/UPower/PowerProfiles org.freedesktop.UPower.PowerProfiles ActiveProfile ActiveProfileHolds
cat /sys/devices/system/cpu/cpufreq/policy0/energy_performance_preference
journalctl --user -b -u pnsense-power.service
journalctl -b -u pnsense-gpu.service
```

To compare FPS, repeat the same scene on AC with the same resolution,
graphics settings, CPU policy and starting temperature. Record average FPS
and 1% lows in PNSense Balanced and Performance. Confirming the profile and
GPU offset alone does not establish an FPS gain.

## Graphics clock

The packaged driver unit starts `pnsense-gpu.service`. This system service
has no command socket and accepts no user-supplied clock values. It follows
the **actual** PNSense Driver profile, including changes from hotkeys and
other software. A dedicated service handles graphics writes because the
[NVML clock offset API](https://docs.nvidia.com/deploy/nvml-api/latest/api/group__nvmlDeviceQueries.html)
can require administrator privileges. The GTK process runs as the regular user.

The service checks power and runtime state every two seconds, defers work
while the GPU is suspended and releases NVML between operations. It selects
the GPU by PCI bus ID, checks the graphics P0 range, and only starts from
zero. A nonzero offset already set by another tool is left alone. After a
write the service reads the offset back. On leaving Performance, unplugging
or stopping the service it clears only its own unchanged +100 MHz offset.
A suspended GPU is reconciled on wake. A private runtime file tracks
ownership across automatic service restarts. The offset is a tuning request.
Actual clock and FPS gains vary.

Check the service journal with `journalctl -b -u pnsense-gpu.service`.
Running the installed libexec tool `pnsense-gpu --check` reads the range
and current offset without setting either. This explicit check may wake the
GPU. To keep the firmware profiles without automatic graphics overclocking,
use `sudo systemctl mask --now pnsense-gpu.service`. Unmask and start it
to opt back in.

## Session features

The existing user service `pnsense-power.service` applies session features
only when the active profile matches the saved PNSense plan for this power
source. It never invokes Polkit for these features.

- WhisperMode requires NVIDIA's optional native NVAPI JPAC controls, a
  single GPU and a positive support notification. If any check fails,
  PNSense leaves WhisperMode alone. It never substitutes a frame limiter
  or forces fan speeds. Existing active WhisperMode is preserved. On a new
  request, the target is Quiet with a 45 FPS minimum. A rejected follow-up
  command triggers a disable request. The Linux 620.85.02 driver tested on
  the ANV15-51 did not expose the JPAC interfaces. The control path has
  been exercised with a test provider only.
- On battery, Eco caps the Intel panel and default audio output at 40%
  and requests zero brightness on `acer::kbd_backlight` if present. Brightness
  uses logind session permissions. Audio requires `pactl` and equal channel
  levels. The service skips unavailable devices, never raises a low level
  on entry, and restores saved values only if they still match the cap.
  It checks the default sink name before restoring audio. Values are kept
  in memory for the lifetime of the power daemon.

## Compatibility evidence

The model and graphics offset come from the matching PCI entry in NitroSense
5.2.84 for Windows x64 and its hardware service's mode-to-GPU table.
Performance selects Extreme, while Turbo is a distinct firmware mode.
The native WhisperMode control sequence uses the numeric value 45 even
though a diagnostic string mentions 60. The Windows interface is not a
guarantee of driver support on Linux. No Acer binaries or configuration
files are needed to build or run PNSense.

### Windows comparison

Static analysis of NitroSense 5.2.84 x64, `AcerHardwareService.exe` (SHA-256
`77672fd3ea582902c11796337c39e4bce8ebaa4c093c638749bc480742672ba0`):

- At `0x14000cee0`, the mode handler sends WMI setting `0x0b` with the mode
  in the next byte. Performance is mode 4 (`0x040b`), also sent by PNSense
  on this model. Mode 4 selects GPU level 2. REA `ev_ae1be4300502630aaec17aafc6a7d2892afb80c99f2b85d7175ca274a5a94e26`.
- At `0x14000d160`, the GPU handler applies board-specific clock settings.
  For the matching PCI entry in `Nitro ANV15-51.ini`, Extreme specifies
  +100 MHz graphics and 0 MHz memory offset. REA `ev_b4cd1b767503a6eb7958d69dc361af0beb6fc4a5ce8242b9f0f7b59a07a18e37`.

No direct CPU overclock was identified in these handlers. The firmware's
internal behavior and Windows runtime power policy remain unverified.
