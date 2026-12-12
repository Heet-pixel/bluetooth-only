#include <Wire.h>
#include <WiFi.h>
#include <WebServer.h>
#include "LocalPage.h"
#include <Update.h>
#include <esp_ota_ops.h>
#define BUDDY_VERSION "1.2.2"
#include <BLEDevice.h>
#include <BLEServer.h>
#include <BLEUtils.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <Preferences.h>
#include <ArduinoJson.h>
#include <atomic>
#include <esp_random.h>
#include <time.h>
#include <sys/time.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>

// ======================= CONFIG =======================
#define SCREEN_WIDTH 128
#define SCREEN_HEIGHT 64
#define OLED_ADDR 0x3C
#define SDA_PIN 8
#define SCL_PIN 9
#define TOUCH_PIN 4

#define LONG_MS 600
#define VLONG_MS 2000
#define MENU_TIMEOUT 30000
#define FRAME_MS 33
#define TAP_GAP_MS 650     // pause after last tap before counting taps
#define SCREEN_MS  10000   // time / weather / countdown stay this long
// ======================================================

#define WH SSD1306_WHITE
#define BK SSD1306_BLACK
#define MAX_MSGS 20
#define MSG_LEN 62
#define MAX_TAPS 10

Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, -1);
Preferences prefs;
char CODE[7];
uint8_t messageEffect=0;
uint8_t nameEffect=0, nameSize=3, messageSize=2; uint32_t nameAt=0, messageAt=0;
// 0=no action, 1=photo, 2=eyes, 3=name, 4=message, 5=menu, 6=clock, 7=settings
uint8_t touchMap[10]={1,2,3,4,5,6,7,0,0,0};

// ---------- settings (same fields as the web app) ----------
enum { A_HAPPY, A_SAD, A_ANGRY, A_GIGGLE, A_HEART, A_WINK, A_DIZZY, A_SLEEPY, A_CAT, A_ROBOT,
       A_MSG, A_PIC, A_TIME, A_WX, A_CD, A_COUNT };
const char* ANAMES[A_COUNT] = { "happy", "sad", "angry", "giggle", "heart", "wink", "dizzy", "sleepy",
                                "cat", "robot", "msg", "pic", "time", "wx", "cd" };

struct Cfg {
  uint8_t eye = 0, anim = 0, speed = 5;
  bool showName = false; char name[16] = ""; uint8_t nameMode = 0;   // 0 startup, 1 often, 2 always
  bool time = true, h24 = false, date = true, weather = true;
  char unit = 'C'; bool humidity = true, wind = true;
  bool countdown = false; char cdLabel[18] = "";
  bool message = false; char msg[44] = "";
  bool night = false, cute = true, angry = true, sad = true;
  uint16_t every = 60;
  uint8_t nMsgs = 0; char msgs[MAX_MSGS][MSG_LEN];
  uint8_t nTaps = 2; uint8_t taps[MAX_TAPS] = { A_HAPPY, A_SAD };
  bool hasImg = false;
  uint8_t home = 1;
};
Cfg cfg;
bool cfgLoaded = false;

struct Wx { bool valid = false; int t = 0, h = 0, w = 0, icon = 3; char desc[24] = ""; } wx;
bool cdValid = false; int cdDays = 0;
long tzOff = 19800;
uint8_t imgBuf[1024]; bool imgLoaded = false;

// ---------- overlay: a temporary eye style / screen, like the preview in the web app ----------
enum { SC_NONE, SC_TIME, SC_WX, SC_CD, SC_NAME, SC_TEXT, SC_PIC, SC_CODE };
struct Overlay { bool on = false; uint32_t until = 0; int8_t eye = -1, anim = -1; uint8_t screen = SC_NONE; char text[64] = ""; };
Overlay ov;

uint8_t snapOld[1024], snapNew[1024];
float T = 0;
int tapIdx = 0, msgIdx = 0;
uint32_t lastMsg = 0, lastName = 0, lastReconn = 0;
bool startupName = false;

// ======================= HELPERS =======================
void setStr(char* d, size_t n, const char* s) { strlcpy(d, s ? s : "", n); }

void centerText(const char* s, int y, int size) {
  int16_t x1, y1; uint16_t w, h;
  display.setTextSize(size);
  display.getTextBounds(s, 0, y, &x1, &y1, &w, &h);
  display.setCursor((SCREEN_WIDTH - (int)w) / 2, y);
  display.print(s);
}

void showMsg2(const char* a, const char* b) {
  display.clearDisplay();
  display.setTextColor(WH);
  centerText(a, 22, 1);
  if (b) centerText(b, 36, 1);
  display.display();
}

void makeCode() {
  const char* A = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
  uint64_t h = ESP.getEfuseMac() * 0x9E3779B97F4A7C15ULL;
  h ^= h >> 29; h *= 0xBF58476D1CE4E5B9ULL; h ^= h >> 32;
  for (int i = 0; i < 6; i++) { CODE[i] = A[h & 31]; h >>= 5; }
  CODE[6] = 0;
}

bool localTm(struct tm* t) {
  time_t n = time(nullptr);
  if (n < 1700000000) return false;
  n += tzOff;
  gmtime_r(&n, t);
  return true;
}

bool isNight() {
  struct tm t;
  if (!cfg.night || !localTm(&t)) return false;
  return t.tm_hour >= 22 || t.tm_hour < 6;
}

// ======================= EYES (port of the web preview) =======================
void rr(int x, int y, int w, int h, int r) {
  if (h < 1) h = 1;
  if (r > h / 2) r = h / 2;
  if (r > w / 2) r = w / 2;
  display.fillRoundRect(x, y, w, h, r, WH);
}
void dot(int x, int y, int r, uint16_t c) { display.fillCircle(x, y, r, c); }
void fillEll(int cx, int cy, int rx, int ry, uint16_t c) {
  if (ry < 1) ry = 1;
  for (int dy = -ry; dy <= ry; dy++) {
    int w = (int)(rx * sqrtf(1.0f - (float)(dy * dy) / (float)(ry * ry)));
    display.drawFastHLine(cx - w, cy + dy, 2 * w + 1, c);
  }
}

void eyeDraw(int st, int cx, int cy, float hf, float pxf, float pyf, int sd) {
  int h = (int)hf; if (h < 2) h = 2;
  int px = (int)lroundf(pxf), py = (int)lroundf(pyf);
  switch (st) {
    case 0:
      rr(cx - 18, cy - h / 2, 36, h, 10);
      if (h > 24) { dot(cx + px, cy + py, 7, BK); dot(cx + px + 2, cy + py - 2, 2, WH); }
      break;
    case 1: {
      int q = (int)(h * 0.9f);
      rr(cx - 18, cy - q / 2, 36, q, 18);
      if (q > 22) { dot(cx + px, cy + py, 10, BK); dot(cx + px - 3, cy + py - 3, 3, WH); }
      break; }
    case 2:
      if (h > 16) {
        float ax = cx + pxf / 2, ay = cy + 8 + pyf / 2;
        for (float a = PI * 1.08f; a <= PI * 1.92f; a += 0.06f)
          dot((int)(ax + cosf(a) * 13), (int)(ay + sinf(a) * 13), 3, WH);
      } else rr(cx - 14, cy - 1, 28, 5, 2);
      break;
    case 3: {
      int q = (int)(h * 0.85f), t = cy + 4 - q / 2;
      rr(cx - 18, t, 36, q, 12);
      if (q > 18) dot(cx + px / 2, cy + 4 + (int)(q * 0.1f), 6, BK);
      display.fillRect(cx - 19, t - 1, 38, (int)(q * 0.45f) + 1, BK);
      break; }
    case 4: {
      int q = (int)(h * 1.05f);
      rr(cx - 15, cy - q / 2, 30, q, 14);
      if (q > 24) {
        int a = cx + (int)(px * 0.6f), b = cy + (int)(py * 0.6f);
        dot(a, b + 2, 11, BK); dot(a - 4, b - 3, 4, WH); dot(a + 4, b + 6, 2, WH);
      }
      break; }
    case 5: {
      int q = (int)(h * 0.85f), t = cy - q / 2;
      rr(cx - 18, t, 36, q, 6);
      if (q > 20) dot(cx - sd * 3 + px, cy + py + 4, 5, BK);
      display.fillTriangle(cx - 19, t - 1, cx + 19, t - 1, sd < 0 ? cx + 19 : cx - 19, t + q / 2, BK);
      break; }
    case 6: {
      int q = (int)(h * 0.85f), t = cy - q / 2;
      rr(cx - 18, t, 36, q, 8);
      if (q > 20) dot(cx + px, cy + py + 5, 7, BK);
      display.fillTriangle(cx - 19, t - 1, cx + 19, t - 1, sd < 0 ? cx - 19 : cx + 19, t + q / 2, BK);
      if (h > 24) dot(cx + sd * 10, cy + q / 2 + 4 + (int)fmodf(T * 18, 10), 2, WH);
      break; }
    case 7: {
      float s = (h / 40.0f) * (1 + 0.08f * sinf(T * 8));
      int r = (int)(10 * s);
      if (r < 1) break;
      int hy = cy + 2;
      dot(cx - (int)(9.5f * s), hy - (int)(8 * s), r, WH);
      dot(cx + (int)(9.5f * s), hy - (int)(8 * s), r, WH);
      display.fillTriangle(cx - (int)(19 * s), hy - (int)(5 * s), cx + (int)(19 * s), hy - (int)(5 * s), cx, hy + (int)(13 * s), WH);
      break; }
    case 8:
      rr(cx - 18, cy - h / 2, 36, h, 16);
      if (h > 20) fillEll(cx + px, cy + py, 3, (int)(h * 0.36f), BK);
      break;
    case 10: {
      int q=h/2; display.fillTriangle(cx,cy-q,cx-18,cy,cx+18,cy,WH); display.fillTriangle(cx,cy+q,cx-18,cy,cx+18,cy,WH); break; }
    case 11: {
      int q=h/2; display.fillTriangle(cx,cy-q,cx-6,cy+q,cx+6,cy+q,WH); display.fillTriangle(cx-17,cy-5,cx+17,cy-5,cx,cy+q,WH); break; }
    case 12:
      if(h>10){display.drawCircle(cx,cy, min(16,h/2),WH);display.drawCircle(cx,cy,min(15,h/2-1),WH);dot(cx,cy,3,WH);}else rr(cx-14,cy,28,3,1);break;
    case 13:
      if(h>10){display.drawLine(cx-13,cy-10,cx+13,cy+10,WH);display.drawLine(cx-13,cy+10,cx+13,cy-10,WH);display.drawLine(cx-13,cy-9,cx+13,cy+11,WH);display.drawLine(cx-13,cy+9,cx+13,cy-11,WH);}else rr(cx-14,cy,28,3,1);break;
    default:
      display.fillRect(cx - 17, cy - h / 2, 34, h, WH);
      if (h > 20) {
        display.fillRect(cx + px - 5, cy + py - 5, 10, 10, BK);
        display.fillRect(cx - 17, cy - h / 2 + (int)fmodf(T * 30, (float)h), 34, 2, BK);
      }
  }
}

// o[0]=left height, o[1]=right height, o[2]=pupil x, o[3]=pupil y, o[4]=body y offset
void pose(int a, float t0, float* o) {
  float t = t0 * (0.5f + cfg.speed / 5.0f);
  float px = sinf(t * 0.9f) * 5, py = sinf(t * 0.6f) * 3, oy = 0;
  const float per = 3.2f;
  float ph = fmodf(t, per);
  float b = ph > per - 0.3f ? (ph - (per - 0.3f)) / 0.3f : -1;
  float bh = 4 + 36 * (b < 0 ? 1 : fabsf(1 - 2 * b));
  float hl = bh, hr = bh;
  if (a == 1) hr = fmodf(t, 4) > 3.3f ? 6 : bh;
  if (a == 2) { hl = hr = 40; px = cosf(t * 5) * 6; py = sinf(t * 5) * 4; }
  if (a == 3) oy = -fabsf(sinf(t * 3)) * 5;
  if (a == 4) { hl = hr = 40; px = sinf(t * 2.2f) * 7; py = 0; }
  if (a == 5) { hl = hr = 24 + 14 * sinf(t * 0.8f); px *= 0.4f; py = 3; }
  o[0] = hl; o[1] = hr; o[2] = px; o[3] = py; o[4] = oy;
}

void drawEyesScene() {
  int eyeIdx = cfg.eye, animIdx = cfg.anim;
  if (ov.on && ov.screen == SC_NONE) {
    if (ov.eye >= 0) eyeIdx = ov.eye;
    if (ov.anim >= 0) animIdx = ov.anim;
  } else if (isNight()) { eyeIdx = 3; animIdx = 5; }
  bool nameUnder = cfg.showName && cfg.nameMode == 2 && cfg.name[0];
  float p[5];
  pose(animIdx, T, p);
  int cy = 32 + (int)lroundf(p[4]) - (nameUnder ? 6 : 0);
  eyeDraw(eyeIdx, 38, cy, p[0], p[2], p[3], -1);
  eyeDraw(eyeIdx, 90, cy, p[1], p[2], p[3], 1);
  if (nameUnder) { display.setTextColor(WH); centerText(cfg.name, 55, 1); }
}

// ======================= SCREENS =======================
void drawCloud(int x, int y) {
  display.fillCircle(x + 10, y + 18, 6, WH);
  display.fillCircle(x + 18, y + 14, 8, WH);
  display.fillCircle(x + 25, y + 19, 5, WH);
  display.fillRoundRect(x + 4, y + 18, 26, 8, 4, WH);
}

// 0 sun, 1 moon, 2 partly cloudy, 3 cloud, 4 rain, 5 snow, 6 thunder, 7 mist
void drawIcon(int icon, int x, int y) {
  switch (icon) {
    case 0:
      display.fillCircle(x + 16, y + 16, 7, WH);
      for (int i = 0; i < 8; i++) {
        float a = i * PI / 4;
        display.drawLine(x + 16 + cos(a) * 10, y + 16 + sin(a) * 10, x + 16 + cos(a) * 14, y + 16 + sin(a) * 14, WH);
      }
      break;
    case 1:
      display.fillCircle(x + 16, y + 16, 11, WH);
      display.fillCircle(x + 22, y + 12, 9, BK);
      break;
    case 2:
      display.fillCircle(x + 22, y + 8, 5, WH);
      for (int i = 0; i < 8; i++) {
        float a = i * PI / 4;
        display.drawLine(x + 22 + cos(a) * 7, y + 8 + sin(a) * 7, x + 22 + cos(a) * 10, y + 8 + sin(a) * 10, WH);
      }
      display.fillRect(x + 2, y + 10, 30, 20, BK);
      drawCloud(x, y + 2);
      break;
    case 3: drawCloud(x, y + 4); break;
    case 4:
      drawCloud(x, y);
      for (int i = 0; i < 3; i++) display.drawLine(x + 9 + i * 7, y + 29, x + 7 + i * 7, y + 34, WH);
      break;
    case 5:
      drawCloud(x, y);
      for (int i = 0; i < 3; i++) display.fillCircle(x + 9 + i * 7, y + 31, 1, WH);
      break;
    case 6:
      drawCloud(x, y);
      display.drawLine(x + 17, y + 27, x + 12, y + 32, WH);
      display.drawLine(x + 12, y + 32, x + 19, y + 32, WH);
      display.drawLine(x + 19, y + 32, x + 14, y + 37, WH);
      break;
    default:
      for (int i = 0; i < 3; i++) display.drawFastHLine(x + 4, y + 10 + i * 7, 26, WH);
  }
}

void drawTimeScr() {
  struct tm t;
  if (!localTm(&t)) {
    centerText("Sync time from phone", 28, 1);
    return;
  }
  char buf[28];
  int hour = t.tm_hour;
  if (!cfg.h24) { hour %= 12; if (hour == 0) hour = 12; }
  snprintf(buf, sizeof buf, cfg.h24 ? "%02d%c%02d" : "%d%c%02d", hour, (t.tm_sec % 2 == 0) ? ':' : ' ', t.tm_min);
  centerText(buf, 6, 3);
  if (cfg.date) { strftime(buf, sizeof buf, "%a, %d %b %Y", &t); centerText(buf, 40, 1); }
  if (cfg.h24) snprintf(buf, sizeof buf, "%02d sec", t.tm_sec);
  else { char ap[4]; strftime(ap, sizeof ap, "%p", &t); snprintf(buf, sizeof buf, "%02d sec  %s", t.tm_sec, ap); }
  centerText(buf, 54, 1);
}

void drawWeatherScr() {
  if (!wx.valid) {
    centerText("Weather unavailable", 28, 1);
    return;
  }
  drawIcon(wx.icon, 6, 2);
  char b[12];
  snprintf(b, sizeof b, "%d", wx.t);
  display.setTextSize(3);
  display.setCursor(50, 8);
  display.print(b);
  int cx = display.getCursorX();
  display.drawCircle(cx + 4, 10, 2, WH);
  display.setTextSize(2);
  display.setCursor(cx + 9, 14);
  display.print(cfg.unit);
  centerText(wx.desc, 40, 1);
  char line[34] = "";
  if (cfg.humidity && cfg.wind) snprintf(line, sizeof line, "Hum %d%%  Wind %dkm/h", wx.h, wx.w);
  else if (cfg.humidity) snprintf(line, sizeof line, "Humidity %d%%", wx.h);
  else if (cfg.wind) snprintf(line, sizeof line, "Wind %d km/h", wx.w);
  if (line[0]) centerText(line, 53, 1);
}

void drawCdScr() {
  if (!cdValid) {
    centerText("Countdown unavailable", 28, 1);
    return;
  }
  centerText(cfg.cdLabel[0] ? cfg.cdLabel : "Countdown", 4, 1);
  char b[12];
  if (cdDays == 0) snprintf(b, sizeof b, "Today!");
  else snprintf(b, sizeof b, "%d", cdDays < 0 ? -cdDays : cdDays);
  centerText(b, 20, cdDays == 0 ? 2 : 3);
  if (cdDays != 0) centerText(cdDays > 0 ? (cdDays == 1 ? "day to go" : "days to go") : "days ago", 52, 1);
}

void drawNameScr() {
  const char* n=cfg.name[0]?cfg.name:"Buddy";
  int sz=nameSize;
  if(nameEffect==0 || nameEffect==3) while(sz>1 && strlen(n)*6*sz>128) --sz;
  int w=strlen(n)*6*sz, x=(128-w)/2;
  uint32_t t=millis()-nameAt;
  if(nameEffect==1) x=128-(int)((t/35)%(128+w));
  if(nameEffect==2) x=-w+(int)((t/35)%(128+w));
  if(nameEffect==3 && (t/500)%2) return;
  display.setTextSize(sz); display.setCursor(x,(64-8*sz)/2); display.print(n);
}

void drawTextScr(const char* s) {
  if(messageEffect && s[0]) {int sz=messageSize; int w=strlen(s)*6*sz; uint32_t t=millis()-messageAt; int x=(128-w)/2; if(messageEffect==1)x=128-(int)((t/35)%(128+w)); if(messageEffect==2)x=-w+(int)((t/35)%(128+w)); if(messageEffect==3){while(sz>1 && strlen(s)*6*sz>128)--sz; x=(128-strlen(s)*6*sz)/2; if((t/500)%2)return;} display.setTextSize(sz);display.setCursor(x,(64-8*sz)/2);display.print(s);return;}

  int sz=messageSize, maxc=128/(6*sz), lh=8*sz, maxl=64/lh;
  int len=strlen(s), total=(len+maxc-1)/maxc;
  if(!total)return;
  int pages=(total+maxl-1)/maxl;
  int first=((millis()-messageAt)/2500 % pages)*maxl;
  int count=min(maxl,total-first);
  for(int i=0;i<count;i++){
    char line[23]; int offset=(first+i)*maxc;
    int n=min(maxc,len-offset); memcpy(line,s+offset,n);line[n]=0;
    centerText(line,(64-count*lh)/2+i*lh,sz);
  }
}

extern const uint8_t photoBitmap[] PROGMEM;
void drawPicScr() {
  if (imgLoaded) display.drawBitmap(0, 0, imgBuf, 128, 64, WH, BK);
  else display.drawBitmap(0, 0, photoBitmap, 128, 64, WH, BK);
}

void drawCodeScr() {
  centerText("Pairing code", 4, 1);
  centerText(CODE, 18, 3);
  centerText("Bluetooth setup", 48, 1);
  centerText("Type it in the app", 56, 1);
}

void renderFrame() {
  T = (millis() % 3600000UL) / 1000.0f;
  display.clearDisplay();
  display.setTextColor(WH);
  if (!ov.on) {
    if (cfg.home == 1) { if (imgLoaded) display.drawBitmap(0,0,imgBuf,128,64,WH); else display.drawBitmap(0,0,photoBitmap,128,64,WH); }
    else if (cfg.home == 3) drawNameScr();
    else if (cfg.home == 4) drawTimeScr();
    else if (cfg.home == 2) drawTextScr(cfg.msg[0] ? cfg.msg : "Hello!");
    else drawEyesScene();
    return;
  }
  if (ov.screen == SC_NONE) { drawEyesScene(); return; }
  switch (ov.screen) {
    case SC_TIME: drawTimeScr(); break;
    case SC_WX:   drawWeatherScr(); break;
    case SC_CD:   drawCdScr(); break;
    case SC_NAME: drawNameScr(); break;
    case SC_TEXT: drawTextScr(ov.text); break;
    case SC_PIC:  drawPicScr(); break;
    default:      drawCodeScr();
  }
}

// ======================= TRANSITIONS =======================
void pushTransition(const uint8_t* from, const uint8_t* to) {
  uint8_t* buf = display.getBuffer();
  const int steps = 10;
  for (int i = 1; i <= steps; i++) {
    float t = (float)i / steps;
    t = 1.0f - (1.0f - t) * (1.0f - t);
    int s = (int)(SCREEN_WIDTH * t);
    for (int p = 0; p < SCREEN_HEIGHT / 8; p++) {
      uint8_t* row = buf + p * SCREEN_WIDTH;
      memcpy(row, from + p * SCREEN_WIDTH + s, SCREEN_WIDTH - s);
      memcpy(row + (SCREEN_WIDTH - s), to + p * SCREEN_WIDTH, s);
    }
    display.display();
    delay(18);
  }
}

void startOverlay(int eye, int anim, int screen, const char* text, uint32_t ms) {
  bool wasEyes = !ov.on || ov.screen == SC_NONE;
  renderFrame();
  memcpy(snapOld, display.getBuffer(), 1024);
  ov.on = true; ov.eye = eye; ov.anim = anim; ov.screen = screen;
  ov.until = millis() + ms;
  setStr(ov.text, sizeof ov.text, text);
  if (!(wasEyes && screen == SC_NONE)) {
    renderFrame();
    memcpy(snapNew, display.getBuffer(), 1024);
    pushTransition(snapOld, snapNew);
  }
}

void endOverlay() {
  bool wasEyes = ov.screen == SC_NONE;
  renderFrame();
  memcpy(snapOld, display.getBuffer(), 1024);
  ov.on = false;
  if (!wasEyes) {
    renderFrame();
    memcpy(snapNew, display.getBuffer(), 1024);
    pushTransition(snapOld, snapNew);
  }
}

// ======================= ACTIONS & TOUCH =======================
int nTotalMsgs() { return cfg.nMsgs + ((cfg.message && cfg.msg[0]) ? 1 : 0); }

const char* nextMsg() {
  int n = nTotalMsgs();
  if (!n) return "Hello!";
  int base = (cfg.message && cfg.msg[0]) ? 1 : 0;
  int i = msgIdx++ % n;
  return (base && i == 0) ? cfg.msg : cfg.msgs[i - base];
}

bool actionOk(int a) {
  if (a == A_TIME) return cfg.time;
  if (a == A_WX)   return cfg.weather;
  if (a == A_CD)   return cfg.countdown;
  if (a == A_MSG)  return nTotalMsgs() > 0 || true;
  return true;
}

void runAction(int a) {
  const uint32_t EYE_MS = 4000;
  switch (a) {
    case A_HAPPY:  startOverlay(2, -1, SC_NONE, "", EYE_MS); break;
    case A_SAD:    startOverlay(6, -1, SC_NONE, "", EYE_MS); break;
    case A_ANGRY:  startOverlay(5, -1, SC_NONE, "", EYE_MS); break;
    case A_GIGGLE: startOverlay(4, -1, SC_NONE, "", EYE_MS); break;
    case A_HEART:  startOverlay(7, -1, SC_NONE, "", EYE_MS); break;
    case A_SLEEPY: startOverlay(3, -1, SC_NONE, "", EYE_MS); break;
    case A_CAT:    startOverlay(8, -1, SC_NONE, "", EYE_MS); break;
    case A_ROBOT:  startOverlay(9, -1, SC_NONE, "", EYE_MS); break;
    case A_WINK:   startOverlay(-1, 1, SC_NONE, "", 4500); break;
    case A_DIZZY:  startOverlay(-1, 2, SC_NONE, "", EYE_MS); break;
    case A_MSG:    lastMsg = millis(); startOverlay(-1, -1, SC_TEXT, nextMsg(), 5000); break;
    case A_PIC:    startOverlay(-1, -1, SC_PIC, "", 6000); break;
    case A_TIME:   startOverlay(-1, -1, SC_TIME, "", SCREEN_MS); break;
    case A_WX:     startOverlay(-1, -1, SC_WX, "", SCREEN_MS); break;
    case A_CD:     startOverlay(-1, -1, SC_CD, "", SCREEN_MS); break;
  }
}

void nextAction() {
  if (cfg.nTaps == 0) { if (cfg.cute) runAction(A_GIGGLE); return; }
  for (int i = 0; i < cfg.nTaps; i++) {
    int a = cfg.taps[tapIdx % cfg.nTaps];
    tapIdx = (tapIdx + 1) % cfg.nTaps;
    if (actionOk(a)) { runAction(a); return; }
  }
}

/* GAME ENGINE */
enum { S_HOME, S_MENU, S_DINO, S_FLAPPY, S_SHOOTER, S_CAR, S_BALL, S_PONG, S_STOPWATCH, S_TIMER, S_SETTINGS, S_TTT };
int state = S_HOME;

// ---------------------------------------------------------------
// Touch handling  (tap / long / very long)
// ---------------------------------------------------------------
bool tDown = false, swallow = false, longFlag = false, vlongFlag = false;
uint32_t tStart = 0;
bool evPress = false, evTap = false, evLong = false, evVLong = false;

void clearEvents() { evPress = evTap = evLong = evVLong = false; }

void updateTouch() {
  bool rPress = false, rRelease = false, rTap = false, rLong = false, rVLong = false;
  bool nowDown = (digitalRead(TOUCH_PIN) == HIGH);
  uint32_t t = millis();
  static bool raw = false; static uint32_t edge = 0;
  if (nowDown != raw) { raw = nowDown; edge = t; }
  if (t - edge < 25) nowDown = tDown;

  if (nowDown && !tDown) {
    tDown = true; tStart = t; longFlag = false; vlongFlag = false; rPress = true;
  } else if (!nowDown && tDown) {
    tDown = false; rRelease = true;
    if (!longFlag) rTap = true;
  }
  if (tDown) {
    uint32_t h = t - tStart;
    if (!longFlag && h >= LONG_MS)   { longFlag = true;  rLong = true; }
    if (!vlongFlag && h >= VLONG_MS) { vlongFlag = true; rVLong = true; }
  }

  // after a screen change, ignore the finger until it is released
  if (swallow) {
    if (rRelease) swallow = false;
    return;
  }
  evPress |= rPress; evTap |= rTap; evLong |= rLong; evVLong |= rVLong;
}

// ---------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------
float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

void printCentered(const char* s, int y, int size) {
  display.setTextSize(size);
  int w = strlen(s) * 6 * size;
  display.setCursor((SCREEN_WIDTH - w) / 2, y);
  display.print(s);
}

// shared game variables
int score = 0;
bool over = false;
uint32_t overAt = 0, readyUntil = 0;
int best[6] = {0, 0, 0, 0, 0, 0};

void endGame() {
  if (over) return;
  over = true; overAt = millis();
  int g = state - S_DINO;
  if (g >= 0 && g < 6 && score > best[g]) best[g] = score;
}

void hudScore() {
  char b[16];
  snprintf(b, sizeof b, "Score %d", score);
  int w = strlen(b) * 6;
  display.fillRect(128 - w - 3, 0, w + 3, 9, BLACK);
  display.setTextSize(1);
  display.setTextColor(WHITE);
  display.setCursor(128 - w, 0);
  display.print(b);
}

const char* gameNames[] = {"DINO RUN", "FLAPPY BIRD", "SPACE SHOOTER", "CAR RACING", "JUMPING BALL", "PING PONG"};
const char* gameHints[] = {"Tap = Jump", "Tap = Flap", "Tap = Fire", "Hold=Right Free=Left", "Tap = Turn around", "Hold=Up Release=Down"};

void drawReady(int g) {
  printCentered(gameNames[g], 8, 1);
  printCentered("GET READY", 24, 2);
  printCentered(gameHints[g], 50, 1);
}

void drawGameOver(int g) {
  char b[24];
  printCentered("GAME OVER", 4, 2);
  snprintf(b, sizeof b, "Score: %d", score);
  printCentered(b, 28, 2);
  snprintf(b, sizeof b, "Best: %d", best[g]);
  printCentered(b, 52, 1);
}

// ---------------------------------------------------------------
// PHOTO
// ---------------------------------------------------------------

void changeState(int s);
int sel = 0, menuTop = 0;

extern const uint8_t photoBitmap[] PROGMEM = {
  0xFB, 0xFF, 0xE0, 0x00, 0x07, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
  0xFB, 0xFF, 0xE0, 0x00, 0x01, 0xFD, 0xDD, 0xDD, 0xEE, 0xDD, 0xDD, 0xFB, 0xBD, 0xB6, 0xDB, 0x55,
  0xDF, 0xFF, 0xC1, 0x00, 0x00, 0xDF, 0xF7, 0xF7, 0xBF, 0xF7, 0xF7, 0xAF, 0xF7, 0xFF, 0xFD, 0xFF,
  0xFF, 0xEF, 0x80, 0x00, 0x00, 0x76, 0xDF, 0x7F, 0xF6, 0xDE, 0xDF, 0xFE, 0xDE, 0xDB, 0x57, 0xBB,
  0xFF, 0xFF, 0x80, 0x08, 0x00, 0x3F, 0xFD, 0xDB, 0x7F, 0xFF, 0xFD, 0xBF, 0xFF, 0xFF, 0xFE, 0xEE,
  0xFF, 0x7F, 0x80, 0x2A, 0xA0, 0x7E, 0xF7, 0xFF, 0xDB, 0x6B, 0x6F, 0xF6, 0xEB, 0x6D, 0xBB, 0xFF,
  0xFB, 0xFF, 0x80, 0x2A, 0x94, 0xF7, 0xBF, 0x6D, 0xFF, 0xFF, 0xFD, 0xDF, 0xBF, 0xFF, 0xEF, 0x5B,
  0xFF, 0xFF, 0x80, 0xB6, 0xA4, 0xFF, 0xF7, 0xFF, 0xF5, 0x6D, 0xB7, 0x7B, 0xFF, 0xDA, 0xFD, 0xFD,
  0xBF, 0xFF, 0xC0, 0xDA, 0xA8, 0x7B, 0x7D, 0xBC, 0x1F, 0xFF, 0xFF, 0xFE, 0xFE, 0xFF, 0xB7, 0xD7,
  0xFF, 0xFF, 0x81, 0xED, 0x52, 0xEF, 0xDF, 0xF0, 0x07, 0xB6, 0xDD, 0xDB, 0xF0, 0x1E, 0xFE, 0xFE,
  0xFF, 0xBF, 0xC4, 0x3D, 0xD4, 0xFE, 0xF6, 0xE0, 0x01, 0xFF, 0xF7, 0xFF, 0xA0, 0x03, 0xDB, 0xB7,
  0xFF, 0xFF, 0xC9, 0x06, 0x80, 0x7B, 0xFF, 0xC0, 0x20, 0xED, 0xDF, 0x6D, 0xE0, 0x01, 0xFE, 0xFD,
  0xFF, 0xFF, 0xC6, 0xC0, 0x40, 0xEF, 0xBB, 0x87, 0xD0, 0xFF, 0x7D, 0xFF, 0xC0, 0x00, 0xD7, 0xD7,
  0x7F, 0xFF, 0xE4, 0x0A, 0x16, 0xFF, 0xEF, 0x15, 0x6C, 0x6D, 0xF7, 0xB7, 0x80, 0x00, 0xFD, 0xFD,
  0xFB, 0xFF, 0xD7, 0xAF, 0x00, 0x6D, 0xFF, 0x1F, 0xB4, 0x7F, 0xDE, 0xFD, 0x00, 0x00, 0x77, 0x5F,
  0xEF, 0xBF, 0xC5, 0xB2, 0x52, 0xFF, 0x7A, 0x2B, 0xEA, 0x5B, 0x7F, 0xDF, 0x00, 0x00, 0x7F, 0xF5,
  0xFE, 0xFE, 0xF7, 0xEF, 0x6C, 0xED, 0xEE, 0x36, 0xB5, 0x3F, 0xF5, 0xF7, 0x1C, 0x10, 0x2A, 0xDF,
  0xB7, 0xF6, 0xD3, 0x9E, 0x38, 0xFF, 0xFB, 0x1F, 0xBE, 0x36, 0xDF, 0x5E, 0x17, 0xD4, 0x3F, 0xF6,
  0x91, 0x5B, 0xE5, 0x73, 0x5C, 0xD6, 0xDE, 0x2F, 0xB8, 0xBF, 0xFB, 0xF6, 0x2E, 0xD4, 0x3B, 0x5F,
  0xF6, 0xFD, 0xFB, 0x70, 0x48, 0xFF, 0xFA, 0x71, 0xA1, 0x3B, 0x6E, 0xBA, 0x61, 0xAA, 0x7F, 0xF5,
  0xBD, 0x7B, 0xFA, 0x02, 0x09, 0xDB, 0x6F, 0x54, 0x64, 0x9F, 0xFB, 0xD6, 0x14, 0xB4, 0x6A, 0xBF,
  0xBB, 0xFD, 0xF9, 0x1D, 0x05, 0xFF, 0xFB, 0x6A, 0x88, 0x16, 0xAE, 0xB9, 0x4E, 0x40, 0x7F, 0xEA,
  0x7E, 0xAF, 0xFD, 0xEF, 0xAB, 0x6D, 0xAE, 0x01, 0x09, 0xAF, 0xFB, 0xD6, 0x73, 0x38, 0xED, 0x7F,
  0x9D, 0x5D, 0xD4, 0xB6, 0xB3, 0xFF, 0x7A, 0x5A, 0xAE, 0xBB, 0x6D, 0x6D, 0x4C, 0xB4, 0xFB, 0xD5,
  0xEF, 0x7F, 0x68, 0xD9, 0x47, 0x6B, 0xEF, 0x6F, 0x67, 0x6F, 0xDE, 0xB5, 0x75, 0x92, 0xDF, 0x7F,
  0xB7, 0xFD, 0xCE, 0x75, 0x27, 0xFE, 0xFD, 0xBE, 0xFA, 0xBF, 0x75, 0xD6, 0xBB, 0xAA, 0xED, 0xD5,
  0xDB, 0x57, 0x2A, 0x3F, 0xC1, 0xDF, 0xDC, 0x75, 0x57, 0x81, 0xFB, 0x6A, 0xAC, 0xA8, 0xFB, 0xFF,
  0xAF, 0xF8, 0x4D, 0x9D, 0x04, 0x7F, 0x80, 0x3F, 0xFA, 0xC0, 0x36, 0xB6, 0xD5, 0x3B, 0xAE, 0xAB,
  0xF9, 0xE9, 0x4A, 0x81, 0x12, 0x38, 0x00, 0x2A, 0xD3, 0x80, 0x1F, 0xDA, 0x67, 0x4B, 0xFB, 0xFD,
  0x7F, 0x4B, 0xAD, 0x60, 0x24, 0x90, 0x00, 0x1D, 0x55, 0x02, 0x06, 0x57, 0x5F, 0x11, 0xAF, 0x57,
  0x3B, 0xD8, 0xB4, 0xA8, 0x04, 0x44, 0x10, 0x1F, 0xAF, 0x08, 0x03, 0xF8, 0x72, 0xAC, 0xFB, 0xFB,
  0x0A, 0x2B, 0x9C, 0xAA, 0xAB, 0xDA, 0x01, 0x07, 0xF4, 0x00, 0x20, 0x01, 0x1D, 0x45, 0x3D, 0x5D,
  0x2B, 0x64, 0x24, 0x52, 0x44, 0x53, 0x80, 0x02, 0xFD, 0x20, 0x80, 0x05, 0x9F, 0x64, 0xB7, 0xEF,
  0x16, 0xC9, 0xB6, 0x08, 0x8A, 0x4A, 0x40, 0x83, 0x6A, 0x00, 0x00, 0x7A, 0x8A, 0x30, 0xBA, 0xB5,
  0x17, 0x2E, 0x94, 0x42, 0x11, 0x90, 0xA2, 0x11, 0x16, 0x04, 0x00, 0xC9, 0x61, 0x76, 0x5F, 0xFF,
  0x0A, 0x64, 0x0E, 0x91, 0x34, 0x5B, 0x40, 0x01, 0x54, 0x40, 0x83, 0xED, 0xAA, 0x36, 0x2A, 0xAA,
  0x09, 0xA5, 0xE9, 0x4A, 0x75, 0x8A, 0xB0, 0x00, 0xD4, 0x02, 0x07, 0xE4, 0xA4, 0x7E, 0x5F, 0xFF,
  0x0D, 0x1D, 0x08, 0x2D, 0xC1, 0x72, 0x51, 0x04, 0xEC, 0x10, 0x0F, 0xF6, 0x51, 0x3C, 0x7A, 0xAB,
  0x0A, 0xC4, 0x6B, 0x2A, 0xCC, 0x1A, 0x40, 0x20, 0x38, 0x40, 0x3F, 0xF7, 0x05, 0x7E, 0xBF, 0xFD,
  0x0B, 0x49, 0xC9, 0xC7, 0xAB, 0xC3, 0xD0, 0x80, 0x38, 0x04, 0x3F, 0xF9, 0xEA, 0xFD, 0xF5, 0x57,
  0x0D, 0x1D, 0x09, 0x23, 0x00, 0xB8, 0x52, 0x05, 0x11, 0x10, 0x7E, 0xFE, 0xB8, 0xFF, 0xFF, 0xFD,
  0x2A, 0x60, 0x2F, 0x64, 0x5C, 0x97, 0x20, 0x10, 0x00, 0x41, 0x7F, 0xFF, 0x4B, 0xFE, 0xDD, 0x57,
  0x91, 0x25, 0x49, 0x34, 0xCB, 0x93, 0x98, 0x40, 0x84, 0x04, 0x77, 0xFF, 0xD7, 0xFB, 0xEE, 0xFD,
  0x5B, 0x6D, 0x09, 0x20, 0x42, 0x34, 0x60, 0x0A, 0x21, 0x40, 0x7F, 0xFF, 0xFF, 0xFF, 0x7E, 0x6F,
  0x0C, 0x21, 0x2B, 0x66, 0xBC, 0x96, 0x09, 0x00, 0x12, 0x12, 0x7F, 0xFF, 0xFF, 0xFF, 0xAE, 0x7B,
  0x33, 0x45, 0x01, 0x04, 0x82, 0x61, 0x30, 0x29, 0x40, 0x40, 0x6F, 0x7F, 0xFF, 0xF6, 0xFA, 0x3D,
  0x08, 0x24, 0x9D, 0x64, 0xB9, 0x0B, 0xA0, 0x80, 0x09, 0x08, 0x7D, 0xFF, 0xFF, 0xDE, 0x6E, 0x37,
  0x86, 0x26, 0x29, 0x0D, 0x16, 0x60, 0x10, 0x0A, 0x90, 0x22, 0xFF, 0xFF, 0xFE, 0xBD, 0x6E, 0x9D,
  0x5B, 0xA0, 0x08, 0x48, 0x92, 0x55, 0xA2, 0x40, 0x01, 0x00, 0x7F, 0xFF, 0xF4, 0xAD, 0x3E, 0x3F,
  0x4A, 0x44, 0x59, 0x4D, 0xB4, 0x45, 0x20, 0x12, 0x48, 0x48, 0x7B, 0xFF, 0xC5, 0xBA, 0xA8, 0x95,
  0x4E, 0x89, 0x01, 0x08, 0x08, 0xA0, 0x51, 0x40, 0x24, 0x82, 0xFD, 0xFC, 0xAF, 0x69, 0x59, 0x1B,
  0x3A, 0x60, 0x5B, 0x09, 0xAC, 0x06, 0x20, 0x15, 0x00, 0x20, 0x5E, 0xED, 0x54, 0x7A, 0xEC, 0xDD,
  0x82, 0x48, 0x00, 0x28, 0xAB, 0x11, 0x62, 0x80, 0x52, 0x08, 0xFD, 0xFD, 0xF4, 0x55, 0x34, 0x16,
  0x59, 0x44, 0x92, 0x49, 0x20, 0x89, 0x40, 0x25, 0x08, 0xA0, 0xDD, 0xBD, 0xE3, 0x75, 0xDC, 0xDB,
  0x1E, 0x54, 0xC8, 0x09, 0x38, 0x29, 0x52, 0x00, 0x20, 0x01, 0x6E, 0xFB, 0x0A, 0xEE, 0xAE, 0x16,
  0xA3, 0x48, 0x11, 0x49, 0x41, 0x03, 0x40, 0x90, 0x00, 0x09, 0xFB, 0xFA, 0x0F, 0x40, 0xAA, 0x6D,
  0x10, 0x68, 0x48, 0x29, 0x28, 0x28, 0x10, 0x02, 0x81, 0x21, 0xBD, 0xD9, 0xFB, 0xD2, 0x92, 0xAF,
  0x5F, 0x00, 0x42, 0xC1, 0x20, 0x0A, 0xC1, 0x10, 0x10, 0x01, 0xFE, 0xFA, 0xF4, 0xC9, 0x95, 0xA1,
  0x52, 0x6A, 0x10, 0x59, 0x29, 0x2A, 0x40, 0x40, 0x00, 0x81, 0xFF, 0x6A, 0xDB, 0xD0, 0x5A, 0xAA,
  0x4A, 0x40, 0x42, 0x19, 0x20, 0x8A, 0xC0, 0x05, 0x24, 0x10, 0x73, 0xFB, 0xBC, 0xD5, 0x55, 0x44,
  0x2A, 0xC8, 0x48, 0x41, 0x49, 0x22, 0x40, 0x90, 0x00, 0x00, 0x00, 0xFD, 0x42, 0x2C, 0xE6, 0xA5,
  0x92, 0x48, 0x03, 0x25, 0x24, 0x19, 0x40, 0x00, 0x94, 0x80, 0x0A, 0x0A, 0xAD, 0xAB, 0x0D, 0x11,
  0x4A, 0x00, 0xDA, 0x48, 0x22, 0x12, 0x40, 0x48, 0x00, 0x09, 0x55, 0xF5, 0xAA, 0xAD, 0x9C, 0x6A,
  0x6D, 0x24, 0x02, 0x55, 0x48, 0x66, 0x81, 0x02, 0x49, 0x00, 0x16, 0x96, 0xAA, 0xB2, 0x92, 0x94,
};



// ---------------------------------------------------------------
// MENU
// ---------------------------------------------------------------
const char* items[] = {"Dino Run", "Flappy Bird", "Space Shooter", "Car Racing",
                       "Jumping Ball", "Ping Pong", "Stopwatch", "Timer", "Tic-Tac-Toe", "Back to Home", "Settings"};
#define N_ITEMS 11
#define VISIBLE 6
uint32_t menuLast = 0;

void menuFrame() {
  uint32_t now = millis();
  if (evTap)  { sel = (sel + 1) % N_ITEMS; menuLast = now; }
  if (evLong) {
    if (sel == 8) changeState(S_TTT);
    else if (sel == 9) changeState(S_HOME);
    else if (sel == 10) changeState(S_SETTINGS);
    else changeState(S_DINO + sel);
    return;
  }
  if (now - menuLast > MENU_TIMEOUT) { changeState(S_HOME); return; }

  if (sel < menuTop) menuTop = sel;
  if (sel >= menuTop + VISIBLE) menuTop = sel - VISIBLE + 1;

  display.setTextSize(1);
  for (int r = 0; r < VISIBLE; r++) {
    int idx = menuTop + r;
    if (idx >= N_ITEMS) break;
    int y = 2 + r * 10;
    if (idx == sel) {
      display.fillRect(0, y - 2, 122, 10, WHITE);
      display.setTextColor(BLACK);
    } else {
      display.setTextColor(WHITE);
    }
    display.setCursor(5, y - 1);
    display.print(items[idx]);
  }
  display.setTextColor(WHITE);
  // scroll bar
  display.drawRect(124, 0, 4, 64, WHITE);
  int th = 64 * VISIBLE / N_ITEMS;
  int ty = (64 - th) * menuTop / (N_ITEMS - VISIBLE);
  display.fillRect(125, ty, 2, th, WHITE);
}

// ---------------------------------------------------------------
// GAME 1 : DINO RUN   (tap = jump)
// ---------------------------------------------------------------
#define GROUND_Y 56
struct Cactus { float x; uint8_t w, h; bool on; };
Cactus cac[3];
float dinoY, dinoV, dSpeed, dDist, dGap, dScore;
uint32_t dFrame;

void dinoInit() {
  for (int i = 0; i < 3; i++) cac[i].on = false;
  dinoY = 0; dinoV = 0; dSpeed = 3; dDist = 0; dGap = 90; dScore = 0; dFrame = 0;
}

void dinoFrame() {
  dFrame++;
  if (evPress && dinoY <= 0) dinoV = 7.2f;
  dinoY += dinoV;
  dinoV -= 0.75f;
  if (dinoY < 0) { dinoY = 0; dinoV = 0; }

  dScore += dSpeed / 18.0f;
  score = (int)dScore;
  dSpeed = 3.0f + score * 0.02f;
  if (dSpeed > 5.0f) dSpeed = 5.0f;

  dDist += dSpeed;
  if (dDist >= dGap) {
    for (int i = 0; i < 3; i++) {
      if (!cac[i].on) {
        cac[i].on = true; cac[i].x = 128;
        cac[i].w = random(5, 11); cac[i].h = random(10, 19);
        break;
      }
    }
    dDist = 0; dGap = random(95, 170);
  }

  for (int i = 0; i < 3; i++) {
    if (!cac[i].on) continue;
    cac[i].x -= dSpeed;
    if (cac[i].x + cac[i].w < 0) { cac[i].on = false; continue; }
    if (cac[i].x < 14 + 10 - 2 && cac[i].x + cac[i].w > 14 + 2 && dinoY < cac[i].h - 2) endGame();
  }

  // draw
  display.drawFastHLine(0, GROUND_Y, 128, WHITE);
  for (int i = 0; i < 3; i++) {
    if (!cac[i].on) continue;
    int x = (int)cac[i].x, top = GROUND_Y - cac[i].h;
    display.fillRect(x, top, cac[i].w, cac[i].h, WHITE);
    if (cac[i].w >= 7) {
      display.fillRect(x - 2, top + 4, 2, 4, WHITE);
      display.fillRect(x + cac[i].w, top + 6, 2, 4, WHITE);
    }
  }
  int top = (int)(GROUND_Y - 12 - dinoY);
  display.fillRect(14, top, 10, 8, WHITE);
  display.fillRect(12, top + 3, 2, 2, WHITE);
  display.drawPixel(21, top + 2, BLACK);
  bool air = dinoY > 0;
  bool step = (dFrame / 4) % 2;
  display.fillRect(15, top + 8, 3, (air || step) ? 4 : 2, WHITE);
  display.fillRect(20, top + 8, 3, (air || !step) ? 4 : 2, WHITE);
  hudScore();
}

// ---------------------------------------------------------------
// GAME 2 : FLAPPY BIRD   (tap = flap)
// ---------------------------------------------------------------
#define BIRD_X   30
#define PIPE_W   12
#define PIPE_GAP 26
struct Pipe { float x; int gapY; bool passed; };
Pipe pipes[3];
float fy, fv;
bool fStarted;

void flappyInit() {
  fy = 28; fv = 0; fStarted = false;
  for (int i = 0; i < 3; i++) {
    pipes[i].x = 140 + i * 60;
    pipes[i].gapY = random(6, 33);
    pipes[i].passed = false;
  }
}

void flappyFrame() {
  if (!fStarted) {
    if (evPress) { fStarted = true; fv = -3.2f; }
    fy = 28 + sin(millis() / 200.0f) * 3;
  } else {
    if (evPress) fv = -3.2f;
    fv += 0.28f;
    fy += fv;
    if (fy < 3) { fy = 3; fv = 0; }
    if (fy + 3 >= 64) endGame();

    for (int i = 0; i < 3; i++) {
      pipes[i].x -= 2;
      if (pipes[i].x + PIPE_W < 0) {
        float maxX = 0;
        for (int j = 0; j < 3; j++) if (pipes[j].x > maxX) maxX = pipes[j].x;
        pipes[i].x = maxX + 60;
        pipes[i].gapY = random(6, 33);
        pipes[i].passed = false;
      }
      if (!pipes[i].passed && pipes[i].x + PIPE_W < BIRD_X - 3) { pipes[i].passed = true; score++; }
      if (BIRD_X + 3 > pipes[i].x && BIRD_X - 3 < pipes[i].x + PIPE_W &&
          (fy - 3 < pipes[i].gapY || fy + 3 > pipes[i].gapY + PIPE_GAP)) endGame();
    }
  }

  for (int i = 0; i < 3; i++) {
    int x = (int)pipes[i].x, g = pipes[i].gapY;
    display.fillRect(x, 0, PIPE_W, g, WHITE);
    display.fillRect(x - 1, g - 4, PIPE_W + 2, 4, WHITE);
    display.fillRect(x, g + PIPE_GAP, PIPE_W, 64 - g - PIPE_GAP, WHITE);
    display.fillRect(x - 1, g + PIPE_GAP, PIPE_W + 2, 4, WHITE);
    display.drawFastVLine(x + 3, 1, g - 5 > 0 ? g - 5 : 0, BLACK);
    display.drawFastVLine(x + 3, g + PIPE_GAP + 5, 64 - g - PIPE_GAP - 6, BLACK);
  }
  display.fillCircle(BIRD_X, (int)fy, 4, BLACK);
  display.fillCircle(BIRD_X, (int)fy, 3, WHITE);
  display.drawPixel(BIRD_X + 1, (int)fy - 1, BLACK);
  hudScore();
}

// ---------------------------------------------------------------
// GAME 3 : SPACE SHOOTER   (ship sweeps left-right, tap = fire)
// ---------------------------------------------------------------
struct Bullet { float x, y; bool on; };
struct Enemy  { float x, y; bool on; };
Bullet bl[4];
Enemy  en[6];
float shipX, spawnEvery;
int shipDir;
uint32_t lastSpawn;

void shooterInit() {
  shipX = 64; shipDir = 1; spawnEvery = 1300; lastSpawn = millis();
  for (int i = 0; i < 4; i++) bl[i].on = false;
  for (int i = 0; i < 6; i++) en[i].on = false;
}

void shooterFrame() {
  uint32_t now = millis();
  shipX += shipDir * 1.7f;
  if (shipX < 5)   { shipX = 5;   shipDir = 1; }
  if (shipX > 122) { shipX = 122; shipDir = -1; }

  if (evPress) {
    for (int i = 0; i < 4; i++) if (!bl[i].on) { bl[i].on = true; bl[i].x = shipX; bl[i].y = 52; break; }
  }

  if (now - lastSpawn >= (uint32_t)spawnEvery) {
    lastSpawn = now;
    spawnEvery -= 20; if (spawnEvery < 500) spawnEvery = 500;
    for (int i = 0; i < 6; i++) if (!en[i].on) { en[i].on = true; en[i].x = random(6, 123); en[i].y = -6; break; }
  }

  float eSpeed = 0.55f + score * 0.015f;
  if (eSpeed > 1.4f) eSpeed = 1.4f;

  for (int i = 0; i < 4; i++) if (bl[i].on) { bl[i].y -= 4; if (bl[i].y < -4) bl[i].on = false; }
  for (int i = 0; i < 6; i++) if (en[i].on) { en[i].y += eSpeed; if (en[i].y + 6 >= 55) endGame(); }

  for (int b = 0; b < 4; b++) {
    if (!bl[b].on) continue;
    for (int e = 0; e < 6; e++) {
      if (!en[e].on) continue;
      if (bl[b].x + 1 >= en[e].x - 4 && bl[b].x - 1 <= en[e].x + 4 &&
          bl[b].y <= en[e].y + 6 && bl[b].y + 4 >= en[e].y) {
        bl[b].on = false; en[e].on = false; score++;
        break;
      }
    }
  }

  // draw
  int sx = (int)shipX;
  display.fillTriangle(sx - 4, 62, sx + 4, 62, sx, 55, WHITE);
  for (int i = 0; i < 4; i++) if (bl[i].on) display.fillRect((int)bl[i].x - 1, (int)bl[i].y, 2, 4, WHITE);
  for (int i = 0; i < 6; i++) {
    if (!en[i].on) continue;
    int x = (int)en[i].x, y = (int)en[i].y;
    display.fillRect(x - 4, y, 9, 4, WHITE);
    display.fillRect(x - 3, y + 4, 2, 2, WHITE);
    display.fillRect(x + 2, y + 4, 2, 2, WHITE);
    display.drawPixel(x - 2, y + 1, BLACK);
    display.drawPixel(x + 2, y + 1, BLACK);
  }
  hudScore();
}

// ---------------------------------------------------------------
// GAME 4 : CAR RACING   (hold = move right, release = move left)
// ---------------------------------------------------------------
#define ROAD_L 34
#define ROAD_R 94
#define CAR_W  10
#define CAR_H  16
#define PCAR_Y 46
struct ECar { float y; uint8_t lane; bool on; };
ECar ec[4];
float carX, cSpeed, cDist, cGap, roadOff;

void carInit() {
  carX = 59; cSpeed = 3; cDist = 0; cGap = 50; roadOff = 0;
  for (int i = 0; i < 4; i++) ec[i].on = false;
}

void drawCar(int x, int y, bool player) {
  if (player) {
    display.fillRect(x, y, CAR_W, CAR_H, WHITE);
    display.fillRect(x + 2, y + 3, 6, 4, BLACK);
    display.fillRect(x + 2, y + 11, 6, 2, BLACK);
  } else {
    display.drawRect(x, y, CAR_W, CAR_H, WHITE);
    display.fillRect(x + 2, y + 8, 6, 4, WHITE);
  }
}

void carFrame() {
  carX += tDown ? 2.4f : -2.4f;
  carX = clampf(carX, ROAD_L + 2, ROAD_R - 2 - CAR_W);

  cSpeed = 3.0f + score * 0.05f;
  if (cSpeed > 5.5f) cSpeed = 5.5f;
  roadOff += cSpeed;

  cDist += cSpeed;
  if (cDist >= cGap) {
    for (int i = 0; i < 4; i++) {
      if (!ec[i].on) { ec[i].on = true; ec[i].y = -CAR_H; ec[i].lane = random(0, 3); break; }
    }
    cDist = 0; cGap = random(55, 95);
  }

  for (int i = 0; i < 4; i++) {
    if (!ec[i].on) continue;
    ec[i].y += cSpeed;
    if (ec[i].y > 64) { ec[i].on = false; score++; continue; }
    float ex = ROAD_L + 5 + ec[i].lane * 20;
    if (ex < carX + CAR_W - 1 && ex + CAR_W > carX + 1 &&
        ec[i].y + CAR_H - 1 > PCAR_Y + 1 && ec[i].y + 1 < PCAR_Y + CAR_H) endGame();
  }

  // draw road
  display.drawFastVLine(ROAD_L, 0, 64, WHITE);
  display.drawFastVLine(ROAD_L - 2, 0, 64, WHITE);
  display.drawFastVLine(ROAD_R, 0, 64, WHITE);
  display.drawFastVLine(ROAD_R + 2, 0, 64, WHITE);
  int off = (int)roadOff % 16;
  for (int y = -16 + off; y < 64; y += 16) {
    display.drawFastVLine(54, y, 8, WHITE);
    display.drawFastVLine(74, y, 8, WHITE);
  }
  for (int i = 0; i < 4; i++) if (ec[i].on) drawCar(ROAD_L + 5 + ec[i].lane * 20, (int)ec[i].y, false);
  drawCar((int)carX, PCAR_Y, true);

  // score on the left side
  display.setTextSize(1);
  display.setCursor(0, 2);
  display.print("SCORE");
  display.setTextSize(score < 100 ? 2 : 1);
  display.setCursor(0, 14);
  display.print(score);
}

// ---------------------------------------------------------------
// GAME 5 : JUMPING BALL   (ball bounces by itself, tap = change direction)
// ---------------------------------------------------------------
#define PLAT_W 22
struct Plat { float x, y; };
Plat pl[6];
float jx, jy, jvx, jvy, scrollAcc;

void ballInit() {
  pl[0].x = 40; pl[0].y = 58;
  for (int i = 1; i < 6; i++) {
    pl[i].y = pl[i - 1].y - random(16, 27);
    pl[i].x = clampf(pl[i - 1].x + random(-40, 41), 0, 128 - PLAT_W);
  }
  jx = 51; jy = 52; jvx = 1.6f; jvy = -4.2f; scrollAcc = 0;
}

void ballFrame() {
  if (evPress) jvx = -jvx;

  float prevBottom = jy + 3;
  jvy += 0.25f;
  jy += jvy;
  jx += jvx;
  if (jx < 0)    jx += 128;
  if (jx >= 128) jx -= 128;

  if (jvy > 0) {
    float bottom = jy + 3;
    for (int i = 0; i < 6; i++) {
      if (prevBottom <= pl[i].y + 2 && bottom >= pl[i].y &&
          jx + 3 > pl[i].x && jx - 3 < pl[i].x + PLAT_W) {
        jvy = -4.2f; jy = pl[i].y - 3;
        break;
      }
    }
  }

  // scroll the world down when the ball goes high
  if (jy < 22) {
    float d = 22 - jy;
    jy = 22;
    for (int i = 0; i < 6; i++) pl[i].y += d;
    scrollAcc += d;
    score = (int)(scrollAcc / 6);
  }

  // recycle platforms that left the bottom
  for (int i = 0; i < 6; i++) {
    if (pl[i].y > 66) {
      int t = 0;
      for (int j = 0; j < 6; j++) if (pl[j].y < pl[t].y) t = j;
      pl[i].y = pl[t].y - random(16, 27);
      pl[i].x = clampf(pl[t].x + random(-40, 41), 0, 128 - PLAT_W);
    }
  }

  if (jy > 68) endGame();

  for (int i = 0; i < 6; i++) display.fillRect((int)pl[i].x, (int)pl[i].y, PLAT_W, 3, WHITE);
  display.fillCircle((int)jx, (int)jy, 3, WHITE);
  if (jx < 4)   display.fillCircle((int)jx + 128, (int)jy, 3, WHITE);
  if (jx > 124) display.fillCircle((int)jx - 128, (int)jy, 3, WHITE);
  hudScore();
}

// ---------------------------------------------------------------
// GAME 6 : PING PONG   (hold = paddle up, release = paddle down)
// ---------------------------------------------------------------
#define PAD_H 16
#define PAD_W 3
#define PX    3
#define AX    122
float pY, aY, pbx, pby, pvx, pvy;
uint32_t serveAt;

void pongServe(float spd) {
  pbx = 64; pby = random(14, 48);
  pvx = spd;
  pvy = (random(0, 2) ? 1 : -1) * (1.0f + random(0, 10) / 10.0f);
  serveAt = millis() + 700;
}

void pongInit() {
  pY = 24; aY = 24;
  pongServe(2.6f);
}

void pongFrame() {
  pY += tDown ? -2.6f : 2.6f;
  pY = clampf(pY, 0, 64 - PAD_H);

  // simple AI (speed limited, so it can miss)
  float target = (pvx > 0) ? (pby - PAD_H / 2) : 24;
  target = clampf(target, 0, 64 - PAD_H);
  float d = target - aY;
  if (d > 1.7f) aY += 1.7f; else if (d < -1.7f) aY -= 1.7f; else aY = target;

  if (millis() >= serveAt) {
    pbx += pvx;
    pby += pvy;
    if (pby <= 0)  { pby = 0;  pvy = -pvy; }
    if (pby >= 61) { pby = 61; pvy = -pvy; }

    // player paddle
    if (pvx < 0 && pbx <= PX + PAD_W && pbx + 3 >= PX && pby + 3 >= pY && pby <= pY + PAD_H) {
      pbx = PX + PAD_W + 1;
      pvx = -pvx * 1.05f; if (pvx > 5.0f) pvx = 5.0f;
      pvy = (((pby + 1.5f) - (pY + PAD_H / 2)) / (PAD_H / 2)) * 3.0f;
      score++;
    }
    // AI paddle
    if (pvx > 0 && pbx + 3 >= AX && pbx <= AX + PAD_W && pby + 3 >= aY && pby <= aY + PAD_H) {
      pbx = AX - 4;
      pvx = -pvx;
      pvy = (((pby + 1.5f) - (aY + PAD_H / 2)) / (PAD_H / 2)) * 3.0f;
    }
    // AI missed -> bonus points, new serve
    if (pbx >= 128) {
      score += 3;
      float s = fabsf(pvx) * 0.8f; if (s < 2.6f) s = 2.6f;
      pongServe(s);
    }
    // player missed -> out
    if (pbx + 3 < 0) endGame();
  }

  for (int y = 0; y < 64; y += 6) display.drawFastVLine(64, y, 3, WHITE);
  display.fillRect(PX, (int)pY, PAD_W, PAD_H, WHITE);
  display.fillRect(AX, (int)aY, PAD_W, PAD_H, WHITE);
  display.fillRect((int)pbx, (int)pby, 3, 3, WHITE);

  char b[8];
  snprintf(b, sizeof b, "%d", score);
  int w = strlen(b) * 6;
  display.fillRect(64 - w / 2 - 2, 0, w + 4, 9, BLACK);
  display.setTextSize(1);
  display.setCursor(64 - w / 2, 0);
  display.print(b);
}

// ---------------------------------------------------------------
// STOPWATCH
// ---------------------------------------------------------------
bool swRun;
uint32_t swStart, swAcc;

void stopwatchInit() { swRun = false; swStart = 0; swAcc = 0; }

void stopwatchFrame() {
  uint32_t now = millis();
  if (evVLong) { changeState(S_MENU); return; }
  if (evTap) {
    if (swRun) { swAcc += now - swStart; swRun = false; }
    else       { swStart = now; swRun = true; }
  }
  if (evLong) { swRun = false; swAcc = 0; }

  uint32_t ms = swAcc + (swRun ? (now - swStart) : 0);
  unsigned m  = (unsigned)((ms / 60000UL) % 100);
  unsigned s  = (unsigned)((ms / 1000UL) % 60);
  unsigned cs = (unsigned)((ms / 10UL) % 100);
  char buf[16];
  snprintf(buf, sizeof buf, "%02u:%02u.%02u", m, s, cs);

  display.setTextSize(1);
  display.setCursor(0, 0);  display.print("STOPWATCH");
  display.setCursor(86, 0); display.print(swRun ? "RUNNING" : "STOPPED");
  printCentered(buf, 20, 2);
  display.setTextSize(1);
  display.setCursor(0, 44); display.print("Tap: start/stop");
  display.setCursor(0, 54); display.print("Hold: reset  2s: menu");
}

// ---------------------------------------------------------------
// TIMER
// ---------------------------------------------------------------
enum { T_SET, T_RUN, T_PAUSE, T_DONE };
const int presets[] = {1, 2, 3, 5, 10, 15, 20, 30, 45, 60};
#define N_PRE 10
int tState, pIdx;
uint32_t tEnd, tLeft;

void timerInit() { tState = T_SET; pIdx = 3; tEnd = 0; tLeft = 0; }

void timerFrame() {
  uint32_t now = millis();
  if (evVLong) { changeState(S_MENU); return; }

  uint32_t shown = 0;
  switch (tState) {
    case T_SET:
      shown = presets[pIdx] * 60000UL;
      if (evTap) pIdx = (pIdx + 1) % N_PRE;
      if (evLong) { tLeft = presets[pIdx] * 60000UL; tEnd = now + tLeft; tState = T_RUN; }
      break;
    case T_RUN:
      if (now >= tEnd) { tState = T_DONE; break; }
      shown = tEnd - now;
      if (evTap)  { tLeft = tEnd - now; tState = T_PAUSE; }
      if (evLong) { tState = T_SET; }
      break;
    case T_PAUSE:
      shown = tLeft;
      if (evTap)  { tEnd = now + tLeft; tState = T_RUN; }
      if (evLong) { tState = T_SET; }
      break;
    case T_DONE:
      if (evTap || evLong) tState = T_SET;
      break;
  }

  unsigned secs = (unsigned)((shown + 999) / 1000);
  char buf[12];
  snprintf(buf, sizeof buf, "%02u:%02u", secs / 60, secs % 60);

  if (tState == T_DONE) {
    bool inv = (now / 400) % 2;
    if (inv) display.fillRect(0, 0, 128, 64, WHITE);
    display.setTextColor(inv ? BLACK : WHITE);
    printCentered("TIME UP!", 14, 2);
    printCentered("Tap: back", 46, 1);
    display.setTextColor(WHITE);
    return;
  }

  display.setTextSize(1);
  display.setCursor(0, 0);  display.print("TIMER");
  const char* st = (tState == T_SET) ? "SET TIME" : (tState == T_RUN ? "RUNNING" : "PAUSED");
  display.setCursor(128 - strlen(st) * 6, 0); display.print(st);
  printCentered(buf, 16, 3);
  display.setTextSize(1);
  if (tState == T_SET) {
    display.setCursor(0, 44); display.print("Tap: change time");
    display.setCursor(0, 54); display.print("Hold: start  2s: menu");
  } else {
    display.setCursor(0, 44); display.print(tState == T_RUN ? "Tap: pause" : "Tap: resume");
    display.setCursor(0, 54); display.print("Hold: cancel 2s: menu");
  }
}

// ---------------------------------------------------------------
// State machine
// ---------------------------------------------------------------
int settingsSel = 0;
char ttt[9]; int cursorTT=0; uint32_t ttEnd=0;
char ttWinner(){const int lines[8][3]={{0,1,2},{3,4,5},{6,7,8},{0,3,6},{1,4,7},{2,5,8},{0,4,8},{2,4,6}};for(auto &l:lines)if(ttt[l[0]]&&ttt[l[0]]==ttt[l[1]]&&ttt[l[0]]==ttt[l[2]])return ttt[l[0]];for(char c:ttt)if(!c)return 0;return 'D';}
void ttNext(){for(int i=0;i<9;i++){cursorTT=(cursorTT+1)%9;if(!ttt[cursorTT])return;}}
void ttFrame(){if(evVLong){changeState(S_MENU);return;}if(!ttWinner()){if(evTap)ttNext();if(evLong&&!ttt[cursorTT]){ttt[cursorTT]='X';if(!ttWinner()){int pick=-1;for(char side: {'O','X'}){for(int i=0;i<9;i++)if(!ttt[i]){ttt[i]=side;bool win=ttWinner()==side;ttt[i]=0;if(win){pick=i;break;}}if(pick>=0)break;}if(pick<0){do{pick=random(9);}while(ttt[pick]);}ttt[pick]='O';}ttNext();}}char w=ttWinner();if(w){if(!ttEnd)ttEnd=millis();if(millis()-ttEnd>3000){changeState(S_MENU);return;}}display.setTextSize(1);for(int i=0;i<9;i++){int x=2+i%3*20,y=2+i/3*20;display.drawRect(x,y,20,20,WH);if(i==cursorTT&&!w)display.drawRect(x+2,y+2,16,16,WH);if(ttt[i]){display.setTextSize(2);display.setCursor(x+5,y+3);display.print(ttt[i]);}}display.setTextSize(1);display.setCursor(68,8);display.print(w=='X'?"You win":w=='O'?"Buddy wins":w=='D'?"Draw":"Your turn");display.setCursor(68,30);display.print("Tap next");display.setCursor(68,44);display.print("Hold OK");}

void changeState(int s) {
  state = s;
  swallow = tDown;
  clearEvents();
  over = false;
  score = 0;
  if (s >= S_DINO && s <= S_PONG) readyUntil = millis() + 1500;

  switch (s) {
    case S_TTT: memset(ttt,0,sizeof ttt);cursorTT=0;ttEnd=0;break;
    case S_SETTINGS: settingsSel = 0; break;
    case S_MENU:      menuLast = millis(); break;
    case S_DINO:      dinoInit();      break;
    case S_FLAPPY:    flappyInit();    break;
    case S_SHOOTER:   shooterInit();   break;
    case S_CAR:       carInit();       break;
    case S_BALL:      ballInit();      break;
    case S_PONG:      pongInit();      break;
    case S_STOPWATCH: stopwatchInit(); break;
    case S_TIMER:     timerInit();     break;
  }
}

void gameFrame() {
  uint32_t now = millis();
  int g = state - S_DINO;

  if (now < readyUntil) { drawReady(g); return; }
  if (over) {
    drawGameOver(g);
    if (now - overAt > 2500) changeState(S_MENU);   // back to menu
    return;
  }
  bool holdControlled = (state == S_CAR || state == S_PONG);
  if (evVLong && !holdControlled) { changeState(S_MENU); return; }

  switch (state) {
    case S_DINO:    dinoFrame();    break;
    case S_FLAPPY:  flappyFrame();  break;
    case S_SHOOTER: shooterFrame(); break;
    case S_CAR:     carFrame();     break;
    case S_BALL:    ballFrame();    break;
    case S_PONG:    pongFrame();    break;
  }
}


uint32_t gameLastFrame = 0;

uint32_t lastTapEnd = 0;
int tapCount = 0;
void homeTouch() {
  if (evLong) { tapCount = 0; ov.on = false; sel = menuTop = 0; changeState(S_MENU); return; }
  if (evTap) { if(tapCount<11)tapCount++; lastTapEnd = millis(); }
  if (!tDown && tapCount && millis()-lastTapEnd >= TAP_GAP_MS) {
    int n = tapCount; tapCount = 0;
    if(n>10)return;
    uint8_t action=touchMap[n-1];
    if(!action)return;
    ov.on=false;
    if(action==5){sel=menuTop=0;changeState(S_MENU);return;}
    if(action==7){changeState(S_SETTINGS);return;}
    if(action==1)cfg.home=1;
    if(action==2)cfg.home=0;
    if(action>=10 && action<=23){cfg.eye=action-10;cfg.home=0;}
    if(action==3){cfg.home=3;nameAt=millis();}
    if(action==4){cfg.home=2;messageAt=millis();}
    if(action==6)cfg.home=4;
  }
}

void autoEvents(uint32_t now) {
  if (ov.on || !cfgLoaded) return;
  bool hasName = cfg.showName && cfg.name[0];
  if (startupName) {
    startupName = false;
    if (hasName && cfg.nameMode == 0) { startOverlay(-1, -1, SC_NAME, "", 4000); return; }
  }
  if (hasName && cfg.nameMode == 1 && now - lastName > 300000UL) {
    lastName = now; startOverlay(-1, -1, SC_NAME, "", 4000); return;
  }
  if (cfg.home != 2 && nTotalMsgs() > 0 && now - lastMsg >= (uint32_t)cfg.every * 1000UL) runAction(A_MSG);
}


#define BUDDY_SERVICE "e6b10001-7a21-4d55-9b30-123456789abc"
#define BUDDY_RX "e6b10002-7a21-4d55-9b30-123456789abc"
#define BUDDY_TX "e6b10003-7a21-4d55-9b30-123456789abc"
BLECharacteristic* replyChar=nullptr;
QueueHandle_t commands;
std::atomic<bool> connected(false), resetRx(false);
BLEServer* bleServer=nullptr;
bool bleOn=false, waiting=false;
uint32_t waitAt=0;
struct BleCommand { char data[256]; };
class BuddyRx: public BLECharacteristicCallbacks {
  String line; bool discard=false;
  void onWrite(BLECharacteristic* c) override {
    if(resetRx.exchange(false)){line="";discard=false;}
    auto v=c->getValue();
    for(size_t i=0;i<v.length();i++) {
      char ch=v[i];
      if(ch=='\n'){if(!discard){BleCommand m{};line.toCharArray(m.data,sizeof m.data);xQueueSend(commands,&m,0);}line="";discard=false;}
      else if(!discard){if(line.length()<255)line+=ch;else discard=true;}
    }
  }
};
class BuddyServer: public BLEServerCallbacks {
  void onConnect(BLEServer*) override {resetRx=true;connected=true;}
  void onDisconnect(BLEServer*) override {connected=false;resetRx=true;}
};
void startMobile(){
  if(!bleOn){
    commands=xQueueCreate(4,sizeof(BleCommand));
    BLEDevice::init((String("Buddy-")+CODE).c_str());
    bleServer=BLEDevice::createServer();bleServer->setCallbacks(new BuddyServer());
    auto svc=bleServer->createService(BUDDY_SERVICE);
    auto rx=svc->createCharacteristic(BUDDY_RX,BLECharacteristic::PROPERTY_WRITE);rx->setCallbacks(new BuddyRx());
    replyChar=svc->createCharacteristic(BUDDY_TX,BLECharacteristic::PROPERTY_READ);replyChar->setValue("0:ready");svc->start();
    auto ad=BLEDevice::getAdvertising();ad->addServiceUUID(BUDDY_SERVICE);ad->setScanResponse(true);bleOn=true;
  }
  if(!connected){BLEDevice::startAdvertising();waiting=true;waitAt=millis();}
  changeState(S_HOME);ov.on=false;
}
extern bool wifiReady; extern uint32_t wifiNotice;
void saveDisplay(){prefs.putUChar("msgEffect",messageEffect);prefs.putUChar("home",cfg.home);prefs.putUChar("eye",cfg.eye);prefs.putUChar("anim",cfg.anim);prefs.putString("homeMsg",cfg.msg);prefs.putString("name",cfg.name);prefs.putUChar("effect",nameEffect);prefs.putUChar("nameSize",nameSize);prefs.putUChar("msgSize",messageSize);}
bool otaActive=false; size_t otaSize=0,otaBytes=0; uint32_t otaLast=0,rebootAt=0,progressUntil=0,noticeUntil=0; int progressPct=0; String progressLabel,noticeText;
void progressShow(const char* label,int pct){progressLabel=label;progressPct=pct;progressUntil=millis()+350;}
void progressFrame(){display.clearDisplay();display.setTextColor(WH);centerText(progressLabel.c_str(),5,1);display.drawRect(8,22,112,12,WH);display.fillRect(10,24,108*progressPct/100,8,WH);centerText((String(progressPct)+"%").c_str(),43,1);display.display();}
uint8_t staging[1024]; size_t received=0; bool receiving=false;
int hexDigit(char c){if(c>='0'&&c<='9')return c-'0';if(c>='a'&&c<='f')return c-'a'+10;return -1;}
String executeCommand(const char* data){
  JsonDocument d; if(deserializeJson(d,data))return "0:bad_json";
  int id=d["id"]|0; String op=d["op"]|""; const char* result="ok"; bool changed=false;
  if(op=="hello") {receiving=false;received=0;if(otaActive){Update.abort();otaActive=false;}}
  else if(op=="version"){return String(id)+":ok:"+BUDDY_VERSION;}
  else if(op=="otaStart"){const esp_partition_t* slot=esp_ota_get_next_update_partition(nullptr);otaSize=d["size"]|0;otaBytes=0;const char* md5=d["md5"]|"";if(!connected||otaActive||!slot||!otaSize||otaSize>slot->size||strlen(md5)!=32)result="invalid_ota_slot_or_size";else if(!Update.begin(otaSize,U_FLASH))result="ota_begin_failed";else if(!Update.setMD5(md5)){Update.abort();result="bad_md5";}else{otaActive=true;otaLast=millis();progressShow("Updating Buddy",0);}}
  else if(op=="otaChunk"){const char* h=d["hex"]|"";size_t n=strlen(h);uint8_t buf[96];bool valid=otaActive&&n>0&&n<=192&&n%2==0&&(size_t)(d["offset"]|-1)==otaBytes&&otaBytes+n/2<=otaSize;for(size_t i=0;valid&&i<n;i+=2){int a=hexDigit(h[i]),b=hexDigit(h[i+1]);if(a<0||b<0)valid=false;else buf[i/2]=(a<<4)|b;}if(!valid||Update.write(buf,n/2)!=n/2){if(otaActive)Update.abort();otaActive=false;result="ota_chunk_failed";}else{otaBytes+=n/2;otaLast=millis();progressShow("Updating Buddy",min(99,(int)(100*otaBytes/otaSize)));}}
  else if(op=="otaEnd"){if(!otaActive||otaBytes!=otaSize||!Update.end()){if(otaActive)Update.abort();result="ota_verify_failed";}else{progressShow("Update complete",100);rebootAt=millis()+2000;}otaActive=false;}
  else if(otaActive){result="update_busy";}
  else if(op=="notify"){noticeText=String(d["text"]|"").substring(0,63);noticeUntil=millis()+3000;}

  else if(op=="eyes"){cfg.eye=constrain((int)(d["eye"]|0),0,13);cfg.anim=constrain((int)(d["anim"]|0),0,5);cfg.home=0;changed=true;}
  else if(op=="name"){setStr(cfg.name,sizeof cfg.name,d["text"]|"");nameEffect=constrain((int)(d["effect"]|0),0,3);nameSize=constrain((int)(d["size"]|3),1,3);cfg.home=3;nameAt=millis();changed=true;}
  else if(op=="text"){setStr(cfg.msg,sizeof cfg.msg,d["text"]|"");messageSize=constrain((int)(d["size"]|2),1,3);messageEffect=constrain((int)(d["effect"]|0),0,3);messageAt=millis();cfg.home=2;changed=true;}
  else if(op=="touchMap"){
    JsonArray arr=d["map"].as<JsonArray>(); uint8_t next[10]; bool valid=arr.size()==10;
    if(valid)for(int i=0;i<10;i++){int v=arr[i]|-1;if(v<0||(v>7&&(v<10||v>23))){valid=false;break;} if(v>=10){for(int j=0;j<i;j++)if(next[j]==v)valid=false;}next[i]=v;}
    if(!valid)result="bad_touch_map";
    else if(prefs.putBytes("touchMap",next,10)!=10)result="save_failed";
    else memcpy(touchMap,next,10);
  }
  else if(op=="photoStart"){received=0;receiving=true;progressShow("Photo upload",0);}
  else if(op=="photoChunk"){
    const char* h=d["hex"]|"";size_t n=strlen(h);int off=d["offset"]|-1;
    if(!receiving||off!=(int)received||n%2||received+n/2>1024)result="bad_chunk";
    else {for(size_t i=0;i<n;i+=2){int a=hexDigit(h[i]),b=hexDigit(h[i+1]);if(a<0||b<0){result="bad_hex";receiving=false;break;}staging[received++]=(a<<4)|b;}if(receiving)progressShow("Photo upload",min(99,(int)(received*100/1024)));}
  }
  else if(op=="photoEnd") {if(!receiving||received!=1024)result="bad_size";else if(prefs.putBytes("photo",staging,1024)!=1024)result="save_failed";else{memcpy(imgBuf,staging,1024);imgLoaded=true;cfg.home=1;changed=true;}receiving=false;}
  else if(op=="clock"){struct timeval tv={(time_t)(d["epoch"]|0L),0};settimeofday(&tv,nullptr);tzOff=d["tz"]|0L;cfg.home=4;changed=true;}
  else result="unknown";
  if(changed){if(wifiReady)wifiNotice=0;progressShow("Saved",100);tapCount=0;saveDisplay();ov.on=false;waiting=false;changeState(S_HOME);}
  return String(id)+":"+result;
}
void handleMobile(){
 if(!bleOn||!connected)return; BleCommand m;
 if(xQueueReceive(commands,&m,0)==pdTRUE)replyChar->setValue(executeCommand(m.data).c_str());
}
WebServer localServer(80);
bool wifiOn=false, wifiJoining=false, wifiReady=false;
uint32_t wifiAt=0,wifiNotice=0; String wifiSSID,wifiPass,apPass,localToken;
void startWifi(){
 WiFi.mode(WIFI_AP_STA); WiFi.setAutoReconnect(false);
 apPass=String(10000000UL+esp_random()%90000000UL); localToken=String(esp_random(),HEX)+String(esp_random(),HEX)+String(esp_random(),HEX);
 if(!WiFi.softAP((String("Buddy-")+CODE).c_str(),apPass.c_str())){showMsg2("WiFi setup failed","Try again");delay(1500);return;}
 wifiOn=true; wifiReady=false; wifiJoining=false; waiting=false; changeState(S_HOME);
 localServer.on("/",HTTP_GET,[]{String page=FPSTR(LOCAL_PAGE);page.replace("__BUDDY_TOKEN__",localToken);localServer.sendHeader("Cache-Control","no-store");localServer.send(200,"text/html",page);});
 localServer.on("/scan",HTTP_GET,[]{JsonDocument d; int n=WiFi.scanComplete(); if(n==WIFI_SCAN_FAILED){WiFi.scanNetworks(true,false);d["pending"]=true;}else if(n==WIFI_SCAN_RUNNING){d["pending"]=true;}else{JsonArray a=d["networks"].to<JsonArray>();for(int i=0;i<n;i++){if(WiFi.channel(i)>14)continue;JsonObject o=a.add<JsonObject>();o["ssid"]=WiFi.SSID(i);o["rssi"]=WiFi.RSSI(i);}WiFi.scanDelete();}String body;serializeJson(d,body);localServer.send(200,"application/json",body);});
 localServer.on("/join",HTTP_POST,[]{if(localServer.header("X-Buddy-Token")!=localToken||wifiJoining||otaActive){localServer.send(403,"text/plain","Not allowed");return;}JsonDocument d;if(deserializeJson(d,localServer.arg("plain"))){localServer.send(400,"text/plain","Invalid data");return;}wifiSSID=String(d["ssid"]|"");wifiPass=String(d["password"]|"");if(!wifiSSID.length()||wifiSSID.length()>32||wifiPass.length()>63){localServer.send(400,"text/plain","Invalid network or password");return;}localServer.send(200,"text/plain","Connecting");WiFi.begin(wifiSSID.c_str(),wifiPass.c_str());wifiPass="";wifiJoining=true;wifiReady=false;wifiAt=millis();});
 localServer.on("/wifi-status",HTTP_GET,[]{JsonDocument d;d["state"]=wifiJoining?"connecting":wifiReady?"connected":"setup";d["ip"]=WiFi.localIP().toString();String body;serializeJson(d,body);localServer.send(200,"application/json",body);});
 localServer.on("/command",HTTP_POST,[]{if(localServer.header("X-Buddy-Token")!=localToken){localServer.send(403,"text/plain","Not allowed");return;}String body=localServer.arg("plain");if(body.length()>255){localServer.send(400,"text/plain","Too long");return;}localServer.send(200,"text/plain",executeCommand(body.c_str()));});
 const char* headers[]={"X-Buddy-Token"};localServer.collectHeaders(headers,1);localServer.begin();
}
void wifiFrame(){display.clearDisplay();display.setTextColor(WH);if(wifiJoining){centerText("Connecting WiFi",12,1);centerText("Please wait...",36,1);}else if(wifiReady){centerText("WiFi connected",4,1);centerText(WiFi.localIP().toString().c_str(),24,1);centerText("Open in Safari",44,1);}else{centerText((String("Buddy-")+CODE).c_str(),2,1);centerText((String("Pass: ")+apPass).c_str(),16,1);centerText("192.168.4.1",32,1);centerText("Hold: offline",52,1);}display.display();}
uint8_t chooseMode(){
  int pick=0;bool down=false;uint32_t at=0;
  while(true){bool t=digitalRead(TOUCH_PIN)==HIGH;if(t&&!down)at=millis();if(!t&&down){if(millis()-at>=LONG_MS)return pick==0?2:pick==1?1:3;pick=(pick+1)%3;}down=t;
    display.clearDisplay();display.setTextColor(WH);centerText("WELCOME TO BUDDY",2,1);
    for(int i=0;i<3;i++){if(i==pick)display.fillRect(0,14+i*13,128,12,WH);display.setTextColor(i==pick?BK:WH);centerText(i==0?"Connect Mobile":i==1?"Offline":"Connect iOS WiFi",16+i*13,1);}display.setTextColor(WH);centerText("Tap next / Hold OK",54,1);display.display();delay(30);}
}
void settingsFrame(){
 const char* opts[]={"Connect Mobile","Connect iOS WiFi","Offline / Disconnect","Reset settings","Back"};
 if(evTap)settingsSel=(settingsSel+1)%5;
 if(evLong){if(settingsSel==0||settingsSel==1){prefs.putUChar("bleMode",settingsSel==0?2:3);ESP.restart();}if(settingsSel==2){prefs.putUChar("bleMode",1);ESP.restart();}if(settingsSel==3){prefs.clear();ESP.restart();}changeState(S_MENU);return;}
 centerText("SETTINGS",0,1);for(int i=0;i<5;i++){int y=12+i*10;if(i==settingsSel)display.fillRect(0,y,128,11,WH);display.setTextColor(i==settingsSel?BK:WH);display.setCursor(2,y+1);display.print(opts[i]);}display.setTextColor(WH);
}
void setup(){
 Serial.begin(115200);pinMode(TOUCH_PIN,INPUT);Wire.begin(SDA_PIN,SCL_PIN);Wire.setClock(100000);
 if(!display.begin(SSD1306_SWITCHCAPVCC,OLED_ADDR,false,false)){while(true)delay(1000);}display.setTextWrap(false);makeCode();prefs.begin("eyebuddy",false);
 messageEffect=constrain((int)prefs.getUChar("msgEffect",0),0,3);cfg.home=prefs.getUChar("home",0);cfg.eye=prefs.getUChar("eye",0);cfg.anim=prefs.getUChar("anim",0);nameEffect=prefs.getUChar("effect",0);nameSize=constrain((int)prefs.getUChar("nameSize",3),1,3);messageSize=constrain((int)prefs.getUChar("msgSize",2),1,3);
 if(prefs.getBytesLength("touchMap")==10){uint8_t saved[10];if(prefs.getBytes("touchMap",saved,10)==10){bool valid=true;for(int i=0;i<10;i++)if(saved[i]>7&&(saved[i]<10||saved[i]>23))valid=false;if(valid)memcpy(touchMap,saved,10);}}
 setStr(cfg.name,sizeof cfg.name,prefs.getString("name","").c_str());setStr(cfg.msg,sizeof cfg.msg,prefs.getString("homeMsg","").c_str());imgLoaded=prefs.getBytesLength("photo")==1024&&prefs.getBytes("photo",imgBuf,1024)==1024;cfg.hasImg=imgLoaded;cfg.weather=false;cfg.countdown=false;
 uint8_t mode=prefs.getUChar("bleMode",0);if(!mode){mode=chooseMode();prefs.putUChar("bleMode",mode);}if(mode==2)startMobile();else if(mode==3)startWifi();randomSeed(esp_random());
}
void loop(){
 handleMobile();if(wifiOn)localServer.handleClient();updateTouch();uint32_t now=millis();
 if(wifiJoining){if(WiFi.status()==WL_CONNECTED){wifiJoining=false;wifiReady=true;wifiNotice=now+15000;}else if(now-wifiAt>30000){WiFi.disconnect(false,false);wifiJoining=false;wifiReady=false;}}
 if(wifiOn&&(!wifiReady|| (int32_t)(wifiNotice-now)>0)&&!otaActive&&!rebootAt){if(evLong){prefs.putUChar("bleMode",1);ESP.restart();}wifiFrame();clearEvents();delay(10);return;}
 if(otaActive&&((!connected&&!wifiOn)||now-otaLast>30000)){Update.abort();otaActive=false;progressUntil=0;}
 if(rebootAt){progressFrame();if((int32_t)(now-rebootAt)>=0)ESP.restart();delay(10);return;}
 if(otaActive||(int32_t)(progressUntil-now)>0){progressFrame();clearEvents();delay(10);return;}
 if((int32_t)(noticeUntil-now)>0){display.clearDisplay();display.setTextColor(WH);centerText("NOTIFICATION",0,1);for(int i=0;i<3;i++){display.setCursor(0,16+i*12);display.print(noticeText.substring(i*21,(i+1)*21));}display.display();clearEvents();delay(10);return;}
 if(waiting){if(connected){waiting=false;clearEvents();}else if(evLong||now-waitAt>120000){BLEDevice::getAdvertising()->stop();waiting=false;clearEvents();}else{showMsg2("Turn on Bluetooth",(String("Buddy-")+CODE).c_str());clearEvents();delay(30);return;}}
 if(state==S_HOME&&ov.on&&(int32_t)(now-ov.until)>=0)endOverlay();
 if(now-gameLastFrame<FRAME_MS){delay(1);return;}gameLastFrame=now;
 if(state==S_HOME){homeTouch();if(state==S_HOME){renderFrame();}}
 else{display.clearDisplay();display.setTextColor(WH);switch(state){case S_MENU:menuFrame();break;case S_TTT:ttFrame();break;case S_SETTINGS:settingsFrame();break;case S_STOPWATCH:stopwatchFrame();break;case S_TIMER:timerFrame();break;default:gameFrame();break;}}
 display.display();clearEvents();
}
