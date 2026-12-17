#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <Preferences.h>
#include <LittleFS.h>
#include <mbedtls/md.h>
#include <mbedtls/sha256.h>
#include <time.h>

#include "BlePass.h"
#include "DusterLink.h"
#include "Secret.h"

// Waveshare ESP32-S3-Relay-1CH: реле GPIO47, свободные линии SH1.0 — GPIO1 и GPIO2.
static const int RELAY_PIN = 47;
static const int WIEGAND_D0 = 1;
static const int WIEGAND_D1 = 2;
static const int RS485_RX = 18;
static const int RS485_TX = 17;
static const int RS485_EN = 21;

static const char* FW = "1.2.0";

Preferences prefs;
WiFiClientSecure net;
DusterLink duster;
DusterMessage incoming;

String serialLine;
uint32_t relayOffAt = 0;
uint32_t pulseMs = 3000;
uint32_t pollMs = 1200;
uint32_t statusMs = 10000;
bool relayInverted = false;
char doorMode[8] = "AUTO";
uint32_t lastPoll = 0;
uint32_t lastBeat = 0;
uint32_t lastWifi = 0;
String lastTag;
uint32_t lastTagAt = 0;
bool bleStarted = false;
char lastBleMac[65] = "";

volatile uint64_t wgBits = 0;
volatile int wgCount = 0;
volatile uint32_t wgLastUs = 0;
portMUX_TYPE wgMux = portMUX_INITIALIZER_UNLOCKED;

struct PendingEvent {
  char command[24];
  char json[480];
  bool used;
};

PendingEvent pending[4];

void IRAM_ATTR onD0() {
  portENTER_CRITICAL_ISR(&wgMux);
  wgBits <<= 1;
  wgCount++;
  wgLastUs = micros();
  portEXIT_CRITICAL_ISR(&wgMux);
}

void IRAM_ATTR onD1() {
  portENTER_CRITICAL_ISR(&wgMux);
  wgBits = (wgBits << 1) | 1;
  wgCount++;
  wgLastUs = micros();
  portEXIT_CRITICAL_ISR(&wgMux);
}

String macHex() {
  String mac = WiFi.macAddress();
  mac.replace(":", "");
  mac.toUpperCase();
  return mac;
}

String deviceId() {
  String salt = prefs.getString("salt", "");
  if (salt.length() == 0) return "";
  String payload = macHex() + ":" + salt;
  uint8_t hash[32];
  mbedtls_sha256((const unsigned char*)payload.c_str(), payload.length(), hash, 0);
  char out[11];
  for (int i = 0; i < 5; i++) sprintf(out + i * 2, "%02X", hash[i]);
  out[10] = 0;
  return String(out);
}

void enqueue(const char* command, const String& json) {
  for (int i = 0; i < 4; i++) {
    if (pending[i].used) continue;
    strncpy(pending[i].command, command, sizeof(pending[i].command) - 1);
    pending[i].command[sizeof(pending[i].command) - 1] = 0;
    json.toCharArray(pending[i].json, sizeof(pending[i].json));
    pending[i].used = true;
    return;
  }
  Serial.println("Очередь событий полна");
}

bool tagAllowed(const String& tag) {
  File file = LittleFS.open("/tags.txt", "r");
  if (!file) return false;
  while (file.available()) {
    String line = file.readStringUntil('\n');
    line.trim();
    if (line.equalsIgnoreCase(tag)) {
      file.close();
      return true;
    }
  }
  file.close();
  return false;
}

int tagCount() {
  File file = LittleFS.open("/tags.txt", "r");
  if (!file) return 0;
  int count = 0;
  while (file.available()) {
    String line = file.readStringUntil('\n');
    line.trim();
    if (line.length() > 0) count++;
  }
  file.close();
  return count;
}

void replaceTags(const char* json) {
  const char* key = strstr(json, "\"tags\"");
  File file = LittleFS.open("/tags.txt", "w");
  if (!file) return;
  if (key != nullptr) {
    const char* cursor = strchr(key, '[');
    if (cursor != nullptr) {
      cursor++;
      while (*cursor && *cursor != ']') {
        if (*cursor == '"') {
          cursor++;
          const char* end = strchr(cursor, '"');
          if (end == nullptr) break;
          file.write((const uint8_t*)cursor, end - cursor);
          file.print('\n');
          cursor = end + 1;
        } else {
          cursor++;
        }
      }
    }
  }
  file.close();
}

long jsonLong(const char* json, const char* key) {
  String pattern = String("\"") + key + "\"";
  const char* found = strstr(json, pattern.c_str());
  if (found == nullptr) return -1;
  found = strchr(found, ':');
  if (found == nullptr) return -1;
  return atol(found + 1);
}

String jsonString(const char* json, const char* key) {
  String pattern = String("\"") + key + "\"";
  const char* found = strstr(json, pattern.c_str());
  if (found == nullptr) return "";
  found = strchr(found, ':');
  if (found == nullptr) return "";
  const char* quote = strchr(found, '"');
  if (quote == nullptr) return "";
  quote++;
  const char* end = strchr(quote, '"');
  if (end == nullptr) return "";
  return String(quote).substring(0, end - quote);
}

bool jsonBool(const char* json, const char* key, bool fallback) {
  String pattern = String("\"") + key + "\"";
  const char* found = strstr(json, pattern.c_str());
  if (found == nullptr) return fallback;
  found = strchr(found, ':');
  if (found == nullptr) return fallback;
  found++;
  while (*found == ' ') found++;
  if (strncmp(found, "true", 4) == 0) return true;
  if (strncmp(found, "false", 5) == 0) return false;
  return fallback;
}

void writeDoor(bool open) {
  digitalWrite(RELAY_PIN, (open != relayInverted) ? HIGH : LOW);
}

void holdDoor() {
  if (strcmp(doorMode, "OPEN") == 0) {
    relayOffAt = 0;
    writeDoor(true);
    return;
  }
  if (relayOffAt == 0) writeDoor(false);
}

void relayPulse(uint32_t ms) {
  if (strcmp(doorMode, "CLOSED") == 0) return;
  if (strcmp(doorMode, "OPEN") == 0) {
    relayOffAt = 0;
    writeDoor(true);
    return;
  }
  writeDoor(true);
  relayOffAt = millis() + ms;
}

void relayTick() {
  if (strcmp(doorMode, "OPEN") == 0) {
    writeDoor(true);
    return;
  }
  if (relayOffAt != 0 && (int32_t)(millis() - relayOffAt) >= 0) {
    writeDoor(false);
    relayOffAt = 0;
  }
}

void setDoorMode(const char* mode) {
  strncpy(doorMode, mode, sizeof(doorMode) - 1);
  doorMode[sizeof(doorMode) - 1] = 0;
  prefs.putString("mode", doorMode);
  if (strcmp(doorMode, "OPEN") != 0) relayOffAt = 0;
  holdDoor();
}

void loadRelay() {
  relayInverted = prefs.getBool("invert", false);
  pulseMs = prefs.getUInt("pulse", 3000);
  pollMs = prefs.getUInt("poll", 1200);
  if (pollMs < 200) pollMs = 200;
  statusMs = prefs.getUInt("status", 10000);
  if (statusMs < 5000) statusMs = 5000;
  String mode = prefs.getString("mode", "AUTO");
  mode.toUpperCase();
  if (mode != "AUTO" && mode != "OPEN" && mode != "CLOSED") mode = "AUTO";
  strncpy(doorMode, mode.c_str(), sizeof(doorMode) - 1);
  doorMode[sizeof(doorMode) - 1] = 0;
  holdDoor();
}

String hmacHex(const char* key, const String& message) {
  uint8_t out[32];
  mbedtls_md_context_t ctx;
  mbedtls_md_init(&ctx);
  const mbedtls_md_info_t* info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
  if (info == nullptr || mbedtls_md_setup(&ctx, info, 1) != 0) {
    mbedtls_md_free(&ctx);
    return "";
  }
  mbedtls_md_hmac_starts(&ctx, (const unsigned char*)key, strlen(key));
  mbedtls_md_hmac_update(&ctx, (const unsigned char*)message.c_str(), message.length());
  mbedtls_md_hmac_finish(&ctx, out);
  mbedtls_md_free(&ctx);
  char hex[65];
  for (int i = 0; i < 32; i++) sprintf(hex + i * 2, "%02x", out[i]);
  hex[64] = 0;
  return String(hex);
}

void reportPassage(const String& tag, const char* typeName, const char* source, bool allow) {
  String id = deviceId();
  if (id.length() == 0) return;
  String json = String("{\"deviceId\":\"") + id + "\",\"tag\":\"" + tag + "\",\"tagType\":\"" + typeName +
                "\",\"decision\":\"" + (allow ? "allow" : "deny") + "\",\"source\":\"" + source +
                "\",\"direction\":\"" + prefs.getString("direction", "UNKNOWN") + "\"}";
  enqueue("passage", json);
}

void applyStatus(long status) {
  if (status >= 5000) {
    statusMs = (uint32_t)status;
    prefs.putUInt("status", statusMs);
  }
}

void acceptBleToken(const String& token) {
  if (token.indexOf('|') < 0) {
    onTag(token, "qr", "ble");
    return;
  }
  int first = token.indexOf('|');
  int second = token.lastIndexOf('|');
  if (first <= 0 || second <= first) {
    Serial.println("BLE: чужой кадр");
    return;
  }
  String expText = token.substring(0, first);
  String tag = token.substring(first + 1, second);
  String mac = token.substring(second + 1);
  mac.toLowerCase();
  if (mac == lastBleMac) return;
  time_t now = time(nullptr);
  if (now < 1700000000) {
    Serial.println("BLE: нет времени NTP, пропуск отклонён");
    reportPassage(tag, "qr", "ble", false);
    return;
  }
  long exp = expText.toInt();
  if (exp < now || exp > now + 60) {
    Serial.println("BLE: токен просрочен");
    reportPassage(tag, "qr", "ble", false);
    return;
  }
  String id = deviceId();
  String expect = hmacHex(SECRET_DEVICE_PASSWORD, id + "\n" + tag + "\n" + expText);
  if (expect.length() == 0 || expect != mac) {
    Serial.println("BLE: подпись не сошлась");
    reportPassage(tag, "qr", "ble", false);
    return;
  }
  strncpy(lastBleMac, mac.c_str(), sizeof(lastBleMac) - 1);
  lastBleMac[sizeof(lastBleMac) - 1] = 0;
  bool allow = strcmp(doorMode, "CLOSED") != 0;
  if (!allow) {
    Serial.println("ЗАКРЫТО, пропуск с телефона отклонён");
  } else if (strcmp(doorMode, "OPEN") == 0) {
    Serial.println("ОТКРЫТО, дверь уже открыта");
  } else {
    relayPulse(pulseMs);
    Serial.printf("ПРОПУСК BLE %s, реле %u мс\n", tag.c_str(), pulseMs);
  }
  reportPassage(tag, "qr", "ble", allow);
}

void ensureBle() {
  if (bleStarted) return;
  String id = deviceId();
  if (id.length() != 10) return;
  bleStart(id.c_str());
  bleStarted = true;
  Serial.printf("BLE RUBIN-%s\n", id.c_str());
}

void onTag(const String& raw, const char* typeName, const char* source) {
  String tag = raw;
  tag.trim();
  tag.toUpperCase();
  tag.replace(" ", "");
  tag.replace(":", "");
  if (tag.length() == 0) return;
  if (tag == lastTag && (millis() - lastTagAt) < 1500) return;
  lastTag = tag;
  lastTagAt = millis();
  bool listed = tagAllowed(tag);
  bool allow = listed;
  if (strcmp(doorMode, "CLOSED") == 0) {
    allow = false;
    Serial.printf("ЗАКРЫТО %s\n", tag.c_str());
  } else if (strcmp(doorMode, "OPEN") == 0) {
    Serial.printf("ОТКРЫТО %s\n", tag.c_str());
  } else if (allow) {
    relayPulse(pulseMs);
    Serial.printf("ПРОХОД %s, реле %u мс\n", tag.c_str(), pulseMs);
  } else {
    Serial.printf("ОТКАЗ %s\n", tag.c_str());
  }
  reportPassage(tag, typeName, source, allow);
}

void applyCommand(const DusterMessage& message) {
  if (strcmp(message.command, "sync_tags") == 0) {
    replaceTags(message.json);
    String direction = jsonString(message.json, "direction");
    if (direction.length() > 0) prefs.putString("direction", direction);
    long pulse = jsonLong(message.json, "pulseMs");
    if (pulse > 0) {
      pulseMs = (uint32_t)pulse;
      prefs.putUInt("pulse", pulseMs);
    }
    String name = jsonString(message.json, "name");
    if (name.length() > 0) prefs.putString("name", name);
    applyStatus(jsonLong(message.json, "statusMs"));
    Serial.printf("Список меток: %d, ревизия %ld\n", tagCount(), jsonLong(message.json, "revision"));
    String id = deviceId();
    enqueue("synced", String("{\"deviceId\":\"") + id + "\",\"revision\":" + String(jsonLong(message.json, "revision")) +
                          ",\"firmware\":\"" + FW + "\"}");
    return;
  }
  if (strcmp(message.command, "settings") == 0) {
    if (strstr(message.json, "\"inverted\"") != nullptr) {
      relayInverted = jsonBool(message.json, "inverted", false);
      prefs.putBool("invert", relayInverted);
    }
    long pulse = jsonLong(message.json, "pulseMs");
    if (pulse > 0) {
      pulseMs = (uint32_t)pulse;
      prefs.putUInt("pulse", pulseMs);
    }
    long poll = jsonLong(message.json, "pollMs");
    if (poll >= 200) {
      pollMs = (uint32_t)poll;
      prefs.putUInt("poll", pollMs);
    }
    applyStatus(jsonLong(message.json, "statusMs"));
    holdDoor();
    Serial.printf("Настройки: импульс %u мс, опрос %u мс, при открытой двери реле %s\n",
                  pulseMs, pollMs, relayInverted ? "разомкнуто" : "замкнуто");
    return;
  }
  if (strcmp(message.command, "mode") == 0) {
    String mode = jsonString(message.json, "mode");
    mode.toUpperCase();
    if (mode != "AUTO" && mode != "OPEN" && mode != "CLOSED") {
      Serial.println("Неизвестный режим двери");
      return;
    }
    setDoorMode(mode.c_str());
    Serial.printf("Режим %s\n", doorMode);
    return;
  }
  if (strcmp(message.command, "pass") == 0 || strcmp(message.command, "open") == 0) {
    String requestId = jsonString(message.json, "requestId");
    const char* decision = "allow";
    if (strcmp(doorMode, "CLOSED") == 0) {
      decision = "deny";
      Serial.println("ЗАКРЫТО, пропуск отклонён");
    } else if (strcmp(doorMode, "OPEN") == 0) {
      Serial.println("ОТКРЫТО, дверь уже открыта");
    } else {
      long pulse = jsonLong(message.json, "pulseMs");
      if (pulse <= 0) pulse = pulseMs;
      relayPulse((uint32_t)pulse);
      Serial.printf("ПРОПУСК, реле %ld мс\n", pulse);
    }
    String id = deviceId();
    enqueue("passage", String("{\"deviceId\":\"") + id + "\",\"source\":\"server\",\"decision\":\"" + decision +
                           "\",\"requestId\":\"" + requestId + "\",\"direction\":\"" +
                           prefs.getString("direction", "UNKNOWN") + "\"}");
    return;
  }
  if (strcmp(message.command, "reset_identity") == 0) {
    String id = deviceId();
    enqueue("identity_cleared", String("{\"deviceId\":\"") + id + "\"}");
    prefs.putString("salt", "");
    LittleFS.remove("/tags.txt");
    Serial.println("Сервер стёр комбинацию. После отправки события плата перезагрузится. Затем: salt <цифры>");
    prefs.putBool("reboot", true);
  }
}

void flushEvents() {
  String id = deviceId();
  for (int i = 0; i < 4; i++) {
    if (!pending[i].used) continue;
    bool sent = duster.producerSend(prefs.getString("host", SECRET_BROKER_HOST).c_str(),
                                  prefs.getUShort("port", SECRET_BROKER_PORT),
                                  SECRET_INGRESS_ID, SECRET_INGRESS_PASSWORD,
                                  pending[i].command, pending[i].json);
    duster.disconnect();
    if (sent) pending[i].used = false;
    else Serial.printf("Событие %s не ушло\n", pending[i].command);
  }
  if (prefs.getBool("reboot", false)) {
    prefs.putBool("reboot", false);
    delay(200);
    ESP.restart();
  }
  (void)id;
}

void pollBroker() {
  if (WiFi.status() != WL_CONNECTED) return;
  bool commandDue = lastPoll == 0 || millis() - lastPoll >= pollMs;
  bool beatDue = lastBeat == 0 || millis() - lastBeat >= statusMs;
  if (!commandDue && !beatDue) return;
  if (commandDue) lastPoll = millis();
  String id = deviceId();
  if (id.length() > 0) {
    bool ok = duster.consumerOnce(prefs.getString("host", SECRET_BROKER_HOST).c_str(),
                                prefs.getUShort("port", SECRET_BROKER_PORT),
                                id.c_str(), SECRET_DEVICE_PASSWORD, &incoming);
    if (ok && incoming.command[0] != 0) {
      applyCommand(incoming);
      if (!duster.consumerStatus(incoming.id, DBP_STATUS_COMPLETED)) Serial.println("Не удалось подтвердить команду");
    }
    duster.disconnect();
    if (ok && beatDue) {
      lastBeat = millis();
      enqueue("heartbeat", String("{\"deviceId\":\"") + id + "\",\"mac\":\"" + WiFi.macAddress() + "\",\"firmware\":\"" + FW + "\"}");
    }
  }
  flushEvents();
}

bool takePort(const String& text, uint16_t& port) {
  if (text.length() == 0) return false;
  for (unsigned i = 0; i < text.length(); i++) {
    if (!isDigit(text[i])) return false;
  }
  long value = text.toInt();
  if (value < 1 || value > 65535) return false;
  port = (uint16_t)value;
  return true;
}

void printStatus() {
  Serial.println("---- Rubin ----");
  Serial.print("MAC ");
  Serial.println(WiFi.macAddress());
  String id = deviceId();
  if (id.length() == 0) Serial.println("Комбинация не задана. Команда: salt <цифры>");
  else {
    Serial.print("ID ");
    Serial.println(id);
  }
  Serial.printf("Wi-Fi %s\n", WiFi.status() == WL_CONNECTED ? WiFi.localIP().toString().c_str() : "нет");
  Serial.printf("Брокер %s:%u\n", prefs.getString("host", SECRET_BROKER_HOST).c_str(), prefs.getUShort("port", SECRET_BROKER_PORT));
  Serial.printf("Меток %d, сторона %s\n", tagCount(), prefs.getString("direction", "UNKNOWN").c_str());
  Serial.printf("Режим %s, импульс %u мс, опрос %u мс, статус %u мс, реле %s\n", doorMode, pulseMs, pollMs, statusMs, relayInverted ? "инвертировано" : "прямо");
  if (deviceId().length() == 10) {
    Serial.print("BLE RUBIN-");
    Serial.println(deviceId());
  }
}

void handleLine(String line) {
  line.trim();
  if (line.length() == 0) return;
  int space = line.indexOf(' ');
  String cmd = (space < 0 ? line : line.substring(0, space));
  String rest = space < 0 ? "" : line.substring(space + 1);
  rest.trim();
  cmd.toLowerCase();
  if (cmd == "help") {
    Serial.println("salt <цифры>   комбинация для ID");
    Serial.println("reset          стереть комбинацию");
    Serial.println("status");
    Serial.println("wifi <ssid> <пароль>");
    Serial.println("broker <хост> <порт>");
    Serial.println("port <номер>   только порт брокера");
    Serial.println("tag <метка>    имитация считывателя");
    Serial.println("Телефон открывает дверь по BLE, имя RUBIN-<ID>");
    return;
  }
  if (cmd == "status") {
    printStatus();
    return;
  }
  if (cmd == "salt") {
    if (rest.length() == 0 || rest.length() > 32) {
      Serial.println("Комбинация — от 1 до 32 цифр");
      return;
    }
    for (unsigned i = 0; i < rest.length(); i++) {
      if (!isDigit(rest[i])) {
        Serial.println("Только цифры");
        return;
      }
    }
    prefs.putString("salt", rest);
    Serial.println("ID прибора:");
    Serial.println(deviceId());
    Serial.println("Введите его в кабинет Rubin. Если ID занят — reset и другая комбинация.");
    return;
  }
  if (cmd == "reset") {
    prefs.putString("salt", "");
    LittleFS.remove("/tags.txt");
    Serial.println("Комбинация стёрта. Задайте новую: salt <цифры>");
    return;
  }
  if (cmd == "wifi") {
    int cut = rest.indexOf(' ');
    if (cut <= 0) {
      Serial.println("Формат: wifi имя пароль");
      return;
    }
    prefs.putString("ssid", rest.substring(0, cut));
    prefs.putString("pass", rest.substring(cut + 1));
    Serial.println("Wi-Fi сохранён, перезагрузка");
    delay(200);
    ESP.restart();
  }
  if (cmd == "broker") {
    int cut = rest.lastIndexOf(' ');
    String host;
    String portText;
    if (cut > 0) {
      host = rest.substring(0, cut);
      portText = rest.substring(cut + 1);
    } else {
      int colon = rest.lastIndexOf(':');
      if (colon > 0) {
        host = rest.substring(0, colon);
        portText = rest.substring(colon + 1);
      }
    }
    host.trim();
    portText.trim();
    uint16_t port = 0;
    if (host.length() == 0 || !takePort(portText, port)) {
      Serial.println("Формат: broker 192.168.1.10 6063");
      return;
    }
    prefs.putString("host", host);
    prefs.putUShort("port", port);
    Serial.printf("Брокер %s:%u\n", host.c_str(), port);
    return;
  }
  if (cmd == "port") {
    uint16_t port = 0;
    if (!takePort(rest, port)) {
      Serial.println("Формат: port 6063");
      return;
    }
    prefs.putUShort("port", port);
    Serial.printf("Порт брокера %u\n", port);
    return;
  }
  if (cmd == "tag") {
    onTag(rest, "rfid", "tag");
    return;
  }
  Serial.println("Неизвестная команда. help");
}

void readWiegand() {
  portENTER_CRITICAL(&wgMux);
  int count = wgCount;
  uint32_t age = micros() - wgLastUs;
  uint64_t bits = wgBits;
  if (count > 0 && age > 25000) {
    wgCount = 0;
    wgBits = 0;
    portEXIT_CRITICAL(&wgMux);
  } else {
    portEXIT_CRITICAL(&wgMux);
    return;
  }
  if (count != 26 && count != 34) {
    Serial.printf("Wiegand %d бит, кадр отброшен\n", count);
    return;
  }
  uint32_t data = (uint32_t)((bits >> 1) & (count == 26 ? 0xFFFFFFu : 0xFFFFFFFFu));
  char text[12];
  sprintf(text, count == 26 ? "%06X" : "%08X", data);
  onTag(text, "rfid", "tag");
}

void readRs485() {
  static String line;
  while (Serial1.available()) {
    char ch = (char)Serial1.read();
    if (ch == '\n' || ch == '\r') {
      if (line.length() > 0) onTag(line, "qr", "tag");
      line = "";
    } else if (line.length() < 80) {
      line += ch;
    }
  }
}

void connectWifi() {
  String ssid = prefs.getString("ssid", SECRET_WIFI_SSID);
  String pass = prefs.getString("pass", SECRET_WIFI_PASS);
  if (ssid.length() == 0) {
    Serial.println("Wi-Fi не задан. Команда: wifi имя пароль");
    return;
  }
  WiFi.mode(WIFI_STA);
  WiFi.begin(ssid.c_str(), pass.c_str());
  Serial.print("Wi-Fi");
  for (int i = 0; i < 30 && WiFi.status() != WL_CONNECTED; i++) {
    delay(250);
    Serial.print(".");
  }
  Serial.println();
  if (WiFi.status() == WL_CONNECTED) {
    Serial.println(WiFi.localIP());
    configTime(0, 0, "pool.ntp.org", "time.google.com");
  } else {
    Serial.println("Wi-Fi не подключился");
  }
}

void setup() {
  Serial.begin(115200);
  delay(300);
  pinMode(RELAY_PIN, OUTPUT);
  digitalWrite(RELAY_PIN, LOW);
  pinMode(WIEGAND_D0, INPUT_PULLUP);
  pinMode(WIEGAND_D1, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(WIEGAND_D0), onD0, FALLING);
  attachInterrupt(digitalPinToInterrupt(WIEGAND_D1), onD1, FALLING);
  pinMode(RS485_EN, OUTPUT);
  digitalWrite(RS485_EN, LOW);
  Serial1.begin(9600, SERIAL_8N1, RS485_RX, RS485_TX);
  prefs.begin("rubin", false);
  loadRelay();
  if (!prefs.isKey("host")) prefs.putString("host", SECRET_BROKER_HOST);
  if (!prefs.isKey("port")) prefs.putUShort("port", SECRET_BROKER_PORT);
  if (!LittleFS.begin(true)) Serial.println("LittleFS не смонтирован");
  WiFi.mode(WIFI_STA);
  duster.begin(net);
#if SECRET_TLS_INSECURE
  net.setInsecure();
#else
  net.setCACert(SECRET_CA_PEM);
#endif
  connectWifi();
  printStatus();
  Serial.println("help — команды");
}

void loop() {
  while (Serial.available()) {
    char ch = (char)Serial.read();
    if (ch == '\n' || ch == '\r') {
      handleLine(serialLine);
      serialLine = "";
    } else if (serialLine.length() < 120) {
      serialLine += ch;
    }
  }
  readWiegand();
  readRs485();
  relayTick();
  ensureBle();
  char bleToken[160];
  if (blePoll(bleToken, sizeof(bleToken))) acceptBleToken(String(bleToken));
  if (WiFi.status() != WL_CONNECTED && prefs.getString("ssid", SECRET_WIFI_SSID).length() > 0 && millis() - lastWifi > 15000) {
    lastWifi = millis();
    connectWifi();
  }
  pollBroker();
}
