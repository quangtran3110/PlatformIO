#pragma once

#include <Arduino.h>
#include <stdint.h>
#include <cstdint>
#include <BlynkSimpleEsp8266.h>
#include <ESP8266HTTPClient.h>
#include <ESP8266WiFi.h>
#include <I2C_eeprom.h>
#include <RTClib.h>
#include <SPI.h>
#include <StreamString.h>
#include <TimeLib.h>
#include <WiFiClientSecure.h>
#include <UrlEncode.h>
#include <Wire.h>
#include "CleanRangeOta.h"

#ifndef BLYNK_API_BASE
constexpr const char *BLYNK_API_BASE = "https://sgp1.blynk.cloud/external/api/";
#endif

// PIN_TERMINAL duoc dinh nghia trong tung main.cpp cua du an, khong dinh nghia default o day de tranh xung dot.
extern const char *PIN_TERMINAL;

constexpr uint8_t EEPROM_PAGE_SIZE = 32;
constexpr uint8_t STATE_SLOT_COUNT = 64;
constexpr uint8_t DAILY_QUEUE_CAPACITY = 40;
constexpr uint16_t DAILY_QUEUE_START = STATE_SLOT_COUNT * EEPROM_PAGE_SIZE;

constexpr uint16_t STATE_SCHEMA_VERSION = 1;
constexpr uint16_t STATE_FLAG_RTC_TRUSTED = 0x0001;
constexpr uint8_t DAILY_RECORD_FLAG_VALID = 0x01;

constexpr int32_t LOCAL_UTC_OFFSET_SECONDS = 7L * 60L * 60L;
constexpr uint32_t MIN_VALID_UNIX = 1704067200UL; // 2024-01-01 00:00:00 UTC
constexpr uint32_t MAX_VALID_UNIX = 4102444799UL; // 2099-12-31 23:59:59 UTC

constexpr uint32_t LIVE_UPLOAD_INTERVAL_MS = 90UL * 1000UL;
constexpr uint32_t DAILY_RETRY_MIN_MS = 15000UL;
constexpr uint32_t DAILY_RETRY_MAX_MS = 300000UL;
constexpr uint32_t PULSE_PERSIST_MIN_INTERVAL_MS = 250UL;
// 100 pulse/hour cho chu ky 36 giay toi thieu; cho phep dung sai 6 giay.
constexpr uint32_t MIN_VALID_PULSE_INTERVAL_US = 30000000UL;
// Dau ra dong ho duoc cau hinh cho xung 4.2 giay (dung sai 3.2s - 5.2s).
constexpr uint32_t MIN_VALID_PULSE_WIDTH_US = 3200000UL;
constexpr uint32_t MAX_VALID_PULSE_WIDTH_US = 5200000UL;
constexpr uint32_t PULSE_INACTIVE_CONFIRM_US = 200000UL;
constexpr uint32_t MAX_TOTAL_INACTIVE_GLITCH_US = 500000UL;
constexpr uint16_t HTTP_TIMEOUT_MS = 5000;

struct __attribute__((packed)) PersistedState {
  uint32_t magic;
  uint16_t schemaVersion;
  uint16_t flags;
  uint32_t generation;
  uint32_t activePulse;
  uint32_t activeDayKey;
  uint32_t lastRtcUnix;
  uint16_t nextSequence;
  uint8_t queueHead;
  uint8_t queueCount;
  uint16_t reserved;
  uint16_t crc;
};

struct __attribute__((packed)) DailyRecord {
  uint32_t timestampUtc;
  uint32_t pulse;
  uint16_t sequence;
  uint8_t flags;
  uint8_t reserved[3];
  uint16_t crc;
};

enum DailyRecordReadStatus {
  RECORD_READ_OK,
  RECORD_READ_CRC_INVALID,
  RECORD_READ_IO_ERROR
};

static_assert(sizeof(PersistedState) == EEPROM_PAGE_SIZE,
              "PersistedState phai chiem dung 1 page EEPROM");
static_assert(sizeof(DailyRecord) <= EEPROM_PAGE_SIZE,
              "DailyRecord phai nam vua trong 1 page EEPROM");
static_assert(DAILY_QUEUE_START + DAILY_QUEUE_CAPACITY * EEPROM_PAGE_SIZE <= EEPROM_SIZE,
              "EEPROM layout vuot qua dung luong chip da khai bao");

I2C_eeprom ee(EEPROM_I2C_ADDRESS, EEPROM_SIZE);

#if defined(USE_RTC_DS1307)
RTC_DS1307 rtcModule;
#elif defined(USE_RTC_DS3231)
RTC_DS3231 rtcModule;
#else
#error "Chua dinh nghia loai RTC: USE_RTC_DS1307 hoac USE_RTC_DS3231"
#endif

BearSSL::WiFiClientSecure apiClient;
BlynkTimer timer;
WiFiEventHandler wifiConnectedHandler;
WiFiEventHandler wifiGotIpHandler;
WiFiEventHandler wifiDisconnectedHandler;

PersistedState state = {};
volatile uint32_t pulseCount = 0;
volatile uint32_t rejectedPulseCount = 0;
volatile uint32_t ignoredPulseGlitchCount = 0;
volatile uint32_t lastAcceptedPulseMicros = 0;
volatile uint32_t pulseStartMicros = 0;
volatile uint32_t pulseInactiveStartMicros = 0;
volatile uint32_t totalInactiveGlitchMicros = 0;
volatile bool pulseFilterArmed = false;
volatile bool pulseEdgeTracking = false;
volatile bool pulseInactivePending = false;

bool storageReady = false;
bool stateLoaded = false;
bool rtcPresent = false;
bool rtcTrusted = false;
bool keyI2cScan = false;
bool queueFullReported = false;

int16_t currentStateSlot = -1;
uint32_t lastPersistedPulse = 0;
uint32_t nextPulsePersistMs = 0;
uint32_t nextLiveUploadMs = 5000UL;
uint32_t lastLiveSentPulse = UINT32_MAX;
uint32_t nextDailyUploadMs = 5000UL;
uint32_t dailyRetryMs = DAILY_RETRY_MIN_MS;

String terminalText;
String lastOtaStatus = "none";

uint16_t crc16Ccitt(const uint8_t *buffer, size_t length) {
  uint16_t crc = 0xFFFF;
  while (length--) {
    crc ^= static_cast<uint16_t>(*buffer++) << 8;
    for (uint8_t bit = 0; bit < 8; bit++) {
      crc = (crc & 0x8000) ? static_cast<uint16_t>((crc << 1) ^ 0x1021)
                           : static_cast<uint16_t>(crc << 1);
    }
  }
  return crc;
}

uint32_t readPulseCount() {
  noInterrupts();
  uint32_t value = pulseCount;
  interrupts();
  return value;
}

uint32_t readRejectedPulseCount() {
  noInterrupts();
  uint32_t value = rejectedPulseCount;
  interrupts();
  return value;
}

uint32_t readIgnoredPulseGlitchCount() {
  noInterrupts();
  uint32_t value = ignoredPulseGlitchCount;
  interrupts();
  return value;
}

IRAM_ATTR void resetPulseCandidate() {
  pulseEdgeTracking = false;
  pulseInactivePending = false;
  totalInactiveGlitchMicros = 0;
}

IRAM_ATTR void startPulseCandidate(uint32_t startMicros) {
  pulseStartMicros = startMicros;
  totalInactiveGlitchMicros = 0;
  pulseInactivePending = false;
  pulseEdgeTracking = true;
}

IRAM_ATTR void finalizePulseCandidate(uint32_t endMicros) {
  uint32_t elapsedMicros = endMicros - pulseStartMicros;
  uint32_t pulseWidth = elapsedMicros >= totalInactiveGlitchMicros
                            ? elapsedMicros - totalInactiveGlitchMicros
                            : 0;
  resetPulseCandidate();

  if (pulseWidth < MIN_VALID_PULSE_WIDTH_US ||
      pulseWidth > MAX_VALID_PULSE_WIDTH_US) {
    rejectedPulseCount++;
    return;
  }

  if (pulseFilterArmed &&
      static_cast<uint32_t>(endMicros - lastAcceptedPulseMicros) <
          MIN_VALID_PULSE_INTERVAL_US) {
    rejectedPulseCount++;
    return;
  }

  lastAcceptedPulseMicros = endMicros;
  pulseFilterArmed = true;
  pulseCount++;
}

void servicePulseInputFilter() {
  noInterrupts();
  uint32_t nowMicros = micros();
  if (pulseFilterArmed &&
      static_cast<uint32_t>(nowMicros - lastAcceptedPulseMicros) >=
          MIN_VALID_PULSE_INTERVAL_US) {
    pulseFilterArmed = false;
  }
  if (pulseEdgeTracking && pulseInactivePending &&
      static_cast<uint32_t>(nowMicros - pulseInactiveStartMicros) >=
          PULSE_INACTIVE_CONFIRM_US) {
    finalizePulseCandidate(pulseInactiveStartMicros);
  } else if (pulseEdgeTracking && !pulseInactivePending &&
             static_cast<uint32_t>(nowMicros - pulseStartMicros) >
                 MAX_VALID_PULSE_WIDTH_US + MAX_TOTAL_INACTIVE_GLITCH_US) {
    resetPulseCandidate();
    rejectedPulseCount++;
  }
  interrupts();
}

IRAM_ATTR void buttonPressed() {
  uint32_t nowMicros = micros();

  if (digitalRead(FLOW_PULSE_PIN) == PULSE_ACTIVE_LEVEL) {
    if (!pulseEdgeTracking) {
      startPulseCandidate(nowMicros);
      return;
    }

    if (!pulseInactivePending) {
      return;
    }

    uint32_t inactiveWidth = nowMicros - pulseInactiveStartMicros;
    if (inactiveWidth >= PULSE_INACTIVE_CONFIRM_US) {
      finalizePulseCandidate(pulseInactiveStartMicros);
      startPulseCandidate(nowMicros);
      return;
    }

    totalInactiveGlitchMicros += inactiveWidth;
    pulseInactivePending = false;
    ignoredPulseGlitchCount++;
    if (totalInactiveGlitchMicros > MAX_TOTAL_INACTIVE_GLITCH_US) {
      resetPulseCandidate();
      rejectedPulseCount++;
    }
    return;
  }

  if (!pulseEdgeTracking || pulseInactivePending) {
    return;
  }

  pulseInactiveStartMicros = nowMicros;
  pulseInactivePending = true;
}

bool timeReached(uint32_t nowMs, uint32_t targetMs) {
  return static_cast<int32_t>(nowMs - targetMs) >= 0;
}

bool isValidUnix(uint32_t value) {
  return value >= MIN_VALID_UNIX && value <= MAX_VALID_UNIX;
}

uint32_t makeDayKey(const DateTime &localTime) {
  return static_cast<uint32_t>(localTime.year()) * 10000UL +
         static_cast<uint32_t>(localTime.month()) * 100UL + localTime.day();
}

// Read one checked RTC snapshot. RTClib::now() does not report I2C read errors.
bool readRtcTime(DateTime &value) {
  Wire.beginTransmission(0x68);
  Wire.write(static_cast<uint8_t>(0));
  if (Wire.endTransmission(false) != 0 ||
      Wire.requestFrom(static_cast<uint8_t>(0x68), static_cast<uint8_t>(7)) != 7) {
    return false;
  }
  uint8_t raw[7];
  for (uint8_t i = 0; i < 7; i++) {
    raw[i] = Wire.read();
    uint8_t bcd = raw[i];
    if (i == 2) bcd &= (raw[i] & 0x40) ? 0x1F : 0x3F;
    if ((bcd & 0x0F) > 9 || (bcd >> 4) > 9) {
      return false;
    }
  }
  // RTClib writes weekday 0 for DS1307; rollover uses the calendar date.
  if ((raw[0] & 0x80) || (raw[1] & 0x80) || (raw[2] & 0x80) ||
      raw[3] > 7 || (raw[4] & 0xC0) || (raw[5] & 0xE0)) return false;
  auto decimal = [](uint8_t bcd) -> uint8_t { return (bcd >> 4) * 10 + (bcd & 15); };
  uint8_t hour = (raw[2] & 0x40)
                     ? decimal(raw[2] & 0x1F) % 12 + ((raw[2] & 0x20) ? 12 : 0)
                     : decimal(raw[2] & 0x3F);
  if ((raw[2] & 0x40) && (decimal(raw[2] & 0x1F) < 1 || decimal(raw[2] & 0x1F) > 12)) return false;
  uint8_t month = decimal(raw[5] & 0x1F);
  uint8_t day = decimal(raw[4] & 0x3F);
  if (month < 1 || month > 12 || day < 1 || day > 31 || hour > 23) return false;
  value = DateTime(2000 + decimal(raw[6]), month, day, hour,
                   decimal(raw[1] & 0x7F), decimal(raw[0] & 0x7F));
  return value.isValid() && isValidUnix(value.unixtime());
}

uint32_t currentLocalDayKey() {
  return makeDayKey(DateTime(static_cast<uint32_t>(now())));
}

uint32_t closeTimestampUtc(uint32_t dayKey) {
  uint16_t yearValue = dayKey / 10000UL;
  uint8_t monthValue = (dayKey / 100UL) % 100UL;
  uint8_t dayValue = dayKey % 100UL;
  if (yearValue < 2024 || yearValue > 2099 || monthValue < 1 || monthValue > 12 ||
      dayValue < 1 || dayValue > 31) {
    return 0;
  }

  DateTime localEnd(yearValue, monthValue, dayValue, 23, 59, 59);
  if (!localEnd.isValid()) return 0;
  uint32_t localEpoch = localEnd.unixtime();
  if (localEpoch <= static_cast<uint32_t>(LOCAL_UTC_OFFSET_SECONDS)) {
    return 0;
  }
  return localEpoch - static_cast<uint32_t>(LOCAL_UTC_OFFSET_SECONDS);
}

bool isNewerGeneration(uint32_t candidate, uint32_t reference) {
  return static_cast<int32_t>(candidate - reference) > 0;
}

bool validState(const PersistedState &candidate) {
  if (candidate.magic != STATE_MAGIC || candidate.schemaVersion != STATE_SCHEMA_VERSION ||
      candidate.queueHead >= DAILY_QUEUE_CAPACITY ||
      candidate.queueCount > DAILY_QUEUE_CAPACITY || candidate.nextSequence == 0) {
    return false;
  }
  return candidate.crc ==
         crc16Ccitt(reinterpret_cast<const uint8_t *>(&candidate),
                    offsetof(PersistedState, crc));
}

bool validDailyRecord(const DailyRecord &record) {
  if ((record.flags & DAILY_RECORD_FLAG_VALID) == 0 || record.sequence == 0 ||
      !isValidUnix(record.timestampUtc)) {
    return false;
  }
  return record.crc ==
         crc16Ccitt(reinterpret_cast<const uint8_t *>(&record),
                    offsetof(DailyRecord, crc));
}

uint16_t stateSlotAddress(uint8_t slot) {
  return static_cast<uint16_t>(slot) * EEPROM_PAGE_SIZE;
}

uint16_t dailyRecordAddress(uint8_t slot) {
  return DAILY_QUEUE_START + static_cast<uint16_t>(slot) * EEPROM_PAGE_SIZE;
}

DailyRecordReadStatus readDailyRecordStatus(uint8_t slot, DailyRecord &record) {
  if (!storageReady || slot >= DAILY_QUEUE_CAPACITY) {
    return RECORD_READ_IO_ERROR;
  }
  int bytesRead = ee.readBlock(dailyRecordAddress(slot),
                               reinterpret_cast<uint8_t *>(&record),
                               sizeof(record));
  if (bytesRead != static_cast<int>(sizeof(record))) {
    return RECORD_READ_IO_ERROR;
  }
  if (!validDailyRecord(record)) {
    return RECORD_READ_CRC_INVALID;
  }
  return RECORD_READ_OK;
}

bool readDailyRecord(uint8_t slot, DailyRecord &record) {
  return readDailyRecordStatus(slot, record) == RECORD_READ_OK;
}

bool writeDailyRecord(uint8_t slot, DailyRecord &record) {
  if (!storageReady || slot >= DAILY_QUEUE_CAPACITY) {
    return false;
  }
  record.crc = crc16Ccitt(reinterpret_cast<const uint8_t *>(&record),
                          offsetof(DailyRecord, crc));
  return ee.writeBlockVerify(dailyRecordAddress(slot),
                             reinterpret_cast<const uint8_t *>(&record), sizeof(record));
}

bool writeStateCandidate(const PersistedState &candidate, uint8_t targetSlot) {
  if (!storageReady) {
    return false;
  }
  if (!ee.writeBlockVerify(stateSlotAddress(targetSlot),
                           reinterpret_cast<const uint8_t *>(&candidate),
                           sizeof(candidate))) {
    Serial.println(F("EEPROM: khong ghi duoc trang thai"));
    return false;
  }
  state = candidate;
  currentStateSlot = targetSlot;
  lastPersistedPulse = candidate.activePulse;
  return true;
}

bool persistState() {
  if (!storageReady) {
    return false;
  }

  PersistedState candidate = state;
  candidate.magic = STATE_MAGIC;
  candidate.schemaVersion = STATE_SCHEMA_VERSION;
  candidate.activePulse = readPulseCount();
  candidate.generation = state.generation + 1UL;
  candidate.reserved = 0;
  candidate.crc = crc16Ccitt(reinterpret_cast<const uint8_t *>(&candidate),
                             offsetof(PersistedState, crc));

  uint8_t nextSlot = currentStateSlot < 0
                         ? 0
                         : static_cast<uint8_t>((currentStateSlot + 1) % STATE_SLOT_COUNT);
  return writeStateCandidate(candidate, nextSlot);
}

bool loadState() {
  bool found = false;
  PersistedState newest = {};
  int16_t newestSlot = -1;
  bool readErrorDetected = false;

  for (uint8_t slot = 0; slot < STATE_SLOT_COUNT; slot++) {
    PersistedState candidate = {};
    int bytesRead = ee.readBlock(stateSlotAddress(slot),
                                 reinterpret_cast<uint8_t *>(&candidate),
                                 sizeof(candidate));
    if (bytesRead != static_cast<int>(sizeof(candidate))) {
      Serial.printf("EEPROM: short read/loi I2C tai state slot %u (%d/%d bytes)\n",
                    slot, bytesRead, static_cast<int>(sizeof(candidate)));
      readErrorDetected = true;
      continue;
    }
    if (!validState(candidate)) {
      continue;
    }
    if (!found || isNewerGeneration(candidate.generation, newest.generation)) {
      newest = candidate;
      newestSlot = slot;
      found = true;
    }
  }

  // Chinh sach an toan: Neu bat ky state slot nao tra ve short read/loi doc, tu choi su dung/khoi tao
  // va tuyet doi khong ghi EEPROM, ke ca khi slot khac doc duoc state hop le (vi slot loi co the la state moi hon).
  if (readErrorDetected) {
    Serial.println(F("EEPROM: phat hien loi doc/short read tai state slot, tu choi khoi tao de bao toan du lieu"));
    storageReady = false;
    return false;
  }

  if (!found) {
    // Chi khoi tao moi khi doc sach toan bo slot va khong gap loi I2C bus
    memset(&state, 0, sizeof(state));
    state.magic = STATE_MAGIC;
    state.schemaVersion = STATE_SCHEMA_VERSION;
    state.nextSequence = 1;
    currentStateSlot = -1;
    lastPersistedPulse = 0;
    stateLoaded = true;
    return true;
  }

  state = newest;
  currentStateSlot = newestSlot;
  noInterrupts();
  pulseCount += state.activePulse; // Keep pulses counted while EEPROM was unavailable.
  interrupts();
  lastPersistedPulse = state.activePulse;
  stateLoaded = true;
  return true;
}

void validateQueuedRecords() {
  if (!storageReady || state.queueCount == 0) {
    return;
  }

  uint8_t validCount = 0;
  for (uint8_t index = 0; index < state.queueCount; index++) {
    uint8_t slot = (state.queueHead + index) % DAILY_QUEUE_CAPACITY;
    DailyRecord record = {};
    DailyRecordReadStatus readStatus = readDailyRecordStatus(slot, record);

    if (readStatus == RECORD_READ_IO_ERROR) {
      // Neu short read/loi I2C: khong truncate, khong persist metadata; vo hieu hoa storage cho boot do va bao loi.
      Serial.printf("EEPROM: short read/loi I2C tai queue slot %u, vo hieu hoa storage de bao ve du lieu\n", slot);
      storageReady = false;
      return;
    }

    if (readStatus == RECORD_READ_CRC_INVALID) {
      // Record doc du nhung CRC sai: dung tai day de trim valid prefix
      break;
    }

    validCount++;
  }

  // Chi duoc trim valid prefix khi record doc du nhung CRC sai
  if (validCount != state.queueCount) {
    Serial.printf("EEPROM: cat hang doi tu %u con %u ban ghi hop le\n", state.queueCount, validCount);
    PersistedState beforeTrim = state;
    state.queueCount = validCount;
    if (!persistState()) {
      // Neu persist metadata trim that bai thi khoi phuc metadata goc trong RAM
      state = beforeTrim;
      Serial.println(F("EEPROM: persist trim hang doi that bai, da khoi phuc metadata goc trong RAM"));
    }
  }
}

bool initializeStorage() {
  if (!ee.begin() || !ee.isConnected()) {
    Serial.printf("EEPROM: khong tim thay tai 0x%02X\n", EEPROM_I2C_ADDRESS);
    storageReady = false;
    return false;
  }

  storageReady = true;
  if (!stateLoaded && !loadState()) {
    storageReady = false;
    Serial.println(F("EEPROM: khoi tao trang thai that bai"));
    return false;
  }
  validateQueuedRecords();
  if (storageReady && !persistState()) storageReady = false;
  if (storageReady) {
    Serial.printf("EEPROM: 0x%02X san sang, pending=%u, pulse=%lu\n",
                  EEPROM_I2C_ADDRESS, state.queueCount,
                  static_cast<unsigned long>(readPulseCount()));
  }
  return storageReady;
}

int apiGet(const String &url, String *response = nullptr) {
  if (WiFi.status() != WL_CONNECTED) {
    return -1;
  }
  HTTPClient http;
  if (!http.begin(apiClient, url)) {
    return -2;
  }
  http.setTimeout(HTTP_TIMEOUT_MS);
  int statusCode = http.GET();
  if (response != nullptr && statusCode > 0) {
    *response = http.getString();
  }
  http.end();
  return statusCode;
}

int apiPostJson(const String &url, const String &body, String &response) {
  if (WiFi.status() != WL_CONNECTED) {
    return -1;
  }
  HTTPClient http;
  if (!http.begin(apiClient, url)) {
    return -2;
  }
  http.setTimeout(HTTP_TIMEOUT_MS);
  http.addHeader(F("Content-Type"), F("application/json"));
  int statusCode = http.POST(body);
  if (statusCode > 0) {
    StreamString payload;
    int bytesRead = http.writeToStream(&payload);
    if (bytesRead < 0) statusCode = bytesRead;
    else response = payload;
  }
  http.end();
  return statusCode;
}

bool sendLivePulse(uint32_t pulse) {
  String url = String(BLYNK_API_BASE) + "batch/update?token=" + MAIN_TOKEN +
               "&" + PIN_LIVE + "=" + String(pulse);
  String response;
  int statusCode = apiGet(url, &response);
  if (statusCode == HTTP_CODE_OK) {
    return true;
  }
  Serial.printf("%s: HTTP %d\n", PIN_LIVE, statusCode);
  return false;
}

bool buildDailyUploadBody(String &body) {
  if (state.queueCount == 0) {
    return false;
  }

  body = "[";
  body.reserve(static_cast<unsigned int>(state.queueCount) * 32U + 2U);
  for (uint8_t index = 0; index < state.queueCount; index++) {
    uint8_t slot = (state.queueHead + index) % DAILY_QUEUE_CAPACITY;
    DailyRecord record = {};
    if (!readDailyRecord(slot, record)) {
      Serial.printf("%s: ban ghi EEPROM loi tai slot %u\n", PIN_DAILY, slot);
      return false;
    }

    if (index != 0) {
      body += ',';
    }
    char entry[48];
    unsigned long long timestampMs =
        static_cast<unsigned long long>(record.timestampUtc) * 1000ULL;
    snprintf(entry, sizeof(entry), "[%llu,%lu]", timestampMs,
             static_cast<unsigned long>(record.pulse));
    body += entry;
  }
  body += ']';
  return true;
}

bool uploadQueuedDailyRecords() {
  String body;
  if (!buildDailyUploadBody(body)) {
    return false;
  }

  String url = String(BLYNK_API_BASE) + "batch/update?token=" + MAIN_TOKEN +
               "&pin=" + PIN_DAILY;
  String response;
  int statusCode = apiPostJson(url, body, response);
  response.trim();
  if (statusCode == HTTP_CODE_OK && (response.length() == 0 || response == "OK")) {
    Serial.printf("%s: da gui %u ban ghi timestamped\n", PIN_DAILY, state.queueCount);
    return true;
  }

  Serial.printf("%s: HTTP %d, response=%s\n", PIN_DAILY, statusCode, response.c_str());
  return false;
}

bool enqueueClosedDay(uint32_t newDayKey) {
  if (!storageReady) {
    return false;
  }
  if (state.queueCount >= DAILY_QUEUE_CAPACITY) {
    if (!queueFullReported) {
      queueFullReported = true;
      Serial.printf("%s: hang doi day, chua the chot ngay\n", PIN_DAILY);
    }
    return false;
  }
  queueFullReported = false;

  uint32_t timestampUtc = closeTimestampUtc(state.activeDayKey);
  if (!isValidUnix(timestampUtc)) {
    Serial.println(F("RTC: ngay dang hoat dong khong hop le"));
    return false;
  }

  noInterrupts();
  uint32_t closedPulse = pulseCount;
  pulseCount = 0;
  interrupts();

  DailyRecord record = {};
  record.timestampUtc = timestampUtc;
  record.pulse = closedPulse;
  record.sequence = state.nextSequence;
  record.flags = DAILY_RECORD_FLAG_VALID;

  uint8_t tail = (state.queueHead + state.queueCount) % DAILY_QUEUE_CAPACITY;
  if (!writeDailyRecord(tail, record)) {
    noInterrupts();
    pulseCount += closedPulse;
    interrupts();
    Serial.println(F("EEPROM: khong ghi duoc du lieu chot ngay"));
    return false;
  }

  PersistedState candidate = state;
  candidate.magic = STATE_MAGIC;
  candidate.schemaVersion = STATE_SCHEMA_VERSION;
  candidate.activePulse = readPulseCount();
  candidate.generation = state.generation + 1UL;
  candidate.queueCount = state.queueCount + 1;
  candidate.nextSequence = state.nextSequence + 1;
  if (candidate.nextSequence == 0) {
    candidate.nextSequence = 1;
  }
  candidate.activeDayKey = newDayKey;
  candidate.reserved = 0;
  candidate.crc = crc16Ccitt(reinterpret_cast<const uint8_t *>(&candidate),
                             offsetof(PersistedState, crc));

  uint8_t nextSlot = currentStateSlot < 0
                         ? 0
                         : static_cast<uint8_t>((currentStateSlot + 1) % STATE_SLOT_COUNT);

  if (!writeStateCandidate(candidate, nextSlot)) {
    noInterrupts();
    pulseCount += closedPulse;
    interrupts();
    Serial.println(F("EEPROM: ghi header that bai, da khoi phuc pulse vao RAM de thu lai"));
    return false;
  }

  Serial.printf("Chot ngay: ts=%lu, pulse=%lu, pending=%u\n",
                static_cast<unsigned long>(timestampUtc),
                static_cast<unsigned long>(closedPulse), state.queueCount);
  nextDailyUploadMs = millis();
  return true;
}

void serviceClockAndRollover() {
  if (!storageReady || timeStatus() == timeNotSet) return;

  // TimeLib keeps running between cloud syncs, even if the RTC briefly fails.
  uint32_t localUnix = static_cast<uint32_t>(now());
  if (!isValidUnix(localUnix)) return;
  uint32_t todayKey = makeDayKey(DateTime(localUnix));
  if (state.activeDayKey == todayKey) return;

  uint32_t previousEnd = closeTimestampUtc(state.activeDayKey);
  uint32_t todayEnd = closeTimestampUtc(todayKey);
  if (previousEnd != 0 && todayEnd > previousEnd &&
      todayEnd - previousEnd == 86400UL) {
    enqueueClosedDay(todayKey);
  } else {
    // Carry the existing total into today; close it only when today ends.
    PersistedState before = state;
    state.activeDayKey = todayKey;
    if (!persistState()) state = before;
  }
}

void applyCloudTime(uint32_t cloudUnix) {
  if (!isValidUnix(cloudUnix)) return;

  setTime(cloudUnix); // Blynk supplies local time; do not add UTC+7 again.
  if (!rtcPresent) rtcPresent = rtcModule.begin();
  if (rtcPresent) rtcModule.adjust(DateTime(cloudUnix));
  DateTime checked;
  rtcTrusted = rtcPresent && readRtcTime(checked) &&
               checked.unixtime() >= cloudUnix && checked.unixtime() - cloudUnix <= 2;
  uint16_t beforeFlags = state.flags;
  if (rtcTrusted) state.flags |= STATE_FLAG_RTC_TRUSTED;
  else state.flags &= ~STATE_FLAG_RTC_TRUSTED;
  state.lastRtcUnix = cloudUnix;
  if (state.flags != beforeFlags) persistState();
  serviceClockAndRollover();
}

void serviceRecovery() {
  if (!storageReady) initializeStorage();
  // Retry every minute until time is set; thereafter sync once an hour.
  if (Blynk.connected() && (timeStatus() == timeNotSet || minute() == 0)) {
    Blynk.sendInternal("rtc", "sync");
  }
}

void servicePulsePersistence() {
  servicePulseInputFilter();
  if (!storageReady) {
    return;
  }

  uint32_t currentPulse = readPulseCount();
  if (currentPulse == lastPersistedPulse || !timeReached(millis(), nextPulsePersistMs)) {
    return;
  }

  if (persistState()) {
    nextPulsePersistMs = millis() + PULSE_PERSIST_MIN_INTERVAL_MS;
  } else {
    nextPulsePersistMs = millis() + 5000UL;
  }
}

void serviceLiveUpload() {
  uint32_t nowMs = millis();
  if (!timeReached(nowMs, nextLiveUploadMs)) {
    return;
  }
  nextLiveUploadMs = nowMs + LIVE_UPLOAD_INTERVAL_MS;

  uint32_t currentPulse = readPulseCount();
  if (currentPulse == lastLiveSentPulse) {
    return;
  }
  if (sendLivePulse(currentPulse)) {
    lastLiveSentPulse = currentPulse;
  }
}

void serviceDailyUpload() {
  if (!storageReady || state.queueCount == 0) {
    return;
  }

  uint32_t nowMs = millis();
  if (!timeReached(nowMs, nextDailyUploadMs)) {
    return;
  }

  if (WiFi.status() != WL_CONNECTED) {
    nextDailyUploadMs = nowMs + dailyRetryMs;
    return;
  }

  if (!uploadQueuedDailyRecords()) {
    nextDailyUploadMs = nowMs + dailyRetryMs;
    dailyRetryMs = dailyRetryMs >= DAILY_RETRY_MAX_MS / 2U
                       ? DAILY_RETRY_MAX_MS
                       : dailyRetryMs * 2U;
    return;
  }

  PersistedState beforeAck = state;
  uint8_t sentCount = state.queueCount;
  state.queueHead = (state.queueHead + sentCount) % DAILY_QUEUE_CAPACITY;
  state.queueCount = 0;
  queueFullReported = false;
  // A full queue blocked rollover: keep the accumulated total as today's value.
  if (sentCount == DAILY_QUEUE_CAPACITY && timeStatus() != timeNotSet) {
    uint32_t todayKey = currentLocalDayKey();
    if (todayKey > state.activeDayKey) state.activeDayKey = todayKey;
  }

  if (!persistState()) {
    state = beforeAck;
    nextDailyUploadMs = nowMs + dailyRetryMs;
    Serial.printf("EEPROM: chua luu duoc xac nhan %s, se gui lai\n", PIN_DAILY);
    return;
  }

  dailyRetryMs = DAILY_RETRY_MIN_MS;
  nextDailyUploadMs = nowMs + DAILY_RETRY_MIN_MS;
}

void setupWifiDiagnostics() {
  wifiConnectedHandler = WiFi.onStationModeConnected(
      [](const WiFiEventStationModeConnected &event) {
        Serial.printf("WiFi event: da lien ket AP, SSID=%s, channel=%u\n",
                      event.ssid.c_str(), event.channel);
      });

  wifiGotIpHandler = WiFi.onStationModeGotIP(
      [](const WiFiEventStationModeGotIP &event) {
        Serial.printf("WiFi event: da nhan IP=%s, gateway=%s\n",
                      event.ip.toString().c_str(), event.gw.toString().c_str());
      });

  wifiDisconnectedHandler = WiFi.onStationModeDisconnected(
      [](const WiFiEventStationModeDisconnected &event) {
        Serial.printf("WiFi event: mat ket noi, reason=%u, status=%d\n",
                      event.reason, static_cast<int>(WiFi.status()));
      });
}

void connectionStatus() {
  const wl_status_t wifiStatus = WiFi.status();
  if (wifiStatus != WL_CONNECTED) {
    Serial.printf("WiFi: dang ket noi lai, status=%d\n",
                  static_cast<int>(wifiStatus));
    WiFi.reconnect();
    return;
  }

  if (!Blynk.connected()) {
    Serial.println(F("Blynk: dang ket noi lai, khong restart ESP"));
    Blynk.connect(1000);
  }
}

void printTerminalDevice() {
  Serial.println(terminalText);
  String messageUrl = String(BLYNK_API_BASE) + "batch/update?token=" +
                      BLYNK_AUTH_TOKEN + "&" + PIN_TERMINAL + "=" + urlEncode(terminalText);
  int messageStatus = apiGet(messageUrl);
  if (messageStatus != HTTP_CODE_OK) {
    Serial.printf("%s API: HTTP %d\n", PIN_TERMINAL, messageStatus);
  }
}

void scanI2cOnce() {
  if (!keyI2cScan) {
    return;
  }
  keyI2cScan = false;

  String report = "Firmware: " BLYNK_FIRMWARE_VERSION "\n";
  report += "Reset: " + ESP.getResetReason() + "\n";
  report += "Last OTA: " + lastOtaStatus + "\n";
  if (CleanRangeOta::lastMinimumHeap() > 0) {
    report += "OTA min heap: " + String(CleanRangeOta::lastMinimumHeap()) + "\n";
  }
  report += "Heap: " + String(ESP.getFreeHeap()) +
            ", max block: " + String(ESP.getMaxFreeBlockSize()) + "\n";
  report += "I2C scan:\n";
  uint8_t found = 0;
  uint8_t scanErrors = 0;
  for (uint8_t address = 1; address < 127; address++) {
    Wire.beginTransmission(address);
    uint8_t error = Wire.endTransmission();
    if (error == 0) {
      char line[24];
      snprintf(line, sizeof(line), "- found 0x%02X\n", address);
      report += line;
      found++;
    } else if (error != 2) {
      scanErrors++;
    }
  }
  if (found == 0) {
    report += "- I2C ERROR: no device found\n";
  }
  if (scanErrors > 0) {
    report += "- I2C ERROR: bus communication failure (" + String(scanErrors) + ")\n";
  }
  report += "Pulse accepted: " + String(readPulseCount()) + "\n";
  report += "Pulse rejected: " + String(readRejectedPulseCount()) + "\n";
  report += "Pulse glitches ignored: " + String(readIgnoredPulseGlitchCount()) + "\n";
  report += "WiFi: " + String(WiFi.RSSI()) + " dBm\n";
  terminalText = report;
  printTerminalDevice();
}

BLYNK_CONNECTED() {
  Blynk.sendInternal("rtc", "sync");
}

BLYNK_WRITE(InternalPinRTC) {
  uint32_t cloudUnix = strtoul(param.asStr(), nullptr, 10);
  applyCloudTime(cloudUnix);
}

BLYNK_WRITE(V0) {
  String command = param.asStr();
  if (command.startsWith("ota_info:")) {
    String requestId = command.substring(9);
    if (requestId.length() != 12) return;
    terminalText = "ota_reply:" + requestId +
                   "|version=" BLYNK_FIRMWARE_VERSION +
                   "|last=" + CleanRangeOta::lastStatus() +
                   "|heap=" + String(ESP.getFreeHeap());
    if (CleanRangeOta::lastMinimumHeap() > 0) {
      terminalText += "|ota_min=" + String(CleanRangeOta::lastMinimumHeap());
    }
    printTerminalDevice();
  } else if (command.startsWith("ota_prepare:")) {
    String requestId = command.substring(12);
    if (requestId.length() != 12) return;
    if (!persistState()) {
      terminalText = "ota_reject:" + requestId + "|reason=persist";
    } else if (!CleanRangeOta::scheduleRequest(1200UL)) {
      terminalText = "ota_reject:" + requestId + "|reason=rtc";
    } else {
      terminalText = "ota_accept:" + requestId +
                     "|version=" BLYNK_FIRMWARE_VERSION;
    }
    printTerminalDevice();
    apiClient.stop();
  } else if (command == "rst") {
    persistState();
    terminalText = "ESP khoi dong lai sau 3s";
    printTerminalDevice();
    delay(3000);
    ESP.restart();
  } else if (command == "update") {
    if (!persistState()) {
      terminalText = "OTA error: khong luu duoc du lieu hien tai";
      printTerminalDevice();
      return;
    }
    if (!CleanRangeOta::scheduleRequest(1200UL)) {
      terminalText = "OTA error: khong ghi duoc yeu cau vao RTC memory";
      printTerminalDevice();
      return;
    }
    terminalText = "Da nhan lenh OTA; ESP se khoi dong vao che do cap nhat sach";
    printTerminalDevice();
    apiClient.stop();
  } else if (command == "rst_vl") {
    if (!storageReady || timeStatus() == timeNotSet) return;
    PersistedState before = state;
    noInterrupts();
    uint32_t clearedPulse = pulseCount;
    pulseCount = 0;
    interrupts();
    state.activeDayKey = currentLocalDayKey();
    if (!persistState()) {
      state = before;
      noInterrupts();
      pulseCount += clearedPulse;
      interrupts();
      terminalText = "EEPROM error; giu nguyen Volume hien tai";
    } else {
      lastLiveSentPulse = UINT32_MAX;
      terminalText = "Da reset Volume hien tai; giu nguyen du lieu ngay dang cho gui";
    }
    printTerminalDevice();
  } else if (command == "i2c") {
    keyI2cScan = true;
  } else if (command == "savedata") {
    bool saved = persistState();
    terminalText = saved ? "DATA_SAVE... ok!" : "DATA_SAVE... error!";
    printTerminalDevice();
  }
}

void setup() {
  Serial.begin(115200);

  // Kiem tra trang thai OTA sach tu RTC memory truoc khi khoi tao bat ky dich vu nao
  if (CleanRangeOta::handleBoot(ssid, password, URL_fw_Bin,
                                BLYNK_FIRMWARE_VERSION)) {
    return;
  }
  lastOtaStatus = CleanRangeOta::lastStatus();

  setupWifiDiagnostics();
  WiFi.mode(WIFI_STA);
  Serial.printf("WiFi: bat dau ket noi SSID=%s, MAC=%s\n", ssid,
                WiFi.macAddress().c_str());
  WiFi.begin(ssid, password);
  Blynk.config(BLYNK_AUTH_TOKEN);
  apiClient.setInsecure();

  Wire.begin();
  Wire.setClock(100000UL);
  rtcPresent = rtcModule.begin();
  bool rtcStopped = true;
  if (rtcPresent) {
#if defined(USE_RTC_DS1307)
    rtcStopped = !rtcModule.isrunning();
#elif defined(USE_RTC_DS3231)
    rtcStopped = rtcModule.lostPower();
#endif
  } else {
#if defined(USE_RTC_DS1307)
    Serial.println(F("RTC: khong tim thay DS1307 tai 0x68"));
#elif defined(USE_RTC_DS3231)
    Serial.println(F("RTC: khong tim thay DS3231 tai 0x68"));
#endif
  }

  initializeStorage();

  DateTime bootTime;
  if (rtcPresent && !rtcStopped && (state.flags & STATE_FLAG_RTC_TRUSTED) != 0 &&
      readRtcTime(bootTime)) {
    rtcTrusted = true;
    setTime(bootTime.unixtime());
#if defined(USE_RTC_DS1307)
    Serial.println(F("RTC: dung thoi gian DS1307 da dong bo"));
#elif defined(USE_RTC_DS3231)
    Serial.println(F("RTC: dung thoi gian DS3231 da dong bo"));
#endif
  } else {
    rtcTrusted = false;
    if ((state.flags & STATE_FLAG_RTC_TRUSTED) != 0) {
      state.flags &= ~STATE_FLAG_RTC_TRUSTED;
      persistState();
    }
    Serial.println(F("RTC: cho dong bo thoi gian tu Blynk"));
  }

  pinMode(FLOW_PULSE_PIN, INPUT);
  attachInterrupt(digitalPinToInterrupt(FLOW_PULSE_PIN), buttonPressed, CHANGE);
  serviceClockAndRollover();

  timer.setInterval(1000L, serviceClockAndRollover);
  timer.setInterval(250L, servicePulsePersistence);
  timer.setInterval(5000L, serviceLiveUpload);
  timer.setInterval(5000L, serviceDailyUpload);
  timer.setInterval(60000L, connectionStatus);
  timer.setInterval(60000L, serviceRecovery);
  timer.setInterval(1000L, scanI2cOnce);
}

void loop() {
  CleanRangeOta::service();
  Blynk.run();
  timer.run();
}
