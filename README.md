# Bộ test sbpipe

## Biên dịch và chạy

Ubuntu (build ngay trên máy ảo):

    make
    sudo ./run_tests.sh

QEMU ARM64 (build trên host, chép cả thư mục vào guest):

    make ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- KDIR=/duong/dan/linux-5.15.163
    # trong guest, bằng root:
    ./run_tests.sh

Cần ít nhất 2 CPU. Mã thoát 0 khi tất cả đạt. Kết quả nằm trong `results/`:
`run.log`, `summary.tsv`, `dmesg.txt`, `mutant.log`.
`STRESS_SEC` chỉnh thời gian C01 (mặc định 60, giữ nguyên khi nộp).

Để bắt lỗi ngủ khi giữ spinlock, deadlock và lỗi bộ nhớ, bật trong kernel QEMU:
`CONFIG_DEBUG_ATOMIC_SLEEP`, `CONFIG_PROVE_LOCKING`, `CONFIG_KASAN`, `CONFIG_DETECT_HUNG_TASK`.

## Đối chiếu yêu cầu và test

| Yêu cầu trong đặc tả | Test |
|---|---|
| Biên dịch không cảnh báo | B01 |
| Cấu trúc 1, 2: module, hai thiết bị tự động | M01, M04 |
| Cấu trúc 3: capacity, trạng thái riêng | M01, M02, F02, C02 |
| Cấu trúc 4: stream, ESPIPE | F01 |
| read có dữ liệu | F03, F04 |
| read ngủ khi rỗng | R02 |
| read trả về 0 | R03 |
| write lưu nhiều nhất có thể | W01, W02, W04 |
| write ngủ khi đầy | W03 |
| write ≤ 64 byte nguyên khối | A01, A02, A03 |
| O_NONBLOCK | N01, A01, W01 |
| Signal | G01, G02 |
| Con trỏ không hợp lệ | E01 |
| poll | P01, P02 |
| rmmod | M03, M04 |
| Mỗi byte đọc đúng một lần | C01, C02, C03, A03 |
| Không ngủ khi giữ lock | R02, W03, A02 + dmesg với kernel debug |
| dmesg sạch | mọi test + DMESG |
| Bộ test bắt được lỗi thật | MUT01 |
