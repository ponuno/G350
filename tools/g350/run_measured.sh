#!/bin/sh
# Run the G350 port and sample memory while it runs.
# usage: sh run_measured.sh RUNTIME_DIR DATA_DIR [extra g350.sh run args...]
# Output: DATA_DIR/logs/monitor-<timestamp>.csv and run-<timestamp>.log
set -eu
here=$(cd "$(dirname "$0")" && pwd)
runtime=$1 data=$2
shift 2
mkdir -p "$data/logs"
stamp=$(date +%Y%m%d-%H%M%S)
csv=$data/logs/monitor-$stamp.csv
runlog=$data/logs/run-$stamp.log
printf 'epoch_s,state,rss_kb,swap_kb,pss_kb,mem_avail_kb,swap_free_kb,shm_kb,pgmajfault,pswpin,pswpout\n' > "$csv"
sh "$here/g350.sh" run "$runtime" "$data" "$@" >"$runlog" 2>&1 &
pid=$!
echo "run pid $pid, log $runlog, samples $csv"
sample() {
    state=$1
    rss=- swap=- pss=- avail=- swapfree=- shm=- maj=- pin=- pout=-
    if [ -r "/proc/$pid/status" ]; then
        rss=$(awk '/^VmRSS:/{print $2}' "/proc/$pid/status" 2>/dev/null || echo -)
        swap=$(awk '/^VmSwap:/{print $2}' "/proc/$pid/status" 2>/dev/null || echo -)
    else
        state=gone
    fi
    if [ -r "/proc/$pid/smaps_rollup" ]; then
        pss=$(awk '/^Pss:/{print $2}' "/proc/$pid/smaps_rollup" 2>/dev/null || echo -)
    fi
    avail=$(awk '/^MemAvailable:/{print $2}' /proc/meminfo)
    swapfree=$(awk '/^SwapFree:/{print $2}' /proc/meminfo)
    shm=$(df -k /dev/shm 2>/dev/null | awk 'NR==2{print $3}' || echo -)
    maj=$(awk '/^pgmajfault /{print $2}' /proc/vmstat)
    pin=$(awk '/^pswpin /{print $2}' /proc/vmstat)
    pout=$(awk '/^pswpout /{print $2}' /proc/vmstat)
    printf '%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s\n' "$(date +%s)" "$state" "$rss" "$swap" "$pss" "$avail" "$swapfree" "$shm" "$maj" "$pin" "$pout" >> "$csv"
}
while kill -0 "$pid" 2>/dev/null; do
    sample running
    sleep 1
done
wait "$pid" || code=$?
code=${code:-0}
sample exit
echo "exit $code"
exit "$code"
