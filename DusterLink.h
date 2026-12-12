#pragma once

#include <Arduino.h>
#include <Client.h>

static const uint8_t DBP_PRODUCER_SEND = 0xB1;
static const uint8_t DBP_PRODUCER_ACCEPTED = 0xB2;
static const uint8_t DBP_PRODUCER_LOGIN = 0xB5;
static const uint8_t DBP_PRODUCER_LOGIN_RESULT = 0xB6;
static const uint8_t DBP_CONSUMER_ASK = 0xC1;
static const uint8_t DBP_CONSUMER_MESSAGE = 0xC2;
static const uint8_t DBP_CONSUMER_EMPTY = 0xC3;
static const uint8_t DBP_CONSUMER_STATUS = 0xC4;
static const uint8_t DBP_CONSUMER_LOGIN = 0xC5;
static const uint8_t DBP_CONSUMER_LOGIN_RESULT = 0xC6;

static const uint8_t DBP_STATUS_ERROR = 0;
static const uint8_t DBP_STATUS_COMPLETED = 1;
static const uint8_t DBP_GUARANTEE_NO = 0;

static const size_t DBP_MAX_FRAME = 16384;
static const size_t DBP_MAX_JSON = 12288;
static const size_t DBP_MAX_COMMAND = 32;

struct DusterMessage {
  uint64_t id;
  char command[DBP_MAX_COMMAND];
  char json[DBP_MAX_JSON];
};

class DusterLink {
 public:
  void begin(Client& client);
  bool consumerOnce(const char* host, uint16_t port, const char* deviceId, const char* password, DusterMessage* message);
  bool consumerStatus(uint64_t id, uint8_t status);
  bool producerSend(const char* host, uint16_t port, const char* ingressId, const char* password,
                    const char* command, const char* json);
  void disconnect();

 private:
  bool login(const char* host, uint16_t port, const char* deviseId, const char* password, uint8_t loginType, uint8_t resultType);
  bool writeFrame(uint8_t type, const uint8_t* payload, size_t payloadLen);
  int readFrame();
  bool takePayload(size_t frameLen, uint8_t expectedType, uint8_t* payload, size_t* payloadLen);
  static uint16_t crc16(const uint8_t* bytes, size_t len);
  static bool unescape(const uint8_t* in, size_t inLen, uint8_t* out, size_t* outLen);

  Client* client_ = nullptr;
  uint8_t frame_[DBP_MAX_FRAME];
  uint8_t payload_[DBP_MAX_FRAME];
};
