#!/bin/sh
# kanso-power against made-up /sys trees. Changes nothing on this computer.
# usage: power_test.sh <kanso-power>
set -u
BIN=$1
T=$(mktemp -d) || exit 1
pid=
trap '[ -z "$pid" ] || kill $pid 2>/dev/null; rm -rf "${T:?}"' EXIT
fail=0
C=sys/devices/system/cpu

w() { mkdir -p "$(dirname "$T/$r/$1")"; printf '%s\n' "$2" >"$T/$r/$1"; }
ask() { "$BIN" --socket "kanso-power-test-$$-$r" "$@"; }
start() {
	# The service looks up its caller in /proc.
	[ -e "$T/$r/proc" ] || ln -s /proc "$T/$r/proc"
	"$BIN" --serve --root "$T/$r" --socket "kanso-power-test-$$-$r" \
		2>"$T/$r.log" &
	pid=$!
	for _ in 1 2 3 4 5 6 7 8 9 10; do
		ask get >/dev/null 2>&1 && return
		sleep 0.1
	done
	echo "FAIL $r: the service does not answer"; fail=1
}
stop() { kill $pid; wait $pid 2>/dev/null; pid=; }
is() {  # is FILE WANTED
	got=$(cat "$T/$r/$1" 2>/dev/null)
	[ "$got" = "$2" ] && return
	echo "FAIL $r: $1 is '$got', not '$2'"; fail=1
}
says() {  # says WANTED-LINE COMMAND...
	want=$1; shift
	"$@" 2>&1 | grep -qxF "$want" && return
	echo "FAIL $r: '$*' does not say '$want'"; fail=1
}

# An older AMD PC: fixed speed steps, a boost switch, one deep idle state.
r=steps
for p in 0 1; do
	d=$C/cpufreq/policy$p
	w $d/scaling_driver acpi-cpufreq
	w $d/scaling_available_governors "ondemand userspace performance schedutil"
	w $d/scaling_governor userspace
	w $d/scaling_available_frequencies "2800000 2200000 1500000 800000"
	w $d/cpuinfo_min_freq 800000
	w $d/cpuinfo_max_freq 2800000
	w $d/scaling_max_freq 2800000
	s=0
	for state in "POLL 0" "C1 0" "C2 100"; do
		w $C/cpu$p/cpuidle/state$s/name "${state% *}"
		w $C/cpu$p/cpuidle/state$s/latency "${state#* }"
		w $C/cpu$p/cpuidle/state$s/disable 0
		s=$((s + 1))
	done
done
w $C/cpufreq/boost 1
start
says profile=balanced ask
is $C/cpufreq/policy1/scaling_governor schedutil
says profile=low ask profile low
is $C/cpufreq/policy1/scaling_governor schedutil
is $C/cpufreq/policy1/scaling_max_freq 1500000
is $C/cpufreq/boost 0
says profile=performance ask profile performance
is $C/cpufreq/policy0/scaling_governor performance
is $C/cpufreq/policy0/scaling_max_freq 2800000
is $C/cpufreq/boost 1
says idle=shallow ask idle shallow
is $C/cpu1/cpuidle/state2/disable 1
is $C/cpu1/cpuidle/state1/disable 0
says "ERR bad request" ask profile turbo
says "ERR bad request" ask profile
says "ERR bad request" ask profile ../../etc
# The choice is kept over a restart and applied again.
stop
w $C/cpufreq/policy0/scaling_governor userspace
w $C/cpu0/cpuidle/state2/disable 0
start
says profile=performance ask
is $C/cpufreq/policy0/scaling_governor performance
is $C/cpu0/cpuidle/state2/disable 1
ask idle deep >/dev/null
is $C/cpu0/cpuidle/state2/disable 0
# A computer that refuses a value keeps the profile it had.
mv "$T/$r/$C/cpufreq/policy1/scaling_max_freq" "$T/moved-away"
says "ERR the computer refused the setting" ask profile low
says profile=performance ask
is $C/cpufreq/policy0/scaling_governor performance
is $C/cpufreq/boost 1
stop

# A newer laptop: the processor weighs speed and power itself, and the maker
# has its own profiles.
r=laptop
d=$C/cpufreq/policy0
w $d/scaling_driver intel_pstate
w $d/scaling_available_governors "performance powersave"
w $d/scaling_governor performance
w $d/energy_performance_available_preferences \
	"default performance balance_performance balance_power power"
w $d/energy_performance_preference performance
w $d/cpuinfo_min_freq 400000
w $d/cpuinfo_max_freq 4200000
w $d/scaling_max_freq 4200000
w $C/intel_pstate/no_turbo 0
w sys/firmware/acpi/platform_profile_choices "low-power balanced performance"
w sys/firmware/acpi/platform_profile performance
start
is $d/scaling_governor powersave
is $d/energy_performance_preference balance_performance
is sys/firmware/acpi/platform_profile balanced
ask profile low >/dev/null
is $d/energy_performance_preference power
is $d/scaling_max_freq 4200000
is $C/intel_pstate/no_turbo 1
is sys/firmware/acpi/platform_profile low-power
ask profile performance >/dev/null
is $d/scaling_governor performance
is $C/intel_pstate/no_turbo 0
is sys/firmware/acpi/platform_profile performance
says "ERR this computer has no deep idle states" ask idle shallow
stop

# A virtual machine: nothing to set.
r=bare
mkdir -p "$T/$r/$C"
start
says none=1 ask
says "ERR this computer has no power profiles" ask profile low
stop

# A program in a jail may look but not change; one that cannot be read
# counts as jailed.
r=jail
d=$C/cpufreq/policy0
w $d/scaling_driver acpi-cpufreq
w $d/scaling_available_governors "performance schedutil"
w $d/scaling_governor schedutil
w $d/cpuinfo_min_freq 800000
w $d/cpuinfo_max_freq 2800000
w $d/scaling_max_freq 2800000
mkdir -p "$T/$r/proc"
caller() {  # caller CGROUP COMMAND...: asks from a program in CGROUP
	cgroup=$1; shift
	sh -c 'mkdir -p "$1/$$"; echo "0::$2" >"$1/$$/cgroup"; shift 2
		exec "$@"' sh "$T/$r/proc" "$cgroup" \
		"$BIN" --socket "kanso-power-test-$$-$r" "$@"
}
start
refused="ERR only the person at the screen can change this"
says "$refused" caller /jail-1000-game profile performance
says "$refused" ask profile performance
is $d/scaling_governor schedutil
says profile=balanced caller /jail-1000-game get
says profile=performance caller /session profile performance
is $d/scaling_governor performance
stop

[ $fail = 0 ] && echo "PASS power_test"
exit $fail
