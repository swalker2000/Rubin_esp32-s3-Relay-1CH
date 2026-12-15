#pragma once

// Скопируйте этот файл в Secret.h и заполните значения.
// Secret.h в git не входит.
// Пароли прибора и входа событий должны совпадать с .env стенда Rubin.
// Сертификат брокера лежит в каталоге Rubin: cert/duster-protocol.crt
// SECRET_TLS_INSECURE 1 — не проверять его (временный сертификат при каждом старте).
// Для постоянного сертификата вставьте содержимое .crt в SECRET_CA_PEM и поставьте 0.

#define SECRET_WIFI_SSID ""
#define SECRET_WIFI_PASS ""
#define SECRET_BROKER_HOST "192.168.1.10"
#define SECRET_BROKER_PORT 6063
#define SECRET_DEVICE_PASSWORD ""
#define SECRET_INGRESS_ID ""
#define SECRET_INGRESS_PASSWORD ""
#define SECRET_TLS_INSECURE 1

// #define SECRET_CA_PEM \
//   "-----BEGIN CERTIFICATE-----\n" \
//   "...\n" \
//   "-----END CERTIFICATE-----\n"
