/*
  ESP32 Hotspot Zone  (REAL MODE: Internet Sharing + Paid Packages + Daily Free Time)

  ESP32 নিজে রাউটারের Wi-Fi-তে কানেক্ট হয় (STA) আর নিজের হটস্পট (AP) চালায়।
  NAPT দিয়ে ইন্টারনেট শেয়ার করে। ইন্টারনেট পায় শুধু যাদের সক্রিয় সেশন আছে।

  দৈনিক ফ্রি: প্রতিটা ডিভাইস দিনে একবার নির্দিষ্ট মিনিট (ডিফল্ট 30) ফ্রি নিতে পারে।
  দিন বদলায় রাত 12টায় (Asia/Dhaka), সময় আসে NTP থেকে, তাই ইন্টারনেট লাগে।

  আটকানোর পদ্ধতি (DNS গেট):
   - সেশনহীন ডিভাইসের প্রতিটি DNS প্রশ্নের উত্তর যায় পোর্টালের IP, তাই সাইট খোলে না
   - সক্রিয় সেশনওয়ালার DNS প্রশ্ন সত্যিকারের DNS-এ পাঠানো হয়
   - মেয়াদ শেষ বা সেশন বাতিল হলে ডিভাইসকে Wi-Fi থেকে কেটে দেওয়া হয়

  সীমাবদ্ধতা (ESP32 এর কারণে, কোড দিয়ে ঠিক করা যায় না):
   - যে ডিভাইসে হাতে স্ট্যাটিক IP আর নিজের DNS (যেমন 8.8.8.8) বসানো, সে গেট এড়িয়ে যেতে পারে
   - টেদারিং (নেট শেয়ার) আটকানো যায় না
   - গতি কম (প্রায় 10 Mbps), একসাথে প্রায় 8 জন

  লাগবে: Arduino-ESP32 core 3.x (NAPT সাপোর্ট), বোর্ড: ESP32 Dev Module, Partition: Default
*/

#include <WiFi.h>
#include <WiFiUdp.h>
#include <time.h>
#include <WebServer.h>
#include <LittleFS.h>
#include <Preferences.h>
#include <esp_wifi.h>
#if ESP_ARDUINO_VERSION_MAJOR < 3
#error "This sketch needs ESP32 Arduino core 3.x or newer (NAPT). Update it from Boards Manager."
#endif
#include "lwip/netif.h"
#include "lwip/etharp.h"
#include "lwip/tcpip.h"

// ================= মূল সেটিংস =================
const char* AP_SSID     = "Free WiFi Zone";
const char* AP_PASSWORD = "";            // ফাঁকা = Open
const int   AP_CHANNEL  = 6;
const int   MAX_CLIENTS = 8;

// রাউটারের Wi-Fi (ইন্টারনেটের উৎস) - পরে /admin থেকেও বদলানো যায়
const char* STA_SSID_DEF = "YourRouterSSID";
const char* STA_PASS_DEF = "YourRouterPassword";

const char* ADMIN_USER  = "admin";
const char* ADMIN_PASS  = "abtkFKaLmGGEnW";   // admin password
const char* SMS_KEY     = "T82GsUrCm57ZDQeKRj";   // SMS forwarder secret key

const size_t MAX_BANNER_BYTES = 120000;
const char* TZ_POSIX = "<+06>-6";   // Asia/Dhaka
const int   TZ_OFFSET_SEC = 6 * 3600;
// ==============================================

#define MAX_SESSIONS 30
#define NUM_PKGS 7

struct Pkg { const char* name; uint32_t secs; int defPrice; };
const Pkg PKGS[NUM_PKGS] = {
  {"10 মিনিট", 600,      5},
  {"30 মিনিট", 1800,     10},
  {"1 ঘন্টা",  3600,     15},
  {"1 দিন",    86400,    40},
  {"2 দিন",    172800,   70},
  {"15 দিন",   1296000,  350},
  {"1 মাস",    2592000,  600}
};
int price[NUM_PKGS];

IPAddress apIP(10, 10, 10, 1);   // রাউটারের নেটওয়ার্কের সাথে না মিললেই হল
IPAddress netMsk(255, 255, 255, 0);

WebServer server(80);
Preferences prefs;

const char* USERS_FILE    = "/users.csv";
const char* VOUCHERS_FILE = "/vouchers.txt";   // CODE,state,pkg
const char* PAYMENTS_FILE = "/payments.txt";   // TRX,state,amount,src
const char* SESSIONS_FILE = "/sessions.txt";   // MAC,remainingSec
const char* BANNER_FILE   = "/banner.bin";
const char* BANNER_TMP    = "/banner.tmp";

String cfgTitle, cfgNote, cfgAd, cfgColor, cfgMime, cfgBkash, cfgNagad, cfgMember, cfgSmsMac, cfgStaSsid, cfgStaPass;
int cfgFreeMin = 30;

void loadConfig() {
  prefs.begin("zone", true);
  cfgTitle  = prefs.getString("title", "আমাদের Hotspot Zone-এ স্বাগতম");
  cfgNote   = prefs.getString("note",  "প্রতিদিন ফ্রি সময় নিন, অথবা প্যাকেজ কিনুন, অথবা ভাউচার কোড দিন।");
  cfgAd     = prefs.getString("ad", "");
  cfgColor  = prefs.getString("color", "#22c55e");
  cfgMime   = prefs.getString("mime", "image/jpeg");
  cfgBkash  = prefs.getString("bkash", "");
  cfgNagad  = prefs.getString("nagad", "");
  cfgMember = prefs.getString("member", "আপনার সময় শেষ না হওয়া পর্যন্ত ইন্টারনেট চালিয়ে যান।");
  cfgSmsMac = prefs.getString("smsmac", "");
  cfgStaSsid = prefs.getString("stassid", STA_SSID_DEF);
  cfgStaPass = prefs.getString("stapass", STA_PASS_DEF);
  cfgFreeMin = prefs.getInt("freemin", 30);
  for (int i = 0; i < NUM_PKGS; i++) price[i] = prefs.getInt(("p" + String(i)).c_str(), PKGS[i].defPrice);
  prefs.end();
}

bool validColor(const String& c) {
  if (c.length() != 7 || c[0] != '#') return false;
  for (int i = 1; i < 7; i++) if (!isxdigit((unsigned char)c[i])) return false;
  return true;
}

// ================= হেল্পার =================
String htmlEscape(String s) {
  s.replace("&", "&amp;"); s.replace("<", "&lt;");
  s.replace(">", "&gt;");  s.replace("\"", "&quot;");
  return s;
}

String cleanField(String s, size_t maxLen) {
  s.trim();
  s.replace(",", " "); s.replace("\n", " "); s.replace("\r", " ");
  if (s.length() > maxLen) s = s.substring(0, maxLen);
  return s;
}

bool isAlnumA(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

String onlyAlnumUpper(const String& s, size_t maxLen) {
  String r;
  for (size_t i = 0; i < s.length() && r.length() < maxLen; i++) if (isAlnumA(s[i])) r += (char)toupper(s[i]);
  return r;
}

String fmtDuration(uint32_t s) {
  uint32_t d = s / 86400; s %= 86400;
  uint32_t h = s / 3600;  s %= 3600;
  uint32_t m = s / 60;
  String r;
  if (d) r += String(d) + " দিন ";
  if (h) r += String(h) + " ঘন্টা ";
  if (m || (!d && !h)) r += String(m) + " মিনিট";
  r.trim();
  return r;
}

String macStr(const uint8_t* m) {
  char b[18];
  snprintf(b, sizeof(b), "%02X:%02X:%02X:%02X:%02X:%02X", m[0], m[1], m[2], m[3], m[4], m[5]);
  return String(b);
}

bool parseMac(const String& s, uint8_t* m) {
  if (s.length() != 17) return false;
  for (int i = 0; i < 6; i++) m[i] = (uint8_t)strtol(s.substring(i * 3, i * 3 + 2).c_str(), NULL, 16);
  return true;
}

void redirectTo(const String& path) {
  server.sendHeader("Location", path, true);
  server.send(302, "text/plain", "");
}

void redirectToPortal() { redirectTo(String("http://") + apIP.toString() + "/"); }

bool requireAuth() {
  if (!server.authenticate(ADMIN_USER, ADMIN_PASS)) { server.requestAuthentication(); return false; }
  return true;
}

// ক্লায়েন্টের IP থেকে MAC বের করা (lwIP ARP টেবিল থেকে, সব core ভার্সনে চলে)
bool getClientMac(IPAddress ip, uint8_t* mac) {
  ip4_addr_t target;
  target.addr = (uint32_t)ip;
  bool found = false;
  LOCK_TCPIP_CORE();
  struct netif* n;
  NETIF_FOREACH(n) {
    struct eth_addr* eth = nullptr;
    const ip4_addr_t* ipr = nullptr;
    if (etharp_find_addr(n, &target, &eth, &ipr) >= 0 && eth != nullptr) {
      memcpy(mac, eth->addr, 6);
      found = true;
      break;
    }
  }
  UNLOCK_TCPIP_CORE();
  return found;
}

bool currentMac(uint8_t* mac) { return getClientMac(server.client().remoteIP(), mac); }

// ডিভাইসকে Wi-Fi থেকে কেটে দেওয়া (মেয়াদ শেষ হলে)
void kickMac(const uint8_t* mac) {
  uint16_t aid = 0;
  if (esp_wifi_ap_get_sta_aid(mac, &aid) == ESP_OK && aid) esp_wifi_deauth_sta(aid);
}

// ================= ফাইল রেকর্ড (ভাউচার/পেমেন্ট) =================
// লাইন ফরম্যাট: KEY,state,rest
bool lookupRecord(const char* file, const String& key, String& state, String& rest) {
  File f = LittleFS.open(file, "r");
  if (!f) return false;
  bool found = false;
  while (f.available()) {
    String l = f.readStringUntil('\n'); l.trim();
    int c1 = l.indexOf(','); if (c1 < 0) continue;
    int c2 = l.indexOf(',', c1 + 1); if (c2 < 0) continue;
    if (l.substring(0, c1) == key) { state = l.substring(c1 + 1, c2); rest = l.substring(c2 + 1); found = true; break; }
  }
  f.close();
  return found;
}

bool claimRecord(const char* file, const String& key) {
  File f = LittleFS.open(file, "r");
  if (!f) return false;
  String out; bool done = false;
  while (f.available()) {
    String l = f.readStringUntil('\n'); l.trim();
    if (!l.length()) continue;
    int c1 = l.indexOf(','); int c2 = (c1 >= 0) ? l.indexOf(',', c1 + 1) : -1;
    if (!done && c1 > 0 && c2 > 0 && l.substring(0, c1) == key && l.substring(c1 + 1, c2) == "0") {
      out += key + ",1," + l.substring(c2 + 1) + "\n"; done = true;
    } else out += l + "\n";
  }
  f.close();
  if (done) { File w = LittleFS.open(file, "w"); if (w) { w.print(out); w.close(); } }
  return done;
}

String tailOf(const char* file, size_t maxBytes) {
  File f = LittleFS.open(file, "r");
  if (!f) return "";
  if (f.size() > maxBytes) f.seek(f.size() - maxBytes);
  String s = f.readString(); f.close();
  return s;
}

int countLines(const char* file) {
  File f = LittleFS.open(file, "r");
  if (!f) return 0;
  int n = 0; while (f.available()) if (f.read() == '\n') n++;
  f.close(); return n;
}

// ================= ভাউচার =================
void generateVouchers(int n, int pkg) {
  const char* chars = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
  const int len = strlen(chars);
  File f = LittleFS.open(VOUCHERS_FILE, "a");
  if (!f) return;
  for (int i = 0; i < n; i++) {
    String code; for (int k = 0; k < 6; k++) code += chars[esp_random() % len];
    f.print(code + ",0," + String(pkg) + "\n");
  }
  f.close();
}

void voucherStats(int& total, int& unused, String& list) {
  total = 0; unused = 0; list = "";
  File f = LittleFS.open(VOUCHERS_FILE, "r");
  if (!f) return;
  while (f.available()) {
    String l = f.readStringUntil('\n'); l.trim();
    if (!l.length()) continue;
    total++;
    int c1 = l.indexOf(','), c2 = l.indexOf(',', c1 + 1);
    if (c1 > 0 && c2 > 0 && l.substring(c1 + 1, c2) == "0") {
      unused++;
      if (unused <= 100) {
        int p = l.substring(c2 + 1).toInt();
        if (p < 0 || p >= NUM_PKGS) p = 0;
        list += l.substring(0, c1) + "  (" + PKGS[p].name + ")\n";
      }
    }
  }
  f.close();
}

// ================= পেমেন্ট (SMS) =================
bool addPayment(const String& trx, int amount, const String& src) {
  String st, rest;
  if (lookupRecord(PAYMENTS_FILE, trx, st, rest)) return false;  // ডুপ্লিকেট
  File f = LittleFS.open(PAYMENTS_FILE, "a");
  if (!f) return false;
  f.print(trx + ",0," + String(amount) + "," + src + "\n");
  f.close();
  return true;
}

String extractTrx(const String& text) {
  String low = text; low.toLowerCase();
  const char* keys[] = {"trxid", "txnid", "trx id", "txn id", "transaction id", "transactionid"};
  for (int k = 0; k < 6; k++) {
    int i = low.indexOf(keys[k]);
    if (i < 0) continue;
    i += strlen(keys[k]);
    while (i < (int)text.length() && !isAlnumA(text[i])) i++;
    String t;
    while (i < (int)text.length() && isAlnumA(text[i])) t += text[i++];
    if (t.length() >= 6) { t.toUpperCase(); return t; }
  }
  return "";
}

int extractAmount(const String& text) {
  String low = text; low.toLowerCase();
  int pos = 0;
  while (true) {
    int p = low.indexOf("tk", pos);
    if (p < 0) return 0;
    int j = p + 2;
    while (j < (int)low.length() && (low[j] == ' ' || low[j] == ':' || low[j] == '.')) j++;
    if (j < (int)low.length() && low[j] >= '0' && low[j] <= '9') {
      String num;
      while (j < (int)low.length() && ((low[j] >= '0' && low[j] <= '9') || low[j] == '.' || low[j] == ',')) {
        if (low[j] != ',') num += low[j];
        j++;
      }
      return (int)(num.toFloat() + 0.5f);
    }
    pos = p + 2;
  }
}

void handleSms() {
  if (server.arg("key") != SMS_KEY) { server.send(403, "text/plain", "ERR key"); return; }
  uint8_t mac[6];
  if (!cfgSmsMac.length()) { server.send(403, "text/plain", "ERR sms phone not registered"); return; }
  if (!currentMac(mac) || macStr(mac) != cfgSmsMac) { server.send(403, "text/plain", "ERR wrong phone"); return; }

  String text = server.arg("text");
  String low = text; low.toLowerCase();
  if (low.indexOf("receive") < 0) { server.send(200, "text/plain", "IGNORED (not a received-money sms)"); return; }

  String trx = extractTrx(text);
  int amount = extractAmount(text);
  if (!trx.length() || amount <= 0) { server.send(400, "text/plain", "ERR parse"); return; }

  String src = server.arg("from"); src = cleanField(src, 12);
  if (!src.length()) src = (low.indexOf("nagad") >= 0 || low.indexOf("txnid") >= 0) ? "nagad" : "bkash";

  if (addPayment(trx, amount, src)) { server.send(200, "text/plain", "OK"); }
  else server.send(200, "text/plain", "DUP");
}

// ================= সেশন (সময়) =================
struct Session { bool used; uint8_t mac[6]; uint32_t remaining; };
Session sessions[MAX_SESSIONS];

int findSession(const uint8_t* mac) {
  for (int i = 0; i < MAX_SESSIONS; i++) if (sessions[i].used && memcmp(sessions[i].mac, mac, 6) == 0) return i;
  return -1;
}
int freeSlot() { for (int i = 0; i < MAX_SESSIONS; i++) if (!sessions[i].used) return i; return -1; }

void saveSessions() {
  File f = LittleFS.open(SESSIONS_FILE, "w");
  if (!f) return;
  for (int i = 0; i < MAX_SESSIONS; i++) if (sessions[i].used) f.print(macStr(sessions[i].mac) + "," + String(sessions[i].remaining) + "\n");
  f.close();
}

void loadSessions() {
  memset(sessions, 0, sizeof(sessions));
  File f = LittleFS.open(SESSIONS_FILE, "r");
  if (!f) return;
  int i = 0;
  while (f.available() && i < MAX_SESSIONS) {
    String l = f.readStringUntil('\n'); l.trim();
    int c = l.indexOf(','); if (c != 17) continue;
    uint8_t m[6]; if (!parseMac(l.substring(0, 17), m)) continue;
    uint32_t rem = (uint32_t)l.substring(c + 1).toInt();
    if (rem == 0) continue;
    sessions[i].used = true; memcpy(sessions[i].mac, m, 6); sessions[i].remaining = rem; i++;
  }
  f.close();
}

bool grantTime(const uint8_t* mac, uint32_t secs) {
  int i = findSession(mac);
  if (i < 0) { i = freeSlot(); if (i < 0) return false; sessions[i].used = true; memcpy(sessions[i].mac, mac, 6); sessions[i].remaining = 0; }
  sessions[i].remaining += secs;
  saveSessions();
  return true;
}

bool hasAccess(const uint8_t* mac) {
  int i = findSession(mac);
  return i >= 0 && sessions[i].remaining > 0;
}

bool authorizedNow() { uint8_t mac[6]; return currentMac(mac) && hasAccess(mac); }

uint32_t remainingFor(const uint8_t* mac) { int i = findSession(mac); return i >= 0 ? sessions[i].remaining : 0; }

void tickSessions() {
  static uint32_t last = 0, lastSave = 0;
  uint32_t now = millis();
  if (now - last >= 1000) {
    uint32_t steps = (now - last) / 1000;
    last += steps * 1000;
    bool changed = false;
    for (int i = 0; i < MAX_SESSIONS; i++) {
      if (!sessions[i].used) continue;
      if (sessions[i].remaining <= steps) { kickMac(sessions[i].mac); sessions[i].used = false; sessions[i].remaining = 0; changed = true; }
      else sessions[i].remaining -= steps;
    }
    if (changed) saveSessions();
  }
  if (now - lastSave >= 300000UL) { lastSave = now; saveSessions(); }  // প্রতি ৫ মিনিটে বাকি সময় সেভ
}

// ভুল চেষ্টার সীমা (৫ বার ভুল হলে ৫ মিনিট ব্লক)
struct Fail { uint8_t mac[6]; uint8_t n; uint32_t until; bool used; };
Fail fails[12];
int failNext = 0;

int findFail(const uint8_t* mac) { for (int i = 0; i < 12; i++) if (fails[i].used && memcmp(fails[i].mac, mac, 6) == 0) return i; return -1; }

bool isLocked(const uint8_t* mac) {
  int i = findFail(mac);
  if (i < 0) return false;
  if (fails[i].n >= 5) { if (millis() >= fails[i].until) { fails[i].n = 0; return false; } return true; }
  return false;
}

void addFail(const uint8_t* mac) {
  int i = findFail(mac);
  if (i < 0) { i = failNext; failNext = (failNext + 1) % 12; fails[i].used = true; memcpy(fails[i].mac, mac, 6); fails[i].n = 0; }
  fails[i].n++;
  if (fails[i].n >= 5) fails[i].until = millis() + 300000UL;
}

void clearFail(const uint8_t* mac) { int i = findFail(mac); if (i >= 0) fails[i].n = 0; }

void saveUser(const String& name, const String& phone, const String& via, int pkg) {
  File f = LittleFS.open(USERS_FILE, "a");
  if (!f) return;
  f.print(name + "," + phone + "," + via + "," + String(PKGS[pkg].name) + "," + String(millis() / 1000) + "\n");
  f.close();
}

// ================= আপস্ট্রিম কানেকশন =================
void connectUpstream(bool wait) {
  if (!cfgStaSsid.length()) return;
  WiFi.begin(cfgStaSsid.c_str(), cfgStaPass.c_str());
  if (!wait) return;
  uint32_t t = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t < 15000) delay(250);
  if (WiFi.status() == WL_CONNECTED) Serial.println("Upstream OK " + WiFi.localIP().toString());
  else Serial.println("Upstream FAILED (check /admin)");
}

void upstreamWatchdog() {
  static uint32_t last = 0;
  if (millis() - last < 10000) return;
  last = millis();
  if (cfgStaSsid.length() && WiFi.status() != WL_CONNECTED) WiFi.reconnect();
}

String upstreamStatusHtml() {
  String r = "<p>রাউটার কানেকশন: <b>";
  if (WiFi.status() == WL_CONNECTED) r += "যুক্ত, IP " + WiFi.localIP().toString() + ", সিগন্যাল " + String(WiFi.RSSI()) + " dBm";
  else r += "যুক্ত নয়";
  r += "</b></p>";
  return r;
}

// ================= DNS প্রক্সি (গেট) =================
WiFiUDP dnsUdp, dnsUp;
struct Pend { bool used; uint16_t nid; uint16_t oid; IPAddress ip; uint16_t port; };
Pend pend[32];
int pendNext = 0;
uint16_t dnsCounter = 1;
uint8_t dnsBuf[1232], dnsOut[1300];

void dnsBegin() {
  memset(pend, 0, sizeof(pend));
  dnsUdp.begin(53);
  dnsUp.begin(53053);
}

bool inApSubnet(IPAddress ip) {
  return ((uint32_t)ip & (uint32_t)netMsk) == ((uint32_t)apIP & (uint32_t)netMsk);
}

// সেশনহীন ডিভাইসকে পোর্টালের IP দিয়ে উত্তর
int buildCaptiveReply(const uint8_t* q, int len, uint8_t* out) {
  if (len < 17 || q[4] != 0 || q[5] != 1) return 0;
  int qEnd = 12;
  while (qEnd < len && q[qEnd] != 0) qEnd += q[qEnd] + 1;
  qEnd += 5;
  if (qEnd > len) return 0;
  uint16_t qtype = (q[qEnd - 4] << 8) | q[qEnd - 3];
  memcpy(out, q, qEnd);
  out[2] = 0x81; out[3] = 0x80;
  out[4] = 0; out[5] = 1;
  out[6] = 0; out[7] = (qtype == 1) ? 1 : 0;
  out[8] = 0; out[9] = 0; out[10] = 0; out[11] = 0;
  int n = qEnd;
  if (qtype == 1) {
    out[n++] = 0xC0; out[n++] = 0x0C;
    out[n++] = 0; out[n++] = 1;
    out[n++] = 0; out[n++] = 1;
    out[n++] = 0; out[n++] = 0; out[n++] = 0; out[n++] = 10;
    out[n++] = 0; out[n++] = 4;
    out[n++] = apIP[0]; out[n++] = apIP[1]; out[n++] = apIP[2]; out[n++] = apIP[3];
  }
  return n;
}

void dnsLoop() {
  int sz = dnsUdp.parsePacket();
  if (sz > 0) {
    IPAddress cip = dnsUdp.remoteIP();
    uint16_t cport = dnsUdp.remotePort();
    int len = dnsUdp.read(dnsBuf, sizeof(dnsBuf));
    if (len >= 12 && inApSubnet(cip)) {
      uint8_t mac[6];
      bool allowed = getClientMac(cip, mac) && hasAccess(mac);
      if (allowed && WiFi.status() == WL_CONNECTED) {
        IPAddress up = WiFi.dnsIP(0);
        if ((uint32_t)up == 0) up = IPAddress(8, 8, 8, 8);
        int slot = pendNext;
        pendNext = (pendNext + 1) % 32;
        pend[slot].used = true;
        pend[slot].nid = ++dnsCounter;
        pend[slot].oid = (dnsBuf[0] << 8) | dnsBuf[1];
        pend[slot].ip = cip;
        pend[slot].port = cport;
        dnsBuf[0] = pend[slot].nid >> 8;
        dnsBuf[1] = pend[slot].nid & 0xFF;
        dnsUp.beginPacket(up, 53);
        dnsUp.write(dnsBuf, len);
        dnsUp.endPacket();
      } else {
        int n = buildCaptiveReply(dnsBuf, len, dnsOut);
        if (n > 0) {
          dnsUdp.beginPacket(cip, cport);
          dnsUdp.write(dnsOut, n);
          dnsUdp.endPacket();
        }
      }
    }
  }

  sz = dnsUp.parsePacket();
  if (sz > 0) {
    int len = dnsUp.read(dnsBuf, sizeof(dnsBuf));
    if (len >= 12) {
      uint16_t id = (dnsBuf[0] << 8) | dnsBuf[1];
      for (int i = 0; i < 32; i++) {
        if (pend[i].used && pend[i].nid == id) {
          dnsBuf[0] = pend[i].oid >> 8;
          dnsBuf[1] = pend[i].oid & 0xFF;
          dnsUdp.beginPacket(pend[i].ip, pend[i].port);
          dnsUdp.write(dnsBuf, len);
          dnsUdp.endPacket();
          pend[i].used = false;
          break;
        }
      }
    }
  }
}

// ================= দৈনিক ফ্রি সময় =================
struct FreeRec { bool used; uint8_t mac[6]; uint32_t day; };
FreeRec freeRecs[200];
const char* FREE_FILE = "/free.txt";

bool timeOk() { return time(nullptr) > 1700000000; }
uint32_t todayNum() { return (uint32_t)((time(nullptr) + TZ_OFFSET_SEC) / 86400); }

void saveFree() {
  if (!timeOk()) return;
  uint32_t today = todayNum();
  File f = LittleFS.open(FREE_FILE, "w");
  if (!f) return;
  for (int i = 0; i < 200; i++)
    if (freeRecs[i].used && freeRecs[i].day == today) f.print(macStr(freeRecs[i].mac) + "," + String(freeRecs[i].day) + "\n");
  f.close();
}

void loadFree() {
  memset(freeRecs, 0, sizeof(freeRecs));
  File f = LittleFS.open(FREE_FILE, "r");
  if (!f) return;
  int i = 0;
  while (f.available() && i < 200) {
    String l = f.readStringUntil('\n'); l.trim();
    if (l.length() < 19 || l[17] != ',') continue;
    uint8_t m[6]; if (!parseMac(l.substring(0, 17), m)) continue;
    freeRecs[i].used = true; memcpy(freeRecs[i].mac, m, 6);
    freeRecs[i].day = (uint32_t)l.substring(18).toInt(); i++;
  }
  f.close();
}

int findFree(const uint8_t* mac) {
  for (int i = 0; i < 200; i++) if (freeRecs[i].used && memcmp(freeRecs[i].mac, mac, 6) == 0) return i;
  return -1;
}

bool freeClaimedToday(const uint8_t* mac) {
  int i = findFree(mac);
  return i >= 0 && freeRecs[i].day == todayNum();
}

int freeUsedToday() {
  if (!timeOk()) return 0;
  int n = 0; uint32_t t = todayNum();
  for (int i = 0; i < 200; i++) if (freeRecs[i].used && freeRecs[i].day == t) n++;
  return n;
}

bool claimFree(const uint8_t* mac) {
  if (cfgFreeMin <= 0 || !timeOk()) return false;
  uint32_t today = todayNum();
  int i = findFree(mac);
  if (i >= 0 && freeRecs[i].day == today) return false;
  if (i < 0) {
    for (int k = 0; k < 200; k++) if (!freeRecs[k].used || freeRecs[k].day != today) { i = k; break; }
    if (i < 0) return false;
    freeRecs[i].used = true; memcpy(freeRecs[i].mac, mac, 6);
  }
  if (!grantTime(mac, (uint32_t)cfgFreeMin * 60)) return false;
  freeRecs[i].day = today;
  saveFree();
  return true;
}

String freeStatusHtml() {
  String r = "<p>সময় (NTP): <b>";
  r += timeOk() ? "সিঙ্ক হয়েছে" : "সিঙ্ক হয়নি";
  r += "</b> | আজ ফ্রি নিয়েছে: <b>" + String(freeUsedToday()) + "</b> জন</p>";
  return r;
}

// ================= পেজ =================
String pageHead(const String& title, bool wide = false) {
  String h = F("<!DOCTYPE html><html lang='bn'><head><meta charset='UTF-8'>"
               "<meta name='viewport' content='width=device-width,initial-scale=1'><title>");
  h += htmlEscape(title);
  h += F("</title><style>:root{--c:");
  h += cfgColor;
  h += F("}body{margin:0;font-family:sans-serif;background:#0f172a;color:#e2e8f0;"
         "display:flex;min-height:100vh;align-items:flex-start;justify-content:center;padding:16px}"
         ".card{background:#1e293b;border-radius:16px;padding:22px;width:100%;max-width:");
  h += wide ? "560px" : "380px";
  h += F(";box-shadow:0 10px 30px rgba(0,0,0,.4);margin:auto}"
         "h2{margin:0 0 8px;font-size:22px}h3{margin:20px 0 8px;font-size:17px;color:var(--c)}"
         "p{color:#94a3b8;margin:0 0 14px;line-height:1.5}"
         "img.banner{width:100%;border-radius:12px;margin-bottom:14px;display:block}"
         "input[type=text],input[type=tel],input[type=number],select{width:100%;"
         "box-sizing:border-box;padding:12px;margin-bottom:10px;border-radius:10px;"
         "border:1px solid #334155;background:#0f172a;color:#e2e8f0;font-size:16px}"
         "input[type=color]{width:60px;height:40px;border:0;background:none;margin-bottom:10px}"
         "label{display:block;margin:6px 0;color:#cbd5e1;font-size:15px}"
         "button{width:100%;padding:13px;border:0;border-radius:10px;background:var(--c);"
         "color:#fff;font-size:16px;font-weight:bold;margin-top:4px}"
         "button.red{background:#ef4444}button.sm{width:auto;padding:6px 10px;font-size:13px;margin:0}"
         "pre{white-space:pre-wrap;word-break:break-all;font-size:13px;background:#0f172a;"
         "padding:12px;border-radius:10px;max-height:240px;overflow:auto}"
         ".ad{margin-top:16px;padding:12px;border-radius:10px;background:#0f172a;"
         "border:1px dashed var(--c);text-align:center}"
         ".err{background:#7f1d1d;color:#fecaca;padding:10px;border-radius:10px;margin-bottom:12px}"
         ".ok{background:#14532d;color:#bbf7d0;padding:10px;border-radius:10px;margin-bottom:12px}"
         ".row{display:flex;justify-content:space-between;align-items:center;gap:8px;margin:6px 0;font-size:14px}"
         "a{color:var(--c)}</style></head><body><div class='card'>");
  return h;
}
String pageFoot() { return F("</div></body></html>"); }

void sendPortalPage(const String& error = "") {
  String h = pageHead("WiFi Zone");
  if (LittleFS.exists(BANNER_FILE)) h += F("<img class='banner' src='/banner' alt=''>");
  h += "<h2>" + htmlEscape(cfgTitle) + "</h2><p>" + htmlEscape(cfgNote) + "</p>";
  if (error.length()) h += "<div class='err'>" + htmlEscape(error) + "</div>";

  if (cfgFreeMin > 0) {
    uint8_t fm[6];
    bool have = currentMac(fm);
    if (!timeOk()) h += F("<div class='ad'>ফ্রি সময় চালু হচ্ছে... কিছুক্ষণ পর পেজ রিফ্রেশ করুন।</div>");
    else if (have && freeClaimedToday(fm)) h += F("<div class='ad'>আজকের ফ্রি সময় নেওয়া হয়ে গেছে। কাল আবার নিতে পারবেন।</div>");
    else h += "<form method='POST' action='/free'><button type='submit'>🎁 আজকের " + String(cfgFreeMin) + " মিনিট ফ্রি নিন</button></form><p style='text-align:center;margin:10px 0'>অথবা প্যাকেজ কিনুন</p>";
  }
  h += F("<form method='POST' action='/buy'>"
         "<input type='text' name='name' placeholder='আপনার নাম' required maxlength='40'>"
         "<input type='tel' name='phone' placeholder='মোবাইল নম্বর' required maxlength='15'>");

  if (cfgBkash.length() || cfgNagad.length()) {
    h += F("<h3>প্যাকেজ কিনুন</h3>");
    for (int i = 0; i < NUM_PKGS; i++) {
      if (price[i] <= 0) continue;
      h += "<label><input type='radio' name='pkg' value='" + String(i) + "'" + (i == 2 ? " checked" : "") + "> " +
           String(PKGS[i].name) + " : " + String(price[i]) + " টাকা</label>";
    }
    h += F("<p style='margin-top:10px'>দাম অনুযায়ী Send Money করুন:<br>");
    if (cfgBkash.length()) h += "bKash: <b>" + htmlEscape(cfgBkash) + "</b><br>";
    if (cfgNagad.length()) h += "Nagad: <b>" + htmlEscape(cfgNagad) + "</b><br>";
    h += F("তারপর নিচে TrxID দিন।</p>"
           "<input type='text' name='trx' placeholder='TrxID' maxlength='20' style='text-transform:uppercase'>");
  }

  h += F("<h3>অথবা ভাউচার কোড</h3>"
         "<input type='text' name='code' placeholder='ভাউচার কোড' maxlength='10' style='text-transform:uppercase'>"
         "<button type='submit'>কানেক্ট করুন</button></form>");
  if (cfgAd.length()) h += "<div class='ad'>" + htmlEscape(cfgAd) + "</div>";
  h += pageFoot();
  server.send(200, "text/html; charset=utf-8", h);
}

void handlePortal() {
  if (authorizedNow()) { redirectTo("/zone"); return; }
  sendPortalPage();
}

void handleBanner() {
  File f = LittleFS.open(BANNER_FILE, "r");
  if (!f) { server.send(404, "text/plain", "no banner"); return; }
  server.sendHeader("Cache-Control", "max-age=300");
  server.streamFile(f, cfgMime);
  f.close();
}

void handleZone() {
  uint8_t mac[6];
  if (!currentMac(mac) || !hasAccess(mac)) { redirectTo("/"); return; }
  String h = pageHead("Zone");
  if (LittleFS.exists(BANNER_FILE)) h += F("<img class='banner' src='/banner' alt=''>");
  h += F("<h2>স্বাগতম</h2><div class='ok'>আপনার বাকি সময়: <b>");
  h += fmtDuration(remainingFor(mac));
  h += F("</b></div>");
  h += "<p>" + htmlEscape(cfgMember) + "</p>";
  if (cfgAd.length()) h += "<div class='ad'>" + htmlEscape(cfgAd) + "</div>";
  h += pageFoot();
  server.send(200, "text/html; charset=utf-8", h);
}

void handleFree() {
  uint8_t mac[6];
  if (!currentMac(mac)) { sendPortalPage("ডিভাইস শনাক্ত করা যায়নি। Wi-Fi বন্ধ করে আবার কানেক্ট করুন।"); return; }
  if (cfgFreeMin <= 0) { sendPortalPage("ফ্রি সময় এখন চালু নেই।"); return; }
  if (!timeOk()) { sendPortalPage("সময় সিঙ্ক হচ্ছে, কিছুক্ষণ পর আবার চেষ্টা করুন।"); return; }
  if (findSession(mac) < 0 && freeSlot() < 0) { sendPortalPage("এই মুহূর্তে নতুন ডিভাইস নেওয়া যাচ্ছে না। পরে চেষ্টা করুন।"); return; }
  if (freeClaimedToday(mac)) { sendPortalPage("আজকের ফ্রি সময় নেওয়া হয়ে গেছে। কাল আবার নিতে পারবেন।"); return; }
  if (!claimFree(mac)) { sendPortalPage("ফ্রি সময় দেওয়া যায়নি, আবার চেষ্টা করুন।"); return; }

  File f = LittleFS.open(USERS_FILE, "a");
  if (f) { f.print("-,-,FREE:" + macStr(mac) + "," + String(cfgFreeMin) + " মিনিট ফ্রি," + String(millis() / 1000) + "\n"); f.close(); }

  String h = pageHead("ফ্রি সময়");
  h += "<h2>ফ্রি সময় চালু!</h2><div class='ok'>" + String(cfgFreeMin) + " মিনিট ফ্রি যুক্ত হয়েছে। এই সময় শুধু আপনার ডিভাইসেই চলবে।</div>";
  h += F("<a href='/zone'><button type='button'>চালু করুন</button></a>");
  h += pageFoot();
  server.send(200, "text/html; charset=utf-8", h);
}

void handleBuy() {
  uint8_t mac[6];
  if (!currentMac(mac)) { sendPortalPage("ডিভাইস শনাক্ত করা যায়নি। Wi-Fi বন্ধ করে আবার কানেক্ট করুন।"); return; }
  if (isLocked(mac)) { sendPortalPage("অনেকবার ভুল চেষ্টা হয়েছে। ৫ মিনিট পর আবার চেষ্টা করুন।"); return; }
  if (findSession(mac) < 0 && freeSlot() < 0) { sendPortalPage("এই মুহূর্তে নতুন ডিভাইস নেওয়া যাচ্ছে না। পরে চেষ্টা করুন।"); return; }

  String name = cleanField(server.arg("name"), 40);
  String phone = cleanField(server.arg("phone"), 15);
  String code = onlyAlnumUpper(server.arg("code"), 10);
  String trx = onlyAlnumUpper(server.arg("trx"), 20);
  if (!name.length() || !phone.length()) { sendPortalPage("নাম ও মোবাইল নম্বর দিন।"); return; }

  int pkg = -1; String via;

  if (code.length()) {
    String st, rest;
    if (!lookupRecord(VOUCHERS_FILE, code, st, rest) || st != "0") {
      addFail(mac); sendPortalPage("ভাউচার কোড ভুল অথবা আগেই ব্যবহার হয়ে গেছে।"); return;
    }
    pkg = rest.toInt();
    if (pkg < 0 || pkg >= NUM_PKGS) pkg = 0;
    claimRecord(VOUCHERS_FILE, code);
    via = "V:" + code;
  } else if (trx.length()) {
    int p = server.arg("pkg").toInt();
    if (p < 0 || p >= NUM_PKGS || price[p] <= 0) { sendPortalPage("একটা প্যাকেজ বেছে নিন।"); return; }
    String st, rest;
    if (!lookupRecord(PAYMENTS_FILE, trx, st, rest)) {
      addFail(mac); sendPortalPage("এই TrxID এর পেমেন্ট এখনো পাইনি। TrxID ঠিক আছে কিনা দেখুন, ১ মিনিট পর আবার চেষ্টা করুন।"); return;
    }
    if (st != "0") { addFail(mac); sendPortalPage("এই TrxID আগেই ব্যবহার হয়ে গেছে।"); return; }
    int amount = rest.toInt();
    if (amount < price[p]) { sendPortalPage("আপনি " + String(amount) + " টাকা পাঠিয়েছেন, কিন্তু এই প্যাকেজের দাম " + String(price[p]) + " টাকা।"); return; }
    claimRecord(PAYMENTS_FILE, trx);
    pkg = p; via = "T:" + trx;
  } else {
    sendPortalPage("TrxID অথবা ভাউচার কোড দিন।"); return;
  }

  grantTime(mac, PKGS[pkg].secs);
  clearFail(mac);
  saveUser(name, phone, via, pkg);

  String h = pageHead("ধন্যবাদ");
  h += "<h2>ধন্যবাদ, " + htmlEscape(name) + "!</h2><div class='ok'>" + String(PKGS[pkg].name) + " যুক্ত হয়েছে। এই সময় শুধু আপনার ডিভাইসেই চলবে।</div>";
  h += F("<a href='/zone'><button type='button'>চালু করুন</button></a>");
  h += pageFoot();
  server.send(200, "text/html; charset=utf-8", h);
}

// ================= অ্যাডমিন =================
void handleAdmin() {
  if (!requireAuth()) return;
  int vTotal, vUnused; String vList;
  voucherStats(vTotal, vUnused, vList);
  int active = 0; for (int i = 0; i < MAX_SESSIONS; i++) if (sessions[i].used) active++;

  server.setContentLength(CONTENT_LENGTH_UNKNOWN);
  server.send(200, "text/html; charset=utf-8", "");

  String h = pageHead("Admin", true);
  h += F("<h2>Admin প্যানেল</h2>");
  h += "<p>কানেক্টেড: <b>" + String(WiFi.softAPgetStationNum()) + "</b> | সক্রিয় সেশন: <b>" + String(active) +
       "</b> | মোট বিক্রি/ইউজার: <b>" + String(countLines(USERS_FILE)) + "</b></p>";
  h += upstreamStatusHtml();
  h += freeStatusHtml();
  server.sendContent(h);

  // সেটিংস
  h = F("<h3>সেটিংস ও দাম</h3><form method='POST' action='/admin/settings'>");
  h += "<label>টাইটেল</label><input type='text' name='title' maxlength='60' value='" + htmlEscape(cfgTitle) + "'>";
  h += "<label>নোট</label><input type='text' name='note' maxlength='120' value='" + htmlEscape(cfgNote) + "'>";
  h += "<label>বিজ্ঞাপন লেখা</label><input type='text' name='ad' maxlength='160' value='" + htmlEscape(cfgAd) + "'>";
  h += "<label>সদস্য-পেজের লেখা (পেমেন্টের পর যা দেখাবে)</label><input type='text' name='member' maxlength='200' value='" + htmlEscape(cfgMember) + "'>";
  h += "<label>bKash নম্বর (Send Money)</label><input type='tel' name='bkash' maxlength='15' value='" + htmlEscape(cfgBkash) + "'>";
  h += "<label>Nagad নম্বর (Send Money)</label><input type='tel' name='nagad' maxlength='15' value='" + htmlEscape(cfgNagad) + "'>";
  h += "<label>প্রতিদিন ফ্রি সময় (মিনিট, 0 = বন্ধ)</label><input type='number' name='freemin' min='0' max='600' value='" + String(cfgFreeMin) + "'>";
  h += "<label>থিম রং</label><input type='color' name='color' value='" + cfgColor + "'>";
  for (int i = 0; i < NUM_PKGS; i++) {
    h += "<label>" + String(PKGS[i].name) + " এর দাম (টাকা, 0 = বন্ধ)</label><input type='number' name='p" + String(i) +
         "' min='0' max='100000' value='" + String(price[i]) + "'>";
  }
  h += F("<button type='submit'>সেভ করুন</button></form>");
  server.sendContent(h);

  // রাউটার (আপস্ট্রিম) Wi-Fi
  h = F("<h3>রাউটার Wi-Fi (ইন্টারনেটের উৎস)</h3><form method='POST' action='/admin/sta'>"
        "<label>রাউটারের Wi-Fi নাম (SSID)</label>");
  h += "<input type='text' name='ssid' maxlength='32' value='" + htmlEscape(cfgStaSsid) + "'>";
  h += F("<label>পাসওয়ার্ড (ফাঁকা রাখলে আগেরটাই থাকবে)</label><input type='text' name='pass' maxlength='64'>"
         "<button type='submit'>কানেক্ট করুন</button></form>");
  server.sendContent(h);

  // ব্যানার
  h = F("<h3>ব্যানার ছবি</h3>");
  if (LittleFS.exists(BANNER_FILE)) h += F("<img class='banner' src='/banner' alt=''>");
  h += "<p>JPG/PNG, সর্বোচ্চ " + String(MAX_BANNER_BYTES / 1000) + "KB</p>";
  h += F("<form method='POST' action='/admin/banner' enctype='multipart/form-data'>"
         "<input type='file' name='banner' accept='image/*' required style='margin-bottom:10px;color:#e2e8f0'>"
         "<button type='submit'>আপলোড</button></form>"
         "<form method='POST' action='/admin/banner/delete'><button class='red'>ব্যানার মুছুন</button></form>");
  server.sendContent(h);

  // SMS ফোন
  h = F("<h3>অটো পেমেন্ট চেক (SMS ফোন)</h3>");
  h += "<p>রেজিস্টার্ড ফোন: <b>" + (cfgSmsMac.length() ? cfgSmsMac : String("এখনো নেই")) + "</b><br>"
       "যে ফোনে bKash/Nagad এর SMS আসে, সেই ফোন দিয়ে এই পেজ খুলে নিচের বাটন চাপুন। "
       "তারপর ওই ফোনের SMS ফরওয়ার্ডার অ্যাপে URL দিন: <b>http://10.10.10.1/sms</b> (POST, ফর্ম ফিল্ড: key, text)।</p>";
  h += F("<form method='POST' action='/admin/setsms'><button type='submit'>এই ডিভাইসকে SMS ফোন করুন</button></form>");
  h += F("<h3>পেমেন্ট লিস্ট (TrxID, 0=অব্যবহৃত 1=ব্যবহৃত, টাকা, মাধ্যম)</h3>");
  String pt = tailOf(PAYMENTS_FILE, 2500);
  h += "<pre>" + (pt.length() ? htmlEscape(pt) : String("এখনো নেই")) + "</pre>";
  h += F("<form method='POST' action='/admin/payment'>"
         "<input type='text' name='trx' placeholder='ম্যানুয়াল TrxID যোগ' maxlength='20'>"
         "<input type='number' name='amount' placeholder='টাকা' min='1' max='100000'>"
         "<button type='submit'>পেমেন্ট যোগ করুন</button></form>");
  server.sendContent(h);

  // ভাউচার
  h = "<h3>ভাউচার (মোট " + String(vTotal) + ", অব্যবহৃত " + String(vUnused) + ")</h3>";
  h += F("<form method='POST' action='/admin/vouchers'><select name='pkg'>");
  for (int i = 0; i < NUM_PKGS; i++) h += "<option value='" + String(i) + "'>" + String(PKGS[i].name) + "</option>";
  h += F("</select><input type='number' name='n' min='1' max='100' value='10'>"
         "<button type='submit'>ভাউচার তৈরি করুন</button></form>");
  h += "<pre>" + (vList.length() ? vList : String("অব্যবহৃত ভাউচার নেই")) + "</pre>";
  h += F("<form method='POST' action='/admin/vouchers/clear'><button class='red'>সব ভাউচার মুছুন</button></form>");
  server.sendContent(h);

  // সেশন
  h = F("<h3>সক্রিয় সেশন</h3>");
  for (int i = 0; i < MAX_SESSIONS; i++) {
    if (!sessions[i].used) continue;
    String m = macStr(sessions[i].mac);
    h += "<div class='row'><span>" + m + " : " + fmtDuration(sessions[i].remaining) + "</span>"
         "<form method='POST' action='/admin/revoke'><input type='hidden' name='mac' value='" + m +
         "'><button class='sm red'>বাতিল</button></form></div>";
  }
  if (!active) h += F("<p>কোনো সক্রিয় সেশন নেই</p>");
  server.sendContent(h);

  // ইউজার
  h = F("<h3>ইউজার লিস্ট (নাম, মোবাইল, মাধ্যম, প্যাকেজ, সেকেন্ড)</h3>");
  String u = tailOf(USERS_FILE, 3000);
  h += "<pre>" + (u.length() ? htmlEscape(u) : String("এখনো কেউ নেই")) + "</pre>";
  h += F("<a href='/admin/users.csv'>CSV ডাউনলোড</a>"
         "<form method='POST' action='/admin/clear' style='margin-top:10px'><button class='red'>ইউজার লিস্ট মুছুন</button></form>");
  h += pageFoot();
  server.sendContent(h);
  server.sendContent("");
}

void handleSettings() {
  if (!requireAuth()) return;
  String color = server.arg("color"); if (!validColor(color)) color = "#22c55e";
  prefs.begin("zone", false);
  prefs.putString("title", cleanField(server.arg("title"), 60));
  prefs.putString("note", cleanField(server.arg("note"), 120));
  prefs.putString("ad", cleanField(server.arg("ad"), 160));
  prefs.putString("member", cleanField(server.arg("member"), 200));
  prefs.putString("bkash", onlyAlnumUpper(server.arg("bkash"), 15));
  prefs.putString("nagad", onlyAlnumUpper(server.arg("nagad"), 15));
  prefs.putString("color", color);
  prefs.putInt("freemin", constrain(server.arg("freemin").toInt(), 0, 600));
  for (int i = 0; i < NUM_PKGS; i++) {
    int v = server.arg("p" + String(i)).toInt();
    if (v < 0) v = 0; if (v > 100000) v = 100000;
    prefs.putInt(("p" + String(i)).c_str(), v);
  }
  prefs.end();
  loadConfig();
  redirectTo("/admin");
}

// ব্যানার আপলোড
File upFile; size_t upTotal = 0; bool upBad = false; String upMime = "image/jpeg";

void handleBannerUpload() {
  HTTPUpload& u = server.upload();
  if (u.status == UPLOAD_FILE_START) {
    upTotal = 0; upBad = !server.authenticate(ADMIN_USER, ADMIN_PASS);
    if (upBad) return;
    String fn = u.filename; fn.toLowerCase();
    if (fn.endsWith(".png")) upMime = "image/png";
    else if (fn.endsWith(".gif")) upMime = "image/gif";
    else if (fn.endsWith(".webp")) upMime = "image/webp";
    else upMime = "image/jpeg";
    upFile = LittleFS.open(BANNER_TMP, "w");
    if (!upFile) upBad = true;
  } else if (u.status == UPLOAD_FILE_WRITE) {
    if (upBad || !upFile) return;
    upTotal += u.currentSize;
    if (upTotal > MAX_BANNER_BYTES) { upBad = true; return; }
    upFile.write(u.buf, u.currentSize);
  } else if (u.status == UPLOAD_FILE_END) {
    if (upFile) upFile.close();
    if (!upBad && upTotal > 0) {
      LittleFS.remove(BANNER_FILE); LittleFS.rename(BANNER_TMP, BANNER_FILE);
      prefs.begin("zone", false); prefs.putString("mime", upMime); prefs.end();
      loadConfig();
    } else LittleFS.remove(BANNER_TMP);
  } else if (u.status == UPLOAD_FILE_ABORTED) {
    if (upFile) upFile.close();
    LittleFS.remove(BANNER_TMP);
  }
}

void handleSta() {
  if (!requireAuth()) return;
  prefs.begin("zone", false);
  prefs.putString("stassid", server.arg("ssid"));
  if (server.arg("pass").length()) prefs.putString("stapass", server.arg("pass"));
  prefs.end();
  loadConfig();
  WiFi.disconnect(false);
  connectUpstream(false);
  redirectTo("/admin");
}

void handleBannerDone()   { if (!requireAuth()) return; redirectTo("/admin"); }
void handleBannerDelete() { if (!requireAuth()) return; LittleFS.remove(BANNER_FILE); redirectTo("/admin"); }

void handleVouchers() {
  if (!requireAuth()) return;
  int n = server.arg("n").toInt(); if (n < 1) n = 1; if (n > 100) n = 100;
  int p = server.arg("pkg").toInt(); if (p < 0 || p >= NUM_PKGS) p = 0;
  generateVouchers(n, p);
  redirectTo("/admin");
}
void handleVouchersClear() { if (!requireAuth()) return; LittleFS.remove(VOUCHERS_FILE); redirectTo("/admin"); }

void handleSetSms() {
  if (!requireAuth()) return;
  uint8_t mac[6];
  if (currentMac(mac)) {
    prefs.begin("zone", false); prefs.putString("smsmac", macStr(mac)); prefs.end();
    loadConfig();
  }
  redirectTo("/admin");
}

void handleManualPayment() {
  if (!requireAuth()) return;
  String trx = onlyAlnumUpper(server.arg("trx"), 20);
  int amount = server.arg("amount").toInt();
  if (trx.length() >= 6 && amount > 0) addPayment(trx, amount, "manual");
  redirectTo("/admin");
}

void handleRevoke() {
  if (!requireAuth()) return;
  uint8_t mac[6];
  if (parseMac(server.arg("mac"), mac)) {
    int i = findSession(mac);
    if (i >= 0) { sessions[i].used = false; sessions[i].remaining = 0; saveSessions(); }
    kickMac(mac);
  }
  redirectTo("/admin");
}

void handleUsersCsv() {
  if (!requireAuth()) return;
  File f = LittleFS.open(USERS_FILE, "r");
  if (!f) { server.send(200, "text/csv", "name,phone,via,package,uptime_sec\n"); return; }
  server.sendHeader("Content-Disposition", "attachment; filename=users.csv");
  server.streamFile(f, "text/csv");
  f.close();
}
void handleUsersClear() { if (!requireAuth()) return; LittleFS.remove(USERS_FILE); redirectTo("/admin"); }

// ================= ক্যাপটিভ পোর্টাল ডিটেকশন =================
// অনুমোদিত ডিভাইসকে "সফল" রেসপন্স দেওয়া হয় যাতে পপআপ বন্ধ হয়ে যায়
void handleAndroidCheck() { if (authorizedNow()) server.send(204, "text/plain", ""); else redirectToPortal(); }
void handleIosCheck()     { if (authorizedNow()) server.send(200, "text/html", "<HTML><HEAD><TITLE>Success</TITLE></HEAD><BODY>Success</BODY></HTML>"); else redirectToPortal(); }
void handleWinConnect()   { if (authorizedNow()) server.send(200, "text/plain", "Microsoft Connect Test"); else redirectToPortal(); }
void handleWinNcsi()      { if (authorizedNow()) server.send(200, "text/plain", "Microsoft NCSI"); else redirectToPortal(); }
void handleNotFound()     { if (authorizedNow()) redirectTo("/zone"); else redirectToPortal(); }

// ================= setup / loop =================
void setup() {
  Serial.begin(115200);
  delay(300);

  if (!LittleFS.begin(true)) Serial.println("LittleFS mount failed");
  loadConfig();
  loadSessions();
  loadFree();

  WiFi.mode(WIFI_AP_STA);
  WiFi.setAutoReconnect(true);
  connectUpstream(true);
  configTzTime(TZ_POSIX, "pool.ntp.org", "time.cloudflare.com");
  if (cfgStaSsid == "YourRouterSSID") Serial.println("WARNING: set your router Wi-Fi in /admin or in STA_SSID_DEF");

  WiFi.softAPConfig(apIP, apIP, netMsk, IPAddress(0, 0, 0, 0), apIP);
  bool ok;
  if (strlen(AP_PASSWORD) >= 8) ok = WiFi.softAP(AP_SSID, AP_PASSWORD, AP_CHANNEL, 0, MAX_CLIENTS);
  else                          ok = WiFi.softAP(AP_SSID, nullptr, AP_CHANNEL, 0, MAX_CLIENTS);
  Serial.println(ok ? "AP started" : "AP FAILED");
  Serial.print("AP IP: "); Serial.println(WiFi.softAPIP());

  bool napt = WiFi.AP.enableNAPT(true);
  Serial.println(napt ? "NAPT on" : "NAPT FAILED");

  dnsBegin();

  server.on("/", HTTP_GET, handlePortal);
  server.on("/zone", HTTP_GET, handleZone);
  server.on("/banner", HTTP_GET, handleBanner);
  server.on("/buy", HTTP_POST, handleBuy);
  server.on("/free", HTTP_POST, handleFree);
  server.on("/sms", HTTP_ANY, handleSms);

  server.on("/admin", HTTP_GET, handleAdmin);
  server.on("/admin/settings", HTTP_POST, handleSettings);
  server.on("/admin/sta", HTTP_POST, handleSta);
  server.on("/admin/banner", HTTP_POST, handleBannerDone, handleBannerUpload);
  server.on("/admin/banner/delete", HTTP_POST, handleBannerDelete);
  server.on("/admin/vouchers", HTTP_POST, handleVouchers);
  server.on("/admin/vouchers/clear", HTTP_POST, handleVouchersClear);
  server.on("/admin/setsms", HTTP_POST, handleSetSms);
  server.on("/admin/payment", HTTP_POST, handleManualPayment);
  server.on("/admin/revoke", HTTP_POST, handleRevoke);
  server.on("/admin/users.csv", HTTP_GET, handleUsersCsv);
  server.on("/admin/clear", HTTP_POST, handleUsersClear);

  server.on("/generate_204", handleAndroidCheck);
  server.on("/gen_204", handleAndroidCheck);
  server.on("/hotspot-detect.html", handleIosCheck);
  server.on("/library/test/success.html", handleIosCheck);
  server.on("/connecttest.txt", handleWinConnect);
  server.on("/ncsi.txt", handleWinNcsi);
  server.on("/fwlink", redirectToPortal);

  server.onNotFound(handleNotFound);
  server.begin();
  Serial.println("Portal ready");
}

void loop() {
  dnsLoop();
  upstreamWatchdog();
  server.handleClient();
  tickSessions();
}
