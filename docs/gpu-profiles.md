# Linux power and NVIDIA adjustments by thermal profile

**English** · [Português (Brasil)](gpu-profiles.pt-BR.md)

The verified combination is **Acer Nitro ANV15-51**, NVIDIA PCI ID
`10de:25ac`, subsystem `1025:171e` (RTX 3050 Laptop 6 GB). Other boards,
including other GPUs sold under this laptop name, keep their normal thermal
profiles. Missing identification, multiple NVIDIA display devices or a
missing PNSense platform profile disable the board-specific GPU adjustments.

| Display name | Kernel profile | Additional behavior |
| --- | --- | --- |
| Performance | `balanced-performance` | On AC, request Linux Performance and +100 MHz on the supported GPU |
| Balanced | `balanced` | Release PNSense adjustments |
| Quiet | `quiet` | Request WhisperMode on AC when supported |
| Eco | `low-power` | Request WhisperMode when supported. On battery, reduce screen brightness and volume and turn off supported keyboard lighting |

## Acer Performance and CPU frequency

Select **AC → Performance** in PNSense. The Acer profile should report `balanced-performance` and Linux should report `performance`. After upgrading, select Performance once to enable the combination for the saved AC plan. Older saved plans keep their previous behavior until selected again.

The user service `pnsense-power.service` requests Performance through the PowerProfiles interface of TuneD or power-profiles-daemon and checks the active mode. The request stays active when the window closes. Leaving Performance, unplugging the charger or stopping the service releases it. Linux chooses the resulting profile based on its previous setting and other requests. A manual GNOME selection takes priority. Click Performance again to request both modes. The service also restores saved plans on startup, resume and reconnection to AC.

TuneD can temporarily reset the Acer profile when switching Linux policies. PNSense checks the profile after the switch and again after 650 ms. Check the user service log for confirmation. If the provider is missing, denies the request or prioritizes Power Saver, firmware controls remain available. The Linux request requires the PNSense driver's `balanced-performance` mode. The GPU offset remains limited to the verified board.

### Automatic setup

The Ubuntu 26.04 and Arch Rolling packages request `power-profiles-daemon` or a compatible provider. Fedora 45 accepts TuneD through `tuned-ppd` or another PowerProfiles provider. PNSense first looks for a running service on either supported D-Bus interface. When you select AC Performance, it can start an idle provider through D-Bus. Opening diagnostics never starts the provider.

**Settings → Driver → Power profiles** shows the current Acer and Linux profiles separately. **Held by PNSense** confirms an active Performance request from the app. **Available, no PNSense hold** means Linux supports Performance but the app has no active request. A manual change or a competing power-saving request may take priority. Use **Refresh diagnostics** to read both profiles again.

A masked service, a power manager without the PowerProfiles API (such as standalone TLP) or hardware that lacks Linux Performance can limit control to the firmware. PNSense does not disable other managers or force a CPU governor.

### CPU and fan behavior

**Combined operation may increase temperature and fan noise.** On the tested Fedora system, TuneD controls CPU policy in Performance. PNSense respects that choice and cannot apply its 78 °C efficiency preference while the governor is `performance`. Return to **Balanced** if thermal throttling occurs.

The supplementary controls below apply only to the verified i5-13420H configuration when all 12 policies are online with active Intel P-State, the `powersave` governor and an energy performance preference (EPP) of `balance_performance`.

- On AC in Performance with the RTX awake, the service samples CPU package temperature every 500 ms. It keeps the normal Linux preference even at 100% GPU utilization.
- At 78 °C or above the service requests `balance_power` and checks all 12 policies. It restores `balance_performance` after 20 consecutive seconds of readings at or below 70 °C. A higher reading restarts the wait.
- Leaving Performance, unplugging AC, GPU suspension, losing the sensor or stopping the service releases only the settings PNSense still owns. CPU thermal management preserves the Acer profile and +100 MHz graphics offset while the profile and power source allow it.
- These thresholds are experimental. The [Intel P-State preference](https://docs.kernel.org/admin-guide/pm/intel_pstate.html) influences frequency selection. Temperature can still rise between readings. In the RDR2 test on `77afe12`, EPP `performance` activated before a 100 °C spike. GPU utilization no longer triggers that change. Explicit Performance selection requests the Linux mode. Temperature and FPS still need a new hardware test.

**Balanced** and **Performance** default to **Auto**, letting the firmware adjust fan speed to temperature. Selecting Auto, Max or Custom saves the confirmed pair by profile and power source in `power_plans.ini`. Selecting a profile or restoring the session plan recalls that pair. The driver selects Auto when switching to Eco or Quiet.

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
Running the installed libexec tool `pnsense-gpu --check` shows the CPU policy,
available RAPL limits, graphics offset and GPU power when available. This explicit check may wake the
GPU. To keep the firmware profiles without the GPU offset or adaptive CPU preference,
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

### How NitroSense applies a profile

Static analysis of the ANV15-51 package, version 5.2.84. REA references below use the first eight digits of each evidence ID.

1. **Thermal mode.** In the UI mode switch, `CheckFanControl` consults the scenario's fan settings and the UI requests WhisperMode for Quiet and Eco. Performance maps to Extreme (4). The Turbo button has a separate path that can request Max. The UI also includes an HID path gated by `oc_profile`. The model configuration sets `ACDCModeSet=true`, which does not establish runtime use of HID. REA `ev_816b1e5b`, checked against `main.js` and `dist/widgets/main/main.ce24a9a875916226.js` in `app.asar`.
2. **Firmware.** At `0x140024ef0`, the service calls `AcerGamingFunction.SetGamingMiscSetting` in `ROOT\WMI` and waits 30 ms after obtaining the response. The Performance value matches [WMID_gaming_set_misc_setting](../drivers/pnsense/src/pnsense.c). Separate handlers set fan behavior, speed, table and gaming profile configuration. There are no direct calls to those handlers in `set_operation_mode`. REA `ev_d4c77cd9`, `ev_cf5bf34b`, `ev_578837a4`.
3. **GPU.** Level 2 reaches the graphics routine at `0x1400258d0`. Core and memory adjustments depend on the board. A clock offset does not specify a wattage. REA `ev_121685d2`.
4. **CPU and Windows power plan.** PE imports identified the write functions in the companion agents. Checking arguments at direct calls to [PowerWriteACValueIndex](https://learn.microsoft.com/en-us/windows/win32/api/powersetting/nf-powersetting-powerwriteacvalueindex) and its DC counterpart yielded 21 sites in `AcerQAAgent.exe` and 12 in `AcerCCAgent.exe`. The subgroups covered video, sleep, battery and energy saver. None used the processor subgroup (`54533251-82be-4824-96c1-47b60b740d00`). This does not rule out switching entire schemes, indirect calls or firmware behavior. REA `ev_fd0f4228` and `ev_e5aae60f` for imports, followed by x64 instruction inspection.

### Limits observed on Fedora

Nitro ANV15-51, BIOS V1.60, i5-13420H, RTX 3050 6 GB, kernel 7.3.9-300.fc45, PNSense `6b90a70`, on AC. With GNOME in Performance and firmware in `balanced-performance`, both [powercap](https://docs.kernel.org/power/powercap.html) interfaces for `package-0` were enabled. These measurements apply to Linux only.

| Interface under /sys/class/powercap | PL1 | Long window | PL2 | Short window |
| --- | ---: | ---: | ---: | ---: |
| `intel-rapl:0` | 65 W | 55.968 s | 115 W | 2.44 ms |
| `intel-rapl-mmio:0` | 35 W | 27.984 s | 115 W | 2.44 ms |

Limits stayed constant across ten RDR2 samples. Reading `energy_uj` required additional privileges. The limits alone do not identify which constraint bound the CPU. [Intel defines Tau](https://cdrdv2-public.intel.com/743844/743844-015.pdf#page=77) as an averaging constant for PL1. It does not specify how many seconds the CPU will stay in Turbo.

GPU utilization was 99% in these samples. GPU power ranged from 50.26 to 56.44 W and the enforced GPU limit from 51.07 to 59.30 W. The frequency ceiling on `policy0` ranged from 2,715 to 3,415 MHz. The `nvidia-powerd` service was active. [Dynamic Boost](https://download.nvidia.com/XFree86/Linux-x86_64/615.78.08/README/dynamicboost.html) can adjust that ceiling with workload. These readings do not identify the cause of each change.

### Application to PNSense and outstanding validation

- Keep Acer thermal selection, board-specific NVML offsets and NVIDIA power management. Distinguish CPU frequency ceilings, measured clocks, both sets of limits and actual GPU power in diagnostics. Avoid hardcoding PL1, PL2, Tau or `scaling_max_freq` from this sample.
- Compare fan state before and after profile changes. Check the second read after 30 ms if immediate verification in [sense_set_profile](../src/backend.c) fails.
- Record Balanced → Performance → Balanced on the same physical notebook under Windows and Linux. Match scene, render resolution, API, V-Sync, power source and starting temperature. Record active power scheme and processor settings, both power interfaces when available, package power, effective clocks, thermal throttling, GPU, RPM and frame times. Compare average FPS and 1% lows across repeated runs.
- On Linux, also compare both GNOME modes, selecting the Acer profile last and confirming +100 MHz. Compare the test build with the previous build under identical conditions. Check restoration on game exit and AC removal.
