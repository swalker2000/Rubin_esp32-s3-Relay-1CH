#include "DusterLink.h"

#include <string.h>

static const uint8_t DBP_START = 0x00;
static const uint8_t DBP_STOP = 0x01;
static const uint8_t DBP_MIRROR = 0x04;
static const uint32_t DBP_TIMEOUT_MS = 8000;

void DusterLink::begin(Client& client) { client_ = &client; }

void DusterLink::disconnect() {
  if (client_ != nullptr) client_->stop();
}

bool DusterLink::consumerOnce(const char* host, uint16_t port, const char* deviceId, const char* password, DusterMessage* message) {
  if (!login(host, port, deviceId, password, DBP_CONSUMER_LOGIN, DBP_CONSUMER_LOGIN_RESULT)) return false;
  if (!writeFrame(DBP_CONSUMER_ASK, nullptr, 0)) return false;
  int frameLen = readFrame();
  if (frameLen < 0) return false;
  uint8_t type = frame_[1];
  size_t payloadLen = 0;
  if (!takePayload((size_t)frameLen, type, payload_, &payloadLen)) return false;
  if (type == DBP_CONSUMER_EMPTY) {
    message->id = 0;
    message->command[0] = 0;
    message->json[0] = 0;
    return true;
  }
  if (type != DBP_CONSUMER_MESSAGE || payloadLen < 19) return false;
  uint64_t id = 0;
  for (int i = 0; i < 8; i++) id |= ((uint64_t)payload_[i]) << (8 * i);
  uint16_t commandLen = (uint16_t)(payload_[16] | (payload_[17] << 8));
  size_t commandEnd = 18u + commandLen;
  if (commandEnd >= payloadLen || commandLen >= DBP_MAX_COMMAND) return false;
  memcpy(message->command, payload_ + 18, commandLen);
  message->command[commandLen] = 0;
  message->id = id;
  size_t jsonLen = payloadLen - commandEnd - 1;
  if (jsonLen >= DBP_MAX_JSON) return false;
  memcpy(message->json, payload_ + commandEnd + 1, jsonLen);
  message->json[jsonLen] = 0;
  return true;
}

bool DusterLink::consumerStatus(uint64_t id, uint8_t status) {
  uint8_t body[9];
  for (int i = 0; i < 8; i++) body[i] = (uint8_t)((id >> (8 * i)) & 0xFF);
  body[8] = status;
  return writeFrame(DBP_CONSUMER_STATUS, body, sizeof(body));
}

bool DusterLink::producerSend(const char* host, uint16_t port, const char* ingressId, const char* password,
                              const char* command, const char* json) {
  if (!login(host, port, ingressId, password, DBP_PRODUCER_LOGIN, DBP_PRODUCER_LOGIN_RESULT)) return false;
  size_t commandLen = strlen(command);
  size_t jsonLen = strlen(json);
  if (11 + commandLen + jsonLen > sizeof(payload_)) return false;
  memset(payload_, 0, 8);
  payload_[8] = (uint8_t)(commandLen & 0xFF);
  payload_[9] = (uint8_t)((commandLen >> 8) & 0xFF);
  memcpy(payload_ + 10, command, commandLen);
  payload_[10 + commandLen] = DBP_GUARANTEE_NO;
  memcpy(payload_ + 11 + commandLen, json, jsonLen);
  if (!writeFrame(DBP_PRODUCER_SEND, payload_, 11 + commandLen + jsonLen)) return false;
  int frameLen = readFrame();
  if (frameLen < 0) return false;
  size_t payloadLen = 0;
  return takePayload((size_t)frameLen, DBP_PRODUCER_ACCEPTED, payload_, &payloadLen);
}

bool DusterLink::login(const char* host, uint16_t port, const char* deviseId, const char* password,
                       uint8_t loginType, uint8_t resultType) {
  disconnect();
  client_->setTimeout(DBP_TIMEOUT_MS);
  if (!client_->connect(host, port)) {
    Serial.println("Нет соединения с брокером");
    return false;
  }
  size_t idLen = strlen(deviseId);
  size_t passLen = strlen(password);
  payload_[0] = (uint8_t)(idLen & 0xFF);
  payload_[1] = (uint8_t)((idLen >> 8) & 0xFF);
  memcpy(payload_ + 2, deviseId, idLen);
  size_t at = 2 + idLen;
  payload_[at] = (uint8_t)(passLen & 0xFF);
  payload_[at + 1] = (uint8_t)((passLen >> 8) & 0xFF);
  memcpy(payload_ + at + 2, password, passLen);
  if (!writeFrame(loginType, payload_, at + 2 + passLen)) return false;
  int frameLen = readFrame();
  if (frameLen < 0) return false;
  size_t payloadLen = 0;
  if (!takePayload((size_t)frameLen, resultType, payload_, &payloadLen) || payloadLen < 1 || payload_[0] != 1) {
    Serial.println("Брокер не пустил. Проверьте ID и что прибор заведён в кабинете.");
    return false;
  }
  return true;
}

bool DusterLink::writeFrame(uint8_t type, const uint8_t* payload, size_t payloadLen) {
  const uint8_t* src = payload == nullptr ? payload_ : payload;
  size_t out = 2;
  for (size_t i = 0; i < payloadLen; i++) {
    uint8_t byte = src[i];
    if (byte == DBP_START || byte == DBP_STOP || byte == DBP_MIRROR) {
      if (out + 1 >= sizeof(frame_) - 3) return false;
      frame_[out++] = DBP_MIRROR;
    }
    if (out >= sizeof(frame_) - 3) return false;
    frame_[out++] = byte;
  }
  uint16_t crc = crc16(src, payloadLen);
  frame_[0] = DBP_START;
  frame_[1] = type;
  frame_[out++] = (uint8_t)((crc >> 8) & 0xFF);
  frame_[out++] = (uint8_t)(crc & 0xFF);
  frame_[out++] = DBP_STOP;
  size_t sent = 0;
  while (sent < out) {
    int wrote = client_->write(frame_ + sent, out - sent);
    if (wrote <= 0) return false;
    sent += (size_t)wrote;
  }
  client_->flush();
  return true;
}

int DusterLink::readFrame() {
  size_t count = 0;
  uint32_t started = millis();
  while ((millis() - started) < DBP_TIMEOUT_MS) {
    if (!client_->connected() && client_->available() == 0) return -1;
    if (client_->available() <= 0) {
      delay(1);
      continue;
    }
    int byte = client_->read();
    if (byte < 0 || count >= sizeof(frame_)) return -1;
    frame_[count++] = (uint8_t)byte;
    if (frame_[0] != DBP_START) {
      size_t shift = count;
      for (size_t i = 0; i < count; i++) {
        if (frame_[i] == DBP_START) {
          shift = i;
          break;
        }
      }
      if (shift >= count) count = 0;
      else if (shift > 0) {
        memmove(frame_, frame_ + shift, count - shift);
        count -= shift;
      }
    }
    if (count >= 5 && frame_[0] == DBP_START && frame_[count - 1] == DBP_STOP) {
      size_t payloadLen = 0;
      if (takePayload(count, frame_[1], payload_, &payloadLen)) return (int)count;
    }
  }
  return -1;
}

bool DusterLink::takePayload(size_t frameLen, uint8_t expectedType, uint8_t* payload, size_t* payloadLen) {
  if (frameLen < 5 || frame_[0] != DBP_START || frame_[frameLen - 1] != DBP_STOP) return false;
  if (frame_[1] != expectedType) return false;
  size_t middleLen = frameLen - 3;
  if (middleLen < 2) return false;
  if (!unescape(frame_ + 2, middleLen - 2, payload, payloadLen)) return false;
  uint16_t crc = crc16(payload, *payloadLen);
  return frame_[frameLen - 3] == (uint8_t)((crc >> 8) & 0xFF) &&
         frame_[frameLen - 2] == (uint8_t)(crc & 0xFF);
}

bool DusterLink::unescape(const uint8_t* in, size_t inLen, uint8_t* out, size_t* outLen) {
  size_t o = 0;
  size_t i = 0;
  while (i < inLen) {
    if (in[i] == DBP_MIRROR) {
      if (i + 1 >= inLen || o >= DBP_MAX_FRAME) return false;
      out[o++] = in[i + 1];
      i += 2;
    } else {
      if (in[i] == DBP_START || in[i] == DBP_STOP || o >= DBP_MAX_FRAME) return false;
      out[o++] = in[i];
      i++;
    }
  }
  *outLen = o;
  return true;
}

uint16_t DusterLink::crc16(const uint8_t* bytes, size_t len) {
  uint16_t crc = 0xFFFF;
  for (size_t i = 0; i < len; i++) {
    crc = (uint16_t)(crc ^ bytes[i]);
    for (int bit = 0; bit < 8; bit++) {
      crc = (crc & 1) ? (uint16_t)((crc >> 1) ^ 0xA001) : (uint16_t)(crc >> 1);
    }
  }
  return crc;
}
