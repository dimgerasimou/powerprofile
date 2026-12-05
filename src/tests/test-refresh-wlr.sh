#!/bin/sh
# See LICENSE file for copyright and license details.
#
# Runs libexec/refresh-wlr against a fake wlr-randr that answers --json from
# a file and records what it is asked to set.
#
# usage: test-refresh-wlr.sh BUILDDIR

dir=${1:-build/tests}
script=$(dirname "$0")/../../libexec/refresh-wlr
root=$dir/wlr-root
failures=0

command -v jq >/dev/null || { echo "skip  jq is not installed"; exit 0; }

rm -rf "$root"
mkdir -p "$root/bin"

cat > "$root/bin/wlr-randr" <<'FAKE'
#!/bin/sh
if [ "$1" = --json ]; then cat "$FAKE_JSON"; else echo "$*" >> "$FAKE_SET"; fi
FAKE
chmod +x "$root/bin/wlr-randr"

# outputs CUR: the panel at 144 or 60 Hz, next to a monitor at 144 Hz
outputs() {
	if [ "$1" = 60 ]; then a=false b=true; else a=true b=false; fi
	cat > "$root/outputs.json" <<JSON
[{"name":"HDMI-A-1","enabled":true,"modes":[
  {"width":2560,"height":1440,"refresh":143.990997,"current":true},
  {"width":3840,"height":2160,"refresh":59.939999,"current":false},
  {"width":2560,"height":1440,"refresh":119.998001,"current":false},
  {"width":2560,"height":1440,"refresh":59.951,"current":false}]},
 {"name":"eDP-1","enabled":true,"modes":[
  {"width":1920,"height":1080,"refresh":144.028,"current":$a},
  {"width":1920,"height":1080,"refresh":60.002998,"current":$b}]}]
JSON
}

# run CUR ARGS...: the exit status and what was set, or "-"
run() {
	outputs "$1"
	shift
	: > "$root/set"
	PATH=$root/bin:$PATH FAKE_JSON=$root/outputs.json FAKE_SET=$root/set \
		sh "$script" "$@" 2>/dev/null
	rc=$?
	out=$(cat "$root/set")
	echo "$rc ${out:--}"
}

expect() {
	if [ "$2" = "$3" ]; then
		echo "ok    $1"
	else
		echo "FAIL  $1 (wanted \"$2\", got \"$3\")"
		failures=$((failures + 1))
	fi
}

expect "60 Hz on the panel" "0 --output eDP-1 --mode 1920x1080@60.002998" "$(run 144 60)"
expect "max on the panel" "0 --output eDP-1 --mode 1920x1080@144.028" "$(run 60 max)"
expect "already there: nothing is set" "0 -" "$(run 144 max)"
expect "already there, by number" "0 -" "$(run 60 60)"
expect "a named output, closest rate" "0 --output HDMI-A-1 --mode 2560x1440@119.998001" "$(run 144 110 HDMI-A-1)"
expect "only modes at the current resolution" "0 --output HDMI-A-1 --mode 2560x1440@59.951" "$(run 144 50 HDMI-A-1)"
expect "an unknown output sets nothing" "0 -" "$(run 144 60 nosuch)"
expect "a bad value is refused" "1 -" "$(run 144 fast)"
expect "an empty value is refused" "1 -" "$(run 144 '')"

if [ "$failures" -ne 0 ]; then
	echo "$failures refresh tests failed"
	exit 1
fi
echo "all refresh tests passed"
