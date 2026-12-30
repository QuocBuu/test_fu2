# Kế hoạch examples test board GSafe G6 Rev1.2

Mỗi example test một module. `./build.sh` tạo cùng lúc hai bản:

| Bản | File trong `build/images/` | Boot mode | J2: MODE_0 / MODE_1 / BOOT | Chạy từ |
|---|---|---|---|---|
| UART | `NN_xxx_uart.bin` | `100` để nạp, `000` để chạy lại | OFF / ON / OFF, rồi cả ba OFF | iFlash |
| XIP | `NN_xxx_xip.bin` | `111` | cả ba ON | NOR QSPI gắn ngoài |

## Đọc trước khi test

1. **Boot UART vẫn ghi vào iFlash.** Boot mode `100` nhận image qua UART, ghi xuống iFlash rồi mới chạy.
   Chip hỏng iFlash không dùng được bản UART, chỉ dùng được bản XIP.
2. **Board không có NOR flash.** Muốn chạy XIP phải nối thêm NOR 3,3 V vào các test point, và nạp
   `_xip.bin` vào offset 0 của NOR bằng máy nạp SPI. Tool UART của SDK không ghi được NOR.

   | NOR | CLK | /CS | IO0 | IO1 | IO2 | IO3 |
   |---|---|---|---|---|---|---|
   | Test point | T49 | T27 | T25 | T21 | T46 | T47 |
   | Net trên board | 485_RO | CHG_CE | CHG_PG | CHG_STAT | 485_RE_DE | 485_DI |

3. **Chạy XIP thì cấp nguồn bằng pin, không cắm 24 V.** Khi có 24 V, IC sạc U10 kéo CHG_PG (IO0) xuống
   0, và kéo cả CHG_STAT (IO1) khi đang sạc, nên MCU không đọc được NOR. Pin cần cầu J6 chân 10-11.
4. Trong bản XIP, U24 vẫn đẩy tín hiệu vào CLK qua R148 470 Ω. Nếu XIP không ổn định, thử tháo R148.
   Tháo dây RS-485 khỏi J8 vì IO2 làm bật/tắt bộ phát RS-485.
5. Console: J4 chân 2 = TX của MCU, chân 3 = RX, chân 4 = GND. Mức 3,3 V, 19200 8N1.

## Danh sách

| # | Example | Nội dung | Đạt khi | Cần thêm | XIP |
|---|---|---|---|---|---|
| 01 | led_buzzer | 7 LED lần lượt, mỗi LED nháy 20 lần trong 5 s; còi 10 s; lặp lại | Nhìn, nghe | | Có |
| 02 | uart_echo | Echo UART0, báo cáo định kỳ | Gõ phím thấy ký tự trả về | | Có |
| 03 | relay | Relay hút 2 s, nhả 2 s | Nghe tiếng, D14 sáng, đo COM-NO/NC | Đồng hồ đo | Có |
| 04 | inputs | Quét IN_NO1..4 | Nối đầu vào với GND_ISO thì đổi trạng thái | Dây nối | Có |
| 05 | eeprom | Ghi/đọc trang cuối M24256, trả lại dữ liệu cũ | `[PASS]` | | Có |
| 06 | power | VIN_OK và điện áp pin | Rút 24 V thì VIN_OK đổi; so áp pin với đồng hồ | Đồng hồ đo | Có |
| 07 | rs232 | Loopback UART2 | `[PASS]` | Nối J8 chân 7-8 | Có |
| 08 | rs485 | Gửi và echo, UART mềm 9600 | PC nhận và gửi được | USB-RS485 | Không |
| 09 | ethernet | W5500: VERSION, ghi/đọc, link, trả lời ping | `[PASS]` và ping được | Dây LAN | Có |
| 10 | lte | Bật N723, AT, SIM, sóng, đăng ký mạng | `[PASS]` | SIM, anten AT2 | Có |
| 11 | rtc | Chạy RTC, so 10 s với clock hệ thống | Sai số dưới 2 % | | Có |
| 12 | charger | CHG_STAT, CHG_PG, bật/tắt sạc | Trạng thái đổi theo CHG_CE | 24 V và pin | Không |
| 13 | test_app | Cả board trên một trang web, có MQTT và mô phỏng: `13_test_app/PLAN.md` | 14 bài đạt | Dây LAN | Có, trừ RS-485 và sạc |
| 14 | cmd_test | Test tổng qua UART, mỗi phím một module, không cần Enter | `BOARD PASS` | Theo từng bài | Có, trừ RS-485 và sạc |

## Test nhanh bằng phím (14)

```sh
./flash.sh 14        # J2: chỉ MODE_1 ON; nạp xong tự mở tool UART
./uart.py            # chỉ mở tool UART (tự tìm cổng, lưu log vào build/logs/)
./uart.py --sim      # thử trên board mô phỏng
```

| Phím | Bài test | Cần |
|---|---|---|
| `a` | Tất cả, rồi in bảng tổng kết | |
| `p` | Nguồn 24 V | 24 V |
| `m` | EEPROM | |
| `t` | RTC, 3 giây | |
| `c` | Sạc | 24 V, pin chưa đầy |
| `2` | RS-232 | Nối J8 chân 7-8 |
| `4` | RS-485 | USB-RS485, chạy `./uart.py /dev/ttyUSB0 --echo485 /dev/ttyUSB1` |
| `e` | Ethernet | Dây LAN; không có DHCP thì ping rồi bấm `y`/`n` |
| `l` `b` `r` | LED, còi, relay | Nhìn, nghe rồi bấm `y`/`n` |
| `i` | 4 đầu vào, tự kết thúc | Chạm lần lượt IN1..IN4 vào GND_ISO |
| `v` | Điện áp pin | Đồng hồ đo; `+`/`-` chỉnh VREFP |
| `g` | LTE, tối đa khoảng 1 phút | SIM, anten |
| `s` / `h` | Bảng tổng kết / danh sách phím | |
| Space | Dừng bài đang chạy; trong `a` là bỏ qua bài đó | |

Bấm phím của bài khác khi đang test thì chuyển ngay sang bài đó. Có bài Skip thì kết quả là
`NOT COMPLETE`, không phải `BOARD PASS`. Sửa code xong chạy `python3 14_cmd_test/selftest.py`.

08 và 12 không có bản XIP vì tín hiệu của chúng nằm trên PD0..PD5, cũng là bus QSPI mà code đang chạy.

LED không test được trong 01: D14 mắc song song cuộn relay (xem 03), D4 do IC sạc điều khiển (xem 12),
D13 xanh do modem điều khiển (xem 10).

## Facts phần cứng (từ netlist PCB)

- **04 inputs:** U23 có S2 = 1. P1, P2 đảo mức chọn kênh. (PA0, PA1) = (1,1) IN1; (0,1) IN2; (1,0) IN3;
  (0,0) IN4. Chờ 5 ms sau khi đổi kênh. Đầu vào có pull-up 20 kΩ lên +3V3_ISO; ngưỡng 1,59 V (PF2) và
  0,45 V (PF3); chân đọc LOW khi áp cao hơn ngưỡng. PF2/PF3 = 0/0 hở; 1/0 điện trở cuối đường dây;
  1/1 chập GND_ISO; 0/1 lỗi. Mất +3V3_ISO thì cả bốn kênh đều ra 1/1.
- **05 eeprom:** I2C0 PA5/PA6, địa chỉ 0x50, 32 KB, trang 64 byte, chu kỳ ghi 5 ms.
- **06 power:** VIN_OK = PB6. ADC kênh 0 = VBAT/4 (300k/100k), kênh 1 = T19. VREFP lấy từ biến trở VR1,
  nên phải đo VREFP rồi sửa hằng số trong code thì số mV mới đúng.
- **07 rs232:** UART2 PA2/PA3, chân này dùng chung JTAG.
- **08 rs485:** PD0/PD1 không có UART phần cứng nên phải bit-bang. DE và RE# nối chung: khi phát không nhận
  lại được, nên không tự loopback trên một board. P5 là opto chậm: chờ 1 ms trước và sau khi phát.
- **09 ethernet:** SPI0 PC4..PC7, CS là SS0 phần cứng. RSTn = PD6, INTn = PD7.
- **10 lte:** UART1 PC2/PC3, 115200. PE1 mức 1 kéo PWRKEY_N xuống 0. PB7 (chân 32 RESERVED) không dùng.
- **11 rtc:** thạch anh 32,768 kHz, prescaler 327.
- **12 charger:** CHG_STAT = 0 đang sạc, CHG_PG = 0 có +5V, CHG_CE = 1 tắt sạc.

## Trạng thái

Cột "Board" chỉ ghi khi đã có người chạy trên board thật.

| # | Build UART | Build XIP | Board |
|---|---|---|---|
| 01 | OK | OK | chưa |
| 02 | OK | OK | chưa |
| 03 | OK | OK | chưa |
| 04 | OK | OK | chưa |
| 05 | OK | OK | chưa |
| 06 | OK | OK | chưa |
| 07 | OK | OK | chưa |
| 08 | OK | không có | chưa |
| 09 | OK | OK | chưa |
| 10 | OK | OK | chưa |
| 11 | OK | OK | chưa |
| 12 | OK | không có | chưa |
| 13 | OK | OK | chưa (mới chạy mô phỏng) |
| 14 | OK | OK | chưa (mới chạy mô phỏng) |
