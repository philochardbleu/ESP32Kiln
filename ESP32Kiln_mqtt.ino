/*
** MQTT reporting and Home Assistant integration
**
** All network traffic lives in its own task (mqtt_task), so a slow or missing broker can never delay the heater control.
** The program task only does two short things, in mqtt_loop(): it takes a snapshot of the kiln state, and it executes
** the command received from the broker, if there is one.
**
** Topics, with MQTT_Topic = esp32kiln:
**   esp32kiln/state    JSON with all the kiln data, retained
**   esp32kiln/status   online/offline, retained ("offline" is sent by the broker when the kiln disappears)
**   esp32kiln/command  START, RESUME, PAUSE, STOP, ABORT - what is accepted depends on MQTT_Control
**   homeassistant/...  Home Assistant discovery, retained
*/
#include <atomic>
#include <espMqttClient.h>

#define MQTT_RECONNECT_MS 10000     // pause between two connection attempts
#define MQTT_SNAPSHOT_MS 500        // how often the program task refreshes the snapshot
#define MQTT_SNAPSHOT_MAX_AGE 15000 // older then this means that the program task is stuck - stop reporting its data as current
#define MQTT_MAX_QUEUE 6            // do not pile up messages in memory if the broker is slow

// Values of MQTT_Control
#define MQTT_CONTROL_NONE 0         // only reporting
#define MQTT_CONTROL_STOP 1         // broker can pause, stop and abort a program - nothing that heats
#define MQTT_CONTROL_FULL 2         // broker can also start and resume a program

typedef enum {
  MQTT_CMD_NONE,
  MQTT_CMD_PAUSE,
  MQTT_CMD_STOP,
  MQTT_CMD_ABORT,
  MQTT_CMD_START,
  MQTT_CMD_RESUME,
  MQTT_CMD_end
} MQTT_COMMAND;

struct MQTT_BUTTON {
  const char *payload;
  const char *name;
  const char *icon;
  uint8_t control;    // lowest MQTT_Control value that accepts it
};

const MQTT_BUTTON MQTT_Buttons[MQTT_CMD_end] = {
  {"","","",255},
  {"PAUSE","Pause","mdi:pause",MQTT_CONTROL_STOP},
  {"STOP","Arrêter","mdi:stop",MQTT_CONTROL_STOP},
  {"ABORT","Abandonner (alarme)","mdi:alert-octagon",MQTT_CONTROL_STOP},
  {"START","Démarrer","mdi:play",MQTT_CONTROL_FULL},
  {"RESUME","Reprendre","mdi:play-pause",MQTT_CONTROL_FULL},
};

// Same order as PROGRAM_RUN_STATE. Also listed in the "options" of the state entity below
const char *MQTT_State_Names[] = {"Aucun programme","Prêt","En cours","En pause","Interrompu","Terminé","En attente","Réglage PID"};

// Same order as PROGRAM_ERROR_STATE
const char *MQTT_Error_Names[] = {
  "Fichier programme illisible","Ligne de programme trop longue","Caractère interdit dans le programme",
  "Température de sécurité dépassée : mettre le bouton général sur 0 !","Température trop basse","Boîtier trop chaud",
  "Sonde du four non connectée","Erreur de lecture de la sonde du four","Erreur du thermocouple du four",
  "Sonde du boîtier non connectée","Erreur de lecture de la sonde du boîtier","Erreur du thermocouple du boîtier",
  "Abandon par l'utilisateur","La température ne monte pas malgré la chauffe",
  "La température monte chauffe coupée : SSR bloqué ? Mettre le bouton général sur 0 !",
  "Non démarré : programme trop chaud pour la sonde ou le maximum réglé","Non démarré : sonde non prête",
  "Non démarré : mise à jour en cours","Cuisson précédente interrompue"
};

struct MQTT_ENTITY {
  const char *component;
  const char *id;       // key in the state JSON
  const char *name;
  const char *extra;    // additional discovery fields, NULL - not available: Home Assistant removes it if it knew it
};

#define MQTT_TEMPERATURE "\"dev_cla\":\"temperature\",\"stat_cla\":\"measurement\",\"unit_of_meas\":\"°C\",\"sug_dsp_prc\":0"

const MQTT_ENTITY MQTT_Entities[] = {
  {"sensor","kiln_temp","Température",MQTT_TEMPERATURE},
  {"sensor","set_temp","Consigne",MQTT_TEMPERATURE},
  {"sensor","int_temp","Température électronique",MQTT_TEMPERATURE ",\"ent_cat\":\"diagnostic\""},
#ifdef MAXCS2
  {"sensor","case_temp","Température boîtier",MQTT_TEMPERATURE},
#endif
#ifdef SSR_TEMP_PIN
  {"sensor","ssr_temp","Température radiateur SSR","\"dev_cla\":\"temperature\",\"stat_cla\":\"measurement\",\"unit_of_meas\":\"°C\",\"sug_dsp_prc\":1"},
#endif
  {"sensor","heat_pct","Puissance de chauffe","\"stat_cla\":\"measurement\",\"unit_of_meas\":\"%\",\"sug_dsp_prc\":0,\"ic\":\"mdi:radiator\""},
  {"sensor","ramp","Vitesse de montée","\"stat_cla\":\"measurement\",\"unit_of_meas\":\"°C/h\",\"sug_dsp_prc\":0,\"ic\":\"mdi:slope-uphill\""},
  {"sensor","state","État","\"dev_cla\":\"enum\",\"ops\":[\"Aucun programme\",\"Prêt\",\"En cours\",\"En pause\",\"Interrompu\",\"Terminé\",\"En attente\",\"Réglage PID\"],\"ic\":\"mdi:kettle-steam\""},
  {"sensor","phase","Phase","\"dev_cla\":\"enum\",\"ops\":[\"Aucune\",\"Montée\",\"Palier\",\"Descente\"],\"ic\":\"mdi:chart-line\""},
  {"sensor","step","Étape","\"ic\":\"mdi:stairs\""},
  {"sensor","step_total","Nombre d'étapes","\"ic\":\"mdi:stairs\""},
  {"sensor","program","Programme","\"ic\":\"mdi:file-document\""},
  {"sensor","description","Description du programme","\"ic\":\"mdi:text\""},
  {"sensor","start","Début","\"dev_cla\":\"timestamp\""},
  {"sensor","end","Fin","\"dev_cla\":\"timestamp\""},
  {"sensor","remaining","Temps restant","\"dev_cla\":\"duration\",\"unit_of_meas\":\"min\""},
  {"sensor","error","Erreur","\"ic\":\"mdi:alert-circle\""},
#ifdef ENERGY_MON_PIN
  {"sensor","power","Puissance électrique","\"dev_cla\":\"power\",\"stat_cla\":\"measurement\",\"unit_of_meas\":\"W\""},
  {"sensor","energy","Énergie consommée","\"dev_cla\":\"energy\",\"stat_cla\":\"total_increasing\",\"unit_of_meas\":\"Wh\""},
#endif
  {"binary_sensor","problem","Problème","\"dev_cla\":\"problem\""},
  {"binary_sensor","sensor_problem","Problème de sonde","\"dev_cla\":\"problem\""},
  {"binary_sensor","alarm","Alarme","\"ic\":\"mdi:bell-ring\""},
#ifdef EMR_RELAY_PIN
  {"binary_sensor","emr","Contacteur de sécurité","\"dev_cla\":\"power\""},
#else
  {"binary_sensor","emr","",NULL},
#endif
#ifdef SSR_FAN_PIN
  {"binary_sensor","ssr_fan","Ventilateur radiateur SSR","\"dev_cla\":\"running\",\"ic\":\"mdi:fan\""},
#endif
  {"sensor","rssi","Signal WiFi","\"dev_cla\":\"signal_strength\",\"stat_cla\":\"measurement\",\"unit_of_meas\":\"dBm\",\"ent_cat\":\"diagnostic\""},
  {"sensor","ip","Adresse IP","\"ent_cat\":\"diagnostic\",\"ic\":\"mdi:ip-network\""},
  {"sensor","heap","Mémoire libre","\"dev_cla\":\"data_size\",\"stat_cla\":\"measurement\",\"unit_of_meas\":\"kB\",\"ent_cat\":\"diagnostic\""},
};
const uint8_t MQTT_Entities_cnt = sizeof(MQTT_Entities)/sizeof(MQTT_Entities[0]);

// Discovery topics of the February 2026 version. They are retained by the broker, so without cleaning them Home Assistant
// would keep the old entities - including a start/stop switch that does not stop anything anymore
const char *MQTT_Legacy_Topics[] = {
  "sensor/pidkiln/kiln","sensor/pidkiln/set","sensor/pidkiln/internal","sensor/pidkiln/case","sensor/pidkiln/heat",
  "sensor/pidkiln/temp_rate","sensor/pidkiln/status","sensor/pidkiln/step","sensor/pidkiln/prog_name",
  "sensor/pidkiln/prog_start","sensor/pidkiln/prog_end","switch/pidkiln/start"
};
const uint8_t MQTT_Legacy_cnt = sizeof(MQTT_Legacy_Topics)/sizeof(MQTT_Legacy_Topics[0]);

struct MQTT_CONFIG {
  char server[65];
  char user[65];
  char pass[129];
  char topic[41];
  uint16_t port;
  uint16_t interval;
  uint8_t control;
};

struct MQTT_SNAPSHOT {
  unsigned long taken;      // millis() of the snapshot, 0 - never
  double kiln, set, internal, housing, ssr, heat, energy;
  float incr;
  int step;
  uint8_t steps, error;
  uint16_t power;
  PROGRAM_RUN_STATE state;
  bool alarm, sensor_ok, fan;
#ifdef EMR_RELAY_PIN
  bool emr;
#endif
  time_t start, end;
  char program[MAX_PROGNAME+1];
  char description[81];
};

// Shared between tasks, guarded by MQTT_mux
portMUX_TYPE MQTT_mux = portMUX_INITIALIZER_UNLOCKED;
MQTT_CONFIG MQTT_new_config;
bool MQTT_config_changed = false;
MQTT_SNAPSHOT MQTT_snapshot;

std::atomic<uint8_t> MQTT_pending_cmd(MQTT_CMD_NONE);

// Used only by mqtt_task
espMqttClient MQTT_client(espMqttClientTypes::UseInternalTask::NO);
MQTT_CONFIG MQTT_config;
MQTT_SNAPSHOT MQTT_now;
char MQTT_device_id[24], MQTT_status_topic[56], MQTT_command_topic[56], MQTT_state_topic[56];
char MQTT_buffer[1024];
uint16_t MQTT_discovery_pos = 0;    // next discovery message to send
bool MQTT_force_publish = false;


// Read MQTT settings from preferences - called on start and every time preferences are changed
//
void mqtt_reload_config(){
static MQTT_CONFIG cfg;

  memset(&cfg,0,sizeof(cfg));
  strlcpy(cfg.server,Prefs[PRF_MQTT_SERVER].value.str,sizeof(cfg.server));
  strlcpy(cfg.user,Prefs[PRF_MQTT_USER].value.str,sizeof(cfg.user));
  strlcpy(cfg.pass,Prefs[PRF_MQTT_PASS].value.str,sizeof(cfg.pass));
  strlcpy(cfg.topic,Prefs[PRF_MQTT_TOPIC].value.str,sizeof(cfg.topic));
  cfg.port=Prefs[PRF_MQTT_PORT].value.uint16;
  cfg.interval=Prefs[PRF_MQTT_INTERVAL].value.uint16;
  cfg.control=Prefs[PRF_MQTT_CONTROL].value.uint8;

  if(!cfg.port) cfg.port=1883;
  if(!cfg.interval) cfg.interval=5;
  if(cfg.control>MQTT_CONTROL_FULL) cfg.control=MQTT_CONTROL_NONE;
  // wildcards are not allowed in a topic, quotes would break the discovery JSON
  for(char *c=cfg.topic; *c; c++) if(strchr("#+\"\\ ",*c)) *c='_';
  while(strlen(cfg.topic) && cfg.topic[strlen(cfg.topic)-1]=='/') cfg.topic[strlen(cfg.topic)-1]='\0';
  if(!strlen(cfg.topic)) strcpy(cfg.topic,"esp32kiln");

  portENTER_CRITICAL(&MQTT_mux);
  if(memcmp(&cfg,&MQTT_new_config,sizeof(cfg))){  // saving other preferences should not break the connection
    MQTT_new_config=cfg;
    MQTT_config_changed=true;
  }
  portEXIT_CRITICAL(&MQTT_mux);
}


/*
** Part running in the program task
*/

// Execute command from the broker, if it makes sense in the current state
//
void mqtt_execute_command(uint8_t cmd){

  DBG dbgLog(LOG_INFO,"[MQTT] Executing command %s\n",MQTT_Buttons[cmd].payload);
  switch(cmd){
    case MQTT_CMD_START:  if(Program_run_state==PR_READY) START_Program(); break;
    case MQTT_CMD_RESUME: RESUME_Program(); break;    // both check the state on their own
    case MQTT_CMD_PAUSE:  PAUSE_Program(); break;
    case MQTT_CMD_STOP:
      if(Program_run_state==PR_CALIBRATE) ABORT_Program(PR_ERR_USER_ABORT);
      else if(Program_active()) END_Program();
      break;
    case MQTT_CMD_ABORT:
      ABORT_Program(PR_ERR_USER_ABORT);
      break;
  }
}


// Called from Program_Loop - has to be fast, no network here
//
void mqtt_loop(){
static unsigned long last=0;
static MQTT_SNAPSHOT s;
uint8_t cmd=MQTT_pending_cmd.exchange(MQTT_CMD_NONE);

  if(cmd!=MQTT_CMD_NONE) mqtt_execute_command(cmd);
  else if(millis()-last<MQTT_SNAPSHOT_MS) return;
  last=millis();

  s.taken=last ? last : 1;
  s.kiln=kiln_temp;
  s.set=set_temp;
  s.internal=int_temp;
  s.housing=case_temp;
  s.ssr=ssr_temp;
  s.fan=ssr_fan;
  s.heat=constrain(pid_out*PID_WINDOW_DIVIDER*100/Prefs[PRF_PID_WINDOW].value.uint16,0.0,100.0);
  s.energy=Energy_Usage;
  s.power=Energy_Wattage;
  s.incr=temp_incr;
  s.step=Program_run_step;
  s.steps=Program_run_size;
  s.error=Program_error;
  s.state=Program_run_state;
  s.alarm=ALARM_countdown>0;
#ifdef EMR_RELAY_PIN
  s.emr=digitalRead(EMR_RELAY_PIN);
#endif
  s.sensor_ok=(TempA_status==TC_OK);
  s.start=Program_run_start;
  s.end=Program_run_end;
  strlcpy(s.program,Program_run_name ? Program_run_name : "",sizeof(s.program));
  utf8_copy(s.description,Program_run_desc ? Program_run_desc : "",sizeof(s.description));

  portENTER_CRITICAL(&MQTT_mux);
  MQTT_snapshot=s;
  portEXIT_CRITICAL(&MQTT_mux);
}


/*
** Part running in the MQTT task
*/

// Add formatted text to MQTT_buffer
//
void mqtt_add(const char *fmt, ...){
size_t len=strlen(MQTT_buffer);
va_list args;

  va_start(args,fmt);
  vsnprintf(MQTT_buffer+len,sizeof(MQTT_buffer)-len,fmt,args);
  va_end(args);
}

// JSON does not know NaN (thermocouple failure) - Home Assistant shows null as unknown
//
void mqtt_add_number(const char *key, double value){
  if(isfinite(value)) mqtt_add("\"%s\":%.1f,",key,value);
  else mqtt_add("\"%s\":null,",key);
}

// Escape text for JSON
//
void mqtt_add_text(const char *key, const char *value){
size_t len;

  mqtt_add("\"%s\":\"",key);
  len=strlen(MQTT_buffer);
  for(; *value && len<sizeof(MQTT_buffer)-3; value++){
    if((uint8_t)*value<32) continue;
    if(*value=='"' || *value=='\\') MQTT_buffer[len++]='\\';
    MQTT_buffer[len++]=*value;
  }
  MQTT_buffer[len]='\0';
  mqtt_add("\",");
}

// Dates are sent in UTC, Home Assistant converts them to local time. No date if the clock was never set
//
void mqtt_add_time(const char *key, time_t t){
struct tm tmm;
char str[24];

  if(t<1704067200) mqtt_add("\"%s\":null,",key);   // before 2024
  else{
    gmtime_r(&t,&tmm);
    strftime(str,sizeof(str),"%FT%TZ",&tmm);
    mqtt_add("\"%s\":\"%s\",",key,str);
  }
}


// Send all the kiln data
//
bool mqtt_publish_state(){
const MQTT_SNAPSHOT &s=MQTT_now;
bool active=(s.state==PR_RUNNING || s.state==PR_PAUSED || s.state==PR_THRESHOLD);
bool dated=(active || s.state==PR_ENDED || s.state==PR_ABORTED);
const char *phase="Aucune";
char error[24];

  if(active) phase=(s.incr>0) ? "Montée" : (s.incr<0) ? "Descente" : "Palier";

  strcpy(MQTT_buffer,"{");
  mqtt_add_number("kiln_temp",s.sensor_ok ? s.kiln : NAN);    // do not show an old value as current
  mqtt_add_number("set_temp",s.set);
  mqtt_add_number("int_temp",fabs(s.internal)<0.01 ? NAN : s.internal);   // 0 - module does not report it
#ifdef MAXCS2
  mqtt_add_number("case_temp",s.housing);
#endif
#ifdef SSR_TEMP_PIN
  mqtt_add_number("ssr_temp",s.ssr);    // null - sensor missing or not answering
#endif
  mqtt_add_number("heat_pct",s.heat);
  mqtt_add_number("ramp",s.state==PR_RUNNING ? s.incr*3600 : 0);    // temp_incr is in C per second
  mqtt_add_text("state",MQTT_State_Names[s.state]);
  mqtt_add_text("phase",phase);
  mqtt_add("\"step\":%d,\"step_total\":%d,",active ? s.step+1 : 0,s.steps);
  mqtt_add_text("program",s.program);
  mqtt_add_text("description",s.description);
  mqtt_add_time("start",dated ? s.start : 0);
  mqtt_add_time("end",dated ? s.end : 0);
  mqtt_add("\"remaining\":%ld,",(active && s.end>time(NULL)) ? (long)((s.end-time(NULL)+59)/60) : 0L);
  if(!s.error) mqtt_add_text("error","Aucune");
  else if(s.error<sizeof(MQTT_Error_Names)/sizeof(MQTT_Error_Names[0])) mqtt_add_text("error",MQTT_Error_Names[s.error]);
  else{
    snprintf(error,sizeof(error),"Erreur %d",s.error);
    mqtt_add_text("error",error);
  }
#ifdef ENERGY_MON_PIN
  mqtt_add("\"power\":%d,",s.power);
  mqtt_add_number("energy",s.energy);
#endif
  mqtt_add("\"sensor_problem\":\"%s\",",s.sensor_ok ? "OFF" : "ON");
  mqtt_add("\"problem\":\"%s\",\"alarm\":\"%s\",",(s.error || s.state==PR_ABORTED) ? "ON" : "OFF",s.alarm ? "ON" : "OFF");
#ifdef EMR_RELAY_PIN
  mqtt_add("\"emr\":\"%s\",",s.emr ? "ON" : "OFF");
#endif
#ifdef SSR_FAN_PIN
  mqtt_add("\"ssr_fan\":\"%s\",",s.fan ? "ON" : "OFF");
#endif
  mqtt_add("\"rssi\":%d,\"ip\":\"%s\",\"heap\":%lu}",(int)WiFi.RSSI(),WiFi.localIP().toString().c_str(),(unsigned long)(ESP.getFreeHeap()/1024));

  return MQTT_client.publish(MQTT_state_topic,0,true,MQTT_buffer)>0;
}


// Send one discovery message - they are sent one by one to not fill the memory
//
void mqtt_publish_discovery(uint16_t pos){
char topic[96];
const char *component,*id,*name;

  MQTT_buffer[0]='\0';
  if(pos<MQTT_Legacy_cnt){
    snprintf(topic,sizeof(topic),"homeassistant/%s/config",MQTT_Legacy_Topics[pos]);
    MQTT_client.publish(topic,1,true,"");   // empty message removes it
    return;
  }
  pos-=MQTT_Legacy_cnt;

  if(pos<MQTT_Entities_cnt){
    const MQTT_ENTITY &e=MQTT_Entities[pos];
    component=e.component; id=e.id; name=e.name;
    if(e.extra)
      mqtt_add("{\"stat_t\":\"%s\",\"val_tpl\":\"{{ value_json.%s }}\",\"exp_aft\":%lu,%s",MQTT_state_topic,id,max(60UL,MQTT_config.interval*4UL),e.extra);
  }else{
    const MQTT_BUTTON &b=MQTT_Buttons[pos-MQTT_Entities_cnt+1];
    component="button"; id=b.payload; name=b.name;
    if(MQTT_config.control>=b.control)
      mqtt_add("{\"cmd_t\":\"%s\",\"pl_prs\":\"%s\",\"qos\":1,\"ret\":false,\"ic\":\"%s\"",MQTT_command_topic,b.payload,b.icon);
  }
  snprintf(topic,sizeof(topic),"homeassistant/%s/%s/%s/config",component,MQTT_device_id,id);

  if(MQTT_buffer[0]) // button that is not allowed, or output that does not exist, is sent empty, so Home Assistant removes it
    mqtt_add(",\"name\":\"%s\",\"uniq_id\":\"%s_%s\",\"avty_t\":\"%s\",\"dev\":{\"ids\":[\"%s\"],\"name\":\"Four\",\"mf\":\"ESP32Kiln\",\"mdl\":\"ESP32\",\"sw\":\"%s\",\"cu\":\"http://%s/\"}}",
      name,MQTT_device_id,id,MQTT_status_topic,MQTT_device_id,PVer,WiFi.localIP().toString().c_str());
  MQTT_client.publish(topic,1,true,MQTT_buffer);
}


// Take over changed settings - client has to be disconnected
//
void mqtt_apply_config(){
  portENTER_CRITICAL(&MQTT_mux);
  MQTT_config=MQTT_new_config;
  MQTT_config_changed=false;
  portEXIT_CRITICAL(&MQTT_mux);

  snprintf(MQTT_state_topic,sizeof(MQTT_state_topic),"%s/state",MQTT_config.topic);
  snprintf(MQTT_status_topic,sizeof(MQTT_status_topic),"%s/status",MQTT_config.topic);
  snprintf(MQTT_command_topic,sizeof(MQTT_command_topic),"%s/command",MQTT_config.topic);

  MQTT_client.setServer(MQTT_config.server,MQTT_config.port);
  MQTT_client.setCredentials(MQTT_config.user[0] ? MQTT_config.user : NULL,MQTT_config.user[0] ? MQTT_config.pass : NULL);
  MQTT_client.setWill(MQTT_status_topic,1,true,"offline");
}


void mqtt_task(void *parameter){
unsigned long last_try=0,last_publish=0;
bool tried=false;
PROGRAM_RUN_STATE last_state=PR_NONE;
int last_step=-1;
uint8_t last_error=0;
bool last_alarm=false,changed;

  for(;;){
    vTaskDelay(pdMS_TO_TICKS(20));

    portENTER_CRITICAL(&MQTT_mux);
    changed=MQTT_config_changed;
    MQTT_now=MQTT_snapshot;
    portEXIT_CRITICAL(&MQTT_mux);

    if(changed){
      if(MQTT_client.disconnected()){
        mqtt_apply_config();
        tried=false;
      }else MQTT_client.disconnect(true);   // without goodbye, so the broker reports the kiln as offline
    }

    MQTT_client.loop();

    if(MQTT_client.disconnected()){
      if(changed || !MQTT_config.server[0] || WiFi.status()!=WL_CONNECTED) continue;
      if(tried && millis()-last_try<MQTT_RECONNECT_MS) continue;
      MQTT_client.clearQueue(true);         // old data is worthless
      MQTT_client.connect();
      last_try=millis();
      tried=true;
      continue;
    }
    if(!MQTT_client.connected()) continue;
    last_try=millis();

    if(MQTT_client.queueSize()>=MQTT_MAX_QUEUE) continue;

    // Kiln data - regularly, and at once if something important has happened
    if(MQTT_now.taken && millis()-MQTT_now.taken<MQTT_SNAPSHOT_MAX_AGE)
      if(MQTT_force_publish || millis()-last_publish>=MQTT_config.interval*1000UL || MQTT_now.state!=last_state || MQTT_now.step!=last_step
        || MQTT_now.error!=last_error || MQTT_now.alarm!=last_alarm)
        if(mqtt_publish_state()){
          MQTT_force_publish=false;
          last_publish=millis();
          last_state=MQTT_now.state;
          last_step=MQTT_now.step;
          last_error=MQTT_now.error;
          last_alarm=MQTT_now.alarm;
        }

    if(MQTT_discovery_pos<MQTT_Legacy_cnt+MQTT_Entities_cnt+MQTT_CMD_end-1) mqtt_publish_discovery(MQTT_discovery_pos++);
  }
}


void Setup_MQTT(){
uint64_t mac=ESP.getEfuseMac();
uint8_t *m=(uint8_t *)&mac;

  snprintf(MQTT_device_id,sizeof(MQTT_device_id),"esp32kiln_%02x%02x%02x",m[3],m[4],m[5]);

  MQTT_client.setClientId(MQTT_device_id);
  MQTT_client.setKeepAlive(15);
  MQTT_client.setCleanSession(true);    // commands sent while the kiln was offline must be lost, not executed later

  MQTT_client.onConnect([](bool session){
    DBG dbgLog(LOG_INFO,"[MQTT] Connected to %s:%d\n",MQTT_config.server,MQTT_config.port);
    if(MQTT_config.control>MQTT_CONTROL_NONE) MQTT_client.subscribe(MQTT_command_topic,1);
    MQTT_client.publish(MQTT_status_topic,1,true,"online");
    MQTT_discovery_pos=0;
    MQTT_force_publish=true;
  });

  MQTT_client.onDisconnect([](espMqttClientTypes::DisconnectReason reason){
    DBG dbgLog(LOG_INFO,"[MQTT] Disconnected: %s\n",espMqttClientTypes::disconnectReasonToString(reason));
  });

  MQTT_client.onMessage([](const espMqttClientTypes::MessageProperties& properties, const char* topic, const uint8_t* payload, size_t len, size_t index, size_t total){
    if(!total) return;
    if(properties.retain){    // stored by the broker who knows when - could start a firing after a reconnect
      DBG dbgLog(LOG_ERR,"[MQTT] Ignoring retained command\n");
      return;
    }
    if(index || len!=total) return;   // our commands are never split
    for(uint8_t a=MQTT_CMD_NONE+1; a<MQTT_CMD_end; a++)
      if(len==strlen(MQTT_Buttons[a].payload) && !memcmp(payload,MQTT_Buttons[a].payload,len)){
        if(MQTT_config.control>=MQTT_Buttons[a].control) MQTT_pending_cmd=a;
        else DBG dbgLog(LOG_ERR,"[MQTT] Command %s is not allowed by MQTT_Control\n",MQTT_Buttons[a].payload);
        return;
      }
    DBG dbgLog(LOG_ERR,"[MQTT] Unknown command\n");
  });

  mqtt_reload_config();

  xTaskCreatePinnedToCore(
              mqtt_task,       /* Task function. */
              "mqtt",          /* String with name of task. */
              6144,            /* Stack size in bytes. */
              NULL,            /* Parameter passed as input of the task */
              1,               /* Priority of the task. */
              NULL,1);         /* Task handle, core 1 - heater control runs on core 0 */
}
