# powerprofile

Power profiles for MSI laptops from one config file: any number of named
profiles (`battery`, `balanced`, `gaming`, `saver`, ...), each setting the CPU energy
performance preference, turbo and performance cap, RAPL power limits, PCIe
ASPM, Wi-Fi power saving, the embedded controller through the
[msi-ec](https://github.com/BeardOverflow/msi-ec) driver (performance
profile, fan mode, cooler boost, super battery, charge thresholds, keyboard
backlight), nvidia-powerd, NVIDIA GPU clock locks, screen brightness and
display refresh rate.

Written for an MSI GL66 (i7-11800H, RTX 3060). No daemon, no D-Bus.

## How it splits

- **`powerprofile auto`, `set`, ...** run as root and apply a profile:
  sysfs writes, the EC, NetworkManager, `nvidia-powerd`, NVIDIA clocks
  through NVML, brightness. They never touch the display.
- **`powerprofile watch`** runs as you, in your session, and sets the
  refresh rate of the internal panel from the profile recorded in
  `/run/powerprofile/last`: through XRandR on X11, through `wlr-randr` on
  Wayland, or through a command of your own with `--exec`.

The two halves share only the config file and that state file, so `watch`
needs no privileges, no `XAUTHORITY` and no output name: it uses your own
session and finds the panel by itself.

The EC support is the attribute table of
[msiecctl](https://github.com/dimgerasimou/msiecctl), used directly: it is
the complete set of files this program will ever write there, and each value
is checked against the firmware's own accepted list first. `msiecd` is not
needed, `powerprofile` already has the privileges, but the two coexist.

## Build / install

```
make
sudo make install
sudo systemctl daemon-reload
sudo systemctl enable powerprofile
sudo systemctl enable --now powerprofile.socket
sudo udevadm control --reload
```

`make install` never overwrites an existing `/etc/powerprofile.conf`, and
`make uninstall` leaves it in place. `PREFIX=`, `LIBEXECDIR=` and `DESTDIR=`
are honoured. `SOCKETGROUP=` names the group that may change profiles
without root, `wheel` by default. `X11=0` builds without the X11 backend of `watch`, `X11=1`
requires it; by default it is built when libX11 and libXrandr are found.
`powerprofile --version` says which. Run `make clean` after changing it.

Upgrading from 0.1: remove `powerprofile-x` and its man page and
completions, and change scripts and hooks to the commands below. Upgrading
from 0.2: remove `/etc/sudoers.d/powerprofile`, enable the socket, and drop
`sudo -n` from scripts and hooks.

### Dependencies

- C compiler (gcc/clang), make
- optional: `libX11` and `libXrandr` development files, for `watch` on X11
- `wlr-randr` and `jq` at run time, for `watch` on Wayland
- Linux with `intel_pstate` and `intel-rapl`
- the `msi-ec` kernel module, loaded, for the EC keys (`lsmod | grep msi_ec`)
- `iw`, for `wifi_powersave` (NetworkManager is optional: with it a reconnect
  keeps the setting)
- the NVIDIA driver, for `gpu_clock` and `mem_clock`: its `libnvidia-ml.so.1`
  is loaded at run time, so it is not needed to build or to run without them

## Setup

1. Edit `/etc/powerprofile.conf`: set `backlight` and adjust the profiles.
   It must be owned by root and not writable by others.
2. Switching without root: enable `powerprofile.socket` and be in its
   group, `wheel` unless built otherwise. `powerprofile set gaming` then
   works as you, for any profile in the config, and so do hooks.
3. Start `powerprofile watch` in your session: with systemd, run
   `systemctl --user enable --now powerprofile-watch` (the unit follows
   `graphical-session.target`, which your compositor or session manager must
   start); otherwise put `powerprofile watch &` in its autostart. A compositor that
   applies its monitor rules again on hotplug or reload (Hyprland does)
   resets the rate: run `powerprofile watch --once` after those. A Wayland
   client that sets a mode for the panel, such as kanshi with a `mode` line
   for it, keeps the rate from changing.
4. TLP: empty its CPU options (`CPU_ENERGY_PERF_POLICY_ON_AC=""`,
   `..._ON_BAT`, `CPU_BOOST_ON_AC`, `CPU_BOOST_ON_BAT`,
   `CPU_SCALING_GOVERNOR_ON_*`) or remove it. Both would write EPP and turbo.

The system unit applies the profile at boot and after resume; the udev rule
does it when the AC adapter is plugged or unplugged.

## Usage

```
powerprofile                    # status (default)
powerprofile status --porcelain # the same as key=value lines, for scripts
powerprofile list               # the profile names
powerprofile auto               # your choice, else the request, else on_battery or on_ac
powerprofile set gaming         # choose a profile for this power source
powerprofile reset              # forget that choice
powerprofile request gaming     # for hooks, e.g. a game starting
powerprofile release gaming     # for hooks, e.g. a game exiting
powerprofile --dry-run set saver
powerprofile watch              # in your session: follow the refresh rates
powerprofile watch --once       # set the current one and exit
```

`auto`, `set`, `reset`, `request` and `release` run directly as root; as
anyone else they go through the socket, which only takes those five
commands and profile names, and logs who asked. `--dry-run` runs locally
without root. See `powerprofile --help`, `man powerprofile` and
`man powerprofile.conf`.

## Config

`/etc/powerprofile.conf`, INI style, full-line `#` comments only. Two profiles
are chosen automatically from the AC adapter, named by `on_battery` and
`on_ac` (defaults `bat` and `ac`); both must exist. Other sections are applied
with `set` or `request`.

`[default]` is what every profile starts from: a profile takes each key it
leaves out from there, so it only lists what differs. This is what makes
switching reliable. Without it, a setting one profile changes
(`super_battery`, `cooler_boost`, ...) stays changed in the next profile that
does not name it. A key that neither the profile nor `[default]` sets leaves
that setting alone, except `pl1`/`pl2`: those restore the firmware default.
`[default]` can hold any profile key but `only`, and is not a profile you can
apply.

A value a key does not accept makes the file invalid, and is reported with
its section and key.

| key | |
|-----|-|
| `backlight` | global: device under `/sys/class/backlight`, default the first one |
| `on_battery`, `on_ac` | global: the profile `auto` applies on battery / on AC, default `bat` / `ac` |
| `epp` | `performance`, `balance_performance`, `balance_power`, `power`; needs HWP, see Notes |
| `governor` | cpufreq governor for every CPU; what exists depends on the driver, an unavailable one is refused |
| `epb` | `performance`, `balance-performance`, `normal`, `balance-power`, `power`; works without HWP |
| `aspm` | `default`, `powersave`, `powersupersave`; needs a kernel that allows it, see Notes |
| `turbo` | `on` / `off` |
| `max_perf` | 1-100, % of max, 100 = no cap |
| `pl1`, `pl2` | RAPL sustained / burst limit, watts |
| `nvidia_powerd` | `on` / `off`, Dynamic Boost; needs firmware support, see Notes |
| `gpu_clock`, `mem_clock` | NVIDIA core / memory clock lock: `MIN-MAX` MHz (`MAX` may be `max`), one clock to fix it, or `auto`; see Notes |
| `wifi_powersave` | `on` / `off`, every wireless interface |
| `brightness` | 1-100, % of max, at most: only dims; unset puts back what it dimmed |
| `refresh` | Hz (the closest), `max` or `min`, applied by `powerprofile watch`; unset puts back the rate it replaced |
| `only` | `ac` or `bat`: usable on that power source only |
| `run` | extra shell command, runs as root |
| `shift_mode` `fan_mode` `cooler_boost` `super_battery` `charge_start` `charge_end` `kbd_backlight` | EC attributes; `msiecctl --list` shows what your firmware has |

`conf/powerprofile.conf` is a full example, with a `[default]` baseline and
each profile listing only its differences.

## Behaviour

- Every profile is applied in full: its own keys, then `[default]`'s for the
  rest. Nothing a previous profile set is left behind, unless no section
  names it.
- The first of these that fits the power source applies: your choice for it
  (`set`, until `reset`), the requested profile (`request`, until
  `release`), the `on_ac` or `on_battery` profile. Each source keeps its own
  choice, and choosing a default counts. Choices and requests end at reboot.
- `brightness` only dims a brighter screen. A profile without it puts back
  the brightness the last dimming replaced, if the screen is still at the
  value set then; one changed since with the keys is kept. Both happen only
  when the profile changes, so re-applying it after resume changes nothing.
- The state is in `/run/powerprofile/`, readable by all, and ends at reboot.
  Scripts should read `powerprofile status --porcelain` rather than those
  files.
- The firmware RAPL limits are read the first time the tool runs after boot
  and restored whenever a profile leaves `pl1`/`pl2` empty.
- Wi-Fi power saving is set on every wireless interface, found in sysfs, so
  no device name is needed. `iw` changes the running device at once;
  NetworkManager cannot, it refuses to reapply `802-11-wireless.powersave` to
  an active connection. The setting is also put on the interface's connection,
  in memory only (`--temporary`), so a later reconnect keeps it. No connection
  profile is edited and nothing reconnects.
- EC values the firmware does not accept, and attributes it does not have,
  are reported and skipped; the rest of the profile is still applied.
- NVIDIA clock locks go through NVML, loaded only when a profile has
  `gpu_clock` or `mem_clock`. A GPU suspended by runtime PM is left alone
  rather than woken. A lock the GPU refuses is reported; going back to `auto`
  never is, since there is nothing to undo. `status` shows the live clocks
  without waking the GPU.
- `watch` acts on the profile name, at startup and when it changes, never on
  a rewrite of the same profile, so a rate you set by hand stays. `max` and
  `min` are the highest and lowest rate at the current resolution, a number
  picks the closest. A profile without `refresh` puts back the rate the last
  change replaced, if the panel is still at the rate `watch` set; that is
  kept in `$XDG_RUNTIME_DIR/powerprofile-refresh`. `--exec` cannot read the
  rate, so with it nothing is put back. It waits with inotify, and exits when the X server or the Wayland compositor
  does. It picks `--exec` if given, else Wayland if `WAYLAND_DISPLAY` is set,
  else X11.

## Testing

```
make test
```

Runs the attribute-table tests, then builds `powerprofile` against a
synthetic sysfs tree with a fake msi-ec, NVML, `iw`, `nmcli` and `systemctl`,
and walks it through battery, AC, choices, brightness, EC writes, Wi-Fi, GPU clock
locks, dry runs, config errors and `watch` under ASan/UBSan, then the Wayland
helper against a fake `wlr-randr`. With `python3`, requests also go through a
stand-in for the socket unit, malformed ones included. Nothing touches the
real machine. `make debug`
builds with the sanitizers and `-fanalyzer`.

## Notes

- A Wi-Fi connection made after a profile was applied uses NetworkManager's
  default until the profile is applied again.
- CPU frequency policy depends on the cpufreq driver. `epp` needs HWP (Intel
  Speed Shift); without it the kernel starts `intel_pstate` in passive mode
  (the `intel_cpufreq` driver), where there is no EPP and the controls are
  `governor` and `epb`. `powerprofile status` shows the driver, the
  governor and `epp: n/a`, and applying a key the driver lacks warns. HWP is
  also what provides `cpufreq/base_frequency`, which `nvidia-powerd` reads.
  If your BIOS has an "Intel Speed Shift" option, enabling it brings `epp`
  back.
- `aspm` is refused by the kernel (`Operation not permitted`) when the
  firmware has PCIe ASPM disabled; `dmesg | grep -i aspm` says whether it is.
- `nvidia_powerd` only does something where the firmware allows Dynamic
  Boost. Otherwise the service starts and logs that the firmware disabled
  it (`journalctl -u nvidia-powerd`); leave the key out then.
- A clock floor can keep the GPU from suspending, so locks apply only while a
  display is connected to it, unless the profile sets
  `clocks_without_display = on`. Apply the profile again when displays change.
- `mem_clock` exists because the NVIDIA driver drops the memory clock at
  idle (P5/P8) and stalls while switching it back up, which shows as a hitch
  on the first scroll after the screen sat still. A floor such as
  `6001-max` removes it, at a few watts of idle power; a floor on the core
  (`gpu_clock = 800-max`) helps the first frames too. Memory locks need an
  Ampere or newer GPU.
- The driver keeps a clock lock only while the GPU stays initialized. The
  systemd unit runs at boot, often before anything uses the dGPU, so the
  lock can be gone by the time the desktop is up; run `powerprofile auto`
  from your compositor's autostart to apply it
  then. A GPU that suspends and wakes again also comes back unlocked.
- dGPU runtime PM (`NVreg_DynamicPowerManagement`), PCI runtime PM and audio
  power saving are static kernel/udev settings, not profile switching.
- Firmware may lock the RAPL limits; those writes then fail with a warning
  and everything else still applies.
- The systemd unit's sandboxing is untested under a real systemd.
- Licensed under the GPL v3, like msiecctl, whose EC code it contains.
