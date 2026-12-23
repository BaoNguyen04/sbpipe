# sbpipe - pipe-like character device (LDD final project)

## Build
Ubuntu x86-64 (native):         make KDIR=/path/to/linux-7.0-build
QEMU ARM64 (cross, tren Ubuntu): make KDIR=~/linux ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu-
Ra: sbpipe.ko, sbpipe_nolock.ko, sbpipe_sleeplock.ko (2 ban co y gay loi), sbpipe_test (static).
KDIR phai la cay kernel DA BUILD, trung cau hinh voi kernel dang chay trong guest.

## Chay (trong guest, root, >= 2 CPU)
./run_tests.sh                       # ban dung: toan bo test, stress 60s
MOD=sbpipe_nolock ./run_tests.sh     # ban bo lock: phai co test FAIL
MOD=sbpipe_sleeplock ./run_tests.sh  # ban ngu khi giu lock: phai co test FAIL
Log: logs/<module>/ (results.txt, tung test, dmesg_final.txt).
Tuy chon: STRESS_SECS=10 (stress ngan de debug), CAPACITY=4096 (nen chia het cho 64).
