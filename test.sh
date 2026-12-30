#!/bin/bash
# Automatic checks 1 to 6 and 8 from REQUIREMENTS.md, section 11.
# Check 7 tested live mode, which the program no longer has.
# Exit code 0 means that all checks passed.

cd "$(dirname "$0")" || exit 1

BUILD="gcc -std=c11 -Wall -Wextra -O2"
RUN="timeout 30 taskset -c 0"	# one core, and never wait forever
OUT=$(mktemp -d)
failed=0

trap 'rm -rf "$OUT" rr_sim_race' EXIT

# check NAME COMMAND...: run the command, print PASS or FAIL.
check() {
	local name=$1
	shift
	if "$@"; then
		echo "PASS  $name"
	else
		echo "FAIL  $name"
		failed=1
	fi
}

# csv_value FILE COLUMN: a value from the last line of a CSV file.
csv_value() { tail -n 1 "$1" | cut -d, -f"$2"; }

# is_true EXPRESSION: compare decimal numbers. The shell itself cannot.
is_true() { awk "BEGIN { exit !($1) }"; }

no_process_left() {
	for _ in 1 2 3 4 5 6 7 8 9 10; do
		pgrep '^rr_sim' > /dev/null || return 0
		sleep 0.2
	done
	return 1
}

if pgrep '^rr_sim' > /dev/null; then
	echo "rr_sim is already running. Stop it first."
	exit 1
fi

# --- 1. Build ---------------------------------------------------------
build_is_clean() { $BUILD -o rr_sim rr_sim.c 2> "$OUT/build" && [ ! -s "$OUT/build" ]; }
check "1. build has zero warnings" build_is_clean
cat "$OUT/build"
[ -x rr_sim ] || exit 1

# --- 2. Normal runs ---------------------------------------------------
sim_run() {	# sim_run NAME QUANTUM
	$RUN ./rr_sim --quantum="$2" --csv="$OUT/$1.csv" > "$OUT/$1" &&
		[ "$(grep -c -- '-> TERMINATED' "$OUT/$1")" -eq 4 ]
}
for quantum in 20 100 500; do
	check "2. quantum $quantum: exit code 0, 4 processes TERMINATED" \
		sim_run "q$quantum" "$quantum"
done
check "5. nothing is left after a normal exit" no_process_left

# --- 3. Trend ---------------------------------------------------------
s20=$(csv_value "$OUT/q20.csv" 9)
s100=$(csv_value "$OUT/q100.csv" 9)
s500=$(csv_value "$OUT/q500.csv" 9)
d20=$(csv_value "$OUT/q20.csv" 7)
d100=$(csv_value "$OUT/q100.csv" 7)
d500=$(csv_value "$OUT/q500.csv" 7)
check "3. context switches go down: $s20 > $s100 > $s500" \
	is_true "$s20 > $s100 && $s100 > $s500"
check "3. editor delay goes up: $d20 < $d100 < $d500 ms" \
	is_true "$d20 < $d100 && $d100 < $d500"

# --- 4. Same seed, same result ----------------------------------------
sim_run again 100
w1=$(csv_value "$OUT/q100.csv" 5)
w2=$(csv_value "$OUT/again.csv" 5)
check "4. same seed, waiting time within 5%: $w1 and $w2 ms" \
	is_true "$w1 > 0 && $w2 >= $w1 * 0.95 && $w2 <= $w1 * 1.05"

# --- 5. SIGINT --------------------------------------------------------
$RUN ./rr_sim > "$OUT/int" &
job=$!
sleep 1
kill -INT "$(pgrep -o -x rr_sim)"
wait "$job"
code=$?
check "5. SIGINT gives exit code 130 (got $code)" [ "$code" -eq 130 ]
check "5. nothing is left after SIGINT" no_process_left

# --- 6. SIGKILL -------------------------------------------------------
$RUN ./rr_sim > "$OUT/kill" &
job=$!
sleep 1
children=$(pgrep -c -P "$(pgrep -o -x rr_sim)")
kill -KILL "$(pgrep -o -x rr_sim)"
wait "$job" 2> /dev/null
check "6. no child stays alive after SIGKILL (had $children)" no_process_left

# --- 8. Preemption race -----------------------------------------------
$BUILD -DTEST_PREEMPT_DELAY_MS=4 -DFILECOPY_BURST_MS=18 -o rr_sim_race rr_sim.c
$RUN ./rr_sim_race --quantum=20 > "$OUT/race"
code=$?
races=$(awk '/races handled/ { print $NF }' "$OUT/race")
check "8. race test ends without a hang (exit code $code)" [ "$code" -eq 0 ]
check "8. races handled: ${races:-0}" [ "${races:-0}" -gt 0 ]
normal_has_no_delay() {
	! gcc -std=c11 -E rr_sim.c |
		sed -n '/^static void preempt_running/,/^}/p' | grep -q sleep_ms
}
check "8. the normal build does not contain the delay" normal_has_no_delay

echo
if [ "$failed" -eq 0 ]; then
	echo "All checks passed."
else
	echo "Some checks FAILED."
fi
exit "$failed"
