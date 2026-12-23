/*
  ESP8266 (NodeMCU) Hotspot Zone - LEAN VERSION
  Internet sharing (NAPT) + paid packages + vouchers + bKash/Nagad SMS check + daily free time

  ESP8266 এর RAM খুব কম, তাই:
   - একসাথে সর্বোচ্চ 4 জন (MAX_CLIENTS)
   - ব্যানার ছবি আপলোড নেই
   - গতি কম (কয়েক Mbps)

  গেট পদ্ধতি (DNS): সেশনহীন ডিভাইস পোর্টালে যায়, সেশনওয়ালা আসল DNS পায়।
  সীমাবদ্ধতা: হাতে স্ট্যাটিক IP + DNS বসিয়ে এড়ানো যায়, টেদারিং আটকানো যায় না।

  Board: NodeMCU 1.0 (ESP-12E Module)   Core: ESP8266 3.x
*/

#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <WiFiUdp.h>
#include <LittleFS.h>
#include <time.h>
#include <lwip/napt.h>
#include <lwip/dns.h>
#include <LwipDhcpServer.h>

// ================= SETTINGS =================
const char* AP_SSID     = "Free WiFi Zone";
const char* AP_PASSWORD = "";                 // empty = open
const int   AP_CHANNEL  = 6;
const int   MAX_CLIENTS = 4;

const char* STA_SSID_DEF = "YourRouterSSID";  // router Wi-Fi (can be changed in /admin)
const char* STA_PASS_DEF = "YourRouterPassword";

const char* ADMIN_USER  = "admin";
const char* ADMIN_PASS  = "abtkFKaLmGGEnW";
const char* SMS_KEY     = "T82GsUrCm57ZDQeKRj";

const int   TZ_OFFSET_SEC = 6 * 3600;         // Asia/Dhaka
// ============================================

#define MAX_SESSIONS 12
#define MAX_FREE 60
#define NUM_PKGS 7
#define NAPT_SIZE 200
#define NAPT_PORTS 8

struct Pkg { const char* name; uint32_t secs; int defPrice; };
const Pkg PKGS[NUM_PKGS] = {
  {"10 মিনিট", 600, 5}, {"30 মিনিট", 1800, 10}, {"1 ঘন্টা", 3600, 15},
  {"1 দিন", 86400, 40}, {"2 দিন", 172800, 70}, {"15 দিন", 1296000, 350}, {"1 মাস", 2592000, 600}
};

IPAddress apIP(10, 10, 10, 1);
IPAddress netMsk(255, 255, 255, 0);
ESP8266WebServer server(80);
WiFiUDP dnsUdp, dnsUp;

const char* CFG_FILE      = "/cfg.txt";
const char* USERS_FILE    = "/users.csv";
const char* VOUCHERS_FILE = "/vouchers.txt";   // CODE,state,pkg
const char* PAYMENTS_FILE = "/payments.txt";   // TRX,state,amount,src
const char* SESSIONS_FILE = "/sessions.txt";   // MAC,remainingSec
const char* FREE_FILE     = "/free.txt";       // MAC,day

// ---------- config ----------
String cTitle, cNote, cAd, cMember, cColor, cBkash, cNagad, cSmsMac, cStaSsid, cStaPass;
int cFree = 30;
int price[NUM_PKGS];

void setDefaults() {
  cTitle = F("আমাদের Hotspot Zone-এ স্বাগতম");
  cNote = F("প্রতিদিন ফ্রি সময় নিন, অথবা প্যাকেজ কিনুন, অথবা ভাউচার কোড দিন।");
  cAd = ""; cMember = F("আপনার সময় শেষ না হওয়া পর্যন্ত ইন্টারনেট চালিয়ে যান।");
  cColor = "#22c55e"; cBkash = ""; cNagad = ""; cSmsMac = "";
  cStaSsid = STA_SSID_DEF; cStaPass = STA_PASS_DEF; cFree = 30;
  for (int i = 0; i < NUM_PKGS; i++) price[i] = PKGS[i].defPrice;
}

void setKey(const String& k, const String& v) {
  if (k == "title") cTitle = v; else if (k == "note") cNote = v; else if (k == "ad") cAd = v;
  else if (k == "member") cMember = v; else if (k == "color") cColor = v;
  else if (k == "bkash") cBkash = v; else if (k == "nagad") cNagad = v; else if (k == "smsmac") cSmsMac = v;
  else if (k == "stassid") cStaSsid = v; else if (k == "stapass") cStaPass = v; else if (k == "free") cFree = v.toInt();
  else if (k.length() == 2 && k[0] == 'p' && isdigit(k[1])) { int i = k[1] - '0'; if (i < NUM_PKGS) price[i] = v.toInt(); }
}

void loadCfg() {
  setDefaults();
  File f = LittleFS.open(CFG_FILE, "r");
  if (!f) return;
  while (f.available()) {
    String l = f.readStringUntil('\n'); l.trim();
    int e = l.indexOf('=');
    if (e < 1) continue;
    setKey(l.substring(0, e), l.substring(e + 1));
  }
  f.close();
}

void saveCfg() {
  File f = LittleFS.open(CFG_FILE, "w");
  if (!f) return;
  f.print("title=" + cTitle + "\n"); f.print("note=" + cNote + "\n"); f.print("ad=" + cAd + "\n");
  f.print("member=" + cMember + "\n"); f.print("color=" + cColor + "\n");
  f.print("bkash=" + cBkash + "\n"); f.print("nagad=" + cNagad + "\n"); f.print("smsmac=" + cSmsMac + "\n");
  f.print("stassid=" + cStaSsid + "\n"); f.print("stapass=" + cStaPass + "\n"); f.print("free=" + String(cFree) + "\n");
  for (int i = 0; i < NUM_PKGS; i++) f.print("p" + String(i) + "=" + String(price[i]) + "\n");
  f.close();
}

// ---------- helpers ----------
String htmlEscape(String s) {
  s.replace("&", "&amp;"); s.replace("<", "&lt;"); s.replace(">", "&gt;"); s.replace("\"", "&quot;");
  return s;
}

String cleanField(String s, size_t maxLen) {
  s.trim(); s.replace(",", " "); s.replace("\n", " "); s.replace("\r", " ");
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

bool getClientMac(IPAddress ip, uint8_t* mac) {
  bool found = false;
  uint32_t want = (uint32_t)ip;
  struct station_info* si = wifi_softap_get_station_info();
  for (struct station_info* p = si; p != NULL; p = STAILQ_NEXT(p, next)) {
    if (p->ip.addr == want) { memcpy(mac, p->bssid, 6); found = true; break; }
  }
  wifi_softap_free_station_info();
  return found;
}

bool currentMac(uint8_t* mac) { return getClientMac(server.client().remoteIP(), mac); }

extern "C" bool wifi_softap_deauth(uint8 mac[6]) __attribute__((weak));
void kickMac(const uint8_t* mac) {
  uint8_t m[6]; memcpy(m, mac, 6);
  if (wifi_softap_deauth) wifi_softap_deauth(m);   // skipped if the SDK has no such function
}

bool timeOk() { return time(nullptr) > 1700000000; }
uint32_t todayNum() { return (uint32_t)((time(nullptr) + TZ_OFFSET_SEC) / 86400); }

// ---------- records (vouchers / payments): KEY,state,rest ----------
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

// ---------- vouchers ----------
void generateVouchers(int n, int pkg) {
  const char* chars = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
  const int len = strlen(chars);
  File f = LittleFS.open(VOUCHERS_FILE, "a");
  if (!f) return;
  for (int i = 0; i < n; i++) {
    String code; for (int k = 0; k < 6; k++) code += chars[RANDOM_REG32 % len];
    f.print(code + ",0," + String(pkg) + "\n");
  }
  f.close();
}

// ---------- payments (SMS) ----------
bool addPayment(const String& trx, int amount, const String& src) {
  String st, rest;
  if (lookupRecord(PAYMENTS_FILE, trx, st, rest)) return false;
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
  if (!cSmsMac.length()) { server.send(403, "text/plain", "ERR sms phone not registered"); return; }
  if (!currentMac(mac) || macStr(mac) != cSmsMac) { server.send(403, "text/plain", "ERR wrong phone"); return; }

  String text = server.arg("text");
  String low = text; low.toLowerCase();
  if (low.indexOf("receive") < 0) { server.send(200, "text/plain", "IGNORED"); return; }

  String trx = extractTrx(text);
  int amount = extractAmount(text);
  if (!trx.length() || amount <= 0) { server.send(400, "text/plain", "ERR parse"); return; }

  String src = (low.indexOf("nagad") >= 0 || low.indexOf("txnid") >= 0) ? "nagad" : "bkash";
  if (addPayment(trx, amount, src)) server.send(200, "text/plain", "OK");
  else server.send(200, "text/plain", "DUP");
}

// ---------- sessions ----------
struct SessRec { bool used; uint8_t mac[6]; uint32_t remaining; };
SessRec sessions[MAX_SESSIONS];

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

bool hasAccess(const uint8_t* mac) { int i = findSession(mac); return i >= 0 && sessions[i].remaining > 0; }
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
  if (now - lastSave >= 300000UL) { lastSave = now; saveSessions(); }
}

// wrong-attempt lock (5 fails = 5 min)
struct Fail { uint8_t mac[6]; uint8_t n; uint32_t until; bool used; };
Fail fails[8];
int failNext = 0;
int findFail(const uint8_t* mac) { for (int i = 0; i < 8; i++) if (fails[i].used && memcmp(fails[i].mac, mac, 6) == 0) return i; return -1; }
bool isLocked(const uint8_t* mac) {
  int i = findFail(mac);
  if (i < 0) return false;
  if (fails[i].n >= 5) { if (millis() >= fails[i].until) { fails[i].n = 0; return false; } return true; }
  return false;
}
void addFail(const uint8_t* mac) {
  int i = findFail(mac);
  if (i < 0) { i = failNext; failNext = (failNext + 1) % 8; fails[i].used = true; memcpy(fails[i].mac, mac, 6); fails[i].n = 0; }
  fails[i].n++;
  if (fails[i].n >= 5) fails[i].until = millis() + 300000UL;
}
void clearFail(const uint8_t* mac) { int i = findFail(mac); if (i >= 0) fails[i].n = 0; }

void saveUser(const String& name, const String& phone, const String& via, const String& pkgName) {
  File f = LittleFS.open(USERS_FILE, "a");
  if (!f) return;
  f.print(name + "," + phone + "," + via + "," + pkgName + "," + String(millis() / 1000) + "\n");
  f.close();
}

// ---------- daily free time ----------
struct FreeRec { bool used; uint8_t mac[6]; uint32_t day; };
FreeRec freeRecs[MAX_FREE];

void saveFree() {
  if (!timeOk()) return;
  uint32_t today = todayNum();
  File f = LittleFS.open(FREE_FILE, "w");
  if (!f) return;
  for (int i = 0; i < MAX_FREE; i++)
    if (freeRecs[i].used && freeRecs[i].day == today) f.print(macStr(freeRecs[i].mac) + "," + String(freeRecs[i].day) + "\n");
  f.close();
}

void loadFree() {
  memset(freeRecs, 0, sizeof(freeRecs));
  File f = LittleFS.open(FREE_FILE, "r");
  if (!f) return;
  int i = 0;
  while (f.available() && i < MAX_FREE) {
    String l = f.readStringUntil('\n'); l.trim();
    if (l.length() < 19 || l[17] != ',') continue;
    uint8_t m[6]; if (!parseMac(l.substring(0, 17), m)) continue;
    freeRecs[i].used = true; memcpy(freeRecs[i].mac, m, 6); freeRecs[i].day = (uint32_t)l.substring(18).toInt(); i++;
  }
  f.close();
}

int findFree(const uint8_t* mac) {
  for (int i = 0; i < MAX_FREE; i++) if (freeRecs[i].used && memcmp(freeRecs[i].mac, mac, 6) == 0) return i;
  return -1;
}

bool freeClaimedToday(const uint8_t* mac) { int i = findFree(mac); return i >= 0 && freeRecs[i].day == todayNum(); }

int freeUsedToday() {
  if (!timeOk()) return 0;
  int n = 0; uint32_t t = todayNum();
  for (int i = 0; i < MAX_FREE; i++) if (freeRecs[i].used && freeRecs[i].day == t) n++;
  return n;
}

bool claimFree(const uint8_t* mac) {
  if (cFree <= 0 || !timeOk()) return false;
  uint32_t today = todayNum();
  int i = findFree(mac);
  if (i >= 0 && freeRecs[i].day == today) return false;
  if (i < 0) {
    for (int k = 0; k < MAX_FREE; k++) if (!freeRecs[k].used || freeRecs[k].day != today) { i = k; break; }
    if (i < 0) return false;
    freeRecs[i].used = true; memcpy(freeRecs[i].mac, mac, 6);
  }
  if (!grantTime(mac, (uint32_t)cFree * 60)) return false;
  freeRecs[i].day = today;
  saveFree();
  return true;
}

// ---------- upstream ----------
void connectUpstream(bool wait) {
  if (!cStaSsid.length()) return;
  WiFi.begin(cStaSsid.c_str(), cStaPass.c_str());
  if (!wait) return;
  uint32_t t = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t < 15000) delay(250);
}

void upstreamWatchdog() {
  static uint32_t last = 0;
  if (millis() - last < 10000) return;
  last = millis();
  if (cStaSsid.length() && WiFi.status() != WL_CONNECTED) WiFi.begin(cStaSsid.c_str(), cStaPass.c_str());
}

// ---------- DNS proxy (gate) ----------
struct Pend { bool used; uint16_t nid; uint16_t oid; IPAddress ip; uint16_t port; };
Pend pend[16];
int pendNext = 0;
uint16_t dnsCounter = 1;
uint8_t dnsBuf[768], dnsOut[320];

bool inApSubnet(IPAddress ip) { return ((uint32_t)ip & (uint32_t)netMsk) == ((uint32_t)apIP & (uint32_t)netMsk); }

int buildCaptiveReply(const uint8_t* q, int len, uint8_t* out) {
  if (len < 17 || len > 300 || q[4] != 0 || q[5] != 1) return 0;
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
    out[n++] = 0xC0; out[n++] = 0x0C; out[n++] = 0; out[n++] = 1; out[n++] = 0; out[n++] = 1;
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
        pendNext = (pendNext + 1) % 16;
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
      for (int i = 0; i < 16; i++) {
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

// ---------- pages ----------
const char CSS[] PROGMEM =
  "body{margin:0;font-family:sans-serif;background:#0f172a;color:#e2e8f0;padding:16px}"
  ".card{background:#1e293b;border-radius:16px;padding:22px;max-width:380px;margin:auto}.w .card{max-width:560px}"
  "h2{margin:0 0 8px;font-size:21px}h3{margin:18px 0 8px;font-size:16px;color:var(--c)}"
  "p{color:#94a3b8;margin:0 0 12px;line-height:1.5}"
  "input[type=text],input[type=tel],input[type=number],select{width:100%;box-sizing:border-box;padding:12px;margin-bottom:10px;"
  "border-radius:10px;border:1px solid #334155;background:#0f172a;color:#e2e8f0;font-size:16px}"
  "input[type=color]{width:60px;height:40px;border:0;background:none}"
  "label{display:block;margin:6px 0;color:#cbd5e1;font-size:15px}"
  "button{width:100%;padding:13px;border:0;border-radius:10px;background:var(--c);color:#fff;font-size:16px;font-weight:bold;margin-top:4px}"
  "button.red{background:#ef4444}button.sm{width:auto;padding:6px 10px;font-size:13px;margin:0}"
  "pre{white-space:pre-wrap;word-break:break-all;font-size:13px;background:#0f172a;padding:12px;border-radius:10px;max-height:220px;overflow:auto}"
  ".ad{margin-top:14px;padding:12px;border-radius:10px;background:#0f172a;border:1px dashed var(--c);text-align:center}"
  ".msg{padding:10px;border-radius:10px;margin-bottom:12px}.err{background:#7f1d1d;color:#fecaca}.ok{background:#14532d;color:#bbf7d0}"
  ".row{display:flex;justify-content:space-between;align-items:center;gap:8px;margin:6px 0;font-size:14px}a{color:var(--c)}";

void pageStart(const char* title, bool wide = false) {
  server.setContentLength(CONTENT_LENGTH_UNKNOWN);
  server.send(200, "text/html; charset=utf-8", "");
  String h = F("<!DOCTYPE html><html lang='bn'><head><meta charset='UTF-8'><meta name='viewport' content='width=device-width,initial-scale=1'><title>");
  h += title;
  h += F("</title><style>:root{--c:");
  h += cColor;
  h += "}";
  server.sendContent(h);
  server.sendContent_P(CSS);
  server.sendContent(wide ? String(F("</style></head><body class='w'><div class='card'>")) : String(F("</style></head><body><div class='card'>")));
}

void pageEnd() {
  server.sendContent(String(F("</div></body></html>")));
  server.sendContent("");
}

void portalPage(const String& error = "") {
  pageStart("WiFi Zone");
  String h = "<h2>" + htmlEscape(cTitle) + "</h2><p>" + htmlEscape(cNote) + "</p>";
  if (error.length()) h += "<div class='msg err'>" + htmlEscape(error) + "</div>";
  server.sendContent(h);

  if (cFree > 0) {
    uint8_t fm[6];
    bool have = currentMac(fm);
    if (!timeOk()) server.sendContent(String(F("<div class='ad'>ফ্রি সময় চালু হচ্ছে... কিছুক্ষণ পর পেজ রিফ্রেশ করুন।</div>")));
    else if (have && freeClaimedToday(fm)) server.sendContent(String(F("<div class='ad'>আজকের ফ্রি সময় নেওয়া হয়ে গেছে। কাল আবার নিতে পারবেন।</div>")));
    else server.sendContent("<form method='POST' action='/free'><button type='submit'>🎁 আজকের " + String(cFree) + " মিনিট ফ্রি নিন</button></form><p style='text-align:center;margin:10px 0'>অথবা প্যাকেজ কিনুন</p>");
  }

  h = F("<form method='POST' action='/buy'><input type='text' name='name' placeholder='আপনার নাম' required maxlength='40'>"
        "<input type='tel' name='phone' placeholder='মোবাইল নম্বর' required maxlength='15'>");
  server.sendContent(h);

  if (cBkash.length() || cNagad.length()) {
    server.sendContent(String(F("<h3>প্যাকেজ কিনুন</h3>")));
    for (int i = 0; i < NUM_PKGS; i++) {
      if (price[i] <= 0) continue;
      server.sendContent("<label><input type='radio' name='pkg' value='" + String(i) + "'" + (i == 2 ? " checked" : "") + "> " +
                         String(PKGS[i].name) + " : " + String(price[i]) + " টাকা</label>");
    }
    h = F("<p style='margin-top:10px'>দাম অনুযায়ী Send Money করুন:<br>");
    if (cBkash.length()) h += "bKash: <b>" + htmlEscape(cBkash) + "</b><br>";
    if (cNagad.length()) h += "Nagad: <b>" + htmlEscape(cNagad) + "</b><br>";
    h += F("তারপর নিচে TrxID দিন।</p><input type='text' name='trx' placeholder='TrxID' maxlength='20'>");
    server.sendContent(h);
  }

  server.sendContent(String(F("<h3>অথবা ভাউচার কোড</h3><input type='text' name='code' placeholder='ভাউচার কোড' maxlength='10'>"
                              "<button type='submit'>কানেক্ট করুন</button></form>")));
  if (cAd.length()) server.sendContent("<div class='ad'>" + htmlEscape(cAd) + "</div>");
  pageEnd();
}

void handlePortal() {
  if (authorizedNow()) { redirectTo("/zone"); return; }
  portalPage();
}

void handleZone() {
  uint8_t mac[6];
  if (!currentMac(mac) || !hasAccess(mac)) { redirectTo("/"); return; }
  pageStart("Zone");
  String h = F("<h2>স্বাগতম</h2><div class='msg ok'>আপনার বাকি সময়: <b>");
  h += fmtDuration(remainingFor(mac));
  h += F("</b></div>");
  h += "<p>" + htmlEscape(cMember) + "</p>";
  if (cAd.length()) h += "<div class='ad'>" + htmlEscape(cAd) + "</div>";
  server.sendContent(h);
  pageEnd();
}

void successPage(const String& title, const String& msg) {
  pageStart("OK");
  server.sendContent("<h2>" + htmlEscape(title) + "</h2><div class='msg ok'>" + htmlEscape(msg) + "</div>"
                     "<a href='/zone'><button type='button'>চালু করুন</button></a>");
  pageEnd();
}

void handleFree() {
  uint8_t mac[6];
  if (!currentMac(mac)) { portalPage("ডিভাইস শনাক্ত করা যায়নি। Wi-Fi বন্ধ করে আবার কানেক্ট করুন।"); return; }
  if (cFree <= 0) { portalPage("ফ্রি সময় এখন চালু নেই।"); return; }
  if (!timeOk()) { portalPage("সময় সিঙ্ক হচ্ছে, কিছুক্ষণ পর আবার চেষ্টা করুন।"); return; }
  if (findSession(mac) < 0 && freeSlot() < 0) { portalPage("এই মুহূর্তে নতুন ডিভাইস নেওয়া যাচ্ছে না। পরে চেষ্টা করুন।"); return; }
  if (freeClaimedToday(mac)) { portalPage("আজকের ফ্রি সময় নেওয়া হয়ে গেছে। কাল আবার নিতে পারবেন।"); return; }
  if (!claimFree(mac)) { portalPage("ফ্রি সময় দেওয়া যায়নি, আবার চেষ্টা করুন।"); return; }
  saveUser("-", "-", "FREE:" + macStr(mac), String(cFree) + " মিনিট ফ্রি");
  successPage("ফ্রি সময় চালু!", String(cFree) + " মিনিট ফ্রি যুক্ত হয়েছে। এই সময় শুধু আপনার ডিভাইসেই চলবে।");
}

void handleBuy() {
  uint8_t mac[6];
  if (!currentMac(mac)) { portalPage("ডিভাইস শনাক্ত করা যায়নি। Wi-Fi বন্ধ করে আবার কানেক্ট করুন।"); return; }
  if (isLocked(mac)) { portalPage("অনেকবার ভুল চেষ্টা হয়েছে। ৫ মিনিট পর আবার চেষ্টা করুন।"); return; }
  if (findSession(mac) < 0 && freeSlot() < 0) { portalPage("এই মুহূর্তে নতুন ডিভাইস নেওয়া যাচ্ছে না। পরে চেষ্টা করুন।"); return; }

  String name = cleanField(server.arg("name"), 40);
  String phone = cleanField(server.arg("phone"), 15);
  String code = onlyAlnumUpper(server.arg("code"), 10);
  String trx = onlyAlnumUpper(server.arg("trx"), 20);
  if (!name.length() || !phone.length()) { portalPage("নাম ও মোবাইল নম্বর দিন।"); return; }

  int pkg = -1; String via;
  if (code.length()) {
    String st, rest;
    if (!lookupRecord(VOUCHERS_FILE, code, st, rest) || st != "0") { addFail(mac); portalPage("ভাউচার কোড ভুল অথবা আগেই ব্যবহার হয়ে গেছে।"); return; }
    pkg = rest.toInt();
    if (pkg < 0 || pkg >= NUM_PKGS) pkg = 0;
    claimRecord(VOUCHERS_FILE, code);
    via = "V:" + code;
  } else if (trx.length()) {
    int p = server.arg("pkg").toInt();
    if (p < 0 || p >= NUM_PKGS || price[p] <= 0) { portalPage("একটা প্যাকেজ বেছে নিন।"); return; }
    String st, rest;
    if (!lookupRecord(PAYMENTS_FILE, trx, st, rest)) { addFail(mac); portalPage("এই TrxID এর পেমেন্ট এখনো পাইনি। TrxID ঠিক আছে কিনা দেখুন, ১ মিনিট পর আবার চেষ্টা করুন।"); return; }
    if (st != "0") { addFail(mac); portalPage("এই TrxID আগেই ব্যবহার হয়ে গেছে।"); return; }
    int amount = rest.toInt();
    if (amount < price[p]) { portalPage("আপনি " + String(amount) + " টাকা পাঠিয়েছেন, কিন্তু এই প্যাকেজের দাম " + String(price[p]) + " টাকা।"); return; }
    claimRecord(PAYMENTS_FILE, trx);
    pkg = p; via = "T:" + trx;
  } else { portalPage("TrxID অথবা ভাউচার কোড দিন।"); return; }

  grantTime(mac, PKGS[pkg].secs);
  clearFail(mac);
  saveUser(name, phone, via, String(PKGS[pkg].name));
  successPage("ধন্যবাদ, " + name + "!", String(PKGS[pkg].name) + " যুক্ত হয়েছে। এই সময় শুধু আপনার ডিভাইসেই চলবে।");
}

// ---------- admin ----------
void handleAdmin() {
  if (!requireAuth()) return;
  int active = 0; for (int i = 0; i < MAX_SESSIONS; i++) if (sessions[i].used) active++;
  pageStart("Admin", true);

  String h = F("<h2>Admin প্যানেল</h2>");
  h += "<p>কানেক্টেড: <b>" + String(WiFi.softAPgetStationNum()) + "</b> | সক্রিয় সেশন: <b>" + String(active) +
       "</b> | মোট বিক্রি/ইউজার: <b>" + String(countLines(USERS_FILE)) + "</b></p>";
  h += F("<p>রাউটার কানেকশন: <b>");
  if (WiFi.status() == WL_CONNECTED) h += "যুক্ত, IP " + WiFi.localIP().toString() + ", সিগন্যাল " + String(WiFi.RSSI()) + " dBm";
  else h += F("যুক্ত নয়");
  h += F("</b></p><p>সময় (NTP): <b>");
  h += timeOk() ? F("সিঙ্ক হয়েছে") : F("সিঙ্ক হয়নি");
  h += "</b> | আজ ফ্রি নিয়েছে: <b>" + String(freeUsedToday()) + "</b> জন | খালি RAM: " + String(ESP.getFreeHeap() / 1024) + " KB</p>";
  server.sendContent(h);

  h = F("<h3>সেটিংস ও দাম</h3><form method='POST' action='/admin/settings'>");
  h += "<label>টাইটেল</label><input type='text' name='title' maxlength='60' value='" + htmlEscape(cTitle) + "'>";
  h += "<label>নোট</label><input type='text' name='note' maxlength='120' value='" + htmlEscape(cNote) + "'>";
  h += "<label>বিজ্ঞাপন লেখা</label><input type='text' name='ad' maxlength='160' value='" + htmlEscape(cAd) + "'>";
  h += "<label>সদস্য-পেজের লেখা</label><input type='text' name='member' maxlength='160' value='" + htmlEscape(cMember) + "'>";
  server.sendContent(h);
  h = "<label>bKash নম্বর</label><input type='tel' name='bkash' maxlength='15' value='" + htmlEscape(cBkash) + "'>";
  h += "<label>Nagad নম্বর</label><input type='tel' name='nagad' maxlength='15' value='" + htmlEscape(cNagad) + "'>";
  h += "<label>প্রতিদিন ফ্রি সময় (মিনিট, 0 = বন্ধ)</label><input type='number' name='free' min='0' max='600' value='" + String(cFree) + "'>";
  h += "<label>থিম রং</label><input type='color' name='color' value='" + cColor + "'>";
  server.sendContent(h);
  for (int i = 0; i < NUM_PKGS; i++) {
    server.sendContent("<label>" + String(PKGS[i].name) + " এর দাম (0 = বন্ধ)</label><input type='number' name='p" + String(i) +
                       "' min='0' max='100000' value='" + String(price[i]) + "'>");
  }
  server.sendContent(String(F("<button type='submit'>সেভ করুন</button></form>")));

  h = F("<h3>রাউটার Wi-Fi (ইন্টারনেটের উৎস)</h3><form method='POST' action='/admin/sta'><label>Wi-Fi নাম (SSID)</label>");
  h += "<input type='text' name='ssid' maxlength='32' value='" + htmlEscape(cStaSsid) + "'>";
  h += F("<label>পাসওয়ার্ড (ফাঁকা রাখলে আগেরটাই থাকবে)</label><input type='text' name='pass' maxlength='64'><button type='submit'>কানেক্ট করুন</button></form>");
  server.sendContent(h);

  h = F("<h3>অটো পেমেন্ট চেক (SMS ফোন)</h3>");
  h += "<p>রেজিস্টার্ড ফোন: <b>" + (cSmsMac.length() ? cSmsMac : String(F("এখনো নেই"))) + "</b><br>"
       "যে ফোনে SMS আসে সেটা দিয়ে এই পেজ খুলে বাটন চাপুন। ফরওয়ার্ডারের URL: <b>http://10.10.10.1/sms</b> (POST: key, text)</p>";
  h += F("<form method='POST' action='/admin/setsms'><button type='submit'>এই ডিভাইসকে SMS ফোন করুন</button></form>"
         "<h3>পেমেন্ট লিস্ট (TrxID, 0=অব্যবহৃত 1=ব্যবহৃত, টাকা, মাধ্যম)</h3>");
  String pt = tailOf(PAYMENTS_FILE, 1500);
  h += "<pre>" + (pt.length() ? htmlEscape(pt) : String(F("এখনো নেই"))) + "</pre>";
  h += F("<form method='POST' action='/admin/payment'><input type='text' name='trx' placeholder='ম্যানুয়াল TrxID' maxlength='20'>"
         "<input type='number' name='amount' placeholder='টাকা' min='1' max='100000'><button type='submit'>পেমেন্ট যোগ করুন</button></form>");
  server.sendContent(h);

  int vTotal = countLines(VOUCHERS_FILE);
  h = "<h3>ভাউচার (মোট " + String(vTotal) + ")</h3><form method='POST' action='/admin/vouchers'><select name='pkg'>";
  for (int i = 0; i < NUM_PKGS; i++) h += "<option value='" + String(i) + "'>" + String(PKGS[i].name) + "</option>";
  h += F("</select><input type='number' name='n' min='1' max='50' value='10'><button type='submit'>ভাউচার তৈরি করুন</button></form>");
  String vt = tailOf(VOUCHERS_FILE, 1200);
  h += F("<p>শেষের ভাউচারগুলো (CODE, 0=অব্যবহৃত 1=ব্যবহৃত, প্যাকেজ নম্বর 0-6):</p><pre>");
  h += vt.length() ? htmlEscape(vt) : String(F("নেই"));
  h += F("</pre><form method='POST' action='/admin/vouchers/clear'><button class='red'>সব ভাউচার মুছুন</button></form>");
  server.sendContent(h);

  server.sendContent(String(F("<h3>সক্রিয় সেশন</h3>")));
  for (int i = 0; i < MAX_SESSIONS; i++) {
    if (!sessions[i].used) continue;
    String m = macStr(sessions[i].mac);
    server.sendContent("<div class='row'><span>" + m + " : " + fmtDuration(sessions[i].remaining) + "</span>"
                       "<form method='POST' action='/admin/revoke'><input type='hidden' name='mac' value='" + m +
                       "'><button class='sm red'>বাতিল</button></form></div>");
  }
  if (!active) server.sendContent(String(F("<p>কোনো সক্রিয় সেশন নেই</p>")));

  h = F("<h3>ইউজার লিস্ট (নাম, মোবাইল, মাধ্যম, প্যাকেজ, সেকেন্ড)</h3>");
  String u = tailOf(USERS_FILE, 1800);
  h += "<pre>" + (u.length() ? htmlEscape(u) : String(F("এখনো কেউ নেই"))) + "</pre>";
  h += F("<a href='/admin/users.csv'>CSV ডাউনলোড</a><form method='POST' action='/admin/clear' style='margin-top:10px'><button class='red'>ইউজার লিস্ট মুছুন</button></form>");
  server.sendContent(h);
  pageEnd();
}

bool validColor(const String& c) {
  if (c.length() != 7 || c[0] != '#') return false;
  for (int i = 1; i < 7; i++) if (!isxdigit((unsigned char)c[i])) return false;
  return true;
}

void handleSettings() {
  if (!requireAuth()) return;
  cTitle = cleanField(server.arg("title"), 60);
  cNote = cleanField(server.arg("note"), 120);
  cAd = cleanField(server.arg("ad"), 160);
  cMember = cleanField(server.arg("member"), 160);
  cBkash = onlyAlnumUpper(server.arg("bkash"), 15);
  cNagad = onlyAlnumUpper(server.arg("nagad"), 15);
  cFree = constrain(server.arg("free").toInt(), 0, 600);
  String col = server.arg("color"); cColor = validColor(col) ? col : String("#22c55e");
  for (int i = 0; i < NUM_PKGS; i++) price[i] = constrain(server.arg("p" + String(i)).toInt(), 0, 100000);
  saveCfg();
  redirectTo("/admin");
}

void handleSta() {
  if (!requireAuth()) return;
  cStaSsid = server.arg("ssid");
  if (server.arg("pass").length()) cStaPass = server.arg("pass");
  saveCfg();
  WiFi.disconnect(false);
  connectUpstream(false);
  redirectTo("/admin");
}

void handleVouchers() {
  if (!requireAuth()) return;
  int n = constrain(server.arg("n").toInt(), 1, 50);
  int p = server.arg("pkg").toInt(); if (p < 0 || p >= NUM_PKGS) p = 0;
  generateVouchers(n, p);
  redirectTo("/admin");
}
void handleVouchersClear() { if (!requireAuth()) return; LittleFS.remove(VOUCHERS_FILE); redirectTo("/admin"); }

void handleSetSms() {
  if (!requireAuth()) return;
  uint8_t mac[6];
  if (currentMac(mac)) { cSmsMac = macStr(mac); saveCfg(); }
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

// captive portal detection: authorized devices get "success"
void handleAndroidCheck() { if (authorizedNow()) server.send(204, "text/plain", ""); else redirectToPortal(); }
void handleIosCheck()     { if (authorizedNow()) server.send(200, "text/html", "<HTML><HEAD><TITLE>Success</TITLE></HEAD><BODY>Success</BODY></HTML>"); else redirectToPortal(); }
void handleWinConnect()   { if (authorizedNow()) server.send(200, "text/plain", "Microsoft Connect Test"); else redirectToPortal(); }
void handleWinNcsi()      { if (authorizedNow()) server.send(200, "text/plain", "Microsoft NCSI"); else redirectToPortal(); }
void handleNotFound()     { if (authorizedNow()) redirectTo("/zone"); else redirectToPortal(); }

// ---------- setup / loop ----------
void setup() {
  Serial.begin(115200);
  delay(200);

  LittleFS.begin();
  loadCfg();
  loadSessions();
  loadFree();
  memset(pend, 0, sizeof(pend));

  WiFi.persistent(false);
  WiFi.mode(WIFI_AP_STA);
  connectUpstream(true);
  configTime(TZ_OFFSET_SEC, 0, "pool.ntp.org", "time.cloudflare.com");
  if (cStaSsid == "YourRouterSSID") Serial.println("WARNING: set your router Wi-Fi in /admin");

  // clients use this ESP as DNS (needed for the gate)
  dhcpSoftAP.dhcps_set_dns(0, apIP);
  WiFi.softAPConfig(apIP, apIP, netMsk);
  WiFi.softAP(AP_SSID, strlen(AP_PASSWORD) >= 8 ? AP_PASSWORD : nullptr, AP_CHANNEL, 0, MAX_CLIENTS);

  err_t ret = ip_napt_init(NAPT_SIZE, NAPT_PORTS);
  if (ret == ERR_OK) ret = ip_napt_enable_no(SOFTAP_IF, 1);
  Serial.println(ret == ERR_OK ? "NAPT on" : "NAPT FAILED");
  Serial.print("AP IP: "); Serial.println(WiFi.softAPIP());

  dnsUdp.begin(53);
  dnsUp.begin(53053);

  server.on("/", HTTP_GET, handlePortal);
  server.on("/zone", HTTP_GET, handleZone);
  server.on("/buy", HTTP_POST, handleBuy);
  server.on("/free", HTTP_POST, handleFree);
  server.on("/sms", HTTP_ANY, handleSms);

  server.on("/admin", HTTP_GET, handleAdmin);
  server.on("/admin/settings", HTTP_POST, handleSettings);
  server.on("/admin/sta", HTTP_POST, handleSta);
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
