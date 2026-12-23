# sbpipe – pipe-like character device (LDD final project)

Môi trường: máy ảo Ubuntu 26.04.1 (x86-64), kernel 7.0.0-48-generic, 4 CPU.

## Biên dịch
sudo apt install build-essential linux-headers-$(uname -r)
make CC=x86_64-linux-gnu-gcc
Tạo ra: sbpipe.ko, sbpipe_nolock.ko, sbpipe_sleeplock.ko (hai bản cố ý gây lỗi), sbpipe_test.

## Nạp / gỡ thủ công
sudo insmod sbpipe.ko capacity=4096
sudo rmmod sbpipe

## Chạy bộ test (cần root)
sudo ./run_tests.sh                            # bản đúng, stress 60 s
sudo MOD=sbpipe_nolock ./run_tests.sh          # bản bỏ lock: T16, T18 phải FAIL
sudo MOD=sbpipe_sleeplock ./run_tests.sh       # bản ngủ khi giữ lock: nhiều test timeout
Log: logs/<tên module>/ (results.txt, log từng test, dmesg_final.txt).
