#include <atomic>
#include <PID_v1.h>
#include <Syslog.h>
#include <map>
#include "ESP32Kiln_sensor.h"
#include "ESP32Kiln_profile.h"


/* 
** Some definitions - usually you should not edit this, but you may want to
*/
#define ENCODER0_PINA    34
#define ENCODER0_PINB    35
#define ENCODER0_BUTTON  32
#define ENCODER_BUTTON_DELAY 150  // 150ms between button press readout
#define ENCODER_ROTATE_DELAY 120  // 120ms between rotate readout
const uint16_t Settings_Press=5000; // holding the button that long opens the settings screen
const uint16_t Long_Press=400; // long press button takes about 0,9 second

const int MAX_Prog_File_Size=10240;  // maximum file size (bytes) that can be uploaded as program, this limit is also defined in JS script (js/program.js)

/*
** Relays and thermocouple defs. and other addons
**
*/

// Without this relay the ESP32 can't cut the power of the kiln: a stuck SSR is only reported, somebody has to use the main switch.
// Uncomment for a relay that has to be closed during a firing and open the rest of the time. That does not suit a relay placed in the
// holding circuit that powers the ESP32 itself: it would cut the power before any firing could start
//#define EMR_RELAY_PIN 21
#define SSR1_RELAY_PIN 19

// Thermostat of the kiln, set by hand before every firing: the only thing that can cut the power if the SSR is stuck. Shown before the start
#define THERMOSTAT_MARGIN 20  // C over the hottest step of the program
#define THERMOSTAT_MAX 1200   // C, limit of the kiln
//#define SSR2_RELAY_PIN 22   // if you want to use additional SSR for second heater, uncoment this

// Thermocouple modules (MAX31856, MAX31855 or MAX6675 - see Thermocouple_Module in preferences)
#define TC_MOSI 13    // HSPI. Only MAX31856 uses MOSI (SDI)
#define TC_MISO 12
#define TC_CLK  14
#define MAXCS1  27    // kiln thermocouple
//#define MAXCS2  15    // same SPI - 2nd device CS-15 (comment out if no second thermocouple)
#define MAXCS2_MODULE TC_MAX31855   // second (housing) module - it can be other then the first one, always with type K

// DS18B20 on the SSR radiator, 3 wires, 4.7k between data and 3.3V. Reported on the LCD and MQTT, and drives the fan below. No alarm, no abort.
// Comment out to remove it, for example if you need this pin for SSR2. Harmless when the sensor is not connected
#define SSR_TEMP_PIN 22
#if defined(SSR_TEMP_PIN) && defined(SSR2_RELAY_PIN)
#if SSR_TEMP_PIN == SSR2_RELAY_PIN
#error "SSR_TEMP_PIN and SSR2_RELAY_PIN use the same pin"
#endif
#endif

// Fan on the SSR radiator, through a transistor: HIGH when the radiator is over SSR_Fan_Temperature
#ifdef SSR_TEMP_PIN
#define SSR_FAN_PIN 33      // comment out if you need this pin for the power meter
#endif

// If you have power meter - uncoment this
//#define ENERGY_MON_PIN 33       // if you don't use - comment out

#if defined(SSR_FAN_PIN) && defined(ENERGY_MON_PIN)
#if SSR_FAN_PIN == ENERGY_MON_PIN
#error "SSR_FAN_PIN and ENERGY_MON_PIN use the same pin"
#endif
#endif

#define ALARM_PIN 26        // Pin goes high on abort
uint16_t ALARM_countdown=0; // countdown in seconds to stop alarm

/*
** Temperature, PID and probes variables/definitions
*/
// Temperature & PID variables
double int_temp=20, kiln_temp=20, case_temp=20;
double set_temp, pid_out;
float ssr_temp=NAN;           // SSR radiator, NAN = no valid readout
bool ssr_fan=false;           // radiator fan is commanded on
bool ssr_temp_seen=false;     // DS18B20 has answered at least once since start
float temp_incr=0;
#define PID_WINDOW_DIVIDER 1
HEAT_GUARD Heat_guard;        // watches if temperature follows the heater, also when no program is running
unsigned long windowStartTime;
unsigned long now;

/*
** PID variables for AutoPID
*/
// float _calP = .5 / DEFAULT_TEMP_RISE_AFTER_OFF;
// float _calI = 4 / DEFAULT_TEMP_RISE_AFTER_OFF;
// float _calD = 5.0 / DEFAULT_TEMP_RISE_AFTER_OFF;

//Specify the links and initial tuning parameters
PID KilnPID(&kiln_temp, &pid_out, &set_temp, 0, 0, 0, P_ON_E, DIRECT);

/*
** Global value of LCD screen/menu and menu position
**
*/
typedef enum {
  SCR_MAIN_VIEW,      // group of main screens showing running program
  SCR_MENU,           // menu
  SCR_START,          // choice of the program, after boot or from the menu
  SCR_PROGRAM,        // selected program step by step, use or delete it
  SCR_QUICK_PROGRAM,  // set manually desire, single program step
  SCR_INFO,           // information and WiFi reconnection
  SCR_WIFI,           // choice of the WiFi network and its password
  SCR_CONFIRM,        // No/Yes question, the same for everything
  SCR_OTHER,          // messages, a press goes to the menu
  SCR_SETTINGS        // thermocouple and fan settings, in the menu too, opened by holding the button for 5 seconds
} LCD_State_enum;

typedef enum { // different main screens
  MAIN_VIEW1,
  MAIN_VIEW2,
  MAIN_VIEW3,
  MAIN_end
} LCD_MAIN_View_enum;

typedef enum { // menu positions
  M_SCR_MAIN_VIEW,
  M_LIST_PROGRAMS,
  M_PROGRAM,
  M_QUICK_PROGRAM,
  M_INFORMATIONS,
  M_PREFERENCES,
  M_PID,
  M_RESTART,
  M_END
} LCD_SCR_MENU_Item_enum;

LCD_State_enum LCD_State=SCR_MAIN_VIEW;          // global variable to keep track on where we are in LCD screen
LCD_MAIN_View_enum LCD_Main=MAIN_VIEW1;          // main screen has some views - where are we
LCD_SCR_MENU_Item_enum LCD_Menu=M_SCR_MAIN_VIEW; // menu items

// Language of the LCD screens: 1 = French, 0 = English
#define LCD_FRENCH 1
#if LCD_FRENCH
#define TXT(fr,en) fr
#else
#define TXT(fr,en) en
#endif

const char *Menu_Names[] = {TXT("Accueil","Home"), TXT("Programmes","Programs"), TXT("Étapes du programme","Program steps"), TXT("Programme rapide","Quick program"), TXT("Informations","Information"), TXT("Paramètres","Settings"), TXT("Auto-réglage PID","PID auto-tune"), TXT("Redémarrer","Restart")};


/*
** ST7796S LCD, 3.5" 320x480, 4-wire SPI (VSPI), used vertically
**
** Never connect SDA-O (the LCD's data output): the usual VSPI MISO pin is GPIO19, which drives the SSR here.
*/
#define LCD_SCK    18
#define LCD_MOSI   23   // SDA on LCD
#define LCD_CS      5
#define LCD_DC     25
#define LCD_RESET   4
#define LCD_SPI_HZ 26666666   // lower it (e.g. 10000000) if the picture is corrupted with long wires
#define LCD_ROTATION 0        // vertical; 2 = upside down
#define LCD_INVERT true       // IPS panels need it; set false if the colours look like a photo negative
#define LCD_RGB_ORDER false   // set true if red and blue are swapped

#define SCREEN_W 320   // LCD screen width and height
#define SCREEN_H 480
#define MAX_CHARS_PL 64  // buffer size for short messages

/*
** Kiln program variables
**
*/
struct PROGRAM {
  uint16_t temp;
  uint16_t togo;
  uint16_t dwell;
};
// maxinum number of program lines (this goes to memory - so be careful)
#define MAX_PRG_LENGTH 40

PROGRAM Program[MAX_PRG_LENGTH];  // We could use here malloc() but...
uint8_t Program_size=0;           // number of actual entries in Program
String Program_desc,Program_name; // First line of the selected program file - it's description

PROGRAM* Program_run;             // running program (made as copy of selected Program)
uint8_t Program_run_size=0;       // number of entries in running program (since elements count from 0 - this value is actually bigger by 1 then numbers of steps)
char *Program_run_desc=NULL,*Program_run_name=NULL;
time_t Program_run_start=0;       // date/time of started program
uint32_t Program_start_uptime=0;   // same as Program_run_start, on the clock that is never set (Uptime())
time_t Program_run_end=0;         // date/time when program ends - during program it's ETA
int Program_run_step=-1;          // at which step are we now... (has to be it - so we can give it -1)
uint16_t Program_start_temp=0;    // temperature on start of the program
uint8_t Program_error=0;          // if program finished with errors - remember number
volatile uint8_t Fault_lock=0;    // fault that forbids any heating until the power is cut (error number, 0 = none)
volatile uint8_t Fault_last=0;    // fault found when the power came back: shown until the next firing starts
byte TempA_errors=0,TempB_errors=0; // how many temperature read errors we have skipped
TC_STATUS TempA_status=TC_STARTING;  // result of last kiln temperature readout

typedef enum { // program menu positions
  PR_NONE,
  PR_READY,
  PR_RUNNING,
  PR_PAUSED,
  PR_ABORTED,
  PR_ENDED,
  PR_THRESHOLD,
  PR_CALIBRATE, // this is for PID calibration
  PR_end
} PROGRAM_RUN_STATE;
PROGRAM_RUN_STATE Program_run_state=PR_NONE; // running program state
const char *Prog_Run_Names[] = {"unknown","Ready","Running","Paused","Aborted","Ended","Waiting","Calibrating"};

/* 
**  Program errors:
*/
typedef enum {
  PR_ERR_FILE_LOAD,       // failed to load file
  PR_ERR_TOO_LONG_LINE,   // program line too long (there is error probably in the line - it should be max. 1111:1111:1111 - so 14 chars, if there where more PIDKiln will throw error without checking why
  PR_ERR_BAD_CHAR,        // a step is not made of 3 numbers and 2 separators ":"
  PR_ERR_TOO_HOT,         // exceeded max temperature defined in MAX_Temp
  PR_ERR_TOO_COLD,        // temperature redout below MIN_Temp
  PR_ERR_TOO_HOT_HOUSING, // housing temperature exceeded
  PR_ERR_MAX31A_NC,       // MAX31855 A not connected
  PR_ERR_MAX31A_INT_ERR,  // failed to read MAX31855 internal temperature on kiln
  PR_ERR_MAX31A_KPROBE,   // failed to read K-probe temperature on kiln
  PR_ERR_MAX31B_NC,       // MAX31855 B not connected
  PR_ERR_MAX31B_INT_ERR,  // failed to read MAX31855 internal temperature on case
  PR_ERR_MAX31B_KPROBE,   // failed to read K-probe temperature on case
  PR_ERR_USER_ABORT,      // user aborted
  PR_ERR_NO_RISE,         // thermal runaway - heating, but temperature does not follow
  PR_ERR_HEATER_STUCK,    // temperature is climbing with heater off
  PR_ERR_PROGRAM_TOO_HOT, // program goes over what is allowed or measurable - not started
  PR_ERR_NO_SENSOR,       // no valid temperature - not started
  PR_ERR_UPDATE,          // firmware update in progress - not started
  PR_ERR_INTERRUPTED,     // found at start: the previous firing was cut by a power failure, a restart or an error
  PR_ERR_end
} PROGRAM_ERROR_STATE;

/*
** Filesystem definintions
**
*/
#define MAX_FILENAME 30   // directory+name can be max 32 on SPIFFS
#define MAX_PROGNAME 20   //  - cos we already have /programs/ directory...

const char allowed_chars_in_filename[]="abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ1234567890._";

struct DIRECTORY {
  char filename[MAX_PROGNAME+1];
  uint16_t filesize=0;
  uint8_t sel=0;
};

DIRECTORY* Programs_DIR=NULL;
uint16_t Programs_DIR_size=0;

DIRECTORY* Logs_DIR=NULL;
uint16_t Logs_DIR_size=0;

/* Directory loading errors:
** 1 - cant open "/programs" directory
** 2 - file name is too long or too short (this should not happened)
** 3 - 
*/

 
/* 
** Spiffs settings
**
*/
#define PRG_DIRECTORY "/programs"
#define PRG_DIRECTORY_X(x) PRG_DIRECTORY x
const char *PRG_Directory = PRG_DIRECTORY;  // I started to use it so often... so this will take less RAM then define

const char *LOG_Directory = "/logs";

#define FORMAT_SPIFFS_IF_FAILED true

// Two filesystems, see partitions.csv:
//   SPIFFS - preferences, programs and logs of the user. Never replaced by an update
//   Web_part - content of the data folder: web pages, default preferences and programs. Replaced as a whole
#define USER_PARTITION "spiffs"
#define WEB_PARTITION "www"
fs::SPIFFSFS Web_part;
fs::FS *Web_FS=&SPIFFS;     // where the web pages are: Web_part, or SPIFFS on a board with the old partition table

/*
**  Preference definitions
*/
#define PREFS_FILE "/etc/pidkiln.conf"
#define PREFS_FILE_NEW "/etc/pidkiln.new"   // being written, replaces PREFS_FILE once complete
#define PRG_NEW_DIRECTORY "/prg_new"        // complete programs that are about to replace the ones in PRG_DIRECTORY

// Other variables
//
typedef enum { // program menu positions
  PRF_NONE,
  PRF_WIFI_SSID,
  PRF_WIFI_PASS,
  PRF_WIFI_MODE,      // 0 - connect to AP if failed, be AP; 1 - connect only to AP; 2 - be only AP
  PRF_WIFI_RETRY_CNT,
  PRF_WIFI_AP_NAME,
  PRF_WIFI_AP_USERNAME,
  PRF_WIFI_AP_PASS,

  PRF_AUTH_USER,
  PRF_AUTH_PASS,

  PRF_NTPSERVER1,
  PRF_NTPSERVER2,
  PRF_NTPSERVER3,
  PRF_GMT_OFFSET,
  PRF_DAYLIGHT_OFFSET,
  PRF_INIT_DATE,
  PRF_INIT_TIME,
  
  PRF_PID_ALGORITHM,
  PRF_PID_WINDOW,
  PRF_PID_KP,
  PRF_PID_KI,
  PRF_PID_KD,
  PRF_PID_POE,
  PRF_PID_TEMP_THRESHOLD,
  PRF_PID_MEASURE_INTERVAL,

  PRF_LOG_WINDOW,
  PRF_LOG_LIMIT,

  PRF_MIN_TEMP,
  PRF_MAX_TEMP,
  PRF_MAX_HOUSING_TEMP,
  PRF_THERMAL_RUN,
  PRF_ALARM_TIMEOUT,
  PRF_ERROR_GRACE_COUNT,
  PRF_TC_MODULE,
  PRF_TC_TYPE,
  PRF_SSR_FAN_TEMP,   // radiator temperature that starts the fan, 0 = never
  PRF_SSR_FAN_OFF,    // radiator temperature that stops it, always below the one that starts it

  PRF_DBG_SERIAL,
  PRF_DBG_SYSLOG,
  PRF_SYSLOG_SRV,
  PRF_SYSLOG_PORT,

  PRF_MQTT_SERVER,    // empty - MQTT disabled
  PRF_MQTT_PORT,
  PRF_MQTT_USER,
  PRF_MQTT_PASS,
  PRF_MQTT_TOPIC,
  PRF_MQTT_INTERVAL,  // seconds between two reports
  PRF_MQTT_CONTROL,   // 0 - only reporting; 1 - broker can pause/stop a program; 2 - broker can also start/resume it

  PRF_end
} PREFERENCES;

const char *PrefsName[]={
"None","WiFi_SSID","WiFi_Password","WiFi_Mode","WiFi_Retry_cnt","WiFi_AP_Name","WiFi_AP_Username","WiFi_AP_Pass",
"Auth_Username","Auth_Password",
"NTP_Server1","NTP_Server2","NTP_Server3","GMT_Offset_sec","Daylight_Offset_sec","Initial_Date","Initial_Time",
"PID_Algorithm", "PID_Window","PID_Kp","PID_Ki","PID_Kd","PID_POE","PID_Temp_Threshold", "PID_MeasureInterval",
"LOG_Window","LOG_Files_Limit",
"MIN_Temperature","MAX_Temperature","MAX_Housing_Temperature","Thermal_Runaway","Alarm_Timeout","MAX31855_Error_Grace_Count","Thermocouple_Module","Thermocouple_Type","SSR_Fan_Temperature","SSR_Fan_Off_Temperature",
"DBG_Serial","DBG_Syslog","DBG_Syslog_Srv","DBG_Syslog_Port",
"MQTT_Server","MQTT_Port","MQTT_Username","MQTT_Password","MQTT_Topic","MQTT_Interval","MQTT_Control",
};

// Preferences types definitions
typedef enum {
 NONE,        // when this value is set - prefs item is off
 UINT8,
 UINT16,
 INT16,
 INT32,
 STRING,
 VFLOAT,
} TYPE;


// Structure for keeping preferences values
struct PrefsStruct {
  TYPE type=NONE;
  union {
    uint8_t uint8;
    uint16_t uint16;
    int16_t int16;
    int32_t int32;
    char *str;
    double vfloat;
  } value;
};

struct PrefsStruct Prefs[PRF_end];

// Pointer to a log file
File CSVFile,LOGFile;

/*
** Other stuff
**
*/
const char *PVer = "ESP32Kiln v2.1";
const char *PDate = "2026.12.29";

// If defined debug - do debug, otherwise comment out all debug lines
#define DBG if(DEBUG)

// Empty syslog instance
WiFiUDP udpClient;
Syslog syslog(udpClient, SYSLOG_PROTO_IETF);

/*
** Session token authentication
*/
#define MAX_SESSIONS 5
#define TOKEN_LENGTH 32
#define SESSION_TIMEOUT_MS 86400000UL  // 24 hours

struct Session {
  char token[TOKEN_LENGTH + 1];
  unsigned long last_active;
  bool active;
};

Session sessions[MAX_SESSIONS];

/*
** LCD frame currently on the display, RGB565 big endian, in PSRAM (NULL without PSRAM)
** Read by GET /api/lcd-screenshot
*/
uint8_t *LCD_front=NULL;
bool LCD_front_valid=false;
#define START_SCREEN_MS 2000    // how long the start screen is shown
bool LCD_ready=false;     // false while booting: the encoder and the screen refresh wait for the end of setup()

/*
** WebSocket push interval and command queue
*/
#define WS_PUSH_INTERVAL_MS 2000
unsigned long ws_last_push = 0;

// Cross-task command from WebSocket to program loop
typedef enum {
  WS_CMD_NONE = 0,
  WS_CMD_START,
  WS_CMD_RESUME,
  WS_CMD_PAUSE,
  WS_CMD_STOP,
  WS_CMD_ABORT
} WS_COMMAND;
std::atomic<WS_COMMAND> ws_pending_cmd(WS_CMD_NONE);

/*
** Updates over the network (Arduino IDE or web page)
** An update and a running kiln exclude each other: see Claim_run() and Claim_update()
*/
portMUX_TYPE Claim_mux = portMUX_INITIALIZER_UNLOCKED;
volatile bool Update_running = false;       // an update is being written, or is waiting for the restart
volatile bool OTA_reload = false;           // preferences have changed - take the new password
volatile bool OTA_restart_wanted = false;   // update written by the web page - restart
volatile unsigned long OTA_restart_at = 0;  // when to do it: leaves the time to answer the browser

/*
** Function defs
**
*/
void load_msg(const char *msg);
uint32_t Uptime();
void Restart_ESP();
void LCD_Display_quick_program(int dir=0,byte pos=0);

uint8_t Cleanup_program(uint8_t err=0);
uint8_t Load_program(char *file=0);
void ABORT_Program(uint8_t error=0);
