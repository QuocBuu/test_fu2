# Firmware test board GSafe G6 Rev1.2 (GT32U2086)

## Cài trên máy mới (Ubuntu)

```sh
sudo apt install gcc-arm-none-eabi cmake ninja-build gcc make python3-serial
sudo usermod -aG dialout $USER      # rồi đăng nhập lại
git clone https://github.com/ftel-cdc/neon_mdf.git ~/Desktop/neon_mdf
```

SDK đang dùng là commit `8c9c043`. SDK để chỗ khác thì đặt biến
`export NEON_MDF_PATH=<đường dẫn>/neon_mdf/neon-mdf`.

## Test board

Nối USB-UART vào J4: chân 2 = TX của MCU, chân 3 = RX, chân 4 = GND, mức 3,3 V. Gạt J2: chỉ MODE_1 ON.

```sh
cd examples
./build.sh 14
./flash.sh 14        # nhấn RESET (SW1) khi tool yêu cầu; nạp xong tự mở console
```

Bấm `a` để test tất cả, `h` để xem danh sách phím. Không cần Enter.

- `./uart.py`: mở lại console mà không nạp; `./uart.py --sim`: chạy thử không cần board.
- Danh sách phím, đồ cần chuẩn bị và các example khác: [examples/PLAN.md](examples/PLAN.md).
- Test qua trang web: [examples/13_test_app/PLAN.md](examples/13_test_app/PLAN.md).
