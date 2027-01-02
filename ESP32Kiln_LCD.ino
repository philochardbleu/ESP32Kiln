/*
** LCD Display components - ST7796S SPI colour screen, vertical 320x480, driven with LovyanGFX
**
** Every screen is drawn in a full frame buffer in PSRAM, then LCD_send() copies only the
** changed lines to the display. Without PSRAM the same code draws straight on the display.
*/
#include <LovyanGFX.hpp>
#include "ESP32Kiln_fonts.h"

class LGFX_Kiln : public lgfx::LGFX_Device {
  lgfx::Panel_ST7796 panel;
  lgfx::Bus_SPI bus;
public:
  LGFX_Kiln(){
    auto b=bus.config();
    b.spi_host=SPI3_HOST;
    b.freq_write=LCD_SPI_HZ;
    b.pin_sclk=LCD_SCK;
    b.pin_mosi=LCD_MOSI;
    b.pin_miso=-1;      // GPIO19 is the SSR, it must never become the SPI input
    b.pin_dc=LCD_DC;
    bus.config(b);
    panel.setBus(&bus);

    auto p=panel.config();
    p.pin_cs=LCD_CS;
    p.pin_rst=LCD_RESET;
    p.readable=false;
    p.invert=LCD_INVERT;
    p.rgb_order=LCD_RGB_ORDER;
    p.bus_shared=false;
    panel.config(p);
    setPanel(&panel);
  }
};

LGFX_Kiln LCD_device;
LGFX_Sprite LCD_frame(&LCD_device);
LovyanGFX *lcd=&LCD_device;         // where screens are drawn: LCD_frame if it could be allocated
SemaphoreHandle_t LCD_mutex=NULL;

// Screens are drawn by the input task, but setup() and the web server can draw too
struct LCD_Lock {
  LCD_Lock(){ if(LCD_mutex) xSemaphoreTakeRecursive(LCD_mutex,portMAX_DELAY); }
  ~LCD_Lock(){ if(LCD_mutex) xSemaphoreGiveRecursive(LCD_mutex); }
};

// Colours (RGB888), chosen by the owner of the kiln
#define C_BG      0xFAFAFAu
#define C_PANEL   0xEAFBEFu
#define C_LINE    0x02000Au
#define C_OFF     0x8B87A6u   // disabled button
#define C_TEXT    0x17123Au
#define C_MUTED   0x554E85u
#define C_HEAT    0xB04040u   // measured temperature
#define C_SET     0x0068C9u   // set temperature, program curve
#define C_OK      0x089CBAu
#define C_WARN    0xAD7800u
#define C_ERROR   0xE0243Fu
// Colour gradients, left to right
#define C_SEL_A   0xD1C4F3u   // selection
#define C_SEL_B   0x9ED0FFu
#define C_HEAD_A  0xEBE5FFu   // top bar
#define C_HEAD_B  0xD9FFD1u

// Fonts
enum { F_SMALL, F_MEDIUM, F_LARGE, F_HUGE, F_COUNT };
lgfx::VLWfont LCD_fonts[F_COUNT];
lgfx::PointerWrapper LCD_font_data[F_COUNT];

const char *LCD_State_Names[] = {"-",TXT("Prêt","Ready"),TXT("En cours","Running"),TXT("En pause","Paused"),TXT("Interrompu","Aborted"),
                                 TXT("Terminé","Ended"),TXT("Attente temp.","Waiting"),TXT("Auto-réglage","Auto-tune")};

// Screen numbers, shown next to the WiFi signal and used by the user's manual: do not renumber, add new ones at the end
enum { S_BOOT=1, S_START, S_MAIN, S_GRAPH, S_COMMANDS, S_MENU, S_PROGRAM, S_QUICK, S_SETTINGS, S_INFO, S_CONFIRM, S_WIFI };

#define LCD_HEADER_H 38
#define LCD_HISTORY 300             // measured temperature samples kept for the graph
#define LCD_NO_SAMPLE 0xFFFF
#define LCD_START_GUARD 800         // ms after loading a program when a press can't start it yet
unsigned long LCD_loaded_at=0;      // when a program was loaded or started from the LCD
uint16_t LCD_history[LCD_HISTORY];
uint16_t LCD_history_size=0;
uint16_t LCD_history_step=10;       // seconds between two samples, doubles each time the buffer is full


/*
** Helping functions
**
*/

// Send the finished frame to the display - only the bands of lines that have changed
//
void LCD_send(){
const int band=8, bytes=SCREEN_W*2*band;

  if(lcd!=&LCD_frame) return;   // no frame buffer - already on the display
  uint8_t *frame=(uint8_t *)LCD_frame.getBuffer();
  LCD_device.startWrite();
  for(int y=0; y<SCREEN_H; y+=band){
    uint8_t *src=frame+y*SCREEN_W*2;
    if(LCD_front){
      uint8_t *dst=LCD_front+y*SCREEN_W*2;
      if(LCD_front_valid && !memcmp(src,dst,bytes)) continue;
      memcpy(dst,src,bytes);
    }
    LCD_device.pushImage(0,y,SCREEN_W,band,(lgfx::swap565_t *)src);
  }
  LCD_device.endWrite();
  LCD_front_valid=(LCD_front!=NULL);
}


// Print text; datum is one of the LovyanGFX text datums (which point of the text is at x,y). Returns its width
//
int LCD_text(const String &txt, int x, int y, uint8_t font, uint32_t color, uint8_t datum=lgfx::middle_left){
  lcd->setFont(&LCD_fonts[font]);
  lcd->setTextColor(color);
  lcd->setTextDatum((lgfx::textdatum_t)datum);
  return lcd->drawString(txt.c_str(),x,y);
}


int LCD_text_width(const String &txt, uint8_t font){
  lcd->setFont(&LCD_fonts[font]);
  return lcd->textWidth(txt.c_str());
}


// Remove the last (UTF-8) character
//
void LCD_chop(String &txt){
int len=txt.length();
  while(len>0 && (txt[len-1]&0xC0)==0x80) len--;
  txt.remove(len>0 ? len-1 : 0);
}


// Shorten text to fit in the width, with an ellipsis
//
String LCD_fit(String txt, int width, uint8_t font){
  if(LCD_text_width(txt,font)<=width) return txt;
  while(txt.length() && LCD_text_width(txt+"…",font)>width) LCD_chop(txt);
  return txt+"…";
}


// Print text on several lines, cut on spaces. Returns y after the last line
//
int LCD_text_wrap(String txt, int x, int y, int width, int max_lines, uint8_t font, uint32_t color, int line_h){
  while(max_lines-- && txt.length()){
    String line=txt;
    if(!max_lines) line=LCD_fit(txt,width,font);
    else while(LCD_text_width(line,font)>width){
      int cut=line.lastIndexOf(' ');
      if(cut>0) line.remove(cut);
      else LCD_chop(line);
    }
    LCD_text(line,x,y,font,color,lgfx::top_left);
    txt=max_lines ? txt.substring(line.length()) : String();
    txt.trim();
    y+=line_h;
  }
  return y;
}


String LCD_temp(double t){
  if(isnan(t)) return "---";
  return String((int)lround(t));
}


// Measured kiln temperature - no number at all when the thermocouple can't be trusted
//
String LCD_kiln_temp(){
  return LCD_temp(TempA_status==TC_OK ? kiln_temp : NAN);
}


// Duration: 8 h 05, 12 min
//
String LCD_duration(long seconds){
char msg[20];
long m=(seconds<0 ? 0 : seconds+30)/60;
  if(m<60) snprintf(msg,sizeof(msg),"%ld min",m);
  else snprintf(msg,sizeof(msg),"%ld h %02ld",m/60,m%60);
  return msg;
}


String LCD_clock(time_t t, const char *format){
char msg[24];
struct tm tmm;
  localtime_r(&t,&tmm);
  strftime(msg,sizeof(msg),format,&tmm);
  return msg;
}


// Is the kiln being driven right now?
//
boolean LCD_program_active(){
  return Program_run_state==PR_RUNNING || Program_run_state==PR_PAUSED || Program_run_state==PR_THRESHOLD;
}


String LCD_program_title(const char *name){
String title=name ? name : "";
  if(title.endsWith(".txt")) title.remove(title.length()-4);
  return title;
}


// Rectangle filled with a gradient from left to right, with rounded corners if r is not 0
//
void LCD_gradient(int x, int y, int w, int h, int r, uint32_t from, uint32_t to){
const int strip=4;
  for(int a=0;a<w;a+=strip){
    uint32_t color=0;
    for(int bit=0;bit<24;bit+=8){
      int c0=(from>>bit)&0xFF,c1=(to>>bit)&0xFF;
      color|=(uint32_t)(c0+(c1-c0)*a/w)<<bit;
    }
    lcd->setClipRect(x+a,y,min(strip,w-a),h);
    if(r) lcd->fillSmoothRoundRect(x,y,w,h,r,color);
    else lcd->fillRect(x+a,y,strip,h,color);
  }
  lcd->clearClipRect();
}


// Background of the selected item
//
void LCD_selection(int x, int y, int w, int h, int r=8){
  LCD_gradient(x,y,w,h,r,C_SEL_A,C_SEL_B);
}


// Clear the screen and draw the top bar: title, screen number, WiFi, clock
//
void LCD_header(uint8_t num, const String &title){
time_t t=time(NULL);
uint32_t wifi=C_OFF;
int x=SCREEN_W-84,y=26;

  lcd->fillScreen(C_BG);
  LCD_gradient(0,0,SCREEN_W,LCD_HEADER_H,0,C_HEAD_A,C_HEAD_B);
  uint8_t font=LCD_text_width(title,F_MEDIUM)<=x-70 ? F_MEDIUM : F_SMALL;
  LCD_text(LCD_fit(title,x-70,font),12,LCD_HEADER_H/2,font,C_TEXT);

  LCD_text(String(num),x-36,LCD_HEADER_H/2,F_SMALL,C_MUTED,lgfx::middle_right);

  if(WiFi.getMode()==WIFI_AP) wifi=C_SET;
  else if(WiFi.isConnected()) wifi=C_OK;
  else if(WiFi.getMode()!=WIFI_OFF) wifi=C_ERROR;
  for(int a=0;a<4;a++) lcd->fillRect(x-28+a*6,y-4-a*4,4,4+a*4,wifi);

  LCD_text(LCD_clock(t,"%H:%M"),SCREEN_W-12,LCD_HEADER_H/2,F_MEDIUM,C_TEXT,lgfx::middle_right);
}


void LCD_button(const String &txt, int x, int y, int w, int h, boolean selected, boolean enabled=true){
uint32_t fg=(selected || enabled) ? C_TEXT : C_OFF;
  if(selected) LCD_selection(x,y,w,h);
  else lcd->fillSmoothRoundRect(x,y,w,h,8,C_PANEL);
  LCD_text(LCD_fit(txt,w-8,F_MEDIUM),x+w/2,y+h/2,F_MEDIUM,fg,lgfx::middle_center);
}


// Rows of buttons: evenly spread on one line
//
void LCD_button_row(const char **names, int count, int selected, int y, int h){
int w=(SCREEN_W-24-(count-1)*8)/count;
  for(int a=0;a<count;a++) LCD_button(names[a],12+a*(w+8),y,w,h,a==selected);
}


// First line to show in a list, so the selected one is about in the middle
//
int LCD_list_start(int selected, int count, int rows){
int start=selected-rows/2;
  if(start>count-rows) start=count-rows;
  return start<0 ? 0 : start;
}


void LCD_scrollbar(int start, int count, int rows, int y, int h){
  if(count<=rows) return;
  int len=h*rows/count;
  lcd->fillRect(SCREEN_W-5,y,3,h,C_PANEL);
  lcd->fillRect(SCREEN_W-5,y+(h-len)*start/(count-rows),3,len,C_MUTED);
}


// Question with No/Yes buttons - used before anything that can't be undone
//
void LCD_question(const String &title, const String &question, const String &detail, boolean yes){
const char *names[]={TXT("Non","No"),TXT("Oui","Yes")};
  LCD_header(S_CONFIRM,title);
  LCD_text_wrap(question,20,90,SCREEN_W-40,3,F_MEDIUM,C_TEXT,32);
  LCD_text_wrap(detail,20,210,SCREEN_W-40,5,F_SMALL,C_MUTED,26);
  LCD_button_row(names,2,yes ? 1 : 0,396,64);
  LCD_send();
}


// Simple message in the middle of the screen
//
void LCD_message(uint8_t num, const String &title, const String &msg, uint32_t color){
  LCD_header(num,title);
  LCD_text_wrap(msg,20,150,SCREEN_W-40,7,F_MEDIUM,color,32);
  LCD_send();
}


// Short message over the current screen. The caller draws the next screen afterwards
//
void LCD_toast(const String &msg, uint32_t color, int ms=2000){
const int h=130,y=(SCREEN_H-h)/2;
  lcd->fillSmoothRoundRect(10,y,SCREEN_W-20,h,12,color);
  lcd->fillSmoothRoundRect(14,y+4,SCREEN_W-28,h-8,9,C_PANEL);
  LCD_text_wrap(msg,28,y+20,SCREEN_W-56,3,F_MEDIUM,color,32);
  LCD_send();
  if(ms) delay(ms);
}


void LCD_display_main_view();

// Refuse actions that would replace or disturb a running program: short message, then the main screen. Returns true if refused
//
boolean LCD_refuse_if_active(){
  if(!Program_active()) return false;
  LCD_toast(TXT("Le four est en marche. Arrêtez-le d'abord.","The kiln is running. Stop it first."),C_WARN);
  LCD_Main=MAIN_VIEW1;
  LCD_display_main_view();
  return true;
}


// Start screen: name, version and origin of the firmware, and what is going on
//
void load_msg(const char *msg){
LCD_Lock lock;
  lcd->fillScreen(C_BG);
  LCD_text(String(S_BOOT),SCREEN_W-12,LCD_HEADER_H/2,F_SMALL,C_MUTED,lgfx::middle_right);
  LCD_text(PVer,SCREEN_W/2,140,F_LARGE,C_HEAT,lgfx::middle_center);
  LCD_text(PDate,SCREEN_W/2,182,F_MEDIUM,C_TEXT,lgfx::middle_center);
  LCD_text(LCD_fit(msg,SCREEN_W-16,F_MEDIUM),SCREEN_W/2,270,F_MEDIUM,C_TEXT,lgfx::middle_center);
  LCD_text("alejandro.md",SCREEN_W/2,400,F_SMALL,C_MUTED,lgfx::middle_center);
  LCD_text("github.com/amd989/ESP32Kiln",SCREEN_W/2,426,F_SMALL,C_MUTED,lgfx::middle_center);
  LCD_send();
}


// Record the measured temperature for the graph - called every second
//
void LCD_history_tick(){
static uint32_t started=0;

  if(started!=Program_start_uptime){   // new program
    started=Program_start_uptime;
    LCD_history_size=0;
    LCD_history_step=10;
  }
  if(!LCD_program_active()) return;
  long elapsed=Uptime()-Program_start_uptime;
  if(!Program_start_uptime || elapsed<0) return;   // starting right now
  while(elapsed/LCD_history_step>=LCD_HISTORY){   // full: keep every second sample
    for(int a=0;a<LCD_HISTORY/2;a++) LCD_history[a]=(a*2<LCD_history_size) ? LCD_history[a*2] : LCD_NO_SAMPLE;
    LCD_history_size=(LCD_history_size+1)/2;
    LCD_history_step*=2;
  }
  int pos=elapsed/LCD_history_step;
  while(LCD_history_size<pos) LCD_history[LCD_history_size++]=LCD_NO_SAMPLE;
  if(LCD_history_size==pos) LCD_history[LCD_history_size++]=(TempA_status!=TC_OK || isnan(kiln_temp)) ? LCD_NO_SAMPLE : (uint16_t)max(0.0,kiln_temp);
}


// Draw the temperature curve of a program, with axes and measured temperature if live
//
void LCD_graph(PROGRAM *prg, int size, int start_temp, int x, int y, int w, int h, boolean live){
const int temp_steps[]={50,100,200,250,500,1000};
const int time_steps[]={5,10,15,30,60,120,240,360,720,1440,2880};  // minutes
long total=0,elapsed=0;
int top=max(start_temp,50),step,tstep;

  for(int a=0;a<size;a++){
    total+=(prg[a].togo+prg[a].dwell)*60L;
    if(prg[a].temp>top) top=prg[a].temp;
  }
  if(live){
    for(int a=0;a<LCD_history_size;a++) if(LCD_history[a]!=LCD_NO_SAMPLE && LCD_history[a]>top) top=LCD_history[a];
    if(Program_run_start) elapsed=(LCD_program_active() ? time(NULL) : Program_run_end)-Program_run_start;
    if(elapsed<0) elapsed=0;
    if(elapsed>total) total=elapsed;
  }
  if(total<60) total=60;
  top+=top/20;

  step=0; while(step<5 && top/temp_steps[step]>5) step++;
  tstep=0; while(tstep<10 && total/60/time_steps[tstep]>w/50) tstep++;
  step=temp_steps[step]; tstep=time_steps[tstep];

  auto px=[&](long s){ return x+(int)((int64_t)s*w/total); };
  auto py=[&](int t){ return y+h-(int)((long)t*h/top); };

  for(int t=0;t<=top;t+=step){
    lcd->drawFastHLine(x,py(t),w,t ? C_PANEL : C_LINE);
    LCD_text(String(t),x-6,py(t),F_SMALL,C_MUTED,lgfx::middle_right);
  }
  for(long m=tstep;m*60<=total;m+=tstep){
    lcd->drawFastVLine(px(m*60),y,h,C_PANEL);
    if(px(m*60)<x+w-16) LCD_text(tstep<60 ? String(m)+" min" : String(m/60)+" h",px(m*60),y+h+4,F_SMALL,C_MUTED,lgfx::top_center);
  }

  int ox=x,oy=py(start_temp);
  long s=0;
  for(int a=0;a<size;a++){
    int ny=py(prg[a].temp);
    s+=prg[a].togo*60L;
    lcd->drawWideLine(ox,oy,px(s),ny,1.0f,C_SET);
    ox=px(s); oy=ny;
    s+=prg[a].dwell*60L;
    lcd->drawWideLine(ox,oy,px(s),oy,1.0f,C_SET);
    ox=px(s);
  }

  if(!live || !Program_run_start) return;
  ox=-1; oy=0;
  for(int a=0;a<LCD_history_size;a++){
    if(LCD_history[a]==LCD_NO_SAMPLE) continue;
    int nx=px(min((long)a*LCD_history_step,total)),ny=py(LCD_history[a]);
    if(ox>=0 && nx==ox && a<LCD_history_size-1) continue;
    if(ox>=0) lcd->drawWideLine(ox,oy,nx,ny,1.5f,C_HEAT);
    ox=nx; oy=ny;
  }
  if(ox>=0) lcd->fillSmoothCircle(ox,oy,5,C_HEAT);
}


/*
** Core/main LCD functions
**
*/

void LCD_display_mainv3(int dir, byte ctrl);   // defined below
void LCD_Display_program(int dir, boolean pressed);
void LCD_Display_start(int dir, boolean pressed, boolean refresh);
void LCD_display_menu();

typedef enum { ASK_NONE, ASK_START, ASK_ABORT, ASK_DELETE, ASK_PID, ASK_RESTART, ASK_STOP } LCD_ASK;

// What to set by hand on the thermostat of the kiln for the loaded program
//
int LCD_thermostat(){
int top=0;
  for(int a=0;a<Program_run_size;a++) if(Program_run[a].temp>top) top=Program_run[a].temp;
  return min(top+THERMOSTAT_MARGIN,THERMOSTAT_MAX);
}


// The only confirmation screen. Called with the thing to confirm (one of LCD_ASK) to open, then with the encoder turn/press
//
void LCD_Display_confirm(uint8_t new_ask, int dir=0, boolean pressed=0){
LCD_Lock lock;
static boolean yes=false;
static uint8_t ask=ASK_NONE;
int sel=Find_selected_program();
boolean calibrating=(Program_run_state==PR_CALIBRATE);

  LCD_State=SCR_CONFIRM;
  if(new_ask!=ASK_NONE){
    ask=new_ask;
    yes=false;
  }
  if(pressed && !yes){    // back to where it was asked
    if(ask==ASK_START || ask==ASK_ABORT) LCD_display_mainv3(0,1);   // same button selected
    else if(ask==ASK_STOP) LCD_display_main_view();
    else if(ask==ASK_DELETE) LCD_Display_program(0,0);
    else LCD_display_menu();
    return;
  }
  if(pressed){
    if(ask==ASK_DELETE){
      boolean ok=(sel>=0 && Erase_program_file());
      LCD_toast(ok ? TXT("Programme effacé","Program deleted") : TXT("Impossible d'effacer ce programme","Could not delete this program"),ok ? C_OK : C_ERROR);
      Cleanup_program();
      Load_programs_dir();
      LCD_Display_start(0,0,0);
      return;
    }
    if(ask==ASK_RESTART) Restart_ESP();
    else if(ask==ASK_PID){
      if(calibrating) CalibrateAbort();
      else if(LCD_refuse_if_active()) return;
      else CalibrateInit();
    }else{
      ws_pending_cmd=(ask==ASK_START) ? WS_CMD_START : (ask==ASK_STOP ? WS_CMD_STOP : WS_CMD_ABORT);    // the program task checks that the command is still possible
      vTaskDelay(50 / portTICK_PERIOD_MS);
    }
    LCD_Main=MAIN_VIEW1;
    LCD_display_main_view();
    return;
  }
  if(dir) yes=(dir>0);

  String name=LCD_program_title(Program_run_name);
  switch(ask){
    case ASK_START:{
      int max_t=0;
      long total=0;
      for(int a=0;a<Program_run_size;a++){
        if(Program_run[a].temp>max_t) max_t=Program_run[a].temp;
        total+=(Program_run[a].togo+Program_run[a].dwell)*60L;
      }
      LCD_question(TXT("Démarrer","Start"),String(TXT("Démarrer la cuisson ","Start program "))+name+" ?",
                   String(TXT("Température maximale : ","Maximum temperature: "))+max_t+" °C. "+TXT("Durée : ","Duration: ")+LCD_duration(total)+". "+TXT("Thermo-régulateur : ","Thermostat: ")+LCD_thermostat()+" °C. "+TXT("Minuterie : 0. Variateur : maximum.","Timer: 0. Energy regulator: maximum."),yes);
      break;
    }
    case ASK_ABORT:
      LCD_question(TXT("Abandonner","Abort"),String(TXT("Abandonner la cuisson ","Abort program "))+name+" ?",
                   TXT("La chauffe sera coupée. La cuisson ne pourra pas être reprise.","Heating will be cut. The firing can't be resumed."),yes);
      break;
    case ASK_STOP:
      LCD_question(TXT("Arrêter","Stop"),String(TXT("Arrêter la cuisson ","Stop program "))+name+" ?",
                   TXT("La chauffe sera coupée. La cuisson ne pourra pas être reprise.","Heating will be cut. The firing can't be resumed."),yes);
      break;
    case ASK_DELETE:
      LCD_question(TXT("Effacer","Delete"),String(TXT("Effacer le programme ","Delete program "))+(sel>=0 ? LCD_program_title(Programs_DIR[sel].filename) : String())+" ?",
                   TXT("Le fichier sera supprimé de la mémoire du four.","The file will be removed from the kiln's memory."),yes);
      break;
    case ASK_PID:
      LCD_question(Menu_Names[M_PID],calibrating ? TXT("Arrêter l'auto-réglage ?","Stop auto-tune?") : TXT("Lancer l'auto-réglage ?","Start auto-tune?"),
                   calibrating ? "" : TXT("Le four va chauffer pour mesurer sa réaction. Restez à côté.","The kiln will heat up to measure how it reacts. Stay next to it."),yes);
      break;
    default:
      LCD_question(Menu_Names[M_RESTART],TXT("Redémarrer le contrôleur ?","Restart the controller?"),
                   LCD_program_active() ? TXT("Attention : la cuisson en cours sera perdue.","Warning: the current firing will be lost.") : "",yes);
  }
}


// Third Home - operations (start,pause,stop)
// ctrl: 0 = just entered, 1 = encoder turned (or refresh if dir==0), 2 = encoder pressed
//
void LCD_display_mainv3(int dir=0, byte ctrl=0){
LCD_Lock lock;
static int what=0;
boolean active=LCD_program_active();
boolean enabled[5];

  if(!Program_run_size) return; //  don't go in if no program loaded
  LCD_State=SCR_MAIN_VIEW;
  LCD_Main=MAIN_VIEW3;  // just in case...

  enabled[0]=!Fault_lock && (Program_run_state==PR_READY || Program_run_state==PR_ENDED || Program_run_state==PR_ABORTED);
  enabled[1]=(Program_run_state==PR_RUNNING || Program_run_state==PR_PAUSED);
  enabled[2]=true;
  enabled[3]=enabled[4]=active;

  if(ctrl==0) what=enabled[0] ? 0 : (enabled[1] ? 1 : 2);
  else if(dir) do what+=dir; while(what>=0 && what<5 && !enabled[what]);

  if(what>4 || what<0){  // we can rotate out of this screen
    LCD_Main=(what<0) ? MAIN_VIEW2 : MAIN_VIEW1;
    LCD_display_main_view();
    return;
  }
  if(!enabled[what]) what=2;    // the program has changed state while we were here

  if(ctrl==2){
    // The program task executes these, like the commands coming from the web page
    if(what==0 || what==4){
      LCD_Display_confirm(what==0 ? ASK_START : ASK_ABORT);
      return;
    }
    if(what==1) ws_pending_cmd=(Program_run_state==PR_PAUSED) ? WS_CMD_RESUME : WS_CMD_PAUSE;
    else if(what==3) ws_pending_cmd=WS_CMD_STOP;
    vTaskDelay(50 / portTICK_PERIOD_MS);
    LCD_Main=MAIN_VIEW1;
    LCD_display_main_view();
    return;
  }

  LCD_header(S_COMMANDS,LCD_program_title(Program_run_name));
  LCD_text(LCD_kiln_temp()+" °C",16,76,F_LARGE,C_HEAT);
  LCD_text(LCD_State_Names[Program_run_state],SCREEN_W-16,76,F_MEDIUM,C_TEXT,lgfx::middle_right);

  const char *names[]={TXT("Démarrer","Start"),Program_run_state==PR_PAUSED ? TXT("Reprendre","Resume") : "Pause",TXT("Retour","Return"),TXT("Arrêter","Stop"),TXT("Abandonner","Abort")};
  for(int a=0;a<5;a++) LCD_button(names[a],12,114+a*72,SCREEN_W-24,62,what==a,enabled[a]);
  LCD_send();
}


// Second Home - program graph
//
void LCD_display_mainv2(){
LCD_Lock lock;

  if(!Program_run_size) return; //  don't go in if no program loaded
  LCD_State=SCR_MAIN_VIEW;
  LCD_Main=MAIN_VIEW2;  // just in case...

  LCD_header(S_GRAPH,LCD_program_title(Program_run_name));
  LCD_graph(Program_run,Program_run_size,Program_run_state!=PR_READY ? (int)Program_start_temp : (int)(isnan(kiln_temp) ? 20 : kiln_temp),50,52,254,336,Program_run_state!=PR_READY);

  // Legend with current values
  const int x=50;
  int y=428;
  lcd->fillSmoothRoundRect(x,y-3,18,6,3,C_HEAT);
  LCD_text(String(TXT("Mesurée ","Measured "))+LCD_kiln_temp()+" °C",x+26,y,F_SMALL,C_TEXT);
  y+=26;
  lcd->fillSmoothRoundRect(x,y-3,18,6,3,C_SET);
  LCD_text(LCD_program_active() ? String(TXT("Consigne ","Set "))+LCD_temp(set_temp)+" °C" : String(TXT("Programme","Program")),x+26,y,F_SMALL,C_TEXT);
  LCD_send();
}


// One small box with a label and a value
//
void LCD_card(const String &label, const String &value, int x, int y, int w, uint32_t color){
  lcd->fillSmoothRoundRect(x,y,w,62,8,C_PANEL);
  LCD_text(label,x+12,y+17,F_SMALL,C_MUTED);
  LCD_text(LCD_fit(value,w-14,F_MEDIUM),x+12,y+43,F_MEDIUM,color);
}


// On the first home screen, a press starts a loaded program - only when the start button is shown
//
boolean LCD_press_starts(){
  return LCD_Main==MAIN_VIEW1 && Program_run_size && Program_run_state==PR_READY && !strlen(Program_error_text());
}


void LCD_start_program(){
  if(millis()-LCD_loaded_at<LCD_START_GUARD) return;   // second click of a double click on the previous screen
  LCD_loaded_at=millis();
  ws_pending_cmd=WS_CMD_START;
  vTaskDelay(50 / portTICK_PERIOD_MS);
  LCD_display_main_view();
}


// During the firing, also paused, the same button stops it, after a confirmation
//
boolean LCD_press_stops(){
  return LCD_Main==MAIN_VIEW1 && Program_run_size && LCD_program_active() && !strlen(Program_error_text());
}


void LCD_stop_program(){
  if(millis()-LCD_loaded_at<LCD_START_GUARD) return;   // second click of a double click on the start button
  LCD_Display_confirm(ASK_STOP);
}


// Fist Home - kiln temperature and running program information. Works also without any program
//
void LCD_display_mainv1(){
LCD_Lock lock;
boolean active=LCD_program_active(), driving=active || Program_run_state==PR_CALIBRATE;
String fault=Program_error_text();
time_t now_t=time(NULL);
uint32_t color;

  LCD_State=SCR_MAIN_VIEW;
  LCD_Main=MAIN_VIEW1;  // just in case...

  LCD_header(S_MAIN,Program_run_size ? LCD_program_title(Program_run_name) : String(PVer));

  // State
  if(Program_run_state!=PR_NONE){
    switch(Program_run_state){
      case PR_RUNNING: color=C_OK; break;
      case PR_ABORTED: color=C_ERROR; break;
      case PR_PAUSED: case PR_THRESHOLD: case PR_CALIBRATE: color=C_WARN; break;
      default: color=C_SET; break;
    }
    lcd->fillSmoothRoundRect(12,48,SCREEN_W-24,36,8,color);
    LCD_text(LCD_State_Names[Program_run_state],SCREEN_W/2,66,F_MEDIUM,C_BG,lgfx::middle_center);
  }

  // Kiln temperature
  int w=LCD_text(LCD_kiln_temp(),14,142,F_HUGE,C_HEAT);
  LCD_text("°C",14+w+8,114,F_LARGE,C_HEAT);
  // Difference with the set temperature: negative when the kiln is colder
  lcd->drawWideLine(18,220,36,220,1.2f,C_SET);
  lcd->drawWideLine(36,220,27,202,1.2f,C_SET);
  lcd->drawWideLine(27,202,18,220,1.2f,C_SET);
  String delta="—";
  if(driving){
    delta=LCD_kiln_temp();
    if(delta!="---"){
      int diff=(int)lround(kiln_temp)-(int)lround(set_temp);    // same rounding as the temperatures shown
      delta=(diff>0 ? "+" : "")+String(diff);
    }
    delta+=" °C";
  }
  LCD_text(delta,48,211,F_MEDIUM,C_SET);

#ifdef SSR_TEMP_PIN
  if(ssr_temp_seen) LCD_text(String("SSR ")+LCD_temp(ssr_temp)+" °C",SCREEN_W-16,212,F_SMALL,ssr_fan ? C_OK : C_MUTED,lgfx::middle_right);
#endif

  // Step, and housing or sensor board temperature
  if(active && Program_run_step>=0 && Program_run_step<Program_run_size){
    String target=String(Program_run[Program_run_step].temp)+" °C";
    LCD_text(String(TXT("Étape ","Step "))+(Program_run_step+1)+" / "+Program_run_size,16,240,F_MEDIUM,C_TEXT);
    if(temp_incr==0) LCD_text(TXT("Maintien à ","Hold at ")+target,16,266,F_SMALL,C_MUTED);
    else{
      LCD_text((temp_incr>0 ? TXT("Montée à ","Heating to ") : TXT("Descente à ","Cooling to "))+target,16,266,F_SMALL,C_MUTED);
      LCD_text(String((int)lround(temp_incr*3600))+" °C/h",SCREEN_W-16,240,F_SMALL,C_MUTED,lgfx::middle_right);
    }
  }
  // Controls of the kiln to set by hand before the start
  if(LCD_press_starts()){
    LCD_text(String(TXT("Thermo-régulateur ","Thermostat "))+LCD_thermostat()+" °C",16,240,F_MEDIUM,C_TEXT);
    LCD_text(TXT("Minuterie 0, variateur max","Timer 0, energy reg. max"),16,266,F_SMALL,C_TEXT);
  }
  // Nothing but the main switch opens the contactor of the kiln
  if(Fault_lock) LCD_text(TXT("Cuisson bloquée après un défaut","Firing locked after a fault"),16,266,F_SMALL,C_ERROR);
  if(Fault_lock || Program_run_state==PR_ENDED || Program_run_state==PR_ABORTED) LCD_text(TXT("Bouton général sur 0","Set main switch to 0"),16,240,F_MEDIUM,C_TEXT);
#ifdef MAXCS2
  LCD_text(String(TXT("Carter ","Housing "))+LCD_temp(case_temp)+" °C",SCREEN_W-16,266,F_SMALL,C_MUTED,lgfx::middle_right);
#else
  if(TempA_status==TC_OK && !LCD_press_starts() && !Fault_lock) LCD_text(String(TXT("Module ","Board "))+LCD_temp(int_temp)+" °C",SCREEN_W-16,266,F_SMALL,C_MUTED,lgfx::middle_right);
#endif

  // Heating power, times
  const int x2=164,y1=284,y2=350,cw=144;
  if(Program_run_size || driving){
    float heat=driving ? pid_out/Prefs[PRF_PID_WINDOW].value.uint16*100*PID_WINDOW_DIVIDER : 0;
    heat=constrain(heat,0.0f,100.0f);
    LCD_card(TXT("Chauffe","Heating"),String((int)lround(heat))+" %",12,y1,cw,heat>0 ? C_HEAT : C_TEXT);
    lcd->drawRect(89,y1+38,56,10,C_LINE);
    lcd->fillRect(90,y1+39,(int)(54*heat/100),8,C_HEAT);
  }
  if(Program_run_size){
    long planned=0;
    float progress=-1;
    for(int a=0;a<Program_run_size;a++) planned+=(Program_run[a].togo+Program_run[a].dwell)*60L;
    if(active){
      long left=Program_run_end-now_t,done=now_t-Program_run_start;
      LCD_card(TXT("Reste","Time left"),LCD_duration(left),x2,y1,cw,C_TEXT);
      LCD_card(TXT("Début","Started"),LCD_clock(Program_run_start,done>72000 ? "%d/%m %H:%M" : "%H:%M"),12,y2,cw,C_TEXT);
      LCD_card(TXT("Fin prévue","Ends at"),LCD_clock(Program_run_end,left>72000 ? "%d/%m %H:%M" : "%H:%M"),x2,y2,cw,C_TEXT);
      if(left>=0 && done>=0 && left+done>0) progress=(float)done/(left+done);
    }else{
      LCD_card(TXT("Durée","Duration"),LCD_duration(planned),x2,y1,cw,C_TEXT);
      LCD_card(TXT("Étapes","Steps"),String(Program_run_size),12,y2,cw,C_TEXT);
      if(Program_run_state!=PR_READY && Program_run_end) LCD_card(TXT("Arrêté le","Ended"),LCD_clock(Program_run_end,"%d/%m %H:%M"),x2,y2,cw,C_TEXT);
    }
    if(progress>=0 && !fault.length()){
      const int bw=236;
      lcd->fillSmoothRoundRect(12,418,bw,8,4,C_PANEL);
      if(progress>0.04f) lcd->fillSmoothRoundRect(12,418,(int)(bw*progress),8,4,C_OK);
      LCD_text(String((int)(progress*100))+" %",SCREEN_W-12,422,F_SMALL,C_TEXT,lgfx::middle_right);
    }
  }

  if(fault.length()){
    lcd->fillSmoothRoundRect(6,415,SCREEN_W-12,63,8,C_ERROR);
    if(LCD_text_width(fault,F_MEDIUM)<=SCREEN_W-32) LCD_text(fault,16,446,F_MEDIUM,C_BG);
    else LCD_text_wrap(fault,14,416,SCREEN_W-26,3,F_SMALL,C_BG,20);
  }else if(!Program_run_size && !driving){
    LCD_text(TXT("Aucun programme chargé","No program loaded"),16,320,F_MEDIUM,C_TEXT);
    LCD_text(TXT("Appuyez pour ouvrir le menu","Press the knob to open the menu"),16,350,F_SMALL,C_MUTED);
  }else if(LCD_press_starts()){
    LCD_button(TXT("Appuyez pour démarrer","Press to start"),12,432,SCREEN_W-24,44,true);
  }else if(LCD_press_stops()){
    LCD_button(TXT("Appuyez pour arrêter","Press to stop"),12,432,SCREEN_W-24,44,true);
  }else if(Program_run_size && !active){
    LCD_text(TXT("Tournez : courbe, puis démarrage","Turn the knob: graph, then start"),16,445,F_SMALL,C_MUTED);
  }
  LCD_send();
}


// Display main screens
//
void LCD_display_main_view(){
LCD_Lock lock;

  LCD_State=SCR_MAIN_VIEW;
  if(!Program_run_size) LCD_Main=MAIN_VIEW1;    // graph and operations need a program
  if(LCD_Main==MAIN_VIEW2) LCD_display_mainv2();
  else if(LCD_Main==MAIN_VIEW3) LCD_display_mainv3();
  else LCD_display_mainv1();
}


// Selected program, read for the two screens below. Own copy: the web page can load another program meanwhile
PROGRAM LCD_prg[MAX_PRG_LENGTH];
String LCD_prg_name,LCD_prg_desc;
uint8_t LCD_prg_size=0,LCD_prg_err=0;

// Read the selected program. Returns its position in the list, -1 if there is no program at all
//
int LCD_load_selected(){
int sel=Find_selected_program();
  if(sel<0) return -1;
  LCD_prg_name=Programs_DIR[sel].filename;
  LCD_prg_err=Load_program();
  LCD_prg_size=LCD_prg_err ? 0 : Program_size;
  memcpy(LCD_prg,Program,sizeof(PROGRAM)*LCD_prg_size);
  LCD_prg_desc=Program_desc;
  return sel;
}


// "OK": prepare the selected program and show the main screen. Nothing heats yet. Returns false if the program can't be read
//
boolean LCD_use_selected(){
  if(LCD_refuse_if_active()) return true;
  if((LCD_prg_err=Load_program((char *)LCD_prg_name.c_str()))) return false;
  Load_program_to_run();
  LCD_loaded_at=millis();
  LCD_Main=MAIN_VIEW1;
  LCD_display_main_view();
  return true;
}


void LCD_no_program(){
  LCD_State=SCR_OTHER;    // nothing to select here, a press goes back to the menu
  LCD_message(S_START,Menu_Names[M_LIST_PROGRAMS],TXT("Aucun programme enregistré. Ajoutez-en depuis la page web.","No program stored. Add some from the web page."),C_TEXT);
}


void LCD_program_error(int y){
  LCD_text_wrap(LCD_prg_err==4 ? String(TXT("Programme trop chaud pour la sonde ou pour la température maximale","Program is too hot for the thermocouple or the maximum temperature"))
                               : String(TXT("Programme illisible, erreur ","Program load failed, error "))+LCD_prg_err,20,y,SCREEN_W-40,5,F_MEDIUM,C_ERROR,32);
}


// Choose a program and press OK - first screen after boot, also in the menu. Turning changes the program, OK is always selected
//
PROGRAM_RUN_STATE LCD_start_state=PR_NONE;    // state when this screen was opened

void LCD_Display_start(int dir=0, boolean pressed=0, boolean refresh=0){
LCD_Lock lock;
static int pos=0,count=0;

  if(pressed){
    if(LCD_prg_err || LCD_use_selected()) return;
  }else if(!refresh){
    if(dir) rotate_selected_program(dir);
    else LCD_start_state=Program_run_state;
    int sel=LCD_load_selected();
    if(sel<0){
      LCD_no_program();
      return;
    }
    pos=sel;
    count=Programs_DIR_size;
  }

  LCD_State=SCR_START;
  LCD_header(S_START,TXT("Programme","Program"));
  // Name, with arrows if there is something on that side
  if(pos>0) lcd->fillTriangle(10,76,22,64,22,88,C_SEL_B);
  if(pos<count-1) lcd->fillTriangle(SCREEN_W-10,76,SCREEN_W-22,64,SCREEN_W-22,88,C_SEL_B);
  String title=LCD_program_title(LCD_prg_name.c_str());
  uint8_t font=LCD_text_width(title,F_LARGE)<=SCREEN_W-60 ? F_LARGE : F_MEDIUM;
  LCD_text(LCD_fit(title,SCREEN_W-60,font),SCREEN_W/2,76,font,C_TEXT,lgfx::middle_center);
  LCD_text(String(TXT("Programme ","Program "))+(pos+1)+" / "+count,12,112,F_SMALL,C_MUTED);
  LCD_text(String(TXT("Four ","Kiln "))+LCD_kiln_temp()+" °C",SCREEN_W-12,112,F_SMALL,C_HEAT,lgfx::middle_right);

  if(LCD_prg_err) LCD_program_error(170);
  else{
    int max_t=0;
    long total=0;
    for(int a=0;a<LCD_prg_size;a++){
      if(LCD_prg[a].temp>max_t) max_t=LCD_prg[a].temp;
      total+=(LCD_prg[a].togo+LCD_prg[a].dwell)*60L;
    }
    if(Fault_lock || Fault_last){   // instead of the description and the graph: the cause has to be looked for first
      lcd->fillSmoothRoundRect(6,125,SCREEN_W-12,198,8,C_ERROR);
      LCD_text(Fault_lock ? TXT("Cuisson bloquée","Firing locked") : TXT("Dernier défaut","Last fault"),14,145,F_MEDIUM,C_BG);
      int y=LCD_text_wrap(Error_text(Fault_lock ? Fault_lock : Fault_last),14,166,SCREEN_W-28,4,F_SMALL,C_BG,22);
      LCD_text_wrap(Fault_lock ? TXT("Trouvez la cause, puis coupez et remettez le courant.","Find the cause, then turn the power off and on again.")
                               : TXT("Trouvez la cause avant une nouvelle cuisson.","Find the cause before a new firing."),14,y+8,SCREEN_W-28,3,F_SMALL,C_BG,22);
    }else if(Program_error==PR_ERR_INTERRUPTED){
      lcd->fillSmoothRoundRect(6,125,SCREEN_W-12,50,8,C_ERROR);
      LCD_text_wrap(Program_error_text(),14,128,SCREEN_W-26,2,F_SMALL,C_BG,21);
    }else LCD_text_wrap(LCD_prg_desc,12,126,SCREEN_W-24,2,F_SMALL,C_MUTED,23);
    if(!Fault_lock && !Fault_last) LCD_graph(LCD_prg,LCD_prg_size,20,50,184,254,112,false);
    LCD_text(TXT("Maximum","Maximum"),12,336,F_SMALL,C_MUTED);
    LCD_text(String(max_t)+" °C",12,360,F_MEDIUM,C_HEAT);
    LCD_text(TXT("Durée","Duration"),130,336,F_SMALL,C_MUTED);
    LCD_text(LCD_duration(total),130,360,F_MEDIUM,C_TEXT);
    LCD_text(TXT("Étapes","Steps"),244,336,F_SMALL,C_MUTED);
    LCD_text(String(LCD_prg_size),244,360,F_MEDIUM,C_TEXT);
  }
  LCD_button("OK",12,382,SCREEN_W-24,56,!LCD_prg_err,!LCD_prg_err);
  LCD_text(TXT("Tournez : autre programme","Turn: other program"),12,451,F_SMALL,C_MUTED);
  LCD_text(TXT("Appui long : menu","Long press: menu"),12,469,F_SMALL,C_MUTED);
  LCD_send();
}


// Selected program step by step, to use or delete it. Turning scrolls the steps first, then goes from OK to the other buttons
//
void LCD_Display_program(int dir=0, boolean pressed=0){
LCD_Lock lock;
static int pos=0;
enum { B_OK, B_BACK, B_DELETE };
const char *names[]={"OK",TXT("Retour","Return"),TXT("Effacer","Delete")};
const int rows=6,row_h=32,y0=198;
const int col[]={30,88,172,254};   // right edge of numbers, left to right: step, temperature, ramp, hold

  if(!dir && !pressed){
    pos=0;
    if(LCD_load_selected()<0){
      LCD_no_program();
      return;
    }
  }
  int hidden=max(0,LCD_prg_size-rows);    // steps to scroll before the buttons
  if(pressed){
    int button=max(0,pos-hidden);
    if(LCD_prg_err && button==B_OK) button=B_BACK;
    if(button==B_DELETE) LCD_Display_confirm(ASK_DELETE);
    else if(button==B_BACK) LCD_Display_start();
    if(button!=B_OK || LCD_use_selected()) return;
    hidden=pos=0;   // became unreadable
  }
  pos=constrain(pos+dir,LCD_prg_err ? (int)B_BACK : 0,hidden+B_DELETE);
  int start=min(pos,hidden);

  LCD_State=SCR_PROGRAM;
  LCD_header(S_PROGRAM,LCD_program_title(LCD_prg_name.c_str()));
  if(LCD_prg_err) LCD_program_error(120);
  else{
    LCD_graph(LCD_prg,LCD_prg_size,20,50,50,254,98,false);
    LCD_text(TXT("N°","No"),col[0],186,F_SMALL,C_MUTED,lgfx::middle_right);
    LCD_text("°C",col[1],186,F_SMALL,C_MUTED,lgfx::middle_right);
    LCD_text(TXT("Durée","Ramp"),col[2],186,F_SMALL,C_MUTED,lgfx::middle_right);
    LCD_text(TXT("Maintien","Hold"),col[3],186,F_SMALL,C_MUTED,lgfx::middle_right);
    LCD_text("°C/h",SCREEN_W-12,186,F_SMALL,C_MUTED,lgfx::middle_right);
    for(int a=start;a<LCD_prg_size && a<start+rows;a++){
      int y=y0+(a-start)*row_h;
      if((a-start)%2==0) lcd->fillRect(0,y,SCREEN_W-8,row_h,C_PANEL);
      y+=row_h/2;
      LCD_text(String(a+1),col[0],y,F_MEDIUM,C_MUTED,lgfx::middle_right);
      LCD_text(String(LCD_prg[a].temp),col[1],y,F_MEDIUM,C_HEAT,lgfx::middle_right);
      LCD_text(LCD_duration(LCD_prg[a].togo*60L),col[2],y,F_MEDIUM,C_TEXT,lgfx::middle_right);
      LCD_text(LCD_duration(LCD_prg[a].dwell*60L),col[3],y,F_MEDIUM,C_TEXT,lgfx::middle_right);
      if(a>0 && LCD_prg[a].togo) LCD_text(String(((int)LCD_prg[a].temp-(int)LCD_prg[a-1].temp)*60/(int)LCD_prg[a].togo),SCREEN_W-12,y,F_MEDIUM,C_SET,lgfx::middle_right);
    }
    LCD_scrollbar(start,LCD_prg_size,rows,y0,rows*row_h);
  }
  LCD_button_row(names,3,max(0,pos-hidden),406,62);
  LCD_send();
}


// Where "home" leads: the choice of a program as long as none is loaded, otherwise the main screens
//
void LCD_Display_home(){
LCD_Lock lock;
  if(!Program_run_size && Program_run_state==PR_NONE && Find_selected_program()>=0) LCD_Display_start();
  else LCD_display_main_view();
}


// Called every second by the input task
//
void LCD_refresh(){
LCD_Lock lock;

  LCD_history_tick();
  if(LCD_State==SCR_START){
    if(Program_run_state==LCD_start_state) LCD_Display_start(0,0,1);
    else LCD_display_main_view();   // loaded or started from the web page, or ended
    return;
  }
  if(LCD_State!=SCR_MAIN_VIEW) return;
  if(LCD_Main==MAIN_VIEW3 && Program_run_size) LCD_display_mainv3(0,1);   // keeps the selected button
  else LCD_display_main_view();
}


// Display menu
//
void LCD_display_menu(){
LCD_Lock lock;
const int rows=9,row_h=47,y0=LCD_HEADER_H+8;
int start=LCD_list_start(LCD_Menu,M_END,rows);

  LCD_State=SCR_MENU;
  LCD_header(S_MENU,"Menu");
  for(int a=start; a<M_END && a<start+rows; a++){
    int y=y0+(a-start)*row_h;
    boolean sel=(a==LCD_Menu);
    if(sel) LCD_selection(8,y,SCREEN_W-20,row_h);
    LCD_text(Menu_Names[a],20,y+row_h/2,F_MEDIUM,C_TEXT);
  }
  LCD_scrollbar(start,M_END,rows,y0,rows*row_h);
  LCD_send();
}


// Number with one digit being edited (digit: 0 = units, 1 = tens..., -1 = none), and its unit
//
void LCD_edit_number(int value, int digits, int digit, const char *unit, int x, int y){
char msg[8];
  snprintf(msg,sizeof(msg),"%0*d",digits,value);
  for(int a=0;a<digits;a++){
    boolean sel=(digits-1-a==digit);
    if(sel) LCD_selection(x-2,y-22,24,44,5);
    LCD_text(String(msg[a]),x+10,y,F_LARGE,C_TEXT,lgfx::middle_center);
    x+=26;
  }
  LCD_text(unit,x+8,y,F_MEDIUM,C_MUTED);
}


// Set manual, quick program step
// Dir - if dial rotated; pos - 0 = yes (if first time showing program (from program list)), 1 = no (rotating encoder), 2 = encoder pressed
//
void LCD_Display_quick_program(int dir,byte pos){
LCD_Lock lock;
static uint8_t what=0;    // 0-3 - temperature digits, 4-6 - time, 7-9 - dwell, 10 - edit again, 11 - load, 12 - cancel
static int qp[3];
const int power[]={1,10,100,1000};
const char *names[]={TXT("Modifier","Edit"),TXT("Utiliser","Use it"),TXT("Annuler","Cancel")};
const char *labels[]={TXT("Température","Temperature"),TXT("Durée de montée","Ramp time"),TXT("Maintien","Hold")};

  LCD_State=SCR_QUICK_PROGRAM;

  if(pos==0 && dir==0){ // if we are here for the first time (not turn)
    what=0;
    qp[0]=(kiln_temp>0) ? (int)kiln_temp : 20;  // target temperature
    qp[1]=10;           // time to go
    qp[2]=10;           // dwell time
  }

  if(pos==2){   // button pressed
    if(what==12){
      LCD_display_menu();
      return;
    }else if(what==11){  // load program and exit
      if(LCD_refuse_if_active()) return;
      Initialize_program_to_run();  // clear current program
      Program_run_desc=strdup("Manually created quick program.");
      Program_run_name=strdup("QuickProgram");
      Update_program_step(0, qp[0], qp[1], qp[2]);
      Program_error=Fault_lock;
      Program_run_state=PR_READY;
      LCD_loaded_at=millis();
      LCD_Main=MAIN_VIEW1;
      LCD_display_main_view();
      return;
    }else if(what==10) what=0;  // edit again
    else what++;
  }else if(what<4) qp[0]+=dir*power[what];
  else if(what<7) qp[1]+=dir*power[what-4];
  else if(what<10) qp[2]+=dir*power[what-7];
  else what=constrain(what+dir,10,12);

  qp[0]=constrain(qp[0],1,(int)Max_allowed_temp());
  qp[1]=constrain(qp[1],1,999);
  qp[2]=constrain(qp[2],1,999);

  LCD_header(S_QUICK,Menu_Names[M_QUICK_PROGRAM]);
  for(int a=0;a<3;a++) LCD_text(labels[a],20,62+a*90,F_MEDIUM,C_TEXT);
  LCD_edit_number(qp[0],4,what<4 ? what : -1,"°C",70,102);
  LCD_edit_number(qp[1],3,(what>3 && what<7) ? what-4 : -1,"min",96,192);
  LCD_edit_number(qp[2],3,(what>6 && what<10) ? what-7 : -1,"min",96,282);
  for(int a=0;a<3;a++) LCD_button(names[a],12,322+a*52,SCREEN_W-24,46,what==a+10);
  LCD_send();
}


// One label with its value below
//
void LCD_info_line(const String &label, const String &value, int y){
  LCD_text(label,16,y,F_SMALL,C_MUTED);
  LCD_text(LCD_fit(value,SCREEN_W-32,F_MEDIUM),16,y+24,F_MEDIUM,C_TEXT);
}


// Information, and reconnection to the WiFi if the initial one failed
//
void LCD_Display_info(int dir=0, boolean pressed=0){
LCD_Lock lock;
static boolean reconnect=false;
const char *names[]={TXT("Retour","Return"),TXT("Reconnecter","Reconnect")};
int y=54;
const int row=52;
wifi_mode_t mode=WiFi.getMode();
boolean wifi=Prefs[PRF_WIFI_MODE].value.uint8;    // enabled in the preferences

  LCD_State=SCR_INFO;
  if(pressed){
    if(!reconnect){
      LCD_display_menu();
      return;
    }
    if(!LCD_connect_wifi()) LCD_toast(TXT("Échec de connexion WiFi","WiFi connection failed"),C_ERROR);
    LCD_Display_info();
    return;
  }
  reconnect=(wifi && dir>0);

  LCD_header(S_INFO,Menu_Names[M_INFORMATIONS]);
  if(mode==WIFI_OFF) LCD_info_line("WiFi",TXT("désactivé","disabled"),y);
  else{
    IPAddress lips;
    Return_Current_IP(lips);
    if(mode==WIFI_STA){
      LCD_info_line(TXT("Réseau WiFi","WiFi network"),Prefs[PRF_WIFI_SSID].value.str,y);
      LCD_info_line(TXT("État","Status"),WiFi.isConnected() ? TXT("connecté","connected") : TXT("déconnecté","disconnected"),y+=row);
    }else LCD_info_line("WiFi",TXT("point d'accès du four","kiln access point"),y);
    LCD_info_line(TXT("Adresse web","Web address"),"http://"+lips.toString(),y+=row);
  }
  LCD_info_line("MAC",WiFi.macAddress(),y+=row);
  LCD_info_line(TXT("Date","Date"),LCD_clock(time(NULL),"%d/%m/%Y %H:%M"),y+=row);
  LCD_info_line(TXT("Fichiers","Files"),String((unsigned)(SPIFFS.usedBytes()/1024))+" / "+String((unsigned)(SPIFFS.totalBytes()/1024))+TXT(" Ko"," KB"),y+=row);
  LCD_info_line(TXT("Mémoire libre","Free memory"),String((unsigned)(ESP.getFreeHeap()/1024))+TXT(" Ko"," KB"),y+=row);
  LCD_button_row(names,wifi ? 2 : 1,reconnect ? 1 : 0,414,54);
  LCD_send();
}


// Bar at the bottom while the button is held, until the settings open
//
void LCD_hold_progress(int percent){
LCD_Lock lock;
  lcd->fillRect(0,SCREEN_H-50,SCREEN_W,50,C_PANEL);
  LCD_text(TXT("Maintenez : paramètres","Keep holding: settings"),SCREEN_W/2,SCREEN_H-31,F_SMALL,C_TEXT,lgfx::middle_center);
  lcd->drawRect(11,SCREEN_H-15,SCREEN_W-22,8,C_LINE);
  lcd->fillRect(12,SCREEN_H-14,(SCREEN_W-24)*min(percent,100)/100,6,C_SEL_B);
  LCD_send();
}


// Restart the WiFi with a message. Returns true if connected to the network of the preferences
//
boolean LCD_connect_wifi(){
  LCD_toast(String(TXT("Connexion à ","Connecting to "))+Prefs[PRF_WIFI_SSID].value.str+"…",C_SET,0);
  Restart_WiFi();     // can also "succeed" as an access point
  if(WiFi.getMode()==WIFI_STA && WiFi.isConnected()){
    IPAddress lips;
    Return_Current_IP(lips);
    LCD_toast(String(TXT("Connecté : http://","Connected: http://"))+lips.toString(),C_OK,3000);
    return true;
  }
  return false;
}


#define LCD_NETWORKS 20             // the strongest ones are kept
String LCD_net_name[LCD_NETWORKS];
int LCD_net_rssi[LCD_NETWORKS];
boolean LCD_net_open[LCD_NETWORKS];
int LCD_net_count=0;

// Look for networks, the strongest first, each name once
//
void LCD_scan_wifi(){
  LCD_toast(TXT("Recherche des réseaux WiFi…","Looking for WiFi networks…"),C_SET,0);
  boolean stopped=WiFi_boot_stop();   // still connecting since the start
  wifi_mode_t mode=WiFi.getMode();
  if(mode==WIFI_STA && !WiFi.isConnected()) WiFi.disconnect();   // no scan is possible during a connection attempt
  int found=WiFi.scanNetworks();
  LCD_net_count=0;
  for(int a=0;a<found && LCD_net_count<LCD_NETWORKS;a++){
    String name=WiFi.SSID(a);
    boolean known=!name.length();   // hidden network
    for(int b=0;b<LCD_net_count;b++) if(LCD_net_name[b]==name) known=true;
    if(known) continue;
    LCD_net_name[LCD_net_count]=name;
    LCD_net_rssi[LCD_net_count]=WiFi.RSSI(a);
    LCD_net_open[LCD_net_count++]=(WiFi.encryptionType(a)==WIFI_AUTH_OPEN);
  }
  WiFi.scanDelete();
  if(WiFi.getMode()!=mode) WiFi.mode(mode);   // scanning turns the client mode on
  if(stopped) WiFi_boot_start();
}


void LCD_Display_settings(int dir, boolean pressed, boolean resume);

// Choice of the WiFi network, then its password. First call without arguments: look for networks
// Turning moves the selection, pressing chooses a network, or types the selected character
//
void LCD_Display_wifi(int dir=0, boolean pressed=0){
LCD_Lock lock;
const char *pages[]={"abcdefghijklmnopqrstuvwxyz","ABCDEFGHIJKLMNOPQRSTUVWXYZ","0123456789.-_@!?*+=/&$%:;,","#'\"()<>[]{}\\|^~` "};
const char *tabs[]={"abc","ABC","123","#(["};
enum { K_DELETE=4, K_CANCEL, K_CONNECT, K_COUNT };    // keys after the characters: 4 pages, then these
static boolean typing=false;
static int sel=0,page=0;
static String ssid,pass;

  LCD_State=SCR_WIFI;
  if(!dir && !pressed){
    typing=false;
    sel=0;
    pass="";
    LCD_scan_wifi();
    for(int a=0;a<LCD_net_count;a++) if(LCD_net_name[a]==Prefs[PRF_WIFI_SSID].value.str) sel=a;
  }

  int chars=strlen(pages[page]);
  int count=typing ? chars+K_COUNT : LCD_net_count+2;
  if(dir) sel=typing ? (sel+dir+count)%count : constrain(sel+dir,0,count-1);    // the keyboard goes round

  boolean connect=false;
  if(pressed && !typing){
    if(sel==LCD_net_count){ // look again
      LCD_Display_wifi();
      return;
    }
    if(sel>LCD_net_count){
      pass="";
      LCD_Display_settings(0,0,1);
      return;
    }
    ssid=LCD_net_name[sel];
    pass="";
    if(LCD_net_open[sel]) connect=true;
    else{
      typing=true;
      page=sel=0;
    }
  }else if(pressed){
    int key=sel-chars;
    if(key<0){
      if(pass.length()<63) pass+=pages[page][sel];
    }else if(key<K_DELETE){
      page=key;
      sel=0;
    }else if(key==K_DELETE){
      if(pass.length()) pass.remove(pass.length()-1);
    }else if(key==K_CANCEL){
      pass="";
      LCD_Display_settings(0,0,1);
      return;
    }else if(pass.length()<8) LCD_toast(TXT("Un mot de passe WiFi a au moins 8 caractères","A WiFi password has at least 8 characters"),C_WARN);
    else if(pass[0]==' ' || pass[pass.length()-1]==' ') LCD_toast(TXT("Pas d'espace au début ni à la fin","No space at the start or the end"),C_WARN);   // lost in the preferences file
    else connect=true;
  }

  if(connect){
    if(LCD_refuse_if_active()) return;    // started from the web page meanwhile
    String old_ssid=Prefs[PRF_WIFI_SSID].value.str, old_pass=Prefs[PRF_WIFI_PASS].value.str;
    uint8_t old_mode=Prefs[PRF_WIFI_MODE].value.uint8;
    Change_prefs_value(PrefsName[PRF_WIFI_SSID],ssid);
    Change_prefs_value(PrefsName[PRF_WIFI_PASS],pass);
    if(old_mode!=1 && old_mode!=2) Prefs[PRF_WIFI_MODE].value.uint8=1;    // was disabled, or only an access point
    if(LCD_connect_wifi()){
      if(!Save_prefs()) LCD_toast(TXT("Connecté, mais non enregistré : mémoire pleine ?","Connected, but not saved: storage full?"),C_ERROR,3000);
      pass="";
      LCD_Display_settings(0,0,1);
      return;
    }
    // Keep what worked before
    Change_prefs_value(PrefsName[PRF_WIFI_SSID],old_ssid);
    Change_prefs_value(PrefsName[PRF_WIFI_PASS],old_pass);
    Prefs[PRF_WIFI_MODE].value.uint8=old_mode;
    LCD_toast(typing ? TXT("Connexion impossible. Vérifiez le mot de passe.","Can't connect. Check the password.") : TXT("Connexion impossible","Can't connect"),C_ERROR,3000);
    Restart_WiFi();
  }

  LCD_header(S_WIFI,"WiFi");
  if(!typing){
    const int rows=9,row_h=47,y0=LCD_HEADER_H+8;
    count=LCD_net_count+2;
    int start=LCD_list_start(sel,count,rows);
    for(int a=start;a<count && a<start+rows;a++){
      int y=y0+(a-start)*row_h;
      if(a==sel) LCD_selection(8,y,SCREEN_W-20,row_h);
      if(a<LCD_net_count){
        LCD_text(LCD_fit(LCD_net_name[a],SCREEN_W-80,F_MEDIUM),20,y+row_h/2,F_MEDIUM,C_TEXT);
        int bars=constrain((LCD_net_rssi[a]+95)/10,1,4);
        for(int b=0;b<4;b++) lcd->fillRect(SCREEN_W-46+b*6,y+28-b*4,4,4+b*4,b<bars ? C_TEXT : C_OFF);
      }else LCD_text(a==LCD_net_count ? TXT("Chercher encore","Look again") : TXT("Retour","Return"),20,y+row_h/2,F_MEDIUM,C_MUTED);
    }
    LCD_scrollbar(start,count,rows,y0,rows*row_h);
  }else{
    chars=strlen(pages[page]);
    LCD_text(LCD_fit(ssid,SCREEN_W-24,F_MEDIUM),12,58,F_MEDIUM,C_TEXT);
    lcd->fillSmoothRoundRect(12,76,SCREEN_W-24,46,8,C_PANEL);
    String shown=pass;    // the end of a long password
    while(LCD_text_width(shown,F_MEDIUM)>SCREEN_W-54) shown.remove(0,1);
    int x=22;
    if(pass.length()) x+=LCD_text_width(shown,F_MEDIUM);
    LCD_text(pass.length() ? shown : String(TXT("Mot de passe","Password")),pass.length() ? 22 : 30,99,F_MEDIUM,pass.length() ? C_SET : C_MUTED);
    lcd->fillRect(x+2,84,2,30,C_HEAT);
    for(int a=0;a<chars;a++){
      int cx=12+(a%7)*42+22,cy=134+(a/7)*44+20;
      if(a==sel) LCD_selection(cx-20,cy-20,40,40);
      char key[2]={pages[page][a],0};
      if(key[0]==' ') LCD_text(TXT("esp.","spc"),cx,cy,F_SMALL,C_TEXT,lgfx::middle_center);
      else LCD_text(key,cx,cy,F_MEDIUM,C_TEXT,lgfx::middle_center);
    }
    LCD_button_row(tabs,4,sel-chars<4 ? sel-chars : -1,316,44);
    lcd->fillRect(12+page*76+8,356,52,3,C_HEAT);   // current page
    const char *keys[]={TXT("Effacer","Delete"),TXT("Annuler","Cancel")};
    LCD_button_row(keys,2,sel-chars-K_DELETE,368,46);
    LCD_button(TXT("Se connecter","Connect"),12,422,SCREEN_W-24,48,sel==chars+K_CONNECT);
  }
  LCD_send();
}


// Thermocouple, radiator fan and WiFi settings. First call without arguments: read current values. Everything else is on the web page
// resume: come back from the WiFi screen with the same values. Turning moves between lines, or changes the value of a line being edited; pressing edits/confirms
//
void LCD_Display_settings(int dir=0, boolean pressed=0, boolean resume=0){
LCD_Lock lock;
enum { L_TYPE, L_MODULE, L_FAN_ON, L_FAN_OFF, L_WIFI, L_SAVE, L_CANCEL };
const int fan_min=20,fan_max=100;   // useful range for the radiator, C
static int line=0;
static boolean edit=false;
static int module=TC_MAX31856, type=TC_TYPE_K, fan_on=50, fan_off=45;
const char *modules[]={"MAX6675","MAX31855","MAX31856"};
const char *labels[]={"Thermocouple","Module",TXT("Ventilateur marche","Fan starts at"),TXT("Ventilateur arrêt","Fan stops at"),"WiFi"};

  if(LCD_refuse_if_active()) return;   // never change the probe during a firing
  LCD_State=SCR_SETTINGS;

  if(!dir && !pressed && !resume){
    line=0;
    edit=false;
    module=Prefs[PRF_TC_MODULE].value.uint8;
    type=Prefs[PRF_TC_TYPE].value.uint8;
    if(module>=TC_MODULE_end) module=TC_MAX31856;   // unreadable in the preferences file
    if(!tc_config_ok(module,type)) type=TC_TYPE_K;
    fan_on=Prefs[PRF_SSR_FAN_TEMP].value.uint16;
    fan_off=Prefs[PRF_SSR_FAN_OFF].value.uint16;
  }else if(pressed){
    if(line==L_WIFI){
      LCD_Display_wifi();
      return;
    }
    if(line==L_FAN_OFF && !fan_on) edit=false;    // the fan never starts
    else if(line<L_SAVE){
      edit=!edit;
      if(!edit && fan_on) fan_off=ssr_fan_off_temp(fan_on,fan_off);
    }else{
      if(line==L_SAVE){
        Prefs[PRF_TC_MODULE].value.uint8=module;
        Prefs[PRF_TC_TYPE].value.uint8=type;
        Prefs[PRF_SSR_FAN_TEMP].value.uint16=fan_on;
        Prefs[PRF_SSR_FAN_OFF].value.uint16=fan_off;
        boolean ok=Save_prefs();
        if(ok) LCD_toast(TXT("Enregistré","Saved"),C_OK,1500);
        else LCD_toast(TXT("Utilisé maintenant, mais non enregistré : mémoire pleine ?","In use now, but not saved: storage full?"),C_ERROR,3000);
      }
      LCD_Main=MAIN_VIEW1;
      LCD_Display_home();
      return;
    }
  }else if(dir && !edit) line=constrain(line+dir,0,(int)L_CANCEL);
  else if(!dir) ;   // only draw
  else if(line==L_TYPE){
    if(tc_config_ok(module,type+dir)) type+=dir;
  }else if(line==L_MODULE){
    module=constrain(module+dir,0,TC_MODULE_end-1);
    if(!tc_config_ok(module,type)) type=TC_TYPE_K;    // the other modules read only type K
  }else if(line==L_FAN_ON){   // below the range: 0 = never
    if(!fan_on) fan_on=(dir>0) ? fan_min : 0;
    else fan_on=(fan_on+dir<fan_min) ? 0 : min(fan_on+dir,fan_max);
  }else fan_off=constrain(fan_off+dir,fan_min-5,fan_on-1);

  String values[]={String("Type ")+TC_Type_Letters[type],modules[module],
                   fan_on ? String(fan_on)+" °C" : String(TXT("Jamais","Never")),
                   fan_on ? String(ssr_fan_off_temp(fan_on,fan_off))+" °C" : String("—"),
                   strlen(Prefs[PRF_WIFI_SSID].value.str) ? LCD_fit(Prefs[PRF_WIFI_SSID].value.str,210,F_MEDIUM) : String(TXT("Choisir","Choose"))};
  LCD_header(S_SETTINGS,Menu_Names[M_PREFERENCES]);
  for(int a=0;a<L_SAVE;a++){
    int y=46+a*51;
    boolean sel=(a==line);
    if(sel && !edit) LCD_selection(12,y,SCREEN_W-24,46);
    else lcd->fillSmoothRoundRect(12,y,SCREEN_W-24,46,8,C_PANEL);
    LCD_text(labels[a],22,y+23,F_SMALL,C_TEXT);
    int w=LCD_text_width(values[a],F_MEDIUM)+16;
    if(sel && edit) LCD_selection(SCREEN_W-16-w,y+4,w,38,6);
    LCD_text(values[a],SCREEN_W-24,y+23,F_MEDIUM,sel ? C_TEXT : C_SET,lgfx::middle_right);
  }

  String hint;
  uint32_t color=C_MUTED;
  if(edit) hint=TXT("Tournez pour changer, appuyez pour valider","Turn to change, press to confirm");
  else if(line==L_FAN_ON || line==L_FAN_OFF) hint=TXT("Températures du radiateur du SSR","Temperatures of the SSR radiator");
  else if(line==L_WIFI) hint=TXT("Appuyez pour choisir le réseau et taper le mot de passe","Press to choose the network and type its password");
  else if(module!=TC_MAX31856){
    hint=TXT("Ce module ne lit que le type K","This module reads only type K");
    color=C_WARN;
  }else hint=String(TXT("Cuisson limitée à ","Firing limited to "))+min(Prefs[PRF_MAX_TEMP].value.uint16,tc_max_temp(module,type))+" °C";
  LCD_text_wrap(hint,16,304,SCREEN_W-32,2,F_SMALL,color,24);
  LCD_button(TXT("Enregistrer","Save"),12,362,SCREEN_W-24,50,line==L_SAVE);
  LCD_button(TXT("Annuler","Cancel"),12,420,SCREEN_W-24,50,line==L_CANCEL);
  LCD_send();
}


// Restart the ESP device
//
void Restart_ESP(){
  load_msg(TXT("Redémarrage…","Restarting…"));
  delay(1000);
  ESP.restart();
}


/*
** Setup LCD screen
**
*/
void Setup_LCD(void) {
const uint8_t *fonts[F_COUNT]={LCD_font_small,LCD_font_medium,LCD_font_large,LCD_font_huge};
const uint32_t sizes[F_COUNT]={sizeof(LCD_font_small),sizeof(LCD_font_medium),sizeof(LCD_font_large),sizeof(LCD_font_huge)};

  LCD_mutex=xSemaphoreCreateRecursiveMutex();
  LCD_device.init();
  LCD_device.setRotation(LCD_ROTATION);
  LCD_device.setColorDepth(16);

  LCD_frame.setColorDepth(16);
  LCD_frame.setPsram(true);
  if(psramFound() && LCD_frame.createSprite(SCREEN_W,SCREEN_H)){
    lcd=&LCD_frame;
    LCD_front=(uint8_t *)ps_malloc(SCREEN_W*SCREEN_H*2);
  }else DBG dbgLog(LOG_ERR,"[LCD] No PSRAM for the frame buffer - drawing directly on the display\n");
  lcd->setBaseColor(C_BG);

  for(int a=0;a<F_COUNT;a++){
    LCD_font_data[a].set(fonts[a],sizes[a]);
    LCD_fonts[a].loadFont(&LCD_font_data[a]);
  }
  load_msg(TXT("Démarrage…","Starting…"));
}
