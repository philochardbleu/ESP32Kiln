/*
** Function for relays (SSR, EMR) and temperature sensors
**
*/
#include <SPI.h>

SPIClass *ESP32_SPI = new SPIClass(HSPI);

TC_SENSOR SensorA = {MAXCS1, 0xFF, 0xFF, false, 0};
boolean TempA_seeded=false;   // kiln_temp comes from real readouts

// If we have defines power meter pins
#ifdef ENERGY_MON_PIN
#include <EmonLib.h>
#define ENERGY_MON_AMPS 30        // how many amps produces 1V on your meter (usualy with voltage output meters it's their max value).
#define EMERGY_MON_VOLTAGE 110    // what is your mains voltage
#define ENERGY_IGNORE_VALUE 0.4   // if measured current is below this - ignore it (it's just noise)
EnergyMonitor emon1;
#endif
uint16_t Energy_Wattage=0;        // keeping present power consumtion in Watts
double Energy_Usage=0;            // total energy used (Watt/time)

// If you have second thermoucouple
#ifdef MAXCS2
TC_SENSOR SensorB = {MAXCS2, MAXCS2_MODULE, TC_TYPE_K, false, 0};
#endif

volatile boolean SSR_On; // just to narrow down state changes.. I don't know if this is needed/faster

// Simple functions to enable/disable SSR - for clarity, everything is separate
//
void Enable_SSR(){
  if(!SSR_On){
    digitalWrite(SSR1_RELAY_PIN, HIGH);
#ifdef SSR2_RELAY_PIN
    digitalWrite(SSR2_RELAY_PIN, HIGH);
#endif
    SSR_On=true;
  }
}

void Disable_SSR(){
  if(SSR_On){
    digitalWrite(SSR1_RELAY_PIN, LOW);
#ifdef SSR2_RELAY_PIN
    digitalWrite(SSR2_RELAY_PIN, LOW);
#endif
    SSR_On=false;
  }
}

void Enable_EMR(){
  digitalWrite(EMR_RELAY_PIN, HIGH);
}

void Disable_EMR(){
  digitalWrite(EMR_RELAY_PIN, LOW);
}

// Turn heater on/off according to pid_out - called every second while program is running
//
void Control_heater(unsigned long now){
uint16_t window=Prefs[PRF_PID_WINDOW].value.uint16;

  if(now-windowStartTime>window) windowStartTime+=window;   // time to shift the Relay Window
  // Never heat without valid temperature - even if we are still below error grace count
  if(TempA_status==TC_OK && pid_out*PID_WINDOW_DIVIDER>now-windowStartTime) Enable_SSR();
  else Disable_SSR();
}


// Full duplex transfer with one module - data is replaced with what module has sent
//
void TC_transfer(TC_SENSOR &s, uint8_t *data, uint8_t len){
  // MAX31856 needs mode 1, others mode 0. 1MHz is fine for all of them
  ESP32_SPI->beginTransaction(SPISettings(1000000, MSBFIRST, s.module==TC_MAX31856 ? SPI_MODE1 : SPI_MODE0));
  digitalWrite(s.cs, LOW);
  delayMicroseconds(1);
  ESP32_SPI->transfer(data, len);
  digitalWrite(s.cs, HIGH);
  ESP32_SPI->endTransaction();
}


void MAX31856_configure(TC_SENSOR &s){
uint8_t off[2]={0x80, MAX31856_CR0_OFF};                            // mains filter can be changed only when conversions are off
uint8_t type[2]={0x81, (uint8_t)MAX31856_CR1(s.type)};
uint8_t on[2]={0x80, MAX31856_CR0};

  TC_transfer(s, off, 2);
  TC_transfer(s, type, 2);
  TC_transfer(s, on, 2);
  s.ready=true;
  s.ready_time=millis();
}


// Read temperature from any supported module
//
TC_READING TC_read(TC_SENSOR &s){
uint8_t d[17]={0};

  if(!tc_config_ok(s.module, s.type)) return tc_result(TC_BAD_CONFIG);
  if(s.module==TC_MAX6675){
    TC_transfer(s, d, 2);
    return tc_decode_max6675(((uint16_t)d[0]<<8)|d[1]);
  }
  if(s.module==TC_MAX31855){
    TC_transfer(s, d, 4);
    return tc_decode_max31855(((uint32_t)d[0]<<24)|((uint32_t)d[1]<<16)|((uint32_t)d[2]<<8)|d[3]);
  }

  if(!s.ready){
    MAX31856_configure(s);
    return tc_result(TC_STARTING);
  }
  if(millis()-s.ready_time<500) return tc_result(TC_STARTING);      // first conversion takes about 300ms
  TC_transfer(s, d, 17);                                            // address 0 and then all 16 registers
  TC_READING r=tc_decode_max31856(d+1, s.type);
  if(r.status==TC_NO_RESPONSE) s.ready=false;                       // configure it again next time
  return r;
}


const char *TC_status_text(TC_STATUS st){
  switch(st){
    case TC_OK: return "";
    case TC_STARTING: return TXT("Démarrage du module de la sonde","Thermocouple module is starting");
    case TC_NO_RESPONSE: return TXT("Le module de la sonde ne répond pas (vérifiez le câblage et le module choisi)","Thermocouple module not responding (check wiring and Thermocouple module setting)");
    case TC_OPEN: return TXT("Thermocouple débranché ou cassé","Thermocouple disconnected or broken");
    case TC_FAULT: return TXT("Fil du thermocouple en court-circuit","Thermocouple wire shorted");
    case TC_RANGE: return TXT("Température hors de la plage du thermocouple","Temperature outside of thermocouple range");
    case TC_BAD_CONFIG: return TXT("Type de thermocouple non lu par ce module (MAX31855 et MAX6675 : type K seulement)","Thermocouple type not supported by this module (MAX31855 and MAX6675 read only type K)");
  }
  return TXT("Erreur de thermocouple inconnue","Unknown thermocouple error");
}


// Highest temperature allowed: user limit, or what thermocouple can really measure if it's lower
//
uint16_t Max_allowed_temp(){
uint16_t sensor=tc_max_temp(Prefs[PRF_TC_MODULE].value.uint8, Prefs[PRF_TC_TYPE].value.uint8);

  // While program is running new thermocouple settings are not applied yet
  if(Program_active()) sensor=tc_max_temp(SensorA.module, SensorA.type);
  return min(Prefs[PRF_MAX_TEMP].value.uint16, sensor);
}


// Kiln thermocouple readout
//
void Update_TemperatureA(){
static uint8_t good=0;
uint8_t module=Prefs[PRF_TC_MODULE].value.uint8, type=Prefs[PRF_TC_TYPE].value.uint8;

  // Never change thermocouple settings in the middle of the program
  if(!Program_active() && (module!=SensorA.module || type!=SensorA.type)){
    SensorA.module=module;
    SensorA.type=type;
    SensorA.ready=false;
    TempA_seeded=false;
  }

  TC_READING r=TC_read(SensorA);
  TempA_status=r.status;

  if(r.status!=TC_OK){
    if(!Program_active()){
      TempA_seeded=false;
      return;
    }
    if(TempA_errors<Prefs[PRF_ERROR_GRACE_COUNT].value.uint8){
      TempA_errors++;
      DBG dbgLog(LOG_ERR,"[ADDONS] Kiln thermocouple: %s - still below grace threshold, continue. Error %d of %d\n",TC_status_text(r.status),TempA_errors,Prefs[PRF_ERROR_GRACE_COUNT].value.uint8);
      return;
    }
    DBG dbgLog(LOG_ERR,"[ADDONS] Kiln thermocouple: %s\n",TC_status_text(r.status));
    ABORT_Program(r.status==TC_NO_RESPONSE || r.status==TC_STARTING ? PR_ERR_MAX31A_NC : PR_ERR_MAX31A_KPROBE);
    return;
  }

  tc_good_reading(TempA_errors, good);  // Lower errors count after proper readouts
  int_temp=r.cold;
  if(TempA_seeded) kiln_temp=(kiln_temp*0.9+r.temp*0.1);    // We try to make bigger hysteresis
  else{
    kiln_temp=r.temp;   // first good readout - otherwise we would start from invented temperature
    TempA_seeded=true;
  }

  DBG dbgLog(LOG_DEBUG, "[ADDONS] Temperature sensor A readout: Internal temp = %.1f \t Last temp = %.1f \t Average kiln temp = %.1f\n", int_temp, r.temp, kiln_temp);
}


#ifdef MAXCS2
// Housing thermocouple readout
//
void Update_TemperatureB(){
static uint8_t good=0;
static boolean seeded=false;
TC_READING r=TC_read(SensorB);

  if(r.status!=TC_OK){
    if(TempB_errors<Prefs[PRF_ERROR_GRACE_COUNT].value.uint8) TempB_errors++;
    else ABORT_Program(r.status==TC_NO_RESPONSE || r.status==TC_STARTING ? PR_ERR_MAX31B_NC : PR_ERR_MAX31B_KPROBE);
    DBG dbgLog(LOG_ERR,"[ADDONS] Housing thermocouple: %s. Error %d of %d\n",TC_status_text(r.status),TempB_errors,Prefs[PRF_ERROR_GRACE_COUNT].value.uint8);
    return;
  }

  tc_good_reading(TempB_errors, good);  // Lower errors count after proper readouts
  case_temp=seeded ? (case_temp*0.8+r.temp*0.2) : r.temp;    // We try to make bigger hysteresis
  seeded=true;

  DBG dbgLog(LOG_DEBUG,"[ADDONS] Temperature sensor B readout: Last temp = %.1f \t Average case temp = %.1f\n", r.temp, case_temp);
}
#endif


// Measure current power usage - to be expanded
//
void Read_Energy_INPUT(){
double Irms;
static uint8_t cnt=0;
static uint32_t last=0;

#ifdef ENERGY_MON_PIN
  Irms = emon1.calcIrms(512);  // Calculate Irms only; 512 = number of samples (internaly ESP does 8 samples per measurement)
  if(Irms<ENERGY_IGNORE_VALUE){
    Energy_Wattage=0;
    return;   // In my case everything below 0,3A is just noise. Comparing to 10-30A we are going to use we can ignore it. Final readout is correct.  
  }
  Energy_Wattage=(uint16_t)(Energy_Wattage+Irms*EMERGY_MON_VOLTAGE)/2;  // just some small hysteresis
  if(last){
    uint16_t ttime;
    ttime=millis()-last;
    Energy_Usage+=(double)(Energy_Wattage*ttime)/3600000;  // W/h - 60*60*1000 (miliseconds)
  }
  last=millis();

  if(cnt++>20){
    DBG dbgLog(LOG_DEBUG,"[ADDONS] VCC is set:%d ; RAW Power: %.1fW, Raw current: %.2fA, Power global:%d W/h:%.6f\n",emon1.readVcc(),Irms*EMERGY_MON_VOLTAGE,Irms,Energy_Wattage,Energy_Usage);
    cnt=0;
  }

#else
  return;
#endif

}


// Power metter loop - read energy consumption
//
void Power_Loop(void * parameter){
  for(;;){
    Read_Energy_INPUT();  // current redout takes around 3-5ms - so we will do it 10 times a second.
    vTaskDelay( 100 / portTICK_PERIOD_MS );
  }
}


// Stops Alarm
//
void STOP_Alarm(){
  ALARM_countdown=0;
  digitalWrite(ALARM_PIN, LOW);
}
// Start Alarm
//
void START_Alarm(){
  if(!Prefs[PRF_ALARM_TIMEOUT].value.uint16) return;
  ALARM_countdown=Prefs[PRF_ALARM_TIMEOUT].value.uint16;
  digitalWrite(ALARM_PIN, HIGH);
}


// Set all relays off - has to be the first thing done on start
//
void Setup_Relays(){
  digitalWrite(SSR1_RELAY_PIN, LOW);
  pinMode(SSR1_RELAY_PIN, OUTPUT);
#ifdef SSR2_RELAY_PIN
  digitalWrite(SSR2_RELAY_PIN, LOW);
  pinMode(SSR2_RELAY_PIN, OUTPUT);
#endif
  digitalWrite(EMR_RELAY_PIN, LOW);
  pinMode(EMR_RELAY_PIN, OUTPUT);
  digitalWrite(ALARM_PIN, LOW);
  pinMode(ALARM_PIN, OUTPUT);
  SSR_On=false;
}


void Setup_Addons(){
  digitalWrite(MAXCS1, HIGH);
  pinMode(MAXCS1, OUTPUT);
#ifdef MAXCS2
  digitalWrite(MAXCS2, HIGH);
  pinMode(MAXCS2, OUTPUT);
#endif
  ESP32_SPI->begin(TC_CLK, TC_MISO, TC_MOSI, -1);
  gpio_pulldown_en((gpio_num_t)TC_MISO);    // missing module reads as zeros, and not as noise
#ifdef ENERGY_MON_PIN
  emon1.current(ENERGY_MON_PIN, ENERGY_MON_AMPS);
  xTaskCreatePinnedToCore(
              Power_Loop,      /* Task function. */
              "Power_metter",  /* String with name of task. */
              8192,            /* Stack size in bytes. */
              NULL,            /* Parameter passed as input of the task */
              2,               /* Priority of the task. */
              NULL,1);         /* Task handle. */
              
#endif
}
