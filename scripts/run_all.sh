#!/usr/bin/env bash
# Run every benchmark, one at a time (they would disturb each other), and
# write CSVs. Takes a little under ten minutes on a Core Ultra 7 165U.
#
#   scripts/run_all.sh [output-dir]
#
# Defaults suit a Core Ultra 7 165U. On other machines choose CPUs from `lscpu -e`:
#   P=0 SIBLING=1 P2=2 P2_CPUS=2-3 E=4 LP=12 scripts/run_all.sh
set -euo pipefail
cd "$(dirname "$0")/.."
OUT=${1:-results/latest}
P=${P:-0} SIBLING=${SIBLING:-1} P2=${P2:-2} P2_CPUS=${P2_CPUS:-2-3} E=${E:-4} LP=${LP:-12}
B=build/affinity-bench
cmake -S . -B build > /dev/null && cmake --build build  # never measure with a stale binary
mkdir -p "$OUT"
$B selftest

pkg_temp() {
  local z
  for z in /sys/class/thermal/thermal_zone*; do
    [[ $(cat "$z/type") == x86_pkg_temp ]] && { cat "$z/temp"; return; }
  done
  echo 0
}
# Start each test from a similar temperature: below 55 C, or after 30 s at most.
# All waits together are capped too, to keep the whole run under ten minutes.
COOL_LEFT=25
cool() {
  local i
  for (( i = 0; i < 30 && COOL_LEFT > 0; i++, COOL_LEFT-- )); do
    (( $(pkg_temp) < 55000 )) && return
    sleep 1
  done
}
run() { local f=$1; shift; cool; echo "== $f: $*"; "$B" "$@" > "$OUT/$f.csv"; }

{
  echo "date: $(date -I)"; echo "kernel: $(uname -r)"
  echo "governor: $(cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_governor)"
  echo "epp: $(cat /sys/devices/system/cpu/cpu0/cpufreq/energy_performance_preference 2>/dev/null || true)"
  echo "on AC: $(cat /sys/class/power_supply/AC*/online 2>/dev/null || true)"
  echo "isolated CPUs: $(cat /sys/devices/system/cpu/isolated)"
  echo; lscpu; echo; lscpu -e; echo; lscpu -C
} > "$OUT/system.txt"

for t in dcache icache; do
  # 11 samples in each of 5 rounds
  run $t-p         $t --samples 11 --cpu "$P"  --label P-core
  run $t-e         $t --samples 11 --cpu "$E"  --label E-core
  run $t-lp        $t --samples 11 --cpu "$LP" --label LP-E-core
  run $t-p-smt     $t --samples 11 --cpu "$P" --partner "$SIBLING" --label sibling-busy
  run $t-p-other   $t --samples 11 --cpu "$P" --partner "$P2"      --label other-core-busy
done
# Name every CPU: isolated ones are missing from the default affinity mask.
run pingpong  pingpong --cpus "$(cat /sys/devices/system/cpu/online)"
run migrate   migrate --cpu "$P" --cpus "$P,$SIBLING,$P2,$E,$LP" --runs 20
# Runs within a round agree; it is the rounds that differ, so take many of them.
run placement placement --cpu "$P2" --reserved "$P2_CPUS" --cpus "$E,$LP" --rounds 10 --runs 20
run latency   latency   --cpu "$P2" --reserved "$P2_CPUS" --cpus "$E,$LP"
run jitter    jitter    --cpu "$P2" --reserved "$P2_CPUS" --seconds 4
run thermal   thermal   --cpu "$P" --seconds 25
echo "Results in $OUT. Now: python3 scripts/plot.py $OUT docs/img"
