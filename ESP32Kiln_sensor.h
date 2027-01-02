/*
** Thermocouple modules: raw data decoding, measuring limits and heating supervision
**
** Plain C++ without any Arduino dependency, so it can be tested on a PC: see test/run.sh
*/
#ifndef ESP32KILN_SENSOR_H
#define ESP32KILN_SENSOR_H

#include <stdint.h>
#include <stdlib.h>
#include <ctype.h>
#include <string.h>
#include <math.h>

// Thermocouple_Module preference
typedef enum {
  TC_MAX6675 = 0,   // type K only, saturates at 1023.75C
  TC_MAX31855 = 1,  // one type per chip version - MAX31855K assumed
  TC_MAX31856 = 2,  // type chosen by software
  TC_MODULE_end
} TC_MODULE;

// Thermocouple_Type preference - same codes as the MAX31856 CR1 register
typedef enum {
  TC_TYPE_B = 0,    // not selectable: the MAX31856 can't measure it below 250C, so a cold kiln could never start
  TC_TYPE_E = 1,
  TC_TYPE_J = 2,
  TC_TYPE_K = 3,
  TC_TYPE_N = 4,
  TC_TYPE_R = 5,
  TC_TYPE_S = 6,
  TC_TYPE_T = 7,
  TC_TYPE_end
} TC_TYPE;

typedef enum {
  TC_OK,
  TC_STARTING,      // configured, first conversion not finished yet
  TC_NO_RESPONSE,   // module missing, badly wired, or not the one chosen in preferences
  TC_OPEN,          // thermocouple unplugged or broken
  TC_FAULT,         // thermocouple wire shorted to ground or supply
  TC_RANGE,         // outside of what module/thermocouple can measure
  TC_BAD_CONFIG     // module can't read this thermocouple type
} TC_STATUS;

struct TC_READING {
  TC_STATUS status;
  double temp;      // hot junction, C
  double cold;      // cold junction (module) temperature, C - 0 if module does not report it
};

// One thermocouple module on the bus
struct TC_SENSOR {
  uint8_t cs;
  uint8_t module, type;       // what is applied now - preferences can already be different
  bool ready;                 // configuration was sent (MAX31856 only)
  unsigned long ready_time;   // ..and when
};

// Forgive one error after every 10 good readouts. Forgiving faster would hide a module that fails every
// other time - like a MAX31855 used with MAX6675 setting, which reads half of the real temperature.
inline void tc_good_reading(uint8_t &errors, uint8_t &good) {
  if (!errors) good = 0;
  else if (++good >= 10) { good = 0; errors--; }
}

// Letters for types, in code order
static const char TC_Type_Letters[] = "BEJKNRST";

// "S", "s" or "6" -> 6. Returns -1 if it's not a selectable type
inline int tc_parse_type(const char *s) {
  int t = -1;
  if (!s || !s[0] || s[1]) return -1;
  if (isdigit((unsigned char)s[0])) t = s[0] - '0';
  else {
    const char *p = strchr(TC_Type_Letters, toupper((unsigned char)s[0]));
    if (p) t = p - TC_Type_Letters;
  }
  return (t > TC_TYPE_B && t < TC_TYPE_end) ? t : -1;
}

// "MAX31856" or "2" -> 2. Returns -1 if unknown
inline int tc_parse_module(const char *s) {
  if (!s) return -1;
  if (!strcasecmp(s, "MAX6675")) return TC_MAX6675;
  if (!strcasecmp(s, "MAX31855")) return TC_MAX31855;
  if (!strcasecmp(s, "MAX31856")) return TC_MAX31856;
  if (s[0] >= '0' && s[0] < '0' + TC_MODULE_end && !s[1]) return s[0] - '0';
  return -1;
}

inline bool tc_config_ok(uint8_t module, uint8_t type) {
  if (module == TC_MAX31856) return type > TC_TYPE_B && type < TC_TYPE_end;
  return module < TC_MODULE_end && type == TC_TYPE_K;
}

// Highest temperature we accept to work at. It has to stay below the point where the reading
// saturates, otherwise the over temperature cut-off could never trip.
inline uint16_t tc_max_temp(uint8_t module, uint8_t type) {
  if (!tc_config_ok(module, type)) return 0;
  if (module == TC_MAX6675) return 1000;    // saturates at 1023.75
  switch (type) {
    case TC_TYPE_E: return 980;             // 1000
    case TC_TYPE_J: return 1180;            // 1200
    case TC_TYPE_K: return 1350;            // 1372
    case TC_TYPE_N: return 1280;            // 1300
    case TC_TYPE_R:
    case TC_TYPE_S: return 1745;            // 1768
    case TC_TYPE_T: return 380;             // 400
  }
  return 0;
}

inline TC_READING tc_result(TC_STATUS st, double temp = 0, double cold = 0) {
  TC_READING r;
  r.status = st; r.temp = temp; r.cold = cold;
  return r;
}

inline TC_READING tc_decode_max6675(uint16_t raw) {
  if (raw == 0 || (raw & 0x8002)) return tc_result(TC_NO_RESPONSE);  // bits 15 and 1 are always 0
  if (raw & 0x0004) return tc_result(TC_OPEN);
  return tc_result(TC_OK, (raw >> 3) * 0.25);
}

inline TC_READING tc_decode_max31855(uint32_t raw) {
  if (raw == 0 || (raw & 0x00020008UL)) return tc_result(TC_NO_RESPONSE);  // bits 17 and 3 are always 0
  if (raw & 0x1) return tc_result(TC_OPEN);
  if (raw & 0x00010006UL) return tc_result(TC_FAULT);
  int32_t t = (int32_t)raw >> 18;             // 14 bits, signed
  int32_t c = (int16_t)(raw & 0xFFFF) >> 4;   // 12 bits, signed
  return tc_result(TC_OK, t * 0.25, c * 0.0625);
}

// MAX31856 configuration: automatic conversion, open circuit detection, 50Hz mains filter, 4 samples averaged
#define MAX31856_CR0_OFF 0x11
#define MAX31856_CR0 0x91
#define MAX31856_CR1(type) (0x20 | (type))

// regs - registers 0x00-0x0F as read in one go
inline TC_READING tc_decode_max31856(const uint8_t *regs, uint8_t type) {
  // Reading our configuration back proves that it's really a MAX31856, and that it did not lose power
  if ((regs[0] & 0xBD) != MAX31856_CR0 || regs[1] != MAX31856_CR1(type)) return tc_result(TC_NO_RESPONSE);
  uint8_t sr = regs[0x0F];
  if (sr & 0x01) return tc_result(TC_OPEN);
  if (sr & 0x02) return tc_result(TC_FAULT);
  if (sr & 0xC0) return tc_result(TC_RANGE);
  int32_t t = (int32_t)(((uint32_t)regs[0x0C] << 24) | ((uint32_t)regs[0x0D] << 16) | ((uint32_t)regs[0x0E] << 8)) >> 13;  // 19 bits, signed
  int32_t c = (int16_t)(((uint16_t)regs[0x0A] << 8) | regs[0x0B]) >> 2;  // 14 bits, signed
  return tc_result(TC_OK, t * 0.0078125, c * 0.015625);
}


/*
** DS18B20 (1-Wire)
*/
// Dallas CRC8 - gives 0 when calculated over the data together with its CRC byte
inline uint8_t ds18b20_crc(const uint8_t *d, uint8_t len) {
  uint8_t crc = 0;
  while (len--) {
    crc ^= *d++;
    for (uint8_t b = 0; b < 8; b++) crc = (crc & 1) ? (crc >> 1) ^ 0x8C : crc >> 1;
  }
  return crc;
}

// d - all 9 bytes of the scratchpad. Returns false if they can't be trusted
inline bool ds18b20_decode(const uint8_t *d, float &temp) {
  if (ds18b20_crc(d, 9)) return false;
  if ((d[4] & 0x9F) != 0x1F) return false;    // fixed bits of the configuration - data line shorted to ground passes the CRC
  int16_t raw = (int16_t)(((uint16_t)d[1] << 8) | d[0]);
  if (raw == 0x0550 && d[6] == 0x0C) return false;    // 85C from power-up: sensor was restarted and did not measure yet
  if (raw < -55 * 16 || raw > 125 * 16) return false;
  temp = raw / 16.0f;
  return true;
}

// Temperature that stops the fan: at least 1C below the one that starts it, whatever was typed in the preferences
inline uint16_t ssr_fan_off_temp(uint16_t limit, uint16_t off) {
  return off < limit ? off : (limit ? limit - 1 : 0);
}

// Should the radiator fan run? on - is it running now, firing - can the SSR be heating
inline bool ssr_fan_wanted(bool on, float temp, uint16_t limit, uint16_t off, bool firing) {
  if (!limit) return false;
  if (temp != temp) return firing;    // NAN: sensor does not answer - cool blindly as long as the SSR can heat up
  return on ? temp > ssr_fan_off_temp(limit, off) : temp > limit;
}


/*
** Lock after a fault
*/
// Error numbers, 0 = none. lock - fault that forbids any heating until the power is cut, last - the one before the power came back, only to be read
struct FAULT_MEMORY {
  uint8_t lock, last;
};

// What to do with the saved faults when the controller starts. Only a real power-on takes the lock away: the cause stays readable as the last fault.
// crashed - a firing was cut by a reset that nobody asked for, crash - its error number
inline FAULT_MEMORY fault_at_start(FAULT_MEMORY saved, bool power_on, bool crashed, uint8_t crash) {
  if (power_on) {
    if (saved.lock) { saved.last = saved.lock; saved.lock = 0; }
  } else if (crashed && !saved.lock) saved.lock = crash;
  return saved;
}


/*
** Heating supervision
*/
typedef enum {
  HEAT_OK,
  HEAT_NO_RISE,   // we are heating but temperature does not follow: broken element, thermocouple out of the kiln..
  HEAT_STUCK      // heater is commanded off but temperature is climbing: SSR failed closed
} HEAT_STATE;

#define HEAT_RISE_STEP 5      // expected rise (C) in every Thermal_Runaway window
#define HEAT_DWELL_MARGIN 50  // when not on a heating ramp, how far below set temperature is a failure (C)
#define HEAT_STUCK_RISE 50    // rise (C) with heater off - has to be more than normal overshoot

struct HEAT_GUARD {
  bool rising, off;
  double rise_ref, off_ref;
  uint32_t rise_start;

  void reset() { rising = off = false; }

  // Call it regularly while program is running. window - minutes, 0 = do not check for missing rise
  HEAT_STATE update(uint32_t now, double temp, double set, bool ramp_up, bool heater, uint16_t window) {
    if (heater) off = false;
    else if (!off || temp < off_ref) { off = true; off_ref = temp; }
    else if (temp > off_ref + HEAT_STUCK_RISE) return HEAT_STUCK;

    if (!window || set <= temp + (ramp_up ? HEAT_RISE_STEP : HEAT_DWELL_MARGIN)) rising = false;
    else if (!rising || temp >= rise_ref + HEAT_RISE_STEP) {
      rising = true;
      rise_ref = temp;
      rise_start = now;
    } else if (now - rise_start >= (uint32_t)window * 60000UL) return HEAT_NO_RISE;
    return HEAT_OK;
  }
};

#endif
