# 13_test_app: test board GSafe G6 qua web

Board tự làm web server qua W5500. PC chạy `server.py`: broker MQTT local, tự tìm board trong LAN.

## Test nhanh trên board

Chuẩn bị: pin, 24 V, dây LAN (cùng mạng với PC), SIM và anten, dây nối J8 chân 7-8 (RS-232),
một dây để chập IN1-IN4 xuống GND_ISO (J6 chân 4), USB-RS485 (nếu test RS-485), đồng hồ đo VREFP.

```sh
cd examples
./flash.sh 13                                     # boot mode 100: chỉ MODE_1 ON, nhấn RESET khi tool báo
python3 13_test_app/server.py                     # cửa sổ thứ hai; in ra địa chỉ web
python3 13_test_app/echo485.py /dev/ttyUSB1       # cửa sổ thứ ba, chỉ khi test RS-485
```

Mở web, nhập serial, đo VREFP của chính board này rồi nhập và bấm **Save** (mỗi board một giá trị, web không tự
dùng lại giá trị cũ; chưa nhập thì bài Pin bị bỏ qua), bấm **Test all**, làm theo ô màu vàng, rồi **Download report**.
Không tìm thấy board: xem dòng `>>> WEB:` trong log UART, chạy `server.py --board <IP>`.
Không có DHCP thì sau 10 s board dùng 192.168.100.200.

Chip hỏng iFlash: nạp `build/images/13_test_app_xip.bin` vào NOR ngoài (xem `../PLAN.md`). Bản XIP bỏ qua
RS-485, sạc pin và bước tắt 24 V.

## Mô phỏng

```sh
python3 13_test_app/server.py --sim     # web http://127.0.0.1:8080, bàn giả lập http://127.0.0.1:8081
python3 13_test_app/selftest.py         # test tự động, khoảng 1 phút
python3 13_test_app/selftest.py --board <IP>    # phần web server, chạy trên board thật
python3 13_test_app/uitest.py [--dark]  # trang web trong Firefox thật (cần geckodriver), khoảng 2 phút, ảnh ở build/uitest
```

`sim/hal_sim.c` thay `src/hal_board.c`; phần còn lại là đúng code chạy trên board. Mô phỏng chứng minh logic
test, HTTP, DHCP, MQTT và giao diện. Nó không chứng minh SPI, W5500 thật, ADC, UART mềm, LTE và timing.

## Bài test

| Bài | Đạt khi |
|---|---|
| Ethernet, MQTT | W5500 đúng version, có link, có địa chỉ IP; gửi một bản tin và nhận lại qua broker |
| Nguồn | Có 24 V |
| Pin | Đã nhập VREFP; áp pin 3,0-4,3 V. Có 24 V thì tắt sạc 10 s rồi mới đo, xem dưới |
| Sạc | Tắt sạc thì CHG_STAT báo ngừng, bật lại thì báo đang sạc. Từ 4,1 V mà không sạc: Skipped, vì có thể pin đầy hoặc không gắn pin |
| EEPROM, RTC | Ghi/đọc đúng rồi trả dữ liệu cũ; 10 s RTC lệch dưới 2,5 % |
| RS-232, RS-485, LTE | Loopback; echo từ PC; SIM đăng ký mạng |
| LED, Còi, Relay | Người test bấm Pass / Fail |
| Giám sát và phát tín hiệu | Chập/tháo từng IN1-IN4, tắt/bật 24 V: đúng kênh, đầu vào về trạng thái Open, relay theo báo động. Nếu đã đặt broker thì bản tin của **từng bước** phải về tới broker trong 3 s. Đổi cài đặt broker giữa chừng thì Fail. Sau mỗi báo động, cả bốn đầu vào được đọc lại, nên hai đầu vào chập nhau thì Fail |

**Pin và IC sạc U10:** theo schematic, khi có 24 V, U10 giữ VBAT gần 4,2 V kể cả khi không gắn pin, nên bài Pin
tắt sạc 10 s trước khi đo. Mô phỏng giả định VBAT tụt với hằng số thời gian 1,9 s khi không có pin.
Bản XIP không tắt sạc được, nên có 24 V thì bài Pin là Skipped.
**Chưa kiểm chứng trên board thật**: cần rút pin và chạy bài Pin một lần để xác nhận kết quả là Fail.

Khi đang bật giám sát, các bài khác bị khóa (bài giám sát thì không; **Test all** tự tắt giám sát). Bắt đầu test hoặc
bấm Stop sẽ tắt LED, còi, relay bật bằng tay.

### Kết quả Pass bị mất hiệu lực

Mỗi kết quả ghi kèm đo cách đây bao lâu. Firmware đo liên tục bốn thứ; nếu chúng hỏng sau khi bài đã Pass thì
kết quả chuyển thành **Fail** và giữ nguyên tới khi test lại, kể cả khi đã hết lỗi:

| Bài | Chuyển Fail khi |
|---|---|
| Ethernet | Mất link LAN hoặc mất địa chỉ IP |
| MQTT | Mất kết nối broker, kể cả khi tắt `server.py`. Đổi địa chỉ broker thì có 10 s để kết nối lại |
| 24 V | Mất 24 V, trừ lúc bài giám sát đang chạy (bài này yêu cầu tắt 24 V) |
| Pin | ADC lỗi hoặc áp ngoài 3,0-4,3 V trong 3 lần đo liền (1,5 s) |

Mất và có lại link LAN, broker đều được ghi vào nhật ký sự kiện. Các bài khác chỉ đo khi bấm test.

Khi web mất kết nối tới board (2 lần hỏi liền không trả lời, khoảng 5 s): Ethernet và MQTT hiện Fail, các
kết quả khác hiện "Old: ...", giá trị đo hiện "Unknown", các nút lệnh bị khóa. Báo cáo tải lúc này có
`"connection": "lost"`. Web tự nối lại khi board trả lời.

Bản tin báo động chưa gửi được (broker mất kết nối) được giữ lại, tối đa 16 bản tin mới nhất, và gửi khi có kết nối
lại, với số thứ tự cũ. Web ghi "not delivered" cho tới khi broker nhận. Chưa đặt broker thì không giữ; đặt cổng broker về 0
thì xóa các bản tin đang chờ. Các bản tin gửi muộn gộp thành một dòng trong nhật ký.

Board khởi động lại hoặc bị thay thì mất hết kết quả. Web hiện thông báo, ghi bước đang chạy, xóa ô serial và VREFP để
nhập lại, và lưu vào `restarts` trong báo cáo. Web nhận ra nhờ số `boot`, sinh lúc khởi động từ bộ tạo số ngẫu nhiên
của chip (TRNG). SDK không có số serial của chip. **TRNG chưa kiểm chứng trên board**: xem dòng `Random number generator`
trong log UART. Nếu `[FAIL]` thì số chỉ lấy từ nhiễu ADC, có thể trùng; khi đó web còn dựa vào thời gian chạy và số sự kiện.

### Lỗi đường dây (đứt dây) khi giám sát

Cần **gắn điện trở cuối đường dây** ở đầu vào, để board đọc được trạng thái Resistor. Đầu vào không gắn điện trở luôn đọc
Open và không bao giờ báo đứt dây, vì board không phân biệt được.

| Tình huống trong lúc giám sát | Bản tin (MQTT, RS-232, RS-485) |
|---|---|
| Đã đọc Resistor ít nhất 1 s, rồi Open quá 1 s | `LINE-CUT-IN1 <n>` |
| Trạng thái Fault quá 1 s, có hay không có điện trở | `LINE-FAULT-IN1 <n>` |
| Bình thường lại quá 1 s | `LINE-OK-IN1 <n>` |

Chuyển từ Fault sang đứt dây (hoặc ngược lại) cũng gửi cảnh báo mới.

Lỗi đường dây kêu còi 0,5 s, tô màu đầu vào trên web, **không đóng relay**: relay chỉ dành cho báo động. Resistor sang
Shorted rồi về Resistor là một báo động bình thường. Mỗi lần bật giám sát, board học lại đầu vào nào có điện trở. Bài
giám sát có hướng dẫn vẫn yêu cầu đầu vào Open (không gắn điện trở) và không báo lỗi đường dây.

LED D9 khi giám sát: đỏ nháy là báo động, xanh sáng đều là không có báo động (kể cả khi có lỗi đường dây). Cách dùng này
ngược với tên net: LED đỏ nằm trên ALM_WAIT, LED xanh trên ALM_WARNING. Muốn đổi lại thì sửa `D9_ALARM` và `D9_NORMAL`
trong `src/app.c`.

Khi giám sát, mỗi báo động cũng được gửi ra RS-232 và RS-485, dạng `GSAFE ALARM-IN1 5`. Hai đường này không
được chấm tự động trong bài giám sát.

## MQTT

Broker ở cổng 1884 (cổng 1883 của máy dev đã có Mosquitto khác). QoS 0, không mật khẩu.
Log: `build/mqtt_log.txt`.

| Topic | Nội dung |
|---|---|
| `gsafe/<id>/state` | JSON tóm tắt, mỗi 5 s |
| `gsafe/<id>/event` | `ALARM-IN1 5`, `CLEAR 7`, `POWER-LOST 9`, `POWER-BACK 11`; số là số thứ tự sự kiện |
| `gsafe/<id>/cmd` | Lệnh gửi tới board, giống nội dung `POST /api/cmd`, ví dụ `c=relay&v=1` |

## Giới hạn

- Web và MQTT không có đăng nhập mà điều khiển được relay: chỉ dùng trong LAN test, không nối relay vào tủ
  báo cháy thật.
- Mọi board dùng chung một địa chỉ MAC: mỗi lúc chỉ cắm một board vào LAN.
- LTE nhận bằng polling: driver lấy byte khỏi FIFO UART ở mỗi lần đọc đồng hồ và giữa các đoạn SPI. Chưa kiểm chứng
  trên board là không mất byte khi web đang tải.
- Phần trăm pin chỉ là ước lượng theo áp; khi đang sạc sẽ cao hơn thực tế.
- Bản XIP lấy lệnh từ NOR nên chậm hơn; UART LTE 115200 có thể mất byte. Chưa kiểm chứng.
