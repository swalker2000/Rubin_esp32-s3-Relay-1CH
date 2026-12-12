#pragma once

// Пароли должны совпадать с .env стенда Rubin.
// SECRET_TLS_INSECURE 1 — лабораторный самоподписанный сертификат брокера.
// Для постоянного сертификата поставьте 0 и задайте SECRET_CA_PEM.

#define SECRET_WIFI_SSID ""
#define SECRET_WIFI_PASS ""
#define SECRET_BROKER_HOST "192.168.1.10"
#define SECRET_BROKER_PORT 9092
#define SECRET_DEVICE_PASSWORD "rubin-device"
#define SECRET_INGRESS_ID "rubin"
#define SECRET_INGRESS_PASSWORD "rubin-ingress"
#define SECRET_TLS_INSECURE 1

// #define SECRET_CA_PEM \
//   "-----BEGIN CERTIFICATE-----\n" \
//   "...\n" \
//   "-----END CERTIFICATE-----\n"
