#!/bin/sh
# Chay toan bo bo test. Ma thoat 0 chi khi TAT CA deu dat.
# Chay bang root, sau khi da "make" (tren may build neu dung QEMU).
cd "$(dirname "$0")" || exit 2
[ "$(id -u)" = 0 ] || { echo "can quyen root"; exit 2; }
[ -x ./sbtest ] && [ -f sbpipe.ko ] || { echo "thieu sbtest/sbpipe.ko, hay chay make"; exit 2; }
if grep -q '^sbpipe ' /proc/modules; then rmmod sbpipe || exit 2; fi

mkdir -p results
LOG=results/run.log
: > $LOG
: > results/summary.tsv
PASS=0; FAIL=0
BAD='Oops|BUG:|kernel BUG|WARNING:|WARNING: |Call [Tt]race|KASAN|UBSAN|KCSAN|possible (circular|recursive)|sleeping function called|scheduling while atomic|blocked for more than|Unable to handle|general protection|refcount_t'

say() { echo "$*" | tee -a $LOG; }

result() {	# id, rc, mo ta
	if [ "$2" = 0 ]; then PASS=$((PASS+1)); s=PASS; else FAIL=$((FAIL+1)); s=FAIL; fi
	say "$s  $1  $3"
	printf '%s\t%s\t%s\n' "$1" "$s" "$3" >> results/summary.tsv
}

mark() { MARK="SBTEST-$$-$1"; echo "$MARK" > /dev/kmsg; }

# 0 = dmesg sach ke tu mark gan nhat
dmesg_clean() {
	dmesg | awk -v m="$MARK" '{ all = all $0 "\n" }
		index($0, m) { f = 1; buf = ""; next }
		f { buf = buf $0 "\n" }
		END { printf "%s", f ? buf : all }' > results/dmesg.tmp
	! grep -E "$BAD" results/dmesg.tmp >> $LOG
}

load()   { insmod ./sbpipe.ko "$@" >> $LOG 2>&1; }
unload() { rmmod sbpipe >> $LOG 2>&1; }

ctest() {	# id, capacity, mo ta
	mark "$1-$2"
	if load capacity="$2"; then
		./sbtest "$1" >> results/out.tmp 2>&1; rc=$?
		cat results/out.tmp | tee -a $LOG; rm -f results/out.tmp
		unload || { say "    khong go duoc module sau test"; rc=1; }
	else
		rc=1
	fi
	dmesg_clean || { say "    dmesg co oops/BUG/WARNING"; rc=1; }
	result "$1@$2" $rc "$3"
}

# ----- Test muc module -----
m_build() {
	[ -f build.log ] && [ -f sbtest-build.log ] &&
	! grep -E '(sbpipe|sbtest)[^ ]*:.*warning:|WARNING: modpost' build.log sbtest-build.log >> $LOG
}
m_devices() {
	load || return 1
	rc=0
	maj=$(awk '$2 == "sbpipe" { print $1 }' /proc/devices)
	[ -n "$maj" ] || rc=1
	for i in 0 1; do
		[ -c /dev/sbpipe$i ] || rc=1
		[ "$(cat /sys/class/sbpipe/sbpipe$i/dev)" = "$maj:$i" ] || rc=1
	done
	[ "$(cat /sys/module/sbpipe/parameters/capacity)" = 4096 ] || rc=1
	unload || rc=1
	return $rc
}
m_param() {
	if load capacity=63; then unload; return 1; fi
	load capacity=64 || return 1
	unload
}
gone() {
	[ ! -e /dev/sbpipe0 ] && [ ! -e /dev/sbpipe1 ] &&
	[ ! -e /sys/class/sbpipe ] && [ ! -e /sys/module/sbpipe ] &&
	! grep -qw sbpipe /proc/devices
}
m_rmmod_busy() {
	load || return 1
	rc=0
	for dev in /dev/sbpipe0 /dev/sbpipe1; do
		exec 3<>$dev
		if unload; then exec 3>&-; return 1; fi
		exec 3>&-
		exec 3<$dev
		if unload; then exec 3<&-; return 1; fi
		exec 3<&-
	done
	unload || rc=1
	gone || rc=1
	return $rc
}
m_reload() {
	n=0
	while [ $n -lt 50 ]; do
		load && unload && gone || return 1
		n=$((n+1))
	done
}

mtest() {	# id, ham, mo ta
	mark "$1"
	$2; rc=$?
	grep -q '^sbpipe ' /proc/modules && unload
	dmesg_clean || { say "    dmesg co oops/BUG/WARNING"; rc=1; }
	result "$1" $rc "$3"
}

say "Kernel: $(uname -r) $(uname -m), CPU: $(grep -c ^processor /proc/cpuinfo)"
[ "$(grep -c ^processor /proc/cpuinfo)" -ge 2 ] || { say "can it nhat 2 CPU"; exit 2; }
mark RUN; RUNMARK=$MARK

mtest B01 m_build      "bien dich khong canh bao"
mtest M01 m_devices    "tao sbpipe0/1, major dong, class, capacity mac dinh"
mtest M02 m_param      "tham so capacity: 63 bi tu choi, 64 duoc nhan"
mtest M03 m_rmmod_busy "rmmod khi con file mo bi tu choi; dong het thi go sach"
mtest M04 m_reload     "nap/go 50 lan"

for c in 4096 64; do
	ctest F01 $c "stream: lseek/pread/pwrite = ESPIPE"
	ctest F02 $c "hai thiet bi doc lap"
	ctest F03 $c "read FIFO, toi da so byte yeu cau"
	ctest F04 $c "ring buffer quay vong"
	ctest R02 $c "read ngu khi rong va con writer"
	ctest R03 $c "EOF khi khong con writer"
	ctest W01 $c "write mot phan khi gan day"
	ctest W02 $c "write rat lon van luu phan vua cho"
	ctest W03 $c "write ngu khi day"
	ctest W04 $c "write blocking lon hon capacity"
	ctest A01 $c "atomic <=64, nonblock"
	ctest A02 $c "atomic <=64, blocking"
	ctest N01 $c "O_NONBLOCK = EAGAIN"
	ctest G01 $c "signal: EINTR, buffer khong doi"
	ctest G02 $c "signal + SA_RESTART: ERESTARTSYS"
	ctest E01 $c "con tro loi = EFAULT, buffer khong doi"
	ctest P01 $c "poll theo trang thai"
	ctest P02 $c "poll duoc danh thuc"
done
ctest A03 128  "atomic nhieu writer, record 4..64 + writer khoi lon"
ctest C01 1000 "stress 4 writer / 4 reader, ${STRESS_SEC:-60} s"
ctest C02 1000 "stress dong thoi 2 thiet bi"
ctest C03 512  "bao toan byte voi write lon"

# ----- Kiem chung bo test: ban bo lock PHAI bi C01 phat hien -----
mark MUT
rc=1
if [ -f mutant/sbpipe.ko ] && insmod mutant/sbpipe.ko capacity=1000 >> $LOG 2>&1; then
	STRESS_SEC=20 ./sbtest C01 > results/mutant.log 2>&1; mrc=$?
	cat results/mutant.log | tee -a $LOG
	[ $mrc = 1 ] && rc=0
	unload || rc=1
fi
dmesg_clean || { say "    dmesg co oops/BUG/WARNING"; rc=1; }
result MUT01 $rc "C01 phai FAIL tren driver bo lock (FAIL o tren la mong doi)"

MARK=$RUNMARK
dmesg_clean; rc=$?
result DMESG $rc "toan bo dmesg trong lan chay"
cp results/dmesg.tmp results/dmesg.txt; rm results/dmesg.tmp

say "Tong: $PASS PASS, $FAIL FAIL"
[ $FAIL = 0 ]
