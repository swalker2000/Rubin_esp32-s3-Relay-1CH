#pragma once

#include <stddef.h>

// Имя в эфире: RUBIN-<publicId>
// Сервис 8d3c7a10-5b2e-4c1a-9f60-1a2b3c4d5e6f
// Характеристика записи 8d3c7a11-5b2e-4c1a-9f60-1a2b3c4d5e6f
void bleStart(const char* deviceId);
bool blePoll(char* out, size_t outLen);
