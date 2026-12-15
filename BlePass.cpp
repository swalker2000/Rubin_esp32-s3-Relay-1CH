#include "BlePass.h"

#include <string>

#include <Arduino.h>
#include <BLEDevice.h>
#include <BLEServer.h>
#include <BLEUtils.h>
#include <BLEAdvertisementData.h>

static const char* SERVICE_UUID = "8d3c7a10-5b2e-4c1a-9f60-1a2b3c4d5e6f";
static const char* CHAR_UUID = "8d3c7a11-5b2e-4c1a-9f60-1a2b3c4d5e6f";

static portMUX_TYPE bleMux = portMUX_INITIALIZER_UNLOCKED;
static char pending[160];
static volatile bool hasPending = false;

class PassCallbacks : public BLECharacteristicCallbacks {
  void onWrite(BLECharacteristic* characteristic, esp_ble_gatts_cb_param_t*) override {
    String value = characteristic->getValue();
    value.trim();
    if (value.length() == 0 || value.length() >= sizeof(pending)) return;
    portENTER_CRITICAL(&bleMux);
    value.toCharArray(pending, sizeof(pending));
    hasPending = true;
    portEXIT_CRITICAL(&bleMux);
  }
};

void bleStart(const char* deviceId) {
  String name = String("RUBIN-") + deviceId;
  BLEDevice::init(name.c_str());
  BLEServer* server = BLEDevice::createServer();
  BLEService* service = server->createService(SERVICE_UUID);
  BLECharacteristic* characteristic = service->createCharacteristic(CHAR_UUID, BLECharacteristic::PROPERTY_WRITE);
  characteristic->setCallbacks(new PassCallbacks());
  service->start();
  BLEAdvertising* advertising = BLEDevice::getAdvertising();
  advertising->addServiceUUID(SERVICE_UUID);
  BLEAdvertisementData response;
  response.setName(std::string(name.c_str()));
  advertising->setScanResponseData(response);
  advertising->setScanResponse(true);
  advertising->start();
}

bool blePoll(char* out, size_t outLen) {
  if (!hasPending || outLen == 0) return false;
  portENTER_CRITICAL(&bleMux);
  strncpy(out, pending, outLen - 1);
  out[outLen - 1] = 0;
  hasPending = false;
  portEXIT_CRITICAL(&bleMux);
  return true;
}
