# Cửa tự động và đếm khách (ESP32)

Dự án môn IoT102. Hệ thống dùng ESP32 để **tự động mở/đóng cửa** khi có người đến gần, **đếm lượt khách vào/ra** và **gửi dữ liệu lên Google Sheets** để thống kê.

## Tính năng

- Mở cửa bằng servo khi cảm biến siêu âm phát hiện người dưới 20 cm; tự đóng sau 3 giây.
- Xác định chiều **vào / ra** bằng thứ tự kích hoạt của hai cảm biến hồng ngoại (IR).
- Hiển thị số lượt vào, ra và số người trong phòng trên LCD; báo trạng thái bằng LED và buzzer.
- Lưu bộ đếm vào flash nên không mất khi mất điện.
- Gửi mỗi lượt vào/ra lên Google Sheets (JSON qua HTTPS); khi mất WiFi, bản ghi được xếp hàng chờ rồi gửi sau.
- Lấy giờ từ NTP (GMT+7) và tự đặt lại bộ đếm khi sang ngày mới.

## Sơ đồ tổng quan

```
HC-SR04 ──► ESP32 ──► Servo (cửa), LED xanh/đỏ, Buzzer, LCD I2C
IR ngoài ──►  │
IR trong ──►  └──(WiFi, HTTPS POST JSON)──► Google Apps Script ──► Google Sheets
```

## Phần cứng

| Linh kiện | Chân ESP32 | Công dụng |
|---|---|---|
| HC-SR04 | TRIG: GPIO 5, ECHO: GPIO 18 | Đo khoảng cách phía ngoài cửa; mở cửa khi dưới 20 cm |
| Cảm biến IR ngoài (phía hành lang) | GPIO 15 | Cùng IR trong xác định chiều đi; mức LOW = có vật |
| Cảm biến IR trong (phía phòng) | GPIO 4 | Cùng IR ngoài xác định chiều đi; mở cửa cho người đi từ trong ra |
| Servo | GPIO 13 | 0° = đóng, 90° = mở |
| LED xanh | GPIO 25 | Sáng khi cửa mở |
| LED đỏ | GPIO 26 | Sáng khi cửa đóng |
| Buzzer | GPIO 27 | 1 tiếng = vào, 2 tiếng = ra (2 tiếng cũng báo khởi động xong) |
| LCD I2C 16x2 (địa chỉ 0x27) | SDA: GPIO 21, SCL: GPIO 22 | Hiển thị số lượt vào/ra/trong phòng |

> **Lưu ý:** chân ECHO của HC-SR04 xuất mức 5 V trong khi GPIO của ESP32 chỉ chịu 3,3 V, nên dùng cầu chia áp cho chân ECHO.

## Cách hoạt động

**Mở/đóng cửa**
- Siêu âm đo liên tục; dưới 20 cm thì servo mở cửa, mỗi lần còn phát hiện sẽ gia hạn thời gian mở.
- Người đi từ trong ra: khi IR trong kích trước, cửa cũng mở và được giữ mở khi IR trong còn bị che.
- Cửa tự đóng sau 3 giây kể từ lần phát hiện chuyển động cuối.

**Đếm vào / ra**
- IR ngoài → IR trong: **vào**. IR trong → IR ngoài: **ra**.
- Chuỗi bị hủy nếu cảm biến còn lại không kích trong 2 giây, hoặc khi cả hai cùng trống.
- Số lượt ra không vượt quá số lượt vào. Số người trong phòng = vào − ra (không âm).

**Gửi dữ liệu**
- Mỗi lượt tạo bản ghi `{event, countIn, countOut, current, timestamp}` đưa vào hàng đợi vòng (tối đa 9 bản ghi chờ), mỗi vòng lặp gửi 1 bản ghi nếu có WiFi.
- Mất WiFi: bản ghi chờ trong RAM, ESP32 thử kết nối lại mỗi 30 giây và gửi tiếp khi có mạng.

**Đặt lại theo ngày**
- Mỗi phút (và mỗi lần WiFi kết nối lại), hệ thống so ngày hiện tại với ngày đã lưu; sang ngày mới thì đặt `countIn`, `countOut` về 0. Cần có giờ NTP (cần WiFi lúc khởi động).

## Hướng dẫn chạy

### 1. Chuẩn bị phần mềm
- Cài [Arduino IDE](https://www.arduino.cc/en/software) và thêm board **ESP32** (Boards Manager, gói *esp32 by Espressif Systems*).
- Cài thư viện (Library Manager): `LiquidCrystal_I2C`, `ESP32Servo`, `ArduinoJson`.
- Các thư viện còn lại (`Wire`, `WiFi`, `WiFiClientSecure`, `HTTPClient`, `Preferences`) đã đi kèm board ESP32.

### 2. Tạo Google Sheet và Apps Script
1. Tạo một Google Sheet mới.
2. Vào **Tiện ích mở rộng → Apps Script** và dán đoạn mã sau:
   ```javascript
   function doPost(e) {
     var data = JSON.parse(e.postData.contents);
     var sheet = SpreadsheetApp.getActiveSpreadsheet().getActiveSheet();

     if (sheet.getLastRow() === 0) {
       sheet.appendRow(["Thời gian", "Sự kiện", "Tổng vào", "Tổng ra", "Đang trong phòng"]);
     }

     sheet.appendRow([data.timestamp, data.event, data.countIn, data.countOut, data.current]);
     return ContentService.createTextOutput("OK");
   }
   ```
3. Chọn **Triển khai → Triển khai mới → Loại: Ứng dụng web**, đặt *Thực thi với tư cách: Tôi* và *Quyền truy cập: Bất kỳ ai*, rồi triển khai.
4. Cấp quyền khi được hỏi và **sao chép URL kết thúc bằng `/exec`**.

### 3. Cấu hình WiFi và URL
Mở `Project_Done_TheoNgay.ino`, tìm phần `//CẤU HÌNH` ở đầu file và thay 3 giá trị bằng thông tin của bạn:

```cpp
const char* WIFI_SSID         = "TEN_WIFI_CUA_BAN";
const char* WIFI_PASSWORD     = "MAT_KHAU_WIFI";
const char* GOOGLE_SCRIPT_URL = "https://script.google.com/macros/s/XXXXXXXX/exec";
```

### 4. Nối dây và nạp chương trình
1. Nối dây theo bảng phần cứng ở trên.
2. Mở `Project_Done_TheoNgay.ino` trong Arduino IDE (thư mục chứa file phải có tên `Project_Done_TheoNgay`).
3. Chọn board (ví dụ *ESP32 Dev Module*), chọn cổng COM và bấm **Upload**.

### 5. Kiểm tra
- Mở Serial Monitor tốc độ **115200**. Mỗi giây chương trình in một dòng, ví dụ:
  ```
  [Debug] dist=150cm | IR_Ngoai=trong | IR_Trong=trong | Cua=DONG | In=0 Out=0 | Ngay=08/12/2026
  ```
- Đưa tay lại gần HC-SR04: cửa mở, LED xanh sáng. Cho vật đi qua IR ngoài rồi IR trong: bộ đếm "Vào" tăng, buzzer kêu 1 tiếng, và một dòng mới xuất hiện trong Google Sheet.
- Dòng log `[Sheets]` có thể hiện mã HTTP 302; với Apps Script điều này thường bình thường, hãy kiểm tra dòng dữ liệu trong Sheet.

## Xử lý sự cố

| Hiện tượng | Cách xử lý |
|---|---|
| LCD sáng nhưng không có chữ | Đổi địa chỉ I2C từ `0x27` sang `0x3F` trong dòng `LiquidCrystal_I2C lcd(...)` |
| Không có dữ liệu trong Sheet | Kiểm tra URL `/exec`, quyền truy cập "Bất kỳ ai", và log `[Sheets]` trên Serial Monitor |
| Timestamp là `No Time` | ESP32 chưa lấy được giờ NTP; kiểm tra kết nối WiFi |
| Đếm sai chiều | Hoán đổi vị trí lắp hai cảm biến IR, hoặc đổi hai chân GPIO 15 và 4 |

## Hạn chế và hướng phát triển

- Bản ghi bị lấy khỏi hàng đợi sau một lần gửi dù server trả lỗi; cần bổ sung cơ chế gửi lại.
- Dùng `setInsecure()` nên chưa xác thực chứng chỉ SSL.
- Việc gửi HTTPS làm chặn vòng lặp chính; có thể chuyển sang tác vụ FreeRTOS riêng.
- Chỉ đếm tốt khi từng người đi qua lần lượt; chưa xử lý trường hợp nhiều người đi cùng lúc.
