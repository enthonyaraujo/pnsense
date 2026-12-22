# PNSense — Predator/Nitro Sense for Linux

**English** · [Português (Brasil)](README.pt-BR.md)

Native GTK4 hardware control and monitoring for Acer Nitro and Predator laptops on Linux, powered by **PNSense Driver**, based on [Linuwu-Sense](https://github.com/0x7375646F/Linuwu-Sense).

[Installation](#installation) · [Fan control](#fan-control) · [Power plans](#power-plans) · [Keyboard RGB](#keyboard-rgb) · [Driver diagnostics](#driver-diagnostics) · [Contributing](#contributing)

## Dashboard and monitoring

PNSense selects the theme from the laptop’s DMI identity or the driver family. The Nitro dashboard was captured on an ANV15-51. The Predator preview uses a simulated model identity.

| Nitro | Predator |
| --- | --- |
| ![Nitro dashboard with orange highlights](docs/images/pnsense.png) | ![Predator dashboard with cyan highlights](docs/images/pnsense-predator.png) |

The fan gauges show current CPU and GPU speeds in RPM. **Monitoring** plots the last 120 samples. Orange or cyan tracks temperature in °C and amber tracks load in percent. A dash indicates an unavailable reading. A suspended NVIDIA GPU can stay asleep while PNSense monitors the rest of the system.

## Fan control

Choose **Auto** for firmware control or **Max** for maximum cooling. In **Custom**, each fan has its own Auto button. Turn Auto off for the fan you want to adjust, then release its slider to apply a speed between 50% and 100%.

![Custom fan controls with independent CPU and GPU sliders](docs/images/fans.png)

## Power plans

Select **AC** or **Battery**, then choose a profile for that power source. The current source’s profile takes effect immediately. PNSense saves the other choice for the next time you plug in or unplug the laptop. Available modes depend on the firmware and power source.

![Battery profile selection with Eco and Balanced on an Acer Nitro](docs/images/power.png)

Select **AC → Performance** to activate the Acer thermal profile and request **Performance** in Linux at the same time. After upgrading, click Performance once even if already selected. On the Nitro ANV15-51 with the verified RTX 3050, the +100 MHz offset remains independent. Combined operation may increase temperatures and fan speeds. See [how to check both profiles and thermal control](docs/gpu-profiles.md).

In **Settings → Driver → Power profiles**, check the Acer profile, the active Linux mode and whether PNSense holds Performance. Use **Refresh diagnostics** after switching modes.

## Hardware settings

Open the gear icon and select **Hardware**. On the Nitro ANV15-51 you can limit charging to 80%, set the keyboard backlight to turn off after 30 seconds and start battery calibration while connected to AC. Other models may also expose USB charging cutoff, boot sound, LCD override or CoolBoost.

![Hardware settings on a Nitro ANV15-51](docs/images/hardware.png)

## Keyboard RGB

Open **Settings → Keyboard RGB**. The preview updates as you choose a color on the wheel, edit the RGB values or adjust brightness. Use **Apply effect** or **Apply zones** to send the settings to the keyboard.

| Whole keyboard | Individual zones |
| --- | --- |
| ![Static orange lighting with the color wheel and RGB inputs](docs/images/demo-rgb.png) | ![Four keyboard zones with different colors and Zone 1 selected](docs/images/rgb-zones.png) |
| Select **All** and choose an effect below the color wheel. **Static** holds one color. **Breathing** pulses at the selected speed. | Click a section of the keyboard or select **Zone 1** through **Zone 4**. Choose a color for each zone before applying them together. |

Both previews use simulated RGB controls. PNSense shows the options the driver exposes. On the Nitro ANV15-51 shown below, the backlight timeout is available under **Hardware** and the RGB tab explains why color controls are hidden.

![Keyboard RGB on a Nitro without four-zone lighting](docs/images/real-rgb.png)

## Driver diagnostics

Open **Settings → Driver** to check the loaded module, kernel, DKMS status, Secure Boot and write permissions. **Refresh diagnostics** updates the readings. Expand **Kernel diagnostic log** to investigate a driver error. On supported GNOME systems, the NitroSense key button binds or unbinds the launcher shortcut.

![Driver status, hardware readings and NitroSense shortcut on Fedora](docs/images/driver.png)

## Installation

Download `.rpm`, `.deb`, or `.pkg.tar.zst` packages from [GitHub Releases](https://github.com/enthonyaraujo/pnsense/releases) and install with your package manager:

- **Fedora**: `sudo dnf install ./pnsense-*.rpm`
- **Ubuntu / Debian**: `sudo apt install ./pnsense_*.deb`
- **Arch Linux**: `sudo pacman -U ./pnsense-*.pkg.tar.zst`

The package builds PNSense Driver through DKMS (x86-64, Linux 6.14+ with matching headers) and enables it on supported hardware. With Secure Boot enabled, enroll the system DKMS signing key.

### Upgrading from OpenSense

Install the PNSense package directly. PNSense 0.1.0 starts a new version series and replaces the former OpenSense package. Accept the package manager's replacement prompt. Keep your existing configuration. On first use, PNSense copies saved AC and battery plans from the old configuration directory if no PNSense plan exists. It migrates the managed GNOME Nitro shortcut and enabled power service in the user session.

If `opensense` or `linuwu_sense` is already loaded, the app can continue using it until reboot. **Settings → Driver** identifies the active driver. After reboot, check `lsmod | grep '^pnsense '` and `dkms status pnsense-driver`. If the build failed, install matching kernel headers and use **Repair / Rebuild**.

The installer preserves the GID and membership when renaming a recognized hardware group. If Linuwu-Sense is still in use during installation, the PNSense Driver service retries the rename at boot after switching modules. It keeps the previous group if the new name is taken. Only managed permission rules and package-owned DKMS registrations are migrated. Independent Linuwu-Sense installations are left intact. Review any custom startup rules that explicitly load an old module.

## Build from Source

```bash
git clone https://github.com/enthonyaraujo/pnsense.git
cd pnsense
meson setup build
meson compile -C build
sudo meson install -C build
```

Build dependencies:

- **Fedora**: `gcc gtk4-devel glib2-devel meson ninja-build pkgconf-pkg-config polkit`
- **Ubuntu / Debian**: `build-essential libgtk-4-dev libglib2.0-dev meson ninja-build pkg-config policykit-1`
- **Arch Linux**: `base-devel gtk4 glib2 meson ninja polkit`

For a source installation, use **Settings → Driver** to install and load PNSense Driver (requires `dkms` and kernel headers).

To build the Arch package from the current commit, run these commands from the repository root. Use a fresh build directory so an older release archive cannot be reused.

```bash
out=$(mktemp -d)
cp packaging/arch/* "$out/"
version=$(git show HEAD:packaging/arch/PKGBUILD | sed -n 's/^pkgver=//p')
git archive --prefix="pnsense-$version/" -o "$out/pnsense-$version.tar.gz" HEAD
(cd "$out" && makepkg)
```

## PNSense Driver source

The DKMS version is tracked separately from the application version and changes when the kernel module source changes.

The complete [PNSense Driver source](drivers/pnsense/) is included in this repository. Meson ships that source directly in the DKMS payload. The original credits and licensing notices remain in the C source. Run `modinfo pnsense` to see module credits.

The packaged driver checks firmware acknowledgements for fan changes. On supported models, **Settings → Driver** also reports SYS2 and GPU2 fan speeds. See [fan controls and telemetry](docs/fan-protocol.md) for the protocol comparison, limitations and build tests.

## Contributing

### Test on a Nitro or Predator

You can help without writing code. Even two laptops sold under the same name can have different GPUs, keyboards or firmware. [Open a GitHub issue](https://github.com/enthonyaraujo/pnsense/issues/new) in English or Portuguese with a success report, a missing feature or a reproducible problem.

Start with **Settings → Driver** and check the readings at idle. Try one supported feature at a time, such as switching power plans on AC and battery or changing a keyboard zone. Restore your previous settings afterward. Copy this template and fill in only what you tested.

```text
Exact model (e.g. ANV15-51), CPU, GPU and BIOS version:
Distribution, kernel (uname -r) and desktop:
PNSense version, package format and active driver:
Power source and feature tested:
Steps and expected behavior:
Observed result (works / failed / option missing / not tested):
```

For fans, distinguish **0 RPM** from a dash (unavailable). For RGB, say whether the physical keys matched the preview. Remove serial numbers, usernames and other personal details from screenshots and logs before sharing.

### Contribute code

Start from the latest `develop` on a topic branch. Follow [Build from Source](#build-from-source) through the compile step, then run `meson test -C build --print-errorlogs`. Installation is optional for these tests. For driver changes, see the [driver build and tests](docs/fan-protocol.md#reproduce-without-installing).

Open a pull request against `develop` with the change, its purpose and test results. Distinguish simulated tests from checks on a physical laptop. Include screenshots for visible changes.

## License

- PNSense: GPL-3.0-or-later ([LICENSE](LICENSE))
- PNSense Driver: inherited license and notices ([driver license](drivers/pnsense/LICENSE), [source provenance](drivers/pnsense/README.md))
