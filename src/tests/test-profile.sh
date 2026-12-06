#!/bin/sh
# See LICENSE file for copyright and license details.
#
# Builds powerprofile against a synthetic sysfs tree, a fake msi-ec, a fake
# NVML, and fake iw, nmcli and systemctl, then walks it through the
# transitions that matter: battery and AC, manual overrides, EC writes, Wi-Fi,
# GPU clock locks, and config errors.
# Nothing here touches the real machine. See the `test` target in the
# Makefile; CC and CFLAGS come from there.
#
# usage: test-profile.sh BUILDDIR

dir=${1:-build/tests}
src=$(dirname "$0")/..
root=$dir/profile-root
S=$root/sys
failures=0

ok() {
	printf '%s %s\n' "$1" "$2"
}

# expect WHAT WANTED GOT
expect() {
	if [ "$2" = "$3" ]; then
		ok "ok    " "$1"
	else
		ok "FAIL  " "$1 (wanted \"$2\", got \"$3\")"
		failures=$((failures + 1))
	fi
}

val() {
	cat "$1" 2>/dev/null || echo "-"
}

rm -rf "$root"
mkdir -p "$root/bin" "$root/run" \
	"$S/devices/system/cpu/cpu0/cpufreq" "$S/devices/system/cpu/cpu1/cpufreq" \
	"$S/devices/system/cpu/intel_pstate" "$S/module/pcie_aspm/parameters" \
	"$S/class/powercap/intel-rapl:0" "$S/class/backlight/intel_backlight" \
	"$S/class/power_supply/ACAD" "$S/class/power_supply/BAT1" \
	"$S/devices/platform/msi-ec/leds/msiacpi::kbd_backlight" \
	"$S/class/net/lo" "$S/class/net/eth0" \
	"$S/class/net/wlan0/wireless" "$S/class/net/wlan1/wireless" \
	"$S/devices/system/cpu/cpu0/power" "$S/devices/system/cpu/cpu1/power" \
	"$S/bus/pci/devices/0000:00:02.0" "$S/bus/pci/devices/0000:01:00.0/power"

for c in 0 1; do
	echo balance_performance > "$S/devices/system/cpu/cpu$c/cpufreq/energy_performance_preference"
done
echo intel_pstate > "$S/devices/system/cpu/cpu0/cpufreq/scaling_driver"
echo active > "$S/devices/system/cpu/intel_pstate/status"
echo "performance powersave schedutil ondemand conservative userspace" \
	> "$S/devices/system/cpu/cpu0/cpufreq/scaling_available_governors"
for c in 0 1; do
	echo powersave > "$S/devices/system/cpu/cpu$c/cpufreq/scaling_governor"
	echo 6 > "$S/devices/system/cpu/cpu$c/power/energy_perf_bias"
done
echo 0 > "$S/devices/system/cpu/intel_pstate/no_turbo"
echo 100 > "$S/devices/system/cpu/intel_pstate/max_perf_pct"
echo default > "$S/module/pcie_aspm/parameters/policy"
echo 45000000 > "$S/class/powercap/intel-rapl:0/constraint_0_power_limit_uw"
echo 109000000 > "$S/class/powercap/intel-rapl:0/constraint_1_power_limit_uw"
echo 96000 > "$S/class/backlight/intel_backlight/max_brightness"
echo 50000 > "$S/class/backlight/intel_backlight/brightness"
echo Mains > "$S/class/power_supply/ACAD/type"
echo Battery > "$S/class/power_supply/BAT1/type"
echo 100 > "$S/class/power_supply/BAT1/charge_control_end_threshold"
echo 0 > "$S/class/power_supply/BAT1/charge_control_start_threshold"

# an Intel iGPU and an NVIDIA dGPU, awake
echo 0x8086 > "$S/bus/pci/devices/0000:00:02.0/vendor"
echo 0x030000 > "$S/bus/pci/devices/0000:00:02.0/class"
nv=$S/bus/pci/devices/0000:01:00.0
echo 0x10de > "$nv/vendor"
echo 0x030000 > "$nv/class"
echo active > "$nv/power/runtime_status"
mkdir -p "$nv/drm/card0/card0-HDMI-A-1"
hdmi=$nv/drm/card0/card0-HDMI-A-1/status
echo connected > "$hdmi"

ec=$S/devices/platform/msi-ec
echo comfort > "$ec/shift_mode"
printf 'eco\ncomfort\nsport\nturbo\n' > "$ec/available_shift_modes"
echo auto > "$ec/fan_mode"
printf 'auto\nsilent\nbasic\nadvanced\n' > "$ec/available_fan_modes"
echo off > "$ec/cooler_boost"
echo off > "$ec/super_battery"
echo 2 > "$ec/leds/msiacpi::kbd_backlight/brightness"
echo 3 > "$ec/leds/msiacpi::kbd_backlight/max_brightness"

# fake nmcli and iw: two wireless interfaces, one with a connection
cat > "$root/bin/nmcli" <<'NM'
#!/bin/sh
echo "$*" >> "$LOGDIR/nmcli.log"
if [ "$1" = "-t" ]; then
	printf 'lo:\neth0:11111111-1111-1111-1111-111111111111\n'
	printf 'wlan0:22222222-2222-2222-2222-222222222222\nwlan1:\n'
fi
NM
cat > "$root/bin/iw" <<'IW'
#!/bin/sh
echo "$*" >> "$LOGDIR/iw.log"
IW
cat > "$root/bin/systemctl" <<'SC'
#!/bin/sh
echo "$*" >> "$LOGDIR/systemctl.log"
SC
chmod +x "$root/bin/nmcli" "$root/bin/iw" "$root/bin/systemctl"

# fake NVML: logs every call, tops out at 2100 MHz core and 7001 MHz memory,
# and with NVML_NOMEM set refuses memory locks like a pre-Ampere GPU
cat > "$root/nvml.c" <<'NVML'
#include <stdio.h>
#include <stdlib.h>

static void
logf_(const char *fmt, unsigned a, unsigned b)
{
	char path[512];
	FILE *f;

	snprintf(path, sizeof(path), "%s/nvml.log", getenv("LOGDIR"));
	if ((f = fopen(path, "a"))) {
		fprintf(f, fmt, a, b);
		fputc('\n', f);
		fclose(f);
	}
}

int nvmlInit_v2(void) { logf_("init", 0, 0); return 0; }
int nvmlShutdown(void) { logf_("shutdown", 0, 0); return 0; }
int nvmlDeviceGetHandleByPciBusId_v2(const char *bus, void **dev) { (void)bus; *dev = dev; return 0; }
int nvmlDeviceGetMaxClockInfo(void *d, int t, unsigned *mhz) { (void)d; *mhz = t == 2 ? 7001 : 2100; return 0; }
int nvmlDeviceGetClockInfo(void *d, int t, unsigned *mhz) { (void)d; *mhz = t == 2 ? 7001 : 810; return 0; }
int nvmlDeviceSetGpuLockedClocks(void *d, unsigned lo, unsigned hi) { (void)d; logf_("lock core %u %u", lo, hi); return 0; }
int nvmlDeviceResetGpuLockedClocks(void *d) { (void)d; logf_("unlock core", 0, 0); return 0; }
int nvmlDeviceSetMemoryLockedClocks(void *d, unsigned lo, unsigned hi)
{
	(void)d;
	if (getenv("NVML_NOMEM"))
		return 3;
	logf_("lock mem %u %u", lo, hi);
	return 0;
}
int nvmlDeviceResetMemoryLockedClocks(void *d) { (void)d; logf_("unlock mem", 0, 0); return 0; }
const char *nvmlErrorString(int r) { return r ? "Not Supported" : "Success"; }
NVML
${CC:-cc} -shared -fPIC -o "$root/libnvidia-ml.so.1" "$root/nvml.c" \
	|| { ok "FAIL  " "build fake NVML"; exit 1; }
export LOGDIR=$root PATH="$root/bin:$PATH"

cat > "$root/powerprofile.conf" <<CONF
backlight = intel_backlight

[default]
governor = schedutil
epb = normal
aspm = default
turbo = on
max_perf = 100
nvidia_powerd = off
gpu_clock = auto
mem_clock = auto
wifi_powersave = off
shift_mode = comfort
fan_mode = auto
cooler_boost = off
super_battery = off
kbd_backlight = 2
epp = balance_performance

[bat]
epp = power
epb = balance-power
aspm = powersupersave
turbo = off
pl1 = 20
pl2 = 35
wifi_powersave = on
brightness = 40
shift_mode = eco
fan_mode = silent
kbd_backlight = 0
run = echo bat >> $root/run.log

[ac]
charge_end = 80

[gaming]
only = ac
epp = performance
governor = performance
epb = performance
nvidia_powerd = on
gpu_clock = 800-max
mem_clock = 6001-max
shift_mode = turbo
fan_mode = advanced
cooler_boost = on

[saver]
only = bat
epp = power
epb = power
aspm = powersupersave
turbo = off
max_perf = 50
pl1 = 10
pl2 = 15
wifi_powersave = on
brightness = 20
shift_mode = eco
super_battery = on
CONF
conf=$root/powerprofile.conf

$CC ${CFLAGS:--O0} -DVERSION='"test"' -DSYSFS="\"$S\"" -DRUNDIR="\"$root/run\"" \
	-DREQUIRE_ROOT=0 -DEC_PLATFORM_DIR="\"$ec\"" -DLIBEXECDIR="\"$root/libexec\"" \
	-DEC_SUPPLY_DIR="\"$S/class/power_supply\"" -DNVML_LIB="\"$root/libnvidia-ml.so.1\"" \
	-DCONF_PATH="\"$conf\"" -I"$src" -o "$root/powerprofile" "$src/powerprofile.c" \
	"$src/serve.c" "$src/watch.c" "$src/x11.c" \
	"$src/ec.c" "$src/gpu.c" "$src/ini.c" "$src/utils.c" -ldl \
	|| { ok "FAIL  " "build"; exit 1; }

pp() {
	"$root/powerprofile" --config "$conf" "$@"
}

state() {
	printf 'epp=%s no_turbo=%s max_perf=%s aspm=%s PL1=%s PL2=%s bright=%s | ' \
		"$(val "$S/devices/system/cpu/cpu1/cpufreq/energy_performance_preference")" \
		"$(val "$S/devices/system/cpu/intel_pstate/no_turbo")" \
		"$(val "$S/devices/system/cpu/intel_pstate/max_perf_pct")" \
		"$(val "$S/module/pcie_aspm/parameters/policy")" \
		"$(val "$S/class/powercap/intel-rapl:0/constraint_0_power_limit_uw")" \
		"$(val "$S/class/powercap/intel-rapl:0/constraint_1_power_limit_uw")" \
		"$(val "$S/class/backlight/intel_backlight/brightness")"
	printf 'last=%s override=%s' "$(val "$root/run/powerprofile/last")" \
		"$(override)"
}

cpustate() {
	printf 'gov=%s epb=%s' "$(val "$S/devices/system/cpu/cpu1/cpufreq/scaling_governor")" \
		"$(val "$S/devices/system/cpu/cpu1/power/energy_perf_bias")"
}

ecstate() {
	printf 'shift=%s fan=%s boost=%s super=%s kbd=%s charge_end=%s' \
		"$(val "$ec/shift_mode")" "$(val "$ec/fan_mode")" "$(val "$ec/cooler_boost")" \
		"$(val "$ec/super_battery")" "$(val "$ec/leds/msiacpi::kbd_backlight/brightness")" \
		"$(val "$S/class/power_supply/BAT1/charge_control_end_threshold")"
}

battery() { echo 0 > "$S/class/power_supply/ACAD/online"; }
plug()    { echo 1 > "$S/class/power_supply/ACAD/online"; }

# the override of the power source in use
override() {
	if [ "$(cat "$S/class/power_supply/ACAD/online")" = 1 ]; then
		val "$root/run/powerprofile/choice-ac"
	else
		val "$root/run/powerprofile/choice-bat"
	fi
}

# --- battery, then a manual override on battery ---
battery
pp auto >/dev/null 2>&1
expect "auto on battery applies bat" \
	"epp=power no_turbo=1 max_perf=100 aspm=powersupersave PL1=20000000 PL2=35000000 bright=38400 | last=bat override=-" "$(state)"
expect "bat sets the EC attributes" \
	"shift=eco fan=silent boost=off super=off kbd=0 charge_end=100" "$(ecstate)"
expect "bat runs its run= command" "bat" "$(val "$root/run.log")"
expect "bat sets the governor from [default] and its own epb" "gov=schedutil epb=balance-power" "$(cpustate)"

: > "$root/nmcli.log"
pp set saver >/dev/null 2>&1
expect "saver applies on battery" \
	"epp=power no_turbo=1 max_perf=50 aspm=powersupersave PL1=10000000 PL2=15000000 bright=19200 | last=saver override=saver" "$(state)"
expect "saver takes the governor from [default]" "gov=schedutil epb=power" "$(cpustate)"
expect "saver turns super_battery on and takes the rest from [default]" \
	"shift=eco fan=auto boost=off super=on kbd=2 charge_end=100" "$(ecstate)"

echo 77777 > "$S/class/backlight/intel_backlight/brightness"
pp auto >/dev/null 2>&1
expect "auto keeps saver, and leaves a dimmed screen alone" \
	"77777" "$(val "$S/class/backlight/intel_backlight/brightness")"
expect "auto on battery keeps the override" "saver" "$(override)"

pp set gaming >/dev/null 2>&1
expect "gaming is refused on battery" "1" "$?"

# --- plug in ---
plug
pp auto >/dev/null 2>&1
expect "plugging in restores firmware RAPL limits and applies ac" \
	"epp=balance_performance no_turbo=0 max_perf=100 aspm=default PL1=45000000 PL2=109000000 bright=77777 | last=ac override=-" "$(state)"
expect "ac inherits the governor and epb from [default]" "gov=schedutil epb=normal" "$(cpustate)"
expect "ac inherits [default], so super_battery is off again" \
	"shift=comfort fan=auto boost=off super=off kbd=2 charge_end=80" "$(ecstate)"

: > "$root/systemctl.log"
pp set gaming >/dev/null 2>&1
expect "gaming applies on AC, brightness untouched" \
	"epp=performance no_turbo=0 max_perf=100 aspm=default PL1=45000000 PL2=109000000 bright=77777 | last=gaming override=gaming" "$(state)"
expect "gaming sets the performance governor and epb" "gov=performance epb=performance" "$(cpustate)"
expect "gaming sets turbo shift mode and cooler boost" \
	"shift=turbo fan=advanced boost=on super=off kbd=2 charge_end=80" "$(ecstate)"
expect "gaming starts nvidia-powerd" "start --no-block nvidia-powerd" "$(val "$root/systemctl.log")"

pp auto >/dev/null 2>&1
expect "auto on AC keeps gaming" "gaming" "$(val "$root/run/powerprofile/last")"

# --- unplug ---
battery
pp auto >/dev/null 2>&1
expect "unplugging restores the battery override" \
	"epp=power no_turbo=1 max_perf=50 aspm=powersupersave PL1=10000000 PL2=15000000 bright=19200 | last=saver override=saver" "$(state)"

plug
pp auto >/dev/null 2>&1
expect "replugging restores gaming" "gaming" "$(val "$root/run/powerprofile/last")"
battery
pp set bat >/dev/null 2>&1
expect "choosing bat on battery keeps the AC choice" "bat gaming" \
	"$(val "$root/run/powerprofile/choice-bat") $(val "$root/run/powerprofile/choice-ac")"

expect "leaving gaming puts the governor and epb back" "gov=schedutil epb=balance-power" "$(cpustate)"
expect "leaving gaming turns cooler_boost off; charge_end, named by no default, is left alone" \
	"shift=eco fan=silent boost=off super=off kbd=0 charge_end=80" "$(ecstate)"

# --- Wi-Fi: iw for the running device, NetworkManager for the next connection ---
: > "$root/nmcli.log"; : > "$root/iw.log"
pp set bat >/dev/null 2>&1
expect "wifi on: iw runs on every wireless interface, none is named in the config" \
"dev wlan0 set power_save on
dev wlan1 set power_save on" "$(sort "$root/iw.log")"
expect "wifi on: the connection is set in memory only, and only where there is one" \
"-t -f DEVICE,CON-UUID device
connection modify --temporary uuid 22222222-2222-2222-2222-222222222222 802-11-wireless.powersave 3" "$(val "$root/nmcli.log")"
expect "wifi: nothing asks NetworkManager to reapply a running device" "0" "$(grep -c reapply "$root/nmcli.log")"

plug; : > "$root/nmcli.log"; : > "$root/iw.log"
pp set ac >/dev/null 2>&1
expect "wifi off: iw turns power saving off" \
"dev wlan0 set power_save off
dev wlan1 set power_save off" "$(sort "$root/iw.log")"
expect "wifi off maps to powersave 2" \
	"connection modify --temporary uuid 22222222-2222-2222-2222-222222222222 802-11-wireless.powersave 2" \
	"$(grep modify "$root/nmcli.log")"
battery

# without NetworkManager only the running device changes, and that is not an error
mv "$root/bin/nmcli" "$root/bin/nmcli.off"; : > "$root/iw.log"
pp set bat >/dev/null 2>&1
expect "wifi: works without NetworkManager" "2" "$(wc -l < "$root/iw.log" | tr -d ' ')"
mv "$root/bin/nmcli.off" "$root/bin/nmcli"

# --- a setting this machine cannot take is said, not silently skipped ---
mkdir -p "$root/hold"
for c in 0 1; do
	mv "$S/devices/system/cpu/cpu$c/cpufreq/energy_performance_preference" "$root/hold/epp$c"
done
echo intel_cpufreq > "$S/devices/system/cpu/cpu0/cpufreq/scaling_driver"
echo passive > "$S/devices/system/cpu/intel_pstate/status"
out=$(pp --dry-run set bat 2>&1)
case $out in
*"epp needs HWP (Intel Speed Shift), which is not active here (cpufreq driver: intel_cpufreq)"*)
	ok "ok    " "a missing EPP is reported with the reason and the cpufreq driver" ;;
*) ok "FAIL  " "missing EPP not reported: $out"; failures=$((failures + 1)) ;;
esac
out=$(pp status 2>&1)
case $out in
*"cpufreq: intel_cpufreq  intel_pstate: passive  governor: schedutil"*"epp: n/a  epb: "*)
	ok "ok    " "status shows the driver, the governor and epp n/a" ;;
*) ok "FAIL  " "status output: $out"; failures=$((failures + 1)) ;;
esac
for c in 0 1; do
	mv "$root/hold/epp$c" "$S/devices/system/cpu/cpu$c/cpufreq/energy_performance_preference"
done
for c in 0 1; do
	mv "$S/devices/system/cpu/cpu$c/power/energy_perf_bias" "$root/hold/epb$c"
done
out=$(pp --dry-run set bat 2>&1)
case $out in
*"epb is not available on this CPU"*) ok "ok    " "a missing EPB is reported" ;;
*) ok "FAIL  " "missing EPB not reported: $out"; failures=$((failures + 1)) ;;
esac
for c in 0 1; do
	mv "$root/hold/epb$c" "$S/devices/system/cpu/cpu$c/power/energy_perf_bias"
done
echo intel_pstate > "$S/devices/system/cpu/cpu0/cpufreq/scaling_driver"
echo active > "$S/devices/system/cpu/intel_pstate/status"

# --- dry run ---
before=$(state)
out=$(pp --dry-run set saver 2>&1)
expect "--dry-run changes nothing" "$before" "$(state)"
case $out in
*'would write "1" to'*no_turbo*'would set shift_mode to "eco"'*) ok "ok    " "--dry-run says what it would do" ;;
*) ok "FAIL  " "--dry-run output: $out"; failures=$((failures + 1)) ;;
esac
: > "$root/nmcli.log"; : > "$root/iw.log"
out=$(pp --dry-run set bat 2>&1)
case $out in
*"would run: iw dev wlan0 set power_save on"*"would run: nmcli connection modify --temporary uuid 2222"*)
	ok "ok    " "--dry-run shows the iw and nmcli commands" ;;
*) ok "FAIL  " "--dry-run wifi output: $out"; failures=$((failures + 1)) ;;
esac
expect "--dry-run runs neither iw nor the modifying nmcli command" \
	"-t -f DEVICE,CON-UUID device|0" "$(val "$root/nmcli.log")|$(wc -c < "$root/iw.log" | tr -d ' ')"

# --- the user's choice, then a hook's request, then the default ---
rm -f "$root"/run/powerprofile/choice-* "$root/run/powerprofile/request"
req() { val "$root/run/powerprofile/request"; }
now() { val "$root/run/powerprofile/last"; }
run() { pp "$@" >/dev/null 2>&1; }

plug
run set gaming; run request saver; run request gaming; run request ac
expect "a request does not replace the user's choice" "gaming ac" "$(now) $(req)"
run reset
expect "reset lets the request through" "ac - ac" "$(now) $(override) $(req)"
run release ac
expect "releasing the request leaves the default" "ac -" "$(now) $(req)"

run request gaming
expect "a request replaces the default" "gaming -" "$(now) $(override)"
run set ac
expect "choosing the default beats a request" "ac ac gaming" "$(now) $(override) $(req)"
run release gaming
expect "releasing a request keeps the choice" "ac ac -" "$(now) $(override) $(req)"
run reset

battery; run auto
run request gaming
expect "a request that does not fit is accepted" "0" "$?"
expect "...and kept while the default applies" "bat gaming" "$(now) $(req)"
plug; run auto
expect "...until charger power lets it apply" "gaming" "$(now)"
battery; run auto
run set saver
plug; run auto
expect "a battery choice does not hide the request on AC" "gaming" "$(now)"
battery; run auto
expect "...and returns on battery" "saver" "$(now)"
run release gaming
expect "release works while the request does not fit" "saver -" "$(now) $(req)"

plug; run request gaming
run release saver
expect "releasing another name changes nothing" "gaming" "$(req)"
run --dry-run release gaming
run --dry-run set saver
run --dry-run reset
expect "--dry-run changes no saved state" "gaming" "$(req)"
case $(pp --dry-run release gaming 2>&1) in
*cooler_boost*) ok "ok    " "--dry-run release says what would apply" ;;
*) ok "FAIL  " "--dry-run release printed nothing useful"; failures=$((failures + 1)) ;;
esac
echo removed-profile > "$root/run/powerprofile/request"
run auto
expect "a request the config no longer has is dropped" "ac -" "$(now) $(req)"
run request nosuch
expect "requesting an unknown profile is refused" "1" "$?"
run request gaming
expect "status --porcelain has the request" "request=gaming" \
	"$(pp status --porcelain | grep '^request=')"
case $(pp status 2>/dev/null) in
"ac: yes  profile: gaming  choice: none  request: gaming"*) ok "ok    " "status shows the request on the first line" ;;
*) ok "FAIL  " "status first line"; failures=$((failures + 1)) ;;
esac
run release gaming

# --- NVIDIA clock locks, through NVML ---
plug; : > "$root/nvml.log"
pp set gaming >/dev/null 2>&1
expect "gaming locks both clocks, max read from the GPU" \
"init
lock core 800 2100
lock mem 6001 7001
shutdown" "$(val "$root/nvml.log")"

: > "$root/nvml.log"
pp set ac >/dev/null 2>&1
expect "a profile that inherits auto from [default] unlocks them" \
"init
unlock core
unlock mem
shutdown" "$(val "$root/nvml.log")"

echo disconnected > "$hdmi"; : > "$root/nvml.log"
pp set gaming >/dev/null 2>&1
expect "without a display, clocks are released, not locked" "0 2" \
	"$(grep -c '^lock' "$root/nvml.log") $(grep -c '^unlock' "$root/nvml.log")"
printf '[bat]\nepp = power\n[ac]\ngpu_clock = 900\nclocks_without_display = on\n' > "$root/nodisp.conf"
: > "$root/nvml.log"
"$root/powerprofile" --config "$root/nodisp.conf" set ac >/dev/null 2>&1
expect "clocks_without_display = on locks anyway" "lock core 900 900" "$(grep '^lock' "$root/nvml.log")"
echo connected > "$hdmi"

echo suspended > "$nv/power/runtime_status"; : > "$root/nvml.log"
out=$(pp set gaming 2>&1)
expect "a suspended GPU is not woken: NVML is never opened" "" "$(val "$root/nvml.log" | grep -v '^-$')"
expect "...and that is not a warning" "" "$out"
out=$(pp status 2>&1)
case $out in
*"nvidia: 0000:01:00.0 suspended"*) ok "ok    " "status says the GPU is suspended" ;;
*) ok "FAIL  " "status suspended: $out"; failures=$((failures + 1)) ;;
esac
expect "...without opening it" "" "$(val "$root/nvml.log" | grep -v '^-$')"
echo active > "$nv/power/runtime_status"

out=$(pp status 2>&1)
case $out in
*"nvidia: 0000:01:00.0  core: 810 MHz  mem: 7001 MHz"*) ok "ok    " "status shows the live clocks" ;;
*) ok "FAIL  " "status clocks: $out"; failures=$((failures + 1)) ;;
esac

: > "$root/nvml.log"
out=$(NVML_NOMEM=1 pp set gaming 2>&1)
case $out in
*"this GPU or driver cannot lock the memory clock"*) ok "ok    " "a memory lock the GPU refuses is reported" ;;
*) ok "FAIL  " "memory lock refusal: $out"; failures=$((failures + 1)) ;;
esac
expect "...and the core is still locked" "1" "$(grep -c 'lock core 800 2100' "$root/nvml.log")"

: > "$root/nvml.log"
out=$(pp --dry-run set gaming 2>&1)
case $out in
*"would lock gpu_clock to 800-max MHz"*"would lock mem_clock to 6001-max MHz"*)
	ok "ok    " "--dry-run says which clocks it would lock" ;;
*) ok "FAIL  " "--dry-run gpu output: $out"; failures=$((failures + 1)) ;;
esac
expect "--dry-run does not open NVML" "" "$(val "$root/nvml.log" | grep -v '^-$')"

printf '[bat]\nepp = power\n[ac]\ngpu_clock = 3000-max\n' > "$root/gpu.conf"
out=$("$root/powerprofile" --config "$root/gpu.conf" set ac 2>&1)
case $out in
*"gpu_clock: 3000 MHz is above the highest this GPU supports, 2100 MHz"*)
	ok "ok    " "a floor above the GPU's highest clock is refused" ;;
*) ok "FAIL  " "floor above max: $out"; failures=$((failures + 1)) ;;
esac

printf '[bat]\nepp = power\n[ac]\ngpu_clock = 900\nmem_clock = 810-1000\n' > "$root/gpu.conf"
: > "$root/nvml.log"
"$root/powerprofile" --config "$root/gpu.conf" set ac >/dev/null 2>&1
expect "a single clock fixes it, a range is taken as given" \
"lock core 900 900
lock mem 810 1000" "$(grep '^lock' "$root/nvml.log")"

mv "$root/libnvidia-ml.so.1" "$root/libnvidia-ml.so.1.off"
out=$(pp set gaming 2>&1)
case $out in
*"cannot load NVML"*) ok "ok    " "a lock without NVML is reported" ;;
*) ok "FAIL  " "missing NVML: $out"; failures=$((failures + 1)) ;;
esac
out=$(pp set ac 2>&1)
expect "unlocking without NVML is not an error: there is nothing to undo" "" "$out"
mv "$root/libnvidia-ml.so.1.off" "$root/libnvidia-ml.so.1"

echo 0x8086 > "$nv/vendor"
out=$(pp set gaming 2>&1)
case $out in
*"no NVIDIA GPU found"*) ok "ok    " "a lock with no NVIDIA GPU is reported" ;;
*) ok "FAIL  " "no NVIDIA GPU: $out"; failures=$((failures + 1)) ;;
esac
out=$(pp set ac 2>&1)
expect "unlocking with no NVIDIA GPU is silent" "" "$out"
echo 0x10de > "$nv/vendor"
battery

# --- listing ---
expect "list prints the profile names" "bat ac gaming saver" "$(pp list | tr '\n' ' ' | sed 's/ $//')"
pp status >/dev/null 2>&1
expect "status runs" "0" "$?"

# --- on_battery and on_ac name the profiles `auto` applies ---
{
	printf 'on_battery = battery\non_ac = balanced\n'
	sed -e 's/^\[bat\]/[battery]/' -e 's/^\[ac\]/[balanced]/' "$conf"
} > "$root/named.conf"

named() {
	"$root/powerprofile" --config "$root/named.conf" "$@"
}

applied() {
	printf 'last=%s override=%s' "$(val "$root/run/powerprofile/last")" \
		"$(override)"
}

expect "the base profiles can have any name" "battery balanced gaming saver" \
	"$(named list | tr '\n' ' ' | sed 's/ $//')"

battery
named set saver >/dev/null 2>&1
expect "a manual override still works with renamed base profiles" \
	"last=saver override=saver" "$(applied)"
named auto >/dev/null 2>&1
expect "auto keeps the override" "last=saver override=saver" "$(applied)"
named set battery >/dev/null 2>&1
expect "choosing the on_battery profile is a choice too" \
	"last=battery override=battery" "$(applied)"
named reset >/dev/null 2>&1

plug
named auto >/dev/null 2>&1
expect "auto on AC applies the on_ac profile" "last=balanced override=-" "$(applied)"
named set gaming >/dev/null 2>&1
expect "gaming is an override on AC" "last=gaming override=gaming" "$(applied)"
named set balanced >/dev/null 2>&1
expect "choosing the on_ac profile replaces it" \
	"last=balanced override=balanced" "$(applied)"
named reset >/dev/null 2>&1
expect "reset returns to the default" "last=balanced override=-" "$(applied)"

battery
named auto >/dev/null 2>&1
expect "auto on battery applies the on_battery profile" \
	"last=battery override=-" "$(applied)"
named set bat >/dev/null 2>&1
expect "the default names are gone once the keys rename them" "1" "$?"

printf 'on_battery = nope\n[bat]\nepp = power\n[ac]\nepp = power\n' > "$root/bad.conf"
out=$("$root/powerprofile" --config "$root/bad.conf" list 2>&1)
expect "config error: on_battery names no profile" "1" "$?"
case $out in
*'on_battery is "nope"'*) ok "ok    " "...and the message names the key" ;;
*) ok "FAIL  " "on_battery message: $out"; failures=$((failures + 1)) ;;
esac
printf 'on_ac = nope\n[bat]\nepp = power\n[ac]\nepp = power\n' > "$root/bad.conf"
"$root/powerprofile" --config "$root/bad.conf" list >/dev/null 2>&1
expect "config error: on_ac names no profile" "1" "$?"
printf 'on_ac = default\n[default]\nepp = power\n[bat]\nepp = power\n[ac]\nepp = power\n' > "$root/bad.conf"
"$root/powerprofile" --config "$root/bad.conf" list >/dev/null 2>&1
expect "config error: [default] is not a profile on_ac can name" "1" "$?"

# --- config errors ---
bad() { # WHAT SNIPPET
	printf '[bat]\nepp = power\n[ac]\nepp = power\n%s\n' "$2" > "$root/bad.conf"
	"$root/powerprofile" --config "$root/bad.conf" list >/dev/null 2>&1
	expect "config error: $1" "1" "$?"
}
bad "bad epp word" "[x]
epp = turbo"
bad "turbo not on/off" "[x]
turbo = maybe"
bad "max_perf out of range" "[x]
max_perf = 500"
bad "refresh not a number" "[x]
refresh = fast"
bad "bad epb word" "[x]
epb = turbo"
bad "gpu_clock not a clock" "[x]
gpu_clock = fast"
bad "gpu_clock range upside down" "[x]
gpu_clock = 900-800"
bad "gpu_clock of zero" "[x]
gpu_clock = 0-max"
bad "gpu_clock negative" "[x]
gpu_clock = -5"
bad "mem_clock with no maximum" "[x]
mem_clock = 6001-"
bad "mem_clock max as the minimum" "[x]
mem_clock = max-max"
bad "duplicate section" "[bat]"
bad "only in [default]" "[default]
only = ac"
bad "[default] twice" "[default]
[default]"
bad "bad value in [default]" "[default]
turbo = maybe"
printf '[bat]\nepp = power\n' > "$root/bad.conf"
"$root/powerprofile" --config "$root/bad.conf" list >/dev/null 2>&1
expect "config error: missing [ac]" "1" "$?"
printf '[bat]\nepp = power\nbogus = 1\n[ac]\nepp = power\n' > "$root/bad.conf"
"$root/powerprofile" --config "$root/bad.conf" list >/dev/null 2>&1
expect "an unknown key only warns" "0" "$?"

# --- values only the firmware can judge are refused when applied, not written ---
printf '[bat]\nshift_mode = ludicrous\nfan_mode = basic\n[ac]\nepp = power\n' > "$root/bad.conf"
before=$(val "$ec/shift_mode")
"$root/powerprofile" --config "$root/bad.conf" set bat >/dev/null 2>&1
expect "an EC value the firmware rejects is not written" "$before" "$(val "$ec/shift_mode")"
expect "...and the next attribute still is" "basic" "$(val "$ec/fan_mode")"

# --- a governor this driver does not offer is refused, not written ---
printf '[bat]\ngovernor = ludicrous\n[ac]\nepp = power\n' > "$root/bad.conf"
before=$(val "$S/devices/system/cpu/cpu1/cpufreq/scaling_governor")
out=$("$root/powerprofile" --config "$root/bad.conf" set bat 2>&1)
expect "an unavailable governor is not written" "$before" "$(val "$S/devices/system/cpu/cpu1/cpufreq/scaling_governor")"
case $out in
*'governor "ludicrous" is not available'*"supported: performance powersave schedutil"*)
	ok "ok    " "...and the message lists what is supported" ;;
*) ok "FAIL  " "governor message: $out"; failures=$((failures + 1)) ;;
esac

# --- a config anybody could have edited is refused, when running as root ---
if [ "$(id -u)" = 0 ]; then
	cp "$conf" "$root/open.conf"
	chmod 666 "$root/open.conf"
	"$root/powerprofile" --config "$root/open.conf" list >/dev/null 2>&1
	expect "a world-writable config is refused as root" "1" "$?"
fi

# --- options ---
"$root/powerprofile" set >/dev/null 2>&1
expect "set needs a name" "1" "$?"
"$root/powerprofile" auto list >/dev/null 2>&1
expect "one command at a time" "1" "$?"
"$root/powerprofile" --profile gaming >/dev/null 2>&1
expect "the old options are gone" "1" "$?"
"$root/powerprofile" frobnicate >/dev/null 2>&1
expect "an unknown command is refused" "1" "$?"
"$root/powerprofile" auto --once >/dev/null 2>&1
expect "--once is only for watch" "1" "$?"
"$root/powerprofile" --verbose --config "$conf" list >/dev/null 2>&1
expect "options can come before the command" "0" "$?"
"$root/powerprofile" set nope --config "$conf" >/dev/null 2>&1
expect "an unknown profile is refused" "1" "$?"
"$root/powerprofile" set default --config "$conf" >/dev/null 2>&1
expect "[default] is not a profile you can apply" "1" "$?"

# --- watch: the refresh rate of the profile applied last ---
printf '[default]\nrefresh = max\n[bat]\nrefresh = 60\n[ac]\nepp = power\n' > "$root/watch.conf"
printf '#!/bin/sh\necho "$*" >> "%s/rates"\n' "$root" > "$root/bin/rate"
chmod +x "$root/bin/rate"
watch() {
	: > "$root/rates"
	env -u DISPLAY -u WAYLAND_DISPLAY "$root/powerprofile" --config "$root/watch.conf" watch "$@"
}
rates() { tr '\n' ',' < "$root/rates" | sed 's/,$//'; }

echo bat > "$root/run/powerprofile/last"
watch --once --exec "$root/bin/rate" >/dev/null 2>&1
expect "watch --exec gets the profile's rate" "60" "$(rates)"
echo ac > "$root/run/powerprofile/last"
watch --once --exec "$root/bin/rate" --output DP-1 >/dev/null 2>&1
expect "...or [default]'s, and the output" "max DP-1" "$(rates)"
watch --once >/dev/null 2>&1
expect "watch outside a session fails" "1" "$?"
if ! "$root/powerprofile" --version | grep -q '(x11)'; then
	env -u WAYLAND_DISPLAY DISPLAY=:9 "$root/powerprofile" --config "$root/watch.conf" \
		watch --once >/dev/null 2>&1
	expect "watch on X11 without X11 support fails" "1" "$?"
fi
out=$(env -u DISPLAY WAYLAND_DISPLAY=wayland-9 "$root/powerprofile" \
	--config "$root/watch.conf" --dry-run watch --once 2>&1)
expect "watch picks Wayland from WAYLAND_DISPLAY" "would set the refresh rate to max (wayland)" "$out"
watch --once --exec "$root/nosuch" >/dev/null 2>&1
expect "a missing command does not stop watch" "0" "$?"

: > "$root/rates"
env -u DISPLAY -u WAYLAND_DISPLAY "$root/powerprofile" --config "$root/watch.conf" \
	watch --exec "$root/bin/rate" >/dev/null 2>&1 &
wpid=$!
sleep 1
echo bat > "$root/run/powerprofile/last"; sleep 1
echo bat > "$root/run/powerprofile/last"; sleep 1
echo ac > "$root/run/powerprofile/last"; sleep 1
kill "$wpid"; wait "$wpid" 2>/dev/null
expect "watch follows profile changes, not rewrites" "max,60,max" "$(rates)"

# --- watch puts back the rate it replaced ---
# A fake Wayland helper for a panel with 144, 120, 60 and 48 Hz modes.
mkdir -p "$root/libexec/powerprofile" "$root/xdg"
cat > "$root/libexec/powerprofile/refresh-wlr" <<'HELPER'
#!/bin/sh
panel=$PANEL_FILE
case $1 in
--get) echo "eDP-1 $(cat "$panel")"; exit 0 ;;
max) r=144.028 ;;
min) r=48 ;;
*) r=$(printf '144.028\n120\n60.003\n48\n' | awk -v w="$1" \
	'{ d = $1 - w; if (d < 0) d = -d; if (NR == 1 || d < b) { b = d; r = $1 } } END { print r }') ;;
esac
echo "$r" > "$panel"
echo "$r"
HELPER
chmod +x "$root/libexec/powerprofile/refresh-wlr"
printf '[bat]\nrefresh = 60\n[ac]\nepp = power\n[saver]\nrefresh = min\n[gaming]\nrefresh = max\n' \
	> "$root/restore.conf"

w() {
	echo "$1" > "$root/run/powerprofile/last"
	env -u DISPLAY WAYLAND_DISPLAY=wayland-9 XDG_RUNTIME_DIR=$root/xdg PANEL_FILE=$root/panel \
		"$root/powerprofile" --config "$root/restore.conf" watch --once >/dev/null 2>&1
}
panel() { echo "$1" > "$root/panel"; }
at() { cat "$root/panel"; }
saved() { val "$root/xdg/powerprofile-refresh"; }

rm -f "$root/xdg/powerprofile-refresh"
panel 144.028; w bat
expect "a lower rate remembers the one it replaced" "60.003 eDP-1 60.003 144.028" "$(at) $(saved)"
w ac
expect "a profile without refresh puts it back" "144.028 -" "$(at) $(saved)"
panel 120; w bat; w ac
expect "...whatever it was" "120" "$(at)"
panel 144.028; w bat; panel 48; w ac
expect "a rate changed by hand since is kept" "48 -" "$(at) $(saved)"
panel 144.028; w bat; w saver
expect "min, keeping the first rate replaced" "48 eDP-1 48.000 144.028" "$(at) $(saved)"
w ac
expect "...which is the one put back" "144.028" "$(at)"
panel 144.028; w bat; panel 144.028; w bat; w ac
expect "a rate reset by the compositor is lowered and put back again" "144.028 -" "$(at) $(saved)"
panel 60.003; w gaming; w ac
expect "an explicit max is undone too" "60.003 -" "$(at) $(saved)"
panel 144.028; w ac
expect "nothing to put back: left alone" "144.028 -" "$(at) $(saved)"
echo bat > "$root/run/powerprofile/last"
env -u DISPLAY -u XDG_RUNTIME_DIR WAYLAND_DISPLAY=wayland-9 PANEL_FILE=$root/panel \
	"$root/powerprofile" --config "$root/restore.conf" watch --once >/dev/null 2>&1
echo ac > "$root/run/powerprofile/last"
env -u DISPLAY -u XDG_RUNTIME_DIR WAYLAND_DISPLAY=wayland-9 PANEL_FILE=$root/panel \
	"$root/powerprofile" --config "$root/restore.conf" watch --once >/dev/null 2>&1
expect "without XDG_RUNTIME_DIR nothing is put back" "60.003" "$(at)"
: > "$root/rates"
echo ac > "$root/run/powerprofile/last"
env -u DISPLAY -u WAYLAND_DISPLAY "$root/powerprofile" --config "$root/restore.conf" \
	watch --once --exec "$root/bin/rate" >/dev/null 2>&1
expect "--exec is not asked to put anything back" "" "$(rates)"
printf '[bat]\nrefresh = min\n[ac]\nrefresh = max\n' > "$root/min.conf"
"$root/powerprofile" --config "$root/min.conf" list >/dev/null 2>&1
expect "refresh takes min" "0" "$?"

# --- status --porcelain ---
out=$(pp status --porcelain)
expect "porcelain: one key=value per line" "" "$(printf '%s\n' "$out" | grep -v '^[a-z0-9_]*=')"
expect "porcelain: the keys, in order" \
	"ac profile choice request cpufreq intel_pstate governor epp epb no_turbo max_perf pl1 pl2" \
	"$(printf '%s\n' "$out" | grep -v '^nvidia' | cut -d= -f1 | tr '\n' ' ' | sed 's/ $//')"
expect "porcelain: none is empty" "request=" "$(printf '%s\n' "$out" | grep '^request=')"
pp auto --porcelain >/dev/null 2>&1
expect "--porcelain is only for status" "1" "$?"

# --- brightness: profiles only dim, and a profile without it puts it back ---
bfile=$S/class/backlight/intel_backlight/brightness
printf '[bat]\nbrightness = 40\n[ac]\nepp = power\n[saver]\nonly = bat\nbrightness = 20\n' \
	> "$root/bright.conf"
b() { "$root/powerprofile" --config "$root/bright.conf" "$@" >/dev/null 2>&1; }
bright() { echo "$(cat "$bfile") $(val "$root/run/powerprofile/brightness")"; }
rm -f "$root/run/powerprofile/last" "$root/run/powerprofile/brightness" \
	"$root"/run/powerprofile/choice-*

plug; echo 90000 > "$bfile"; b auto
battery; b auto
expect "unplugging dims, remembering the brightness" "38400 intel_backlight 38400 90000" "$(bright)"
plug; b auto
expect "plugging in puts it back" "90000 -" "$(bright)"
echo 30000 > "$bfile"; battery; b auto
expect "a darker screen is not brightened" "30000 -" "$(bright)"
plug; b auto
expect "...and nothing is put back" "30000 -" "$(bright)"
echo 90000 > "$bfile"; battery; b auto; b set saver
expect "a dimmer profile keeps the first brightness" "19200 intel_backlight 19200 90000" "$(bright)"
b reset; b reset
expect "...also through a brighter one" "19200 intel_backlight 19200 90000" "$(bright)"
plug; b auto
expect "...which is the one put back" "90000 -" "$(bright)"
battery; b auto; echo 50000 > "$bfile"; plug; b auto
expect "a brightness set by hand since is kept" "50000 -" "$(bright)"
battery; b auto; b --dry-run set saver; plug; b --dry-run auto
expect "--dry-run neither dims nor puts back" "38400 intel_backlight 38400 50000" "$(bright)"
b auto
expect "...then a real run does" "50000 -" "$(bright)"

# --- requests through the socket ---
if command -v python3 >/dev/null; then
	sock=$root/run/powerprofile.sock
	: > "$root/serve.log"
	python3 "$(dirname "$0")/fake-socket.py" "$sock" "$root/powerprofile" "$root/serve.log" \
		> "$root/fake-socket.out" 2>&1 &
	spid=$!
	i=0
	while ! grep -q ready "$root/fake-socket.out" 2>/dev/null && [ "$i" -lt 50 ]; do
		sleep 0.1; i=$((i + 1))
	done

	rp() { POWERPROFILE_TEST_REMOTE=1 "$root/powerprofile" "$@"; }
	# send LINE: what the server answers a raw request
	send() {
		printf '%s' "$1" | python3 -c '
import socket, sys
s = socket.socket(socket.AF_UNIX); s.connect(sys.argv[1])
s.sendall(sys.stdin.buffer.read()); s.shutdown(socket.SHUT_WR)
out = b""
while True:
    b = s.recv(4096)
    if not b: break
    out += b
sys.stdout.write(out.decode().replace("\x1f", "^"))' "$sock"
	}

	plug; rp reset >/dev/null 2>&1; rp auto >/dev/null 2>&1
	rp set gaming >/dev/null 2>&1
	expect "set through the socket" "0 gaming gaming" "$? $(now) $(override)"
	rp reset >/dev/null 2>&1
	expect "reset through the socket" "ac -" "$(now) $(override)"
	rp request gaming >/dev/null 2>&1; rp release gaming >/dev/null 2>&1
	expect "request and release through the socket" "ac -" "$(now) $(req)"
	out=$(rp set nosuch 2>&1)
	expect "an error comes back, with its status" "1 powerprofile: no such profile \"nosuch\"" "$? $out"
	battery; out=$(rp set gaming 2>&1); st=$?; plug
	expect "a refused profile comes back too" "1 powerprofile: gaming is for AC power" "$st $out"
	rp --verbose auto 2>&1 | grep -q "applied profile ac"
	expect "--verbose is passed on" "0" "$?"
	rp --config "$conf" auto >/dev/null 2>&1
	expect "--config is not sent" "1" "$?"
	expect "status stays local" "0" "$(rp status >/dev/null 2>&1; echo $?)"
	grep -q "uid [0-9]*: request gaming" "$root/serve.log"
	expect "the server logs who asked" "0" "$?"

	expect "list is not served" "powerprofile: not a command the socket takes
^status 2" "$(send 'list
')"
	expect "neither is serve" "powerprofile: not a command the socket takes
^status 2" "$(send 'serve
')"
	expect "set needs a name" "powerprofile: needs a profile name
^status 2" "$(send 'set
')"
	expect "auto takes none" "powerprofile: takes no profile name
^status 2" "$(send 'auto gaming
')"
	expect "no options" "powerprofile: malformed request
^status 2" "$(send '--config /tmp/x
')"
	expect "no path characters" "powerprofile: malformed request
^status 2" "$(send 'set ../etc
')"
	expect "no extra words" "powerprofile: malformed request
^status 2" "$(send 'set a b
')"
	expect "a long request is refused" "powerprofile: malformed request
^status 2" "$(send "set $(printf '%080d' 0)
")"
	expect "an unterminated request is refused" "powerprofile: malformed request
^status 2" "$(send 'auto')"
	expect "an empty request is refused" "powerprofile: malformed request
^status 2" "$(send '
')"

	kill "$spid"; wait "$spid" 2>/dev/null
	rm -f "$sock"
	out=$(rp auto 2>&1)
	expect "without the socket, it says what to do" \
		"1 powerprofile: needs root: use sudo, or enable powerprofile.socket" "$? $out"
	"$root/powerprofile" serve </dev/null >/dev/null 2>&1
	expect "serve refuses anything but a connection" "1" "$?"
else
	echo "skip  socket tests: python3 is not installed"
fi

if [ "$failures" -ne 0 ]; then
	echo "$failures test(s) failed"
	exit 1
fi
echo "all profile tests passed"
