#include <stdio.h>
#include <math.h>
#include "../ESP32Kiln_sensor.h"

static int failed = 0, checks = 0;
#define CHECK(x) do { checks++; if (!(x)) { failed++; printf("FAILED line %d: %s\n", __LINE__, #x); } } while (0)
static bool near(double a, double b) { return fabs(a - b) < 0.02; }

static void regs(uint8_t *r, uint8_t type, double temp, double cold, uint8_t fault) {
  memset(r, 0, 16);
  r[0] = MAX31856_CR0; r[1] = MAX31856_CR1(type);
  uint32_t t = (uint32_t)((int32_t)lround(temp * 128)) << 5;
  uint16_t c = (uint16_t)((int16_t)lround(cold * 64)) << 2;
  r[0xA] = c >> 8; r[0xB] = c;
  r[0xC] = t >> 16; r[0xD] = t >> 8; r[0xE] = t;
  r[0xF] = fault;
}

static uint32_t max31855(double temp, double cold) {
  return ((uint32_t)(int32_t)lround(temp * 4) << 18) | (((uint32_t)(int32_t)lround(cold * 16) & 0xFFF) << 4);
}

int main() {
  // Settings
  CHECK(tc_parse_type("K") == 3); CHECK(tc_parse_type("s") == 6); CHECK(tc_parse_type("5") == TC_TYPE_R);
  CHECK(tc_parse_type("B") == -1); CHECK(tc_parse_type("0") == -1); CHECK(tc_parse_type("8") == -1);
  CHECK(tc_parse_type("") == -1); CHECK(tc_parse_type("KK") == -1); CHECK(tc_parse_type("X") == -1);
  CHECK(tc_parse_module("MAX31856") == 2); CHECK(tc_parse_module("max6675") == 0); CHECK(tc_parse_module("1") == 1);
  CHECK(tc_parse_module("3") == -1); CHECK(tc_parse_module("") == -1);
  CHECK(tc_config_ok(TC_MAX31856, TC_TYPE_S)); CHECK(!tc_config_ok(TC_MAX31855, TC_TYPE_S));
  CHECK(!tc_config_ok(TC_MAX6675, TC_TYPE_J)); CHECK(!tc_config_ok(0xFF, 0xFF)); CHECK(!tc_config_ok(TC_MAX31856, TC_TYPE_end));
  CHECK(tc_max_temp(TC_MAX6675, TC_TYPE_K) < 1023); CHECK(tc_max_temp(TC_MAX31856, TC_TYPE_K) == 1350);
  CHECK(tc_max_temp(TC_MAX31855, TC_TYPE_S) == 0);

  // MAX6675
  CHECK(tc_decode_max6675(0).status == TC_NO_RESPONSE); CHECK(tc_decode_max6675(0xFFFF).status == TC_NO_RESPONSE);
  CHECK(tc_decode_max6675((100 << 3) | 4).status == TC_OPEN);
  CHECK(tc_decode_max6675(100 << 3).status == TC_OK && near(tc_decode_max6675(100 << 3).temp, 25));

  // MAX31855, values from the datasheet
  CHECK(tc_decode_max31855(0).status == TC_NO_RESPONSE); CHECK(tc_decode_max31855(0xFFFFFFFF).status == TC_NO_RESPONSE);
  CHECK(near(tc_decode_max31855(0x64000000).temp, 1600)); CHECK(near(tc_decode_max31855(0xF0600000).temp, -250));
  CHECK(near(tc_decode_max31855(max31855(1000, 25.5)).temp, 1000)); CHECK(near(tc_decode_max31855(max31855(1000, 25.5)).cold, 25.5));
  CHECK(near(tc_decode_max31855(max31855(20, -10)).cold, -10));
  CHECK(tc_decode_max31855(max31855(20, 20) | 0x10001).status == TC_OPEN);
  CHECK(tc_decode_max31855(max31855(20, 20) | 0x10002).status == TC_FAULT);

  // MAX31856
  uint8_t r[16];
  regs(r, TC_TYPE_S, 1234.5, 31.25, 0);
  CHECK(tc_decode_max31856(r, TC_TYPE_S).status == TC_OK && near(tc_decode_max31856(r, TC_TYPE_S).temp, 1234.5));
  CHECK(near(tc_decode_max31856(r, TC_TYPE_S).cold, 31.25));
  CHECK(tc_decode_max31856(r, TC_TYPE_K).status == TC_NO_RESPONSE);     // chip is set to another type
  regs(r, TC_TYPE_K, -12.25, -5.5, 0);
  CHECK(near(tc_decode_max31856(r, TC_TYPE_K).temp, -12.25) && near(tc_decode_max31856(r, TC_TYPE_K).cold, -5.5));
  regs(r, TC_TYPE_K, 20, 20, 0x01); CHECK(tc_decode_max31856(r, TC_TYPE_K).status == TC_OPEN);
  regs(r, TC_TYPE_K, 20, 20, 0x02); CHECK(tc_decode_max31856(r, TC_TYPE_K).status == TC_FAULT);
  regs(r, TC_TYPE_K, 1372, 20, 0x40); CHECK(tc_decode_max31856(r, TC_TYPE_K).status == TC_RANGE);
  memset(r, 0, 16); CHECK(tc_decode_max31856(r, TC_TYPE_K).status == TC_NO_RESPONSE);
  memset(r, 0xFF, 16); CHECK(tc_decode_max31856(r, TC_TYPE_K).status == TC_NO_RESPONSE);

  // DS18B20, values from its datasheet
  uint8_t d[9]; float ds = 0;
  #define DS(lsb, msb, cfg, b6) d[0] = lsb; d[1] = msb; d[2] = 0x4B; d[3] = 0x46; d[4] = cfg; d[5] = 0xFF; d[6] = b6; d[7] = 0x10; d[8] = ds18b20_crc(d, 8)
  const uint8_t rom[8] = {0x02, 0x1C, 0xB8, 0x01, 0x00, 0x00, 0x00, 0xA2};    // example of Maxim application note 27
  CHECK(ds18b20_crc(rom, 8) == 0);
  DS(0x91, 0x01, 0x7F, 0x0F); CHECK(ds18b20_decode(d, ds) && near(ds, 25.0625));
  DS(0x5E, 0xFF, 0x7F, 0x02); CHECK(ds18b20_decode(d, ds) && near(ds, -10.125));
  DS(0x50, 0x05, 0x7F, 0x10); CHECK(ds18b20_decode(d, ds) && near(ds, 85));     // really 85C
  DS(0x50, 0x05, 0x7F, 0x0C); CHECK(!ds18b20_decode(d, ds));                    // 85C after power-up
  DS(0x91, 0x01, 0x7F, 0x0F); d[0] ^= 0x04; CHECK(!ds18b20_decode(d, ds));      // one wrong bit
  memset(d, 0, 9); CHECK(!ds18b20_decode(d, ds));                               // shorted to ground
  memset(d, 0xFF, 9); CHECK(!ds18b20_decode(d, ds));                            // unplugged while reading

  // Radiator fan, limit 50C
  CHECK(!ssr_fan_wanted(false, 50, 50, 45, true) && ssr_fan_wanted(false, 50.1f, 50, 45, false));
  CHECK(ssr_fan_wanted(true, 45.1f, 50, 45, false) && !ssr_fan_wanted(true, 45, 50, 45, true));
  CHECK(ssr_fan_wanted(false, NAN, 50, 45, true) && !ssr_fan_wanted(true, NAN, 50, 45, false));   // sensor lost
  CHECK(!ssr_fan_wanted(true, 90, 0, 45, true) && !ssr_fan_wanted(false, NAN, 0, 45, true));      // disabled
  CHECK(ssr_fan_wanted(true, 31, 50, 30, false) && !ssr_fan_wanted(true, 30, 50, 30, false));  // own stop temperature
  CHECK(ssr_fan_off_temp(40, 45) == 39 && ssr_fan_off_temp(50, 45) == 45 && ssr_fan_off_temp(0, 45) == 0);

  // MAX31855 connected, but MAX6675 chosen: it would read half of the temperature. Has to be noticed before 100C
  uint8_t errors = 0, good = 0; double t;
  for (t = 20; t < 1000 && errors <= 5; t += 0.05) {
    if (tc_decode_max6675(max31855(t, 25) >> 16).status != TC_OK) errors++; else tc_good_reading(errors, good);
  }
  CHECK(t < 100);

  // Heating supervision, one call per second
  HEAT_GUARD g; HEAT_STATE st; uint32_t s;
  #define RUN(sec, temp, set, ramp, heat, win) g.reset(); st = HEAT_OK; for (s = 0; s < (sec) && st == HEAT_OK; s++) st = g.update(0xFFFFF000u + s * 1000, temp, set, ramp, heat, win)
  RUN(36000, 20 + s * 0.02, 60 + s * 0.02, true, true, 30);  CHECK(st == HEAT_OK);        // healthy ramp, lagging 40C
  RUN(36000, 20, 20 + s * 0.02, true, true, 30);             CHECK(st == HEAT_NO_RISE && s > 1800 && s < 2200);  // dead element
  RUN(36000, 20, 20 + s * 0.02, true, true, 0);              CHECK(st == HEAT_OK);        // disabled
  RUN(36000, 1190, 1200, false, true, 30);                   CHECK(st == HEAT_OK);        // dwell a bit too low
  RUN(36000, s < 600 ? 1200 : 200, 1200, false, true, 30);   CHECK(st == HEAT_NO_RISE && s < 2500);  // thermocouple fell out while dwelling
  RUN(36000, 1200 - s * 0.03, 1000 - s * 0.03, false, false, 30); CHECK(st == HEAT_OK);   // slow cooling
  RUN(36000, 1200 + (s < 300 ? s * 0.1 : 30), 1190, false, false, 30); CHECK(st == HEAT_OK);  // overshoot
  RUN(36000, 1000 + s * 0.1, 990, false, false, 0);          CHECK(st == HEAT_STUCK && s < 520);     // SSR stuck
  RUN(36000, 20 + (s % 7200) * 0.004, 0, false, false, 0);   CHECK(st == HEAT_OK);        // no program: warm day
  RUN(36000, s < 3000 ? 900 - s * 0.1 : 600 + (s - 3000) * 0.1, 0, false, false, 0); CHECK(st == HEAT_STUCK && s > 3400 && s < 3600);  // SSR fails while cooling, no program

  // Lock after a fault (error 9), crash during a firing is 18
  FAULT_MEMORY f;
  #define START(l, la, on, cr) f = FAULT_MEMORY{l, la}; f = fault_at_start(f, on, cr, 18)
  START(0, 0, true, false);  CHECK(!f.lock && !f.last);
  START(9, 0, true, false);  CHECK(!f.lock && f.last == 9);       // power was cut: free, cause still readable
  START(9, 3, true, true);   CHECK(!f.lock && f.last == 9);
  START(0, 9, true, false);  CHECK(!f.lock && f.last == 9);       // and after another power cut
  START(9, 0, false, false); CHECK(f.lock == 9 && !f.last);       // restarted from the menu or after an update: still locked
  START(9, 0, false, true);  CHECK(f.lock == 9);                  // first cause is kept
  START(0, 0, false, true);  CHECK(f.lock == 18);                 // crash during a firing
  START(0, 0, true, true);   CHECK(!f.lock && !f.last);           // power failure during a firing is not a fault of the kiln

  printf("%d checks, %d failed\n", checks, failed);
  return failed ? 1 : 0;
}
