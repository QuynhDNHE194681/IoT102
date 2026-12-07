#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include <ESP32Servo.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <Preferences.h>   // Lưu countIn/countOut vào flash (thay EEPROM)
#include "time.h"

//KHAI BÁO
struct LogEntry {
  String event;
  int    totalIn;
  int    totalOut;
  int    current;
  String timestamp;
};

void updateLCD();
void saveCounts();
void sendToGoogleSheets(LogEntry& entry);

//CẤU HÌNH
const char* WIFI_SSID        = "cuatudong";
const char* WIFI_PASSWORD    = "88888888";
const char* GOOGLE_SCRIPT_URL =
  "https://script.google.com/macros/s/AKfycbzCGdzo8g1zsMg1JFA5s6N19V8Oq_iNULeAu36WQhfdo8mF_p4CaoQn_QTQgUtm8xy6/exec";

//CẤU HÌNH CHÂN GPIO

#define TRIG_PIN      5
#define ECHO_PIN      18
#define IR_OUT_PIN    15   // IR phía ngoài (hành lang) — phát hiện chiều RA
#define IR_IN_PIN     4    // IR phía trong (phòng)    — phát hiện chiều VÀO
#define SERVO_PIN     13
#define LED_GREEN     25
#define LED_RED       26
#define BUZZER_PIN    27
#define LCD_SDA       21
#define LCD_SCL       22

//THAM SỐ HOẠT ĐỘNG
#define DIST_THRESHOLD    20     // cm
#define DOOR_CLOSE_DELAY  3000    // ms  — thời gian chờ trước khi tự đóng cửa
#define IR_DEBOUNCE_MS    30      // ms  — chống nhiễu IR sensor
#define WIFI_TIMEOUT_MS   15000   // ms  — timeout kết nối WiFi
#define SEND_RETRY_MS     30000   // ms  — thử gửi lại khi mất WiFi
#define QUEUE_SIZE        10      // số lượng log chờ gửi tối đa
#define DEBUG_INTERVAL_MS 1000    // ms  — in debug mỗi 1 giây
#define DAY_CHECK_MS      60000   // ms  — kiểm tra ngày mới mỗi 1 phút

//NTP — Giờ Việt Nam GMT+7
const char* NTP_SERVER     = "pool.ntp.org";
const long  GMT_OFFSET_SEC = 7 * 3600;
const int   DST_OFFSET_SEC = 0;

//ĐỐI TƯỢNG & BIẾN TOÀN CỤC
LiquidCrystal_I2C lcd(0x27, 16, 2);
Servo             doorServo;
Preferences       prefs;

// Bộ đếm — tự khôi phục sau khi mất điện
int  countIn  = 0;
int  countOut = 0;

//RESET THEO NGÀY — lưu ngày cuối cùng vào flash
String lastDate = "";
unsigned long lastDayCheck = 0;

// Lấy chuỗi ngày hiện tại "DD/MM/YYYY"
String getDateOnly() {
  struct tm ti;
  if (!getLocalTime(&ti, 1000)) return "";
  char buf[12];
  strftime(buf, sizeof(buf), "%d/%m/%Y", &ti);
  return String(buf);
}

// Kiểm tra ngày mới — nếu sang ngày thì reset bộ đếm
void checkDayReset() {
  String today = getDateOnly();
  if (today == "" ) return;

  if (lastDate == "") {
    // Lần đầu tiên có giờ NTP — lưu lại, không reset
    lastDate = today;
    prefs.putString("lastDate", lastDate);
    Serial.printf("[Ngay] Khoi tao ngay: %s\n", lastDate.c_str());
    return;
  }

  if (today != lastDate) {
    Serial.printf("[Ngay] Sang ngay moi: %s → %s — Reset bo dem!\n",
                  lastDate.c_str(), today.c_str());

    // Reset bộ đếm về 0
    countIn  = 0;
    countOut = 0;
    lastDate = today;

    // Lưu vào flash
    prefs.putInt("countIn",  0);
    prefs.putInt("countOut", 0);
    prefs.putString("lastDate", lastDate);

    // Cập nhật LCD ngay
    updateLCD();
    Serial.println("[Ngay] Bo dem da duoc reset ve 0.");
  }
}

// Trạng thái cửa
bool doorOpen       = false;
unsigned long lastMotionTime = 0;

// Logic IR: 0=chờ · 1=IR Ngoài kích trước · 2=IR Trong kích trước
int           lastIR         = 0;
unsigned long irTriggerTime  = 0;
#define IR_SEQUENCE_TIMEOUT  2000

// Hàng đợi gửi Google Sheets (không block loop chính)
LogEntry logQueue[QUEUE_SIZE];
int      queueHead = 0;
int      queueTail = 0;

// Theo dõi WiFi
unsigned long lastSendAttempt = 0;
bool          wifiConnected   = false;
unsigned long lastDebugPrint  = 0;  // Debug timer

//HÀM TIỆN ÍCH

// Lấy timestamp "DD/MM/YYYY HH:MM:SS"
String getTimestamp() {
  struct tm ti;
  if (!getLocalTime(&ti, 1000)) return "No Time";
  char buf[25];
  strftime(buf, sizeof(buf), "%d/%m/%Y %H:%M:%S", &ti);
  return String(buf);
}

// Đọc khoảng cách HC-SR04 (cm), trả 999 nếu timeout
long readDistance() {
  // Đảm bảo TRIG sạch trước khi gửi xung
  digitalWrite(TRIG_PIN, LOW);
  delayMicroseconds(4);
  // Gửi xung 10µs
  digitalWrite(TRIG_PIN, HIGH);
  delayMicroseconds(10);
  digitalWrite(TRIG_PIN, LOW);
  // Đọc ECHO — timeout 12000µs
  long dur = pulseIn(ECHO_PIN, HIGH, 12000);
  if (dur == 0) return 999;
  long cm = (long)(dur * 0.034 / 2);
  // Lọc giá trị không hợp lệ
  if (cm < 2 || cm > 400) return 999;
  return cm;
}

// Mở/đóng cửa + cập nhật LED
void setDoorStatus(bool open) {
  doorOpen = open;
  doorServo.write(open ? 90 : 0);
  digitalWrite(LED_GREEN, open  ? HIGH : LOW);
  digitalWrite(LED_RED,   !open ? HIGH : LOW);
}

// Beep n tiếng
void beep(int times) {
  for (int i = 0; i < times; i++) {
    digitalWrite(BUZZER_PIN, HIGH); delay(50);
    digitalWrite(BUZZER_PIN, LOW);  delay(50);
  }
}

// Hiển thị LCD dòng 0 + dòng 1
void lcdMsg(const String& line0, const String& line1 = "") {
  lcd.clear();
  lcd.setCursor(0, 0); lcd.print(line0);
  if (line1.length() > 0) {
    lcd.setCursor(0, 1); lcd.print(line1);
  }
}

// Cập nhật LCD với số liệu hiện tại
void updateLCD() {
  int inRoom = max(0, countIn - countOut);
  lcd.clear();
  lcd.setCursor(0, 0);
  lcd.print("Vao:");   lcd.print(countIn);
  lcd.print(" Ra:");   lcd.print(countOut);
  lcd.setCursor(0, 1);
  lcd.print("Phong: "); lcd.print(inRoom);
  lcd.print(" nguoi");
}

// Lưu countIn / countOut vào flash (tồn tại qua reboot)
void saveCounts() {
  prefs.putInt("countIn",  countIn);
  prefs.putInt("countOut", countOut);
}

//HÀNG ĐỢI & GỬI GOOGLE SHEETS
void enqueueLog(const String& event) {
  int next = (queueTail + 1) % QUEUE_SIZE;
  if (next == queueHead) return; // Hàng đầy — bỏ qua
  logQueue[queueTail] = {
    event,
    countIn,
    countOut,
    max(0, countIn - countOut),
    getTimestamp()
  };
  queueTail = next;
}

bool queueEmpty() { return queueHead == queueTail; }

void sendToGoogleSheets(LogEntry& entry) {
  if (WiFi.status() != WL_CONNECTED) return;

  StaticJsonDocument<256> doc;
  doc["event"]     = entry.event;
  doc["countIn"]   = entry.totalIn;
  doc["countOut"]  = entry.totalOut;
  doc["current"]   = entry.current;
  doc["timestamp"] = entry.timestamp;

  String payload;
  serializeJson(doc, payload);

  WiFiClientSecure client;
  client.setInsecure();          // Bỏ qua xác thực SSL (Google Script)
  client.setTimeout(10);

  HTTPClient http;
  http.begin(client, GOOGLE_SCRIPT_URL);
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  http.addHeader("Content-Type", "application/json");
  http.setTimeout(1000);

  int code = http.POST(payload);
  if (code > 0) {
    Serial.printf("[Sheets] %s → HTTP %d\n", payload.c_str(), code);
  } else {
    Serial.printf("[Sheets] Lỗi gửi: %s\n", http.errorToString(code).c_str());
  }
  http.end();
}

//SETUP
void setup() {
  Serial.begin(115200);
  Serial.println("\n=== HE THONG CUA TU DONG ===");

  // ── Phần cứng 
  pinMode(TRIG_PIN,    OUTPUT);
  pinMode(ECHO_PIN,    INPUT);
  pinMode(IR_OUT_PIN,  INPUT);
  pinMode(IR_IN_PIN,   INPUT);
  pinMode(LED_GREEN,   OUTPUT);
  pinMode(LED_RED,     OUTPUT);
  pinMode(BUZZER_PIN,  OUTPUT);

  digitalWrite(BUZZER_PIN, LOW);
  digitalWrite(LED_GREEN,  LOW);
  digitalWrite(LED_RED,    LOW);

  // ── Servo 
  ESP32PWM::allocateTimer(0);
  doorServo.setPeriodHertz(50);
  doorServo.attach(SERVO_PIN, 500, 2400);
  doorServo.write(0);

  // ── LCD 
  Wire.begin(LCD_SDA, LCD_SCL);
  lcd.init();
  lcd.backlight();
  lcdMsg("He Thong Cua", "Khoi dong...");
  delay(1000);

  // ── Khôi phục số liệu từ flash 
  prefs.begin("doorApp", false);
  countIn  = prefs.getInt("countIn",  0);
  countOut = prefs.getInt("countOut", 0);
  lastDate = prefs.getString("lastDate", "");   // ← Khôi phục ngày đã lưu
  Serial.printf("[Flash] Phục hồi: Vào=%d Ra=%d Ngày=%s\n",
                countIn, countOut, lastDate.c_str());

  // ── WiFi 
  lcdMsg("Ket noi WiFi", String(WIFI_SSID).substring(0, 16));
  Serial.printf("[WiFi] Kết nối: %s\n", WIFI_SSID);
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

  unsigned long t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < WIFI_TIMEOUT_MS) {
    delay(400);
    Serial.print(".");
  }

  if (WiFi.status() == WL_CONNECTED) {
    wifiConnected = true;
    Serial.printf("\n[WiFi] OK: %s\n", WiFi.localIP().toString().c_str());
    lcdMsg("WiFi OK!", WiFi.localIP().toString());
    configTime(GMT_OFFSET_SEC, DST_OFFSET_SEC, NTP_SERVER);
    delay(1500);

    // ── Kiểm tra reset ngày ngay sau khi có NTP 
    checkDayReset();

  } else {
    wifiConnected = false;
    Serial.println("\n[WiFi] Không có WiFi — chạy offline");
    lcdMsg("WiFi: offline", "Du lieu luu sau");
    delay(2000);
  }

  // ── Hoàn tất 
  updateLCD();
  setDoorStatus(false);
  beep(2);
  Serial.println("[System] San sang!");
  Serial.println("[Debug] Bat dau doc cam bien — mo Serial Monitor de xem gia tri...");
  Serial.println("[Debug] Dinh dang: dist=XXcm IR_OUT=X IR_IN=X");

  // ── Test HC-SR04 tại startup 
  Serial.println("[HC-SR04] Kiem tra...");
  for(int i = 0; i < 5; i++) {
    long d = readDistance();
    Serial.printf("  → Lan %d: %ld cm\n", i+1, d);
    delay(200);
  }
  Serial.println("[IR] Kiem tra: IR_OUT=" + String(digitalRead(IR_OUT_PIN)) + " IR_IN=" + String(digitalRead(IR_IN_PIN)));
}

//LOOP
void loop() {
  unsigned long now = millis();

  // ── Kiểm tra ngày mới mỗi DAY_CHECK_MS (1 phút) 
  if (now - lastDayCheck >= DAY_CHECK_MS) {
    lastDayCheck = now;
    checkDayReset();
  }

  // ── Đọc cảm biến 
  long dist  = readDistance();
  bool irOut = (digitalRead(IR_OUT_PIN) == LOW);  // LOW = có vật
  bool irIn  = (digitalRead(IR_IN_PIN)  == LOW);

  // ── DEBUG: In giá trị cảm biến mỗi 1 giây 
  if (now - lastDebugPrint >= DEBUG_INTERVAL_MS) {
    lastDebugPrint = now;
    Serial.printf("[Debug] dist=%ldcm | IR_Ngoai=%s | IR_Trong=%s | Cua=%s | In=%d Out=%d | Ngay=%s\n",
      dist,
      irOut ? "CO VAT" : "trong",
      irIn  ? "CO VAT" : "trong",
      doorOpen ? "MO" : "DONG",
      countIn, countOut,
      lastDate.c_str());
  }

  // ── Mở cửa khi HC-SR04 phát hiện người (phía ngoài) 
  if (dist > 0 && dist < DIST_THRESHOLD) {
    if (!doorOpen) {
      setDoorStatus(true);
      Serial.printf("[Cua] Mo - HC-SR04 (khoang cach: %ldcm)\n", dist);
    }
    lastMotionTime = now;
  }

  // ── Mở cửa khi IR Trong phát hiện người (phía trong) 
  // Người trong phòng tiến đến cửa → IR_IN bị kích → mở cửa ngay
  if (irIn && !doorOpen && lastIR == 2) {
    setDoorStatus(true);
    lastMotionTime = now;
}
  // Giữ cửa mở khi người còn đứng trước IR Trong
  if (irIn && doorOpen) {
    lastMotionTime = now;
  }

  // ── Reset chuỗi IR nếu quá timeout 
  if (lastIR != 0 && (now - irTriggerTime > IR_SEQUENCE_TIMEOUT)) {
    Serial.println("[IR] Timeout — reset chuoi");
    lastIR = 0;
  }

  // ── Ghi nhận IR đầu tiên bị kích 
  if (lastIR == 0) {
    if (irOut && !irIn) {
      lastIR        = 1;
      irTriggerTime = now;
    } else if (irIn && !irOut) {
      lastIR        = 2;
      irTriggerTime = now;
    }
  }

  // ── Hoàn thành chuỗi: người VÀO phòng 
  // IR Ngoài kích trước → IR Trong kích sau = đi từ ngoài vào
  if (lastIR == 1 && irIn) {
    delay(IR_DEBOUNCE_MS);
    countIn++;
    beep(1);
    updateLCD();
    enqueueLog("IN");
    saveCounts();
    lastIR         = 0;
    lastMotionTime = now;
    Serial.printf("[Vao] countIn=%d countOut=%d inRoom=%d\n",
                  countIn, countOut, max(0, countIn - countOut));
  }

  // ── Hoàn thành chuỗi: người RA khỏi phòng
  // IR Trong kích trước → IR Ngoài kích sau = đi từ trong ra
  if (lastIR == 2 && irOut) {
    delay(IR_DEBOUNCE_MS);
    if (countOut < countIn) countOut++;
    beep(2);
    updateLCD();
    enqueueLog("OUT");
    saveCounts();
    lastIR         = 0;
    lastMotionTime = now;
    Serial.printf("[Ra]  countIn=%d countOut=%d inRoom=%d\n",
                  countIn, countOut, max(0, countIn - countOut));
  }

  // ── Reset lastIR khi cả 2 IR đều trống 
  if (!irOut && !irIn) lastIR = 0;

  // ── Tự đóng cửa sau DOOR_CLOSE_DELAY 
  if (doorOpen && (now - lastMotionTime > DOOR_CLOSE_DELAY)) {
    setDoorStatus(false);
    Serial.println("[Cua] Dong");
  }

  // ── Reconnect WiFi tự động 
  if (WiFi.status() != WL_CONNECTED) {
    wifiConnected = false;
    if (now - lastSendAttempt > SEND_RETRY_MS) {
      Serial.println("[WiFi] Thu ket noi lai...");
      WiFi.reconnect();
      lastSendAttempt = now;
    }
  } else if (!wifiConnected) {
    wifiConnected = true;
    Serial.println("[WiFi] Ket noi lai thanh cong");
    configTime(GMT_OFFSET_SEC, DST_OFFSET_SEC, NTP_SERVER);

    // ← Kiểm tra reset ngày ngay khi WiFi kết nối lại
    checkDayReset();
  }

  // ── Gửi 1 entry trong hàng đợi mỗi vòng loop 
  if (!queueEmpty() && wifiConnected) {
    sendToGoogleSheets(logQueue[queueHead]);
    queueHead = (queueHead + 1) % QUEUE_SIZE;
  }

  delay(10);
}
