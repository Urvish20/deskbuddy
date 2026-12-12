// DeskBuddy v3: ESP32-C3 SuperMini + 1.3" SH1106 OLED (I2C) + TTP223 touch, talks to your web app over HTTPS
// Library (Arduino Library Manager): U8g2   (no MQTT broker needed)
// Board: "ESP32C3 Dev Module", USB CDC On Boot: Enabled
//
// Wiring: OLED SDA=GPIO5, SCL=GPIO6, touch OUT=GPIO4, 3V3 and GND shared.
//
// Screens: clock, weather, stat, face, message, timer, animated text, navigation, drawing.
// Touch: tap = next screen or dismiss, double tap = inbox, long press = start/stop 25 min focus timer.

#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <vector>
#include "mbedtls/base64.h"
#include <U8g2lib.h>
#include <Wire.h>
#include <time.h>
#include <math.h>

// ---------- EDIT THESE ----------
const char* WIFI_SSID = "YOUR_WIFI_NAME";
const char* WIFI_PASS = "YOUR_WIFI_PASSWORD";
const char* SERVER_URL = "https://your-app.onrender.com";   // no trailing slash, must be https
const char* DEVICE_KEY = "change-me-to-a-long-random-string"; // must match DEVICE_KEY on the server
// --------------------------------

#define PIN_SDA 5
#define PIN_SCL 6
#define PIN_TOUCH 4

// If your 1.3" OLED is an SSD1306, use this instead:
// U8G2_SSD1306_128X64_NONAME_F_HW_I2C u8g2(U8G2_R0, U8X8_PIN_NONE);
U8G2_SH1106_128X64_NONAME_F_HW_I2C u8g2(U8G2_R0, U8X8_PIN_NONE);

// ---------- connection to the server (runs in its own task so animations never stutter) ----------

SemaphoreHandle_t mu;
std::vector<String> pending;     // "topic<TAB>value" lines from the server
std::vector<String> outEvents;   // touch and timer events to report
volatile bool serverOk = false;
long sinceId = 0;

void netTask(void*) {
  WiFiClientSecure client;
  client.setInsecure();  // encrypts traffic but does not verify the server certificate
  HTTPClient http;
  http.setReuse(true);
  http.setTimeout(15000);
  for (;;) {
    if (WiFi.status() != WL_CONNECTED) { serverOk = false; vTaskDelay(1000 / portTICK_PERIOD_MS); continue; }

    for (;;) {  // report queued events first
      String e;
      xSemaphoreTake(mu, portMAX_DELAY);
      if (!outEvents.empty()) { e = outEvents.front(); outEvents.erase(outEvents.begin()); }
      xSemaphoreGive(mu);
      if (e.length() == 0) break;
      if (http.begin(client, String(SERVER_URL) + "/device/event")) {
        http.addHeader("X-Device-Key", DEVICE_KEY);
        http.addHeader("Content-Type", "text/plain");
        http.POST(e);
        http.end();
      }
    }

    if (!http.begin(client, String(SERVER_URL) + "/device/poll?since=" + String(sinceId))) {
      serverOk = false; vTaskDelay(3000 / portTICK_PERIOD_MS); continue;
    }
    http.addHeader("X-Device-Key", DEVICE_KEY);
    int code = http.GET();
    if (code == 200) {
      serverOk = true;
      String body = http.getString();
      int pos = 0;
      while (pos < (int)body.length()) {
        int nl = body.indexOf('\n', pos);
        if (nl < 0) nl = body.length();
        String line = body.substring(pos, nl);
        pos = nl + 1;
        if (line.length() == 0) continue;
        if (line.startsWith("latest:")) { sinceId = line.substring(7).toInt(); continue; }
        int t1 = line.indexOf('\t');
        int t2 = line.indexOf('\t', t1 + 1);
        if (t1 > 0 && t2 > t1) {
          xSemaphoreTake(mu, portMAX_DELAY);
          pending.push_back(line.substring(t1 + 1, t2) + "\t" + line.substring(t2 + 1));
          xSemaphoreGive(mu);
        }
      }
    } else {
      serverOk = false;
      vTaskDelay(3000 / portTICK_PERIOD_MS);
    }
    http.end();
  }
}

enum Mode { CLOCK, MSG, TIMER, WEATHER, FACE, STAT, ANIM, NAV, BITMAP };
Mode mode = CLOCK;
Mode idleScreen = CLOCK;

String inbox[5];
int inboxCount = 0;
String currentMsg = "";
String weatherStr = "";
String statLabel = "", statValue = "";
String faceName = "happy";
bool faceAuto = false;
unsigned long lastFaceChange = 0;
String animText = "", animEffect = "typewriter";
int animSpeed = 50;
unsigned long animStart = 0;
String navDir = "straight", navDist = "", navStreet = "";
bool navActive = false;
unsigned long navUntil = 0;
uint8_t bitmap[1024];

unsigned long tempUntil = 0;   // MSG, ANIM and BITMAP go away after this
unsigned long timerEnd = 0;
bool timerRunning = false;
unsigned long lastActivity = 0;
unsigned long lastReconnect = 0;
uint8_t brightness = 150;
bool dimmed = false;

bool tPrev = false;
unsigned long tDown = 0, lastTapAt = 0;
int tapCount = 0;

const char* FACE_LIST[] = {"happy", "love", "cool", "wink", "surprised", "sleepy", "busy", "sad", "angry", "alert"};
const int FACE_COUNT = 10;

// ---------- helpers ----------

void ev(const char* e) {
  xSemaphoreTake(mu, portMAX_DELAY);
  if (outEvents.size() < 20) outEvents.push_back(String(e));
  xSemaphoreGive(mu);
}

void wake() {
  lastActivity = millis();
  if (dimmed) { dimmed = false; u8g2.setContrast(brightness); }
}

bool isTemp() { return mode == MSG || mode == ANIM || mode == BITMAP; }

Mode backMode() {
  if (navActive && millis() < navUntil) return NAV;
  if (timerRunning) return TIMER;
  return idleScreen;
}

void flashScreen() {
  for (int i = 0; i < 3; i++) {
    u8g2.sendF("c", 0xA7); delay(110);
    u8g2.sendF("c", 0xA6); delay(110);
  }
}

void addToInbox(const String& m) {
  for (int i = 4; i > 0; i--) inbox[i] = inbox[i - 1];
  inbox[0] = m;
  if (inboxCount < 5) inboxCount++;
}

void showInbox() {
  if (inboxCount == 0) currentMsg = "Inbox is empty";
  else {
    currentMsg = "";
    for (int i = 0; i < inboxCount; i++) currentMsg += String(i + 1) + "." + inbox[i].substring(0, 17) + " ";
  }
  mode = MSG;
  tempUntil = millis() + 15000;
}

void drawWrapped(const String& text, int y0) {
  const int perLine = 21;
  u8g2.setFont(u8g2_font_6x12_tf);
  int y = y0;
  for (unsigned int i = 0; i < text.length() && y <= 64; i += perLine) {
    u8g2.drawStr(0, y, text.substring(i, i + perLine).c_str());
    y += 13;
  }
}

void drawCentered(const String& s, int y) {
  int w = u8g2.getStrWidth(s.c_str());
  u8g2.drawStr((128 - w) / 2, y, s.c_str());
}

void drawHeader() {
  u8g2.setFont(u8g2_font_5x7_tf);
  u8g2.drawStr(0, 7, WiFi.status() == WL_CONNECTED ? "WiFi" : "no wifi");
  u8g2.drawStr(90, 7, serverOk ? "online" : "offline");
  u8g2.drawHLine(0, 10, 128);
}

String wordAt(const String& s, int n) {
  int start = 0, count = 0;
  while (true) {
    int sp = s.indexOf(' ', start);
    String w = (sp < 0) ? s.substring(start) : s.substring(start, sp);
    if (w.length() > 0) {
      if (count == n) return w;
      count++;
    }
    if (sp < 0) break;
    start = sp + 1;
  }
  return s;
}

int wordCount(const String& s) {
  int start = 0, count = 0;
  while (true) {
    int sp = s.indexOf(' ', start);
    String w = (sp < 0) ? s.substring(start) : s.substring(start, sp);
    if (w.length() > 0) count++;
    if (sp < 0) break;
    start = sp + 1;
  }
  return count < 1 ? 1 : count;
}

// ---------- faces ----------

void drawHeart(int cx, int cy, int s) {
  u8g2.drawDisc(cx - s / 2, cy, s / 2);
  u8g2.drawDisc(cx + s / 2, cy, s / 2);
  u8g2.drawTriangle(cx - s, cy + 1, cx + s, cy + 1, cx, cy + s + s / 2);
}

void eyesDisc(int r, int dx, bool blink) {
  if (blink) {
    u8g2.drawHLine(44 + dx - r, 26, r * 2);
    u8g2.drawHLine(84 + dx - r, 26, r * 2);
  } else {
    u8g2.drawDisc(44 + dx, 26, r);
    u8g2.drawDisc(84 + dx, 26, r);
  }
}

void drawFace() {
  unsigned long m = millis();
  if (faceAuto && m - lastFaceChange > 6000) {
    faceName = FACE_LIST[random(0, FACE_COUNT)];
    lastFaceChange = m;
  }
  bool blink = (m % 4200) < 140;
  int look = (int)(sin(m / 1300.0) * 5);

  if (faceName == "sleepy") {
    u8g2.drawHLine(34, 28, 20); u8g2.drawHLine(74, 28, 20);
    u8g2.drawCircle(64, 50, 4);
    int zy = 24 - (int)((m / 350) % 10);
    u8g2.setFont(u8g2_font_6x12_tf);
    u8g2.drawStr(104, zy + 8, "z");
    u8g2.drawStr(112, zy, "Z");
  } else if (faceName == "alert") {
    int sh = ((m / 70) % 2) ? 2 : -2;
    u8g2.drawDisc(44 + sh, 26, 10); u8g2.drawDisc(84 + sh, 26, 10);
    u8g2.setDrawColor(0);
    u8g2.drawDisc(44 + sh + look / 2, 26, 4); u8g2.drawDisc(84 + sh + look / 2, 26, 4);
    u8g2.setDrawColor(1);
    u8g2.drawCircle(64 + sh, 52, 5);
    u8g2.drawBox(60 + sh, 4, 8, 3);
  } else if (faceName == "busy") {
    eyesDisc(4, look / 2, false);
    u8g2.drawHLine(50, 50, 28);
    u8g2.drawLine(34, 16, 54, 20); u8g2.drawLine(94, 16, 74, 20);
    int dy = (int)((m / 140) % 22);
    u8g2.drawDisc(108, 12 + dy, 2);
  } else if (faceName == "love") {
    int s = 6 + (int)(sin(m / 180.0) * 1.5);
    drawHeart(44, 20, s);
    drawHeart(84, 20, s);
    u8g2.drawCircle(64, 38, 14, U8G2_DRAW_LOWER_LEFT | U8G2_DRAW_LOWER_RIGHT);
  } else if (faceName == "cool") {
    u8g2.drawBox(26, 18, 30, 14);
    u8g2.drawBox(72, 18, 30, 14);
    u8g2.drawHLine(56, 20, 16);
    u8g2.drawLine(26, 20, 16, 16); u8g2.drawLine(102, 20, 112, 16);
    u8g2.drawCircle(64, 38, 12, U8G2_DRAW_LOWER_LEFT | U8G2_DRAW_LOWER_RIGHT);
  } else if (faceName == "sad") {
    eyesDisc(5, 0, blink);
    u8g2.drawCircle(64, 62, 14, U8G2_DRAW_UPPER_LEFT | U8G2_DRAW_UPPER_RIGHT);
    int ty = 34 + (int)((m / 110) % 16);
    u8g2.drawDisc(40, ty, 2);
  } else if (faceName == "angry") {
    eyesDisc(5, 0, false);
    u8g2.drawLine(30, 10, 56, 20); u8g2.drawLine(98, 10, 72, 20);
    u8g2.drawHLine(50, 50, 28);
    u8g2.drawLine(50, 50, 46, 54); u8g2.drawLine(78, 50, 82, 54);
  } else if (faceName == "wink") {
    u8g2.drawDisc(44 + look, 26, 6);
    u8g2.drawHLine(76 + look, 26, 16);
    u8g2.drawLine(76 + look, 22, 84 + look, 26); u8g2.drawLine(92 + look, 22, 84 + look, 26);
    u8g2.drawCircle(64, 38, 16, U8G2_DRAW_LOWER_LEFT | U8G2_DRAW_LOWER_RIGHT);
  } else if (faceName == "surprised") {
    u8g2.drawCircle(44, 24, 9); u8g2.drawCircle(84, 24, 9);
    u8g2.drawDisc(44 + look / 2, 24, 3); u8g2.drawDisc(84 + look / 2, 24, 3);
    u8g2.drawCircle(64, 52, 7);
    u8g2.drawHLine(34, 8, 20); u8g2.drawHLine(74, 8, 20);
  } else {
    eyesDisc(6, look, blink);
    u8g2.drawCircle(64, 38, 16, U8G2_DRAW_LOWER_LEFT | U8G2_DRAW_LOWER_RIGHT);
  }
}

// ---------- weather, stat ----------

void drawWeather() {
  int sep = weatherStr.indexOf('|');
  if (sep < 0) {
    u8g2.setFont(u8g2_font_6x12_tf);
    u8g2.drawStr(20, 40, "Waiting for weather");
    return;
  }
  String t = weatherStr.substring(0, sep);
  String c = weatherStr.substring(sep + 1);
  u8g2.setFont(u8g2_font_logisoso28_tn);
  int w = u8g2.getStrWidth(t.c_str());
  u8g2.drawStr(10, 48, t.c_str());
  u8g2.setFont(u8g2_font_10x20_tf);
  u8g2.drawStr(10 + w + 4, 48, "C");
  u8g2.setFont(u8g2_font_6x12_tf);
  u8g2.drawStr(10, 62, c.c_str());
}

void drawStat() {
  if (statValue.length() == 0) {
    u8g2.setFont(u8g2_font_6x12_tf);
    drawCentered("No stat yet", 40);
    return;
  }
  u8g2.setFont(u8g2_font_6x12_tf);
  drawCentered(statLabel, 26);
  u8g2.setFont(u8g2_font_logisoso24_tf);
  if (u8g2.getStrWidth(statValue.c_str()) > 124) u8g2.setFont(u8g2_font_10x20_tf);
  if (u8g2.getStrWidth(statValue.c_str()) > 124) u8g2.setFont(u8g2_font_6x12_tf);
  drawCentered(statValue, 58);
}

// ---------- navigation ----------

void drawArrow(int cx, int cy, float deg, float sc) {
  float a = deg * 3.14159265f / 180.0f, c = cosf(a), s = sinf(a);
  auto P = [&](float x, float y, int& ox, int& oy) {
    x *= sc; y *= sc;
    ox = cx + (int)lroundf(x * c - y * s);
    oy = cy + (int)lroundf(x * s + y * c);
  };
  int x1, y1, x2, y2, x3, y3, x4, y4;
  P(-3, 18, x1, y1); P(3, 18, x2, y2); P(3, -6, x3, y3); P(-3, -6, x4, y4);
  u8g2.drawTriangle(x1, y1, x2, y2, x3, y3);
  u8g2.drawTriangle(x1, y1, x3, y3, x4, y4);
  P(-12, -6, x1, y1); P(12, -6, x2, y2); P(0, -24, x3, y3);
  u8g2.drawTriangle(x1, y1, x2, y2, x3, y3);
}

float navAngle(const String& d) {
  if (d == "slight_right") return 45;
  if (d == "right") return 90;
  if (d == "sharp_right") return 135;
  if (d == "uturn") return 180;
  if (d == "sharp_left") return -135;
  if (d == "left") return -90;
  if (d == "slight_left") return -45;
  return 0;
}

void drawNav() {
  if (navDir == "arrive") {
    u8g2.drawDisc(26, 20, 11);
    u8g2.drawTriangle(17, 26, 35, 26, 26, 44);
    u8g2.setDrawColor(0); u8g2.drawDisc(26, 20, 4); u8g2.setDrawColor(1);
  } else {
    drawArrow(26, 26, navAngle(navDir), 0.9f);
  }
  u8g2.setFont(u8g2_font_10x20_tf);
  u8g2.drawStr(56, 32, navDist.c_str());
  u8g2.drawHLine(0, 50, 128);
  u8g2.setFont(u8g2_font_6x12_tf);
  u8g2.drawStr(0, 62, navStreet.substring(0, 21).c_str());
}

// ---------- animated text ----------

void drawAnim() {
  unsigned long t = millis() - animStart;
  int len = animText.length();

  if (animEffect == "typewriter") {
    int pause = 1500 / animSpeed + 1;
    int idx = (int)((t / animSpeed) % (unsigned long)(len + pause));
    int n = idx < len ? idx : len;
    drawWrapped(animText.substring(0, n), 14);
  } else if (animEffect == "scroll") {
    u8g2.setFont(u8g2_font_logisoso22_tf);
    int w = u8g2.getStrWidth(animText.c_str());
    int total = w + 128;
    int step = (int)(((t / animSpeed) * 2) % (unsigned long)total);
    u8g2.drawStr(128 - step, 44, animText.c_str());
  } else if (animEffect == "wave" && len <= 21) {
    bool big = len <= 12;
    int cw = big ? 10 : 6;
    u8g2.setFont(big ? u8g2_font_10x20_tf : u8g2_font_6x12_tf);
    int x0 = (128 - len * cw) / 2;
    float phase = t / (float)animSpeed * 0.35f;
    char ch[2] = {0, 0};
    for (int i = 0; i < len; i++) {
      ch[0] = animText[i];
      int y = 36 + (int)(sinf(phase + i * 0.7f) * 9.0f);
      u8g2.drawStr(x0 + i * cw, y, ch);
    }
  } else if (animEffect == "words") {
    int n = wordCount(animText);
    int idx = (int)((t / (animSpeed * 8UL)) % (unsigned long)n);
    String w = wordAt(animText, idx);
    u8g2.setFont(u8g2_font_logisoso22_tf);
    if (u8g2.getStrWidth(w.c_str()) > 124) u8g2.setFont(u8g2_font_10x20_tf);
    if (u8g2.getStrWidth(w.c_str()) > 124) u8g2.setFont(u8g2_font_6x12_tf);
    drawCentered(w, 40);
  } else {
    u8g2.setFont(u8g2_font_logisoso22_tf);
    int w = u8g2.getStrWidth(animText.c_str());
    int total = w + 128;
    int step = (int)(((t / animSpeed) * 2) % (unsigned long)total);
    u8g2.drawStr(128 - step, 44, animText.c_str());
  }
}

// ---------- render ----------

void render() {
  u8g2.clearBuffer();
  bool header = (mode == CLOCK || mode == MSG || mode == TIMER || mode == WEATHER || mode == STAT);
  if (header) drawHeader();
  struct tm t;
  switch (mode) {
    case MSG: drawWrapped(currentMsg, 24); break;
    case TIMER: {
      long left = ((long)timerEnd - (long)millis()) / 1000;
      if (left < 0) left = 0;
      char buf[8];
      sprintf(buf, "%02ld:%02ld", left / 60, left % 60);
      u8g2.setFont(u8g2_font_logisoso28_tn);
      u8g2.drawStr(10, 52, buf);
      break;
    }
    case WEATHER: drawWeather(); break;
    case STAT: drawStat(); break;
    case FACE: drawFace(); break;
    case ANIM: drawAnim(); break;
    case NAV: drawNav(); break;
    case BITMAP: u8g2.drawXBM(0, 0, 128, 64, bitmap); break;
    default:
      if (getLocalTime(&t, 10)) {
        char hm[8], d[24];
        strftime(hm, sizeof(hm), "%H:%M", &t);
        strftime(d, sizeof(d), "%a %d %b", &t);
        u8g2.setFont(u8g2_font_logisoso28_tn);
        u8g2.drawStr(10, 46, hm);
        u8g2.setFont(u8g2_font_6x12_tf);
        u8g2.drawStr(34, 62, d);
      } else {
        u8g2.setFont(u8g2_font_6x12_tf);
        u8g2.drawStr(20, 40, "Syncing time...");
      }
  }
  u8g2.sendBuffer();
}

// ---------- touch ----------

Mode nextIdle(Mode m) {
  if (m == CLOCK) return WEATHER;
  if (m == WEATHER) return statValue.length() ? STAT : FACE;
  if (m == STAT) return FACE;
  return CLOCK;
}

void onGesture(int g) {
  wake();
  if (g == 1) {
    ev("touch:tap");
    if (isTemp()) { mode = backMode(); return; }
    if (mode == NAV || mode == TIMER) return;
    idleScreen = nextIdle(idleScreen);
    mode = idleScreen;
  } else if (g == 2) {
    ev("touch:double");
    showInbox();
  } else if (g == 3) {
    ev("touch:long");
    if (timerRunning) {
      timerRunning = false;
      mode = backMode();
      ev("pomodoro_stop");
    } else {
      timerEnd = millis() + 25UL * 60UL * 1000UL;
      timerRunning = true;
      mode = TIMER;
      ev("pomodoro_start:25");
    }
  }
}

void handleTouch() {
  bool t = digitalRead(PIN_TOUCH) == HIGH;
  unsigned long now = millis();
  if (t && !tPrev) { tDown = now; wake(); }
  if (!t && tPrev) {
    unsigned long d = now - tDown;
    if (d >= 800) onGesture(3);
    else if (d > 30) { tapCount++; lastTapAt = now; }
  }
  tPrev = t;
  if (tapCount > 0 && now - lastTapAt > 350) {
    onGesture(tapCount >= 2 ? 2 : 1);
    tapCount = 0;
  }
}

// ---------- commands from the server ----------

void handle(const String& sub, const String& p) {
  if (sub == "bitmap") {
    size_t outLen = 0;
    int rc = mbedtls_base64_decode(bitmap, sizeof(bitmap), &outLen, (const unsigned char*)p.c_str(), p.length());
    if (rc == 0 && outLen == 1024) {
      mode = BITMAP;
      tempUntil = millis() + 30000;
      wake();
    }
    return;
  }

  if (sub == "msg") {
    wake();
    currentMsg = p;
    addToInbox(p);
    mode = MSG;
    tempUntil = millis() + 10000;
    flashScreen();
  } else if (sub == "mode") {
    wake();
    if (p == "clock") { idleScreen = CLOCK; mode = CLOCK; }
    else if (p == "weather") { idleScreen = WEATHER; mode = WEATHER; }
    else if (p == "face") { idleScreen = FACE; mode = FACE; }
    else if (p == "stat") { idleScreen = STAT; mode = STAT; }
    else if (p == "inbox") showInbox();
  } else if (sub == "face") {
    if (p == "auto") { faceAuto = true; lastFaceChange = 0; }
    else { faceAuto = false; faceName = p; }
  } else if (sub == "weather") {
    weatherStr = p;
  } else if (sub == "stat") {
    int sep = p.indexOf('|');
    if (sep > 0) { statLabel = p.substring(0, sep); statValue = p.substring(sep + 1); }
  } else if (sub == "anim") {
    int i1 = p.indexOf('|');
    int i2 = p.indexOf('|', i1 + 1);
    if (i1 > 0 && i2 > i1) {
      animEffect = p.substring(0, i1);
      animSpeed = constrain(p.substring(i1 + 1, i2).toInt(), 10, 500);
      animText = p.substring(i2 + 1);
      animStart = millis();
      mode = ANIM;
      tempUntil = millis() + 60000;
      wake();
    }
  } else if (sub == "nav") {
    if (p == "end") {
      navActive = false;
      if (mode == NAV) mode = backMode();
    } else {
      int i1 = p.indexOf('|');
      int i2 = p.indexOf('|', i1 + 1);
      if (i1 > 0 && i2 > i1) {
        navDir = p.substring(0, i1);
        navDist = p.substring(i1 + 1, i2);
        navStreet = p.substring(i2 + 1);
        navActive = true;
        navUntil = millis() + 120000;
        if (mode != MSG) mode = NAV;
        wake();
      }
    }
  } else if (sub == "brightness") {
    brightness = constrain(p.toInt(), 0, 255);
    u8g2.setContrast(brightness);
  } else if (sub == "timer") {
    wake();
    long s = p.toInt();
    if (s > 0) { timerEnd = millis() + s * 1000UL; timerRunning = true; mode = TIMER; }
    else { timerRunning = false; mode = backMode(); }
  } else if (sub == "clear") {
    inboxCount = 0;
    mode = backMode();
  }
}

void processPending() {
  std::vector<String> local;
  xSemaphoreTake(mu, portMAX_DELAY);
  local.swap(pending);
  xSemaphoreGive(mu);
  for (auto& l : local) {
    int t = l.indexOf('\t');
    if (t > 0) handle(l.substring(0, t), l.substring(t + 1));
  }
}

// ---------- setup / loop ----------

void setup() {
  pinMode(PIN_TOUCH, INPUT);
  Wire.begin(PIN_SDA, PIN_SCL);
  u8g2.begin();
  u8g2.setBusClock(400000);
  u8g2.setContrast(brightness);
  mu = xSemaphoreCreateMutex();
  randomSeed(micros());
  memset(bitmap, 0, sizeof(bitmap));

  u8g2.clearBuffer();
  u8g2.setFont(u8g2_font_6x12_tf);
  u8g2.drawStr(25, 36, "DeskBuddy booting");
  u8g2.sendBuffer();

  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  configTime(19800, 0, "pool.ntp.org", "time.google.com");  // IST = UTC+5:30

  xTaskCreate(netTask, "net", 16384, NULL, 1, NULL);
  lastActivity = millis();
}

void loop() {
  if (WiFi.status() != WL_CONNECTED && millis() % 10000 < 50) WiFi.reconnect();
  processPending();
  handleTouch();

  if (navActive && millis() > navUntil) {
    navActive = false;
    if (mode == NAV) mode = backMode();
  }
  if (isTemp() && millis() > tempUntil) mode = backMode();
  if (timerRunning && millis() > timerEnd) {
    timerRunning = false;
    ev("timer_done");
    currentMsg = "Timer done!";
    mode = MSG;
    tempUntil = millis() + 8000;
    wake();
    flashScreen();
  }

  // dim after 60s without activity to save battery (not while navigating)
  if (!dimmed && !navActive && millis() - lastActivity > 60000) { dimmed = true; u8g2.setContrast(5); }

  static unsigned long lastDraw = 0;
  unsigned long every = (mode == FACE || mode == ANIM) ? 50 : 250;
  if (millis() - lastDraw > every) { lastDraw = millis(); render(); }
}
