/*
** Network related functions
**
*/

#define DEFAULT_AP "ESP32Kiln_AP"
#define DEFAULT_PASS "hotashell"

// Other variables
//
volatile boolean WiFi_boot_running=false;   // connection started by setup(), in its own task
volatile boolean WiFi_boot_cancel=false;    // the LCD needs the WiFi: give up

// Print local time to serial
void printLocalTime(){
struct tm timeinfo;
  if(!getLocalTime(&timeinfo)){
    Serial.println("[NET] Failed to obtain time");
    return;
  }
  Serial.println(&timeinfo, "%A, %B %d %Y %H:%M:%S");
}


// Set some default time - if there is no NTP
//
void Setup_start_date(){
struct timeval tv;
struct tm mytm;
uint8_t pos;
char *tmp,msg[20];

  strcpy(msg,Prefs[PRF_INIT_DATE].value.str);
  tmp=strtok(msg,".-:");
  DBG dbgLog(LOG_INFO,"[NET] Y:%s ",tmp);
  mytm.tm_year = atoi(tmp)-1900;  // year after 1900
  
  tmp=strtok(NULL,".-:");
  DBG dbgLog(LOG_INFO,"[NET] M:%s ",tmp);
  mytm.tm_mon = atoi(tmp)-1;        //0-11 WHY???
  
  tmp=strtok(NULL,".-:");
  DBG dbgLog(LOG_INFO,"[NET] D:%s ",tmp);
  mytm.tm_mday = atoi(tmp);       //1-31 - depending on month

  strcpy(msg,Prefs[PRF_INIT_TIME].value.str);
  tmp=strtok(msg,".-:");
  DBG dbgLog(LOG_INFO,"[NET] H:%s ",tmp);
  mytm.tm_hour = atoi(tmp);       //0-23

  tmp=strtok(NULL,".-:");
  DBG dbgLog(LOG_INFO,"[NET] m:%s ",tmp);
  mytm.tm_min = atoi(tmp);        //0-59

  tmp=strtok(NULL,".-:");
  DBG dbgLog(LOG_INFO,"[NET] s:%s\n",tmp);
  mytm.tm_sec = atoi(tmp);        //0-59
  
  time_t t = mktime(&mytm);

  tv.tv_sec = t;
  tv.tv_usec = 0;

  settimeofday(&tv, NULL);
}


// Returns in lip current IP depending on WiFi mode
//
void Return_Current_IP(IPAddress &lip){
  if(WiFi.getMode()==WIFI_STA){
    lip=WiFi.localIP();
  }else if(WiFi.getMode()==WIFI_AP){
    lip=WiFi.softAPIP();
  }
}


// Turns off WiFi
//
void Disable_WiFi(){
  WiFi.disconnect(true);
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_OFF);
}


// Starts WiFi in SoftAP mode
//
boolean Start_WiFi_AP(){
  if(!Prefs[PRF_WIFI_MODE].value.uint8) return 1;   // if WiFi disabled

  WiFi.mode(WIFI_AP);
  
  IPAddress local_IP(192,168,10,1);
  IPAddress gateway(192,168,10,1);
  IPAddress subnet(255,255,255,0);

  WiFi.softAPConfig(local_IP, gateway, subnet);
  
  DBG dbgLog(LOG_INFO,"[NET] Creating WiFi Access Point (AP)");
  WiFi.softAP(DEFAULT_AP, DEFAULT_PASS, 8);
  return 0;
}


// Tries to connect to WiFi AP
//
boolean Start_WiFi_CLIENT(){

  if(!Prefs[PRF_WIFI_MODE].value.uint8) return 1;   // if WiFi disabled
  if(strlen(Prefs[PRF_WIFI_SSID].value.str)<1) return 1;  // missing SSID. No password = open network

  WiFi.mode(WIFI_STA);
   
  WiFi.begin(Prefs[PRF_WIFI_SSID].value.str, Prefs[PRF_WIFI_PASS].value.str);
  DBG dbgLog(LOG_INFO,"[NET] Connecting to WiFi as Client...\n");
    
  byte max_retries = Prefs[PRF_WIFI_RETRY_CNT].value.uint8 ? Prefs[PRF_WIFI_RETRY_CNT].value.uint8 : 20;  // 0 = try up to 20 times (30s) instead of infinite
  for(byte a=0; a<max_retries; a++){
    delay(1500);
    if (WiFi.status() == WL_CONNECTED) return 0;
    if (WiFi_boot_cancel) break;
    DBG dbgLog(LOG_INFO,"[NET] Connecting to AP WiFi... %d/%d\n",a+1,Prefs[PRF_WIFI_RETRY_CNT].value.uint8);
  }

  DBG dbgLog(LOG_INFO,"[NET] Connecting to AP WiFi failed!\n");
  Disable_WiFi();
  return 1;
}


// Starts WiFi and all networks services
//
boolean Setup_WiFi(){
struct tm timeinfo;

  if(time(NULL)<1600000000L) Setup_start_date();    // only if the clock was never set: going back in time would block a running program

  if(Prefs[PRF_WIFI_MODE].value.uint8){ // we have WiFi enabled in config - start it
    int err=0;

    if(Prefs[PRF_WIFI_MODE].value.uint8==1 || Prefs[PRF_WIFI_MODE].value.uint8==2){ // 1 - tries as client if failed, be AP; 2 - just try as client
      err=Start_WiFi_CLIENT();
      if(!err){
        configTime(Prefs[PRF_GMT_OFFSET].value.int32, Prefs[PRF_DAYLIGHT_OFFSET].value.int16, Prefs[PRF_NTPSERVER1].value.str, Prefs[PRF_NTPSERVER2].value.str, Prefs[PRF_NTPSERVER3].value.str); // configure RTC clock with NTP server - or at least try
        SETUP_WebServer(); // Setup function for Webserver from PIDKiln_http.ino
        initSysLog();
        return 0;    // all is ok - connected
      }else if(Prefs[PRF_WIFI_MODE].value.uint8==2) return err;  // not connected and won't try be AP
      if(WiFi_boot_cancel) return 1;
    }
    // Now we try to be AP - if previous failed or not configured

    err=Start_WiFi_AP();
    
    if(!err){ // WiFi enabled in client mode (connected to AP - perhaps with Internet - try it)
      SETUP_WebServer();
      return 0;
    }return err;
  }else{
    Disable_WiFi();
    return 1; // WiFi disabled
  }
}

// Perform WiFi restart - usually when something does not work right - reinitialize it (perhaps preferences has changed)
//
boolean Restart_WiFi(){
  WiFi_boot_stop();
  STOP_WebServer();
  delay(100);
  Disable_WiFi();
  delay(500);
  return Setup_WiFi();
}


/*
** Updates from the Arduino IDE
**
*/

boolean ArduinoOTA_owner=false;      // the update in progress comes from the Arduino IDE

// Prepare ArduinoOTA. OTA_loop() starts and stops it
//
void Setup_OTA(){
  ArduinoOTA.setHostname("ESP32Kiln");
  ArduinoOTA.onStart([]() {
    // The program task is here, so only a PID tuning started from the LCD at this very moment can get in the way
    if(!Claim_update()){
      DBG dbgLog(LOG_ERR,"[OTA] Refused, the kiln is running\n");
      Update.abort();
      return;
    }
    ArduinoOTA_owner=true;
    if(ArduinoOTA.getCommand()!=U_FLASH && !Web_partition_updatable()){
      DBG dbgLog(LOG_ERR,"[OTA] Refused, old partition table: this would erase the preferences and programs\n");
      Update.abort();
      return;
    }
    Disable_SSR();
    Disable_EMR();
    DBG dbgLog(LOG_INFO,"[OTA] Start updating: %s\n",ArduinoOTA.getCommand()==U_FLASH ? "sketch" : "filesystem");
  });
}


// Called all the time from Program_Loop. The kiln answers the Arduino IDE only when it is not running:
// during a firing, a tuning or an update by the web page the network port is closed, so nothing can block the regulation
//
void OTA_loop(){
static boolean listening=false;

  if(OTA_restart_wanted && (long)(millis()-OTA_restart_at)>=0) Restart_ESP();

  boolean network=(WiFi.getMode()==WIFI_AP) || (WiFi.getMode()==WIFI_STA && WiFi.isConnected());
  boolean wanted=network && !Program_active() && !Update_running;

  if(listening && (!wanted || OTA_reload)){
    ArduinoOTA.end();
    listening=false;
  }
  if(!wanted) return;

  if(!listening){
    static boolean no_password=false;
    if(OTA_reload || !no_password){
      OTA_reload=false;
      no_password=!strlen(Prefs[PRF_AUTH_PASS].value.str);
      if(no_password) DBG dbgLog(LOG_ERR,"[OTA] Auth_Password is empty - no update from the Arduino IDE\n");
    }
    if(no_password) return;     // never without a password
    ArduinoOTA.setPassword(Prefs[PRF_AUTH_PASS].value.str);
    ArduinoOTA.begin();
    listening=true;
  }

  ArduinoOTA.handle();          // returns after the whole update, which restarts the controller
  if(ArduinoOTA_owner){   // still here: the update has failed
    ArduinoOTA_owner=false;
    Update_running=false;
  }
}


// First connection, in the background: the kiln can be used at once, also when the network is missing
//
void WiFi_boot_task(void *parameter){
  Setup_WiFi();     // then OTA_loop() opens the updates over the network by itself
  WiFi_boot_running=false;
  vTaskDelete(NULL);
}

void WiFi_boot_start(){
  WiFi_boot_running=true;
  if(xTaskCreatePinnedToCore(WiFi_boot_task,"wifi_boot",8192,NULL,1,NULL,1)!=pdPASS) WiFi_boot_running=false;   // core 1 - heater control runs on core 0
}


// To be called before touching the WiFi from another task. Waits for the first connection to end, or to give up (1.5s at most)
// Returns true if it was interrupted
//
boolean WiFi_boot_stop(){
  if(!WiFi_boot_running) return false;
  WiFi_boot_cancel=true;
  while(WiFi_boot_running) delay(20);
  WiFi_boot_cancel=false;
  return WiFi.getMode()==WIFI_OFF;
}
