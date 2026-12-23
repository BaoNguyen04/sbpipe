#!/bin/sh
# Chay toan bo bo test sbpipe. Can quyen root. Ma thoat 0 neu TAT CA test dat.
#   ./run_tests.sh                       # module sbpipe, capacity 4096, stress 60s
#   MOD=sbpipe_nolock ./run_tests.sh     # ban co y bo lock  -> phai co test FAIL
#   MOD=sbpipe_sleeplock ./run_tests.sh  # ban co y ngu khi giu lock -> phai co test FAIL
#   STRESS_SECS=10 CAPACITY=4096 ./run_tests.sh
MOD=${MOD:-sbpipe}
CAP=${CAPACITY:-4096}
export SBPIPE_CAP=$CAP
export STRESS_SECS=${STRESS_SECS:-60}
export STRESS_B_SECS=${STRESS_B_SECS:-5}
BIN=./sbpipe_test
LOGDIR=${LOGDIR:-logs/$MOD}
mkdir -p "$LOGDIR"
RES="$LOGDIR/results.txt"; : > "$RES"
FAILS=0

[ "$(id -u)" = 0 ] || { echo "can chay bang root"; exit 2; }

devnodes() {	# tao node thu cong neu khong co devtmpfs/udev
	[ -e /dev/sbpipe0 ] && return 0
	major=$(awk '$2=="sbpipe"{print $1}' /proc/devices)
	[ -n "$major" ] || return 1
	mknod /dev/sbpipe0 c "$major" 0 && mknod /dev/sbpipe1 c "$major" 1
}
load() {
	insmod "./$MOD.ko" capacity="$CAP" || return 1
	i=0
	while [ ! -e /dev/sbpipe0 ] && [ $i -lt 10 ]; do sleep 0.1; i=$((i+1)); done
	devnodes
}
unload() { rmmod "$MOD"; rc=$?; rm -f /dev/sbpipe0 /dev/sbpipe1; return $rc; }
record() {	# id name status
	printf '%-4s %-14s %s\n' "$1" "$2" "$3" | tee -a "$RES"
	[ "$3" = PASS ] || FAILS=$((FAILS+1))
}

# T17: rmmod bi tu choi khi con file mo; sau khi dong het thi go sach
test_rmmod() {
	load || { echo "insmod fail"; return 1; }
	exec 3<>/dev/sbpipe0 || { echo "open fail"; return 1; }
	if rmmod "$MOD" 2>/dev/null; then
		exec 3>&-; echo "rmmod THANH CONG khi con file dang mo (sai)"; return 1
	fi
	echo "rmmod bi tu choi khi con file mo: dung"
	grep -q "^$MOD " /proc/modules || { exec 3>&-; echo "module bien mat"; return 1; }
	exec 3>&-
	rmmod "$MOD" || { echo "rmmod that bai sau khi dong file"; return 1; }
	sleep 0.3
	grep -q "^$MOD " /proc/modules && { echo "module van con"; return 1; }
	grep -qw sbpipe /proc/devices && { echo "/proc/devices con sbpipe"; return 1; }
	[ -e /sys/class/sbpipe ] && { echo "/sys/class/sbpipe con"; return 1; }
	[ -e "/sys/module/$MOD" ] && { echo "/sys/module/$MOD con"; return 1; }
	rm -f /dev/sbpipe0 /dev/sbpipe1
	echo "go sach: dung"
	return 0
}

dmesg -C 2>/dev/null || dmesg -c >/dev/null 2>&1
echo "== sbpipe tests: MOD=$MOD capacity=$CAP kernel=$(uname -r) cpus=$(nproc 2>/dev/null) ==" | tee -a "$RES"

while read -r id name tmo; do
	if ! load >"$LOGDIR/$id-$name.log" 2>&1; then record "$id" "$name" "FAIL(insmod)"; continue; fi
	timeout "$tmo" "$BIN" "$name" >>"$LOGDIR/$id-$name.log" 2>&1
	rc=$?
	if [ $rc -eq 0 ]; then st=PASS; elif [ $rc -eq 124 ] || [ $rc -eq 143 ]; then st="FAIL(timeout)"; else st=FAIL; fi
	unload >>"$LOGDIR/$id-$name.log" 2>&1 || st="FAIL(rmmod)"
	record "$id" "$name" "$st"
done <<LIST
T01 lseek_espipe 20
T02 read_order 20
T03 read_blocks 20
T04 read_eof 20
T05 write_partial 20
T06 write_blocks 30
T07 nb_read 20
T08 nb_write 20
T09 signal_read 30
T10 signal_write 30
T11 efault_read 20
T12 efault_write 20
T13 poll_state 20
T14 poll_wakeup 30
T15 independent 20
T16 atomic_mixed $((STRESS_B_SECS + 30))
T18 stress $((STRESS_SECS + 60))
LIST

if test_rmmod >"$LOGDIR/T17-rmmod.log" 2>&1; then record T17 rmmod PASS; else record T17 rmmod FAIL; fi

dmesg > "$LOGDIR/dmesg_final.txt"
if grep -Eq 'BUG:|WARNING|Oops|Call Trace|general protection|kernel BUG|hung task|possible .*deadlock|lockdep|KASAN|UBSAN' "$LOGDIR/dmesg_final.txt"; then
	record T19 dmesg_clean FAIL
	grep -En 'BUG:|WARNING|Oops|Call Trace|general protection|kernel BUG|hung task|possible .*deadlock|lockdep|KASAN|UBSAN' "$LOGDIR/dmesg_final.txt" | head -20
else
	record T19 dmesg_clean PASS
fi

echo "== $FAILS test khong dat ==" | tee -a "$RES"
[ "$FAILS" -eq 0 ]
