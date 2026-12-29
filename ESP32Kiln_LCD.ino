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

// Colours (RGB888)
#define C_BG      0x101018u
#define C_PANEL   0x1B222Cu
#define C_LINE    0x36404Du
#define C_OFF     0x5C6878u   // disabled button
#define C_TEXT    0xF2F4F7u
#define C_MUTED   0xA3AFBEu
#define C_HEAT    0xFF9A3Cu   // measured temperature, selection
#define C_SET     0x5CC8F5u   // set temperature, program curve
#define C_OK      0x5BD07Au
#define C_WARN    0xFFC940u
#define C_ERROR   0xFF6B62u

// Fonts
enum { F_SMALL, F_MEDIUM, F_LARGE, F_HUGE, F_COUNT };
lgfx::VLWfont LCD_fonts[F_COUNT];
lgfx::PointerWrapper LCD_font_data[F_COUNT];

const char *LCD_State_Names[] = {"-",TXT("Prêt","Ready"),TXT("En cours","Running"),TXT("En pause","Paused"),TXT("Interrompu","Aborted"),
                                 TXT("Terminé","Ended"),TXT("Attente temp.","Waiting"),TXT("Auto-réglage","Auto-tune")};

// Screen numbers, shown next to the WiFi signal and used by the user's manual: do not renumber, add new ones at the end
enum { S_BOOT=1, S_START, S_MAIN, S_GRAPH, S_COMMANDS, S_CONFIRM_START, S_CONFIRM_ABORT, S_MENU, S_PROGRAMS, S_PROGRAM, S_STEPS,
       S_DELETE, S_QUICK, S_INFO, S_PREFS, S_WIFI, S_ABOUT, S_PID, S_RESTART, S_SETTINGS, S_REFUSED };

#define LCD_HEADER_H 38
#define LCD_HISTORY 300             // measured temperature samples kept for the graph
#define LCD_NO_SAMPLE 0xFFFF
#define LCD_START_GUARD 800         // ms after loading a program when a press can't start it yet
unsigned long LCD_loaded_at=0;      // when a program was loaded from the LCD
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


// Clear the screen and draw the top bar: title, screen number, WiFi, clock
//
void LCD_header(uint8_t num, const String &title){
time_t t=time(NULL);
uint32_t wifi=C_LINE;
int x=SCREEN_W-84,y=26;

  lcd->fillScreen(C_BG);
  lcd->fillRect(0,0,SCREEN_W,LCD_HEADER_H,C_PANEL);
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
uint32_t bg=selected ? C_HEAT : C_PANEL;
uint32_t fg=selected ? C_BG : (enabled ? C_TEXT : C_OFF);
  lcd->fillSmoothRoundRect(x,y,w,h,8,bg);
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
void LCD_confirm(uint8_t num, const String &title, const String &question, const String &detail, boolean yes){
const char *names[]={TXT("Non","No"),TXT("Oui","Yes")};
  LCD_header(num,title);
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


// Refuse actions that would replace or disturb a running program. Returns true if refused
//
boolean LCD_refuse_if_active(const String &title){
  if(!Program_active()) return false;
  LCD_State=SCR_OTHER;
  LCD_message(S_REFUSED,title,TXT("Le four est en marche. Arrêtez d'abord le programme en cours.","The kiln is running. Stop the current program first."),C_WARN);
  return true;
}


// Start screens: name of the firmware and what is going on
//
void load_msg(const char *msg){
LCD_Lock lock;
  lcd->fillScreen(C_BG);
  LCD_text(String(S_BOOT),SCREEN_W-12,LCD_HEADER_H/2,F_SMALL,C_MUTED,lgfx::middle_right);
  LCD_text(PVer,SCREEN_W/2,190,F_LARGE,C_HEAT,lgfx::middle_center);
  LCD_text(LCD_fit(msg,SCREEN_W-16,F_MEDIUM),SCREEN_W/2,260,F_MEDIUM,C_TEXT,lgfx::middle_center);
  LCD_send();
}


// Record the measured temperature for the graph - called every second
//
void LCD_history_tick(){
static time_t started=0;

  if(started!=Program_run_start){   // new program
    started=Program_run_start;
    LCD_history_size=0;
    LCD_history_step=10;
  }
  if(!LCD_program_active()) return;
  long elapsed=time(NULL)-Program_run_start;
  if(!Program_run_start || elapsed<0 || elapsed>30*86400L) return;   // starting right now, or the clock was set after the start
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

// Ask before starting or aborting a program. Called with a command (WS_CMD_START or WS_CMD_ABORT) to open, then with the encoder turn/press
//
void LCD_Display_command(int dir=0, boolean pressed=0, uint8_t new_cmd=WS_CMD_NONE){
LCD_Lock lock;
static boolean yes=false;
static uint8_t cmd=WS_CMD_NONE;

  LCD_State=SCR_COMMAND;
  if(new_cmd!=WS_CMD_NONE){
    cmd=new_cmd;
    yes=false;
  }
  if(pressed){
    if(yes){
      ws_pending_cmd=(WS_COMMAND)cmd;     // the program task checks that the command is still possible
      vTaskDelay(50 / portTICK_PERIOD_MS);
      LCD_Main=MAIN_VIEW1;
      LCD_display_main_view();
    }else LCD_display_mainv3(0,1);  // back to the buttons, with the same one selected
    return;
  }
  if(dir) yes=(dir>0);
  String name=LCD_program_title(Program_run_name);
  if(cmd==WS_CMD_START){
    int max_t=0;
    long total=0;
    for(int a=0;a<Program_run_size;a++){
      if(Program_run[a].temp>max_t) max_t=Program_run[a].temp;
      total+=(Program_run[a].togo+Program_run[a].dwell)*60L;
    }
    LCD_confirm(S_CONFIRM_START,TXT("Démarrer","Start"),String(TXT("Démarrer la cuisson ","Start program "))+name+" ?",
                String(TXT("Température maximale : ","Maximum temperature: "))+max_t+" °C. "+TXT("Durée : ","Duration: ")+LCD_duration(total)+".",yes);
  }else LCD_confirm(S_CONFIRM_ABORT,TXT("Abandonner","Abort"),String(TXT("Abandonner la cuisson ","Abort program "))+name+" ?",
                TXT("La chauffe sera coupée. La cuisson ne pourra pas être reprise.","Heating will be cut. The firing can't be resumed."),yes);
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

  enabled[0]=(Program_run_state==PR_READY || Program_run_state==PR_ENDED || Program_run_state==PR_ABORTED);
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
      LCD_Display_command(0,0,what==0 ? WS_CMD_START : WS_CMD_ABORT);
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
  ws_pending_cmd=WS_CMD_START;
  vTaskDelay(50 / portTICK_PERIOD_MS);
  LCD_display_main_view();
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
  LCD_text(TXT("Consigne","Set point"),16,212,F_SMALL,C_MUTED);
  LCD_text(driving ? LCD_temp(set_temp)+" °C" : String("—"),108,211,F_MEDIUM,C_SET);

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
#ifdef MAXCS2
  LCD_text(String(TXT("Carter ","Housing "))+LCD_temp(case_temp)+" °C",SCREEN_W-16,266,F_SMALL,C_MUTED,lgfx::middle_right);
#else
  if(TempA_status==TC_OK) LCD_text(String(TXT("Module ","Board "))+LCD_temp(int_temp)+" °C",SCREEN_W-16,266,F_SMALL,C_MUTED,lgfx::middle_right);
#endif

  // Heating power, times
  const int x2=164,y1=284,y2=350,cw=144;
  if(Program_run_size || driving){
    float heat=driving ? pid_out/Prefs[PRF_PID_WINDOW].value.uint16*100*PID_WINDOW_DIVIDER : 0;
    heat=constrain(heat,0.0f,100.0f);
    LCD_card(TXT("Chauffe","Heating"),String((int)lround(heat))+" %",12,y1,cw,heat>0 ? C_HEAT : C_TEXT);
    lcd->fillRect(90,y1+40,54,6,C_LINE);
    lcd->fillRect(90,y1+40,(int)(54*heat/100),6,C_HEAT);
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
      lcd->fillSmoothRoundRect(12,438,bw,14,7,C_PANEL);
      if(progress>0.06f) lcd->fillSmoothRoundRect(12,438,(int)(bw*progress),14,7,C_OK);
      LCD_text(String((int)(progress*100))+" %",SCREEN_W-12,445,F_MEDIUM,C_TEXT,lgfx::middle_right);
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
    LCD_button(TXT("Appuyez pour démarrer","Press to start"),12,418,SCREEN_W-24,54,true);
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


// Choose a program and press OK - first screen after boot. Turning changes the program, OK is always selected
//
void LCD_Display_start(int dir=0, boolean pressed=0, boolean refresh=0){
LCD_Lock lock;
static PROGRAM prg[MAX_PRG_LENGTH];   // own copy: the web page can load another program meanwhile
static String name,desc;
static uint8_t size=0,err=0;
static int pos=0,count=0;

  LCD_State=SCR_START;
  if(pressed){
    if(err || LCD_refuse_if_active(TXT("Programme","Program"))) return;
    if((err=Load_program((char *)name.c_str()))==0){
      Load_program_to_run();
      LCD_loaded_at=millis();
      LCD_Main=MAIN_VIEW1;
      LCD_display_main_view();
      return;
    }
  }else if(!refresh){
    if(dir) rotate_selected_program(dir);
    int sel=Find_selected_program();
    if(sel<0){
      LCD_display_main_view();
      return;
    }
    pos=sel;
    count=Programs_DIR_size;
    name=Programs_DIR[sel].filename;
    err=Load_program();
    size=err ? 0 : Program_size;
    memcpy(prg,Program,sizeof(PROGRAM)*size);
    desc=Program_desc;
  }

  LCD_header(S_START,TXT("Programme","Program"));
  // Name, with arrows if there is something on that side
  if(pos>0) lcd->fillTriangle(10,76,22,64,22,88,C_HEAT);
  if(pos<count-1) lcd->fillTriangle(SCREEN_W-10,76,SCREEN_W-22,64,SCREEN_W-22,88,C_HEAT);
  String title=LCD_program_title(name.c_str());
  uint8_t font=LCD_text_width(title,F_LARGE)<=SCREEN_W-60 ? F_LARGE : F_MEDIUM;
  LCD_text(LCD_fit(title,SCREEN_W-60,font),SCREEN_W/2,76,font,C_TEXT,lgfx::middle_center);
  LCD_text(String(TXT("Programme ","Program "))+(pos+1)+" / "+count,12,112,F_SMALL,C_MUTED);
  LCD_text(String(TXT("Four ","Kiln "))+LCD_kiln_temp()+" °C",SCREEN_W-12,112,F_SMALL,C_HEAT,lgfx::middle_right);

  if(err) LCD_text_wrap(err==4 ? String(TXT("Programme trop chaud pour la sonde ou pour la température maximale","Program is too hot for the thermocouple or the maximum temperature"))
                               : String(TXT("Programme illisible, erreur ","Program load failed, error "))+err,20,170,SCREEN_W-40,5,F_MEDIUM,C_ERROR,32);
  else{
    int max_t=0;
    long total=0;
    for(int a=0;a<size;a++){
      if(prg[a].temp>max_t) max_t=prg[a].temp;
      total+=(prg[a].togo+prg[a].dwell)*60L;
    }
    LCD_text_wrap(desc,12,126,SCREEN_W-24,2,F_SMALL,C_MUTED,23);
    LCD_graph(prg,size,20,50,184,254,112,false);
    LCD_text(TXT("Maximum","Maximum"),12,336,F_SMALL,C_MUTED);
    LCD_text(String(max_t)+" °C",12,360,F_MEDIUM,C_TEXT);
    LCD_text(TXT("Durée","Duration"),130,336,F_SMALL,C_MUTED);
    LCD_text(LCD_duration(total),130,360,F_MEDIUM,C_TEXT);
    LCD_text(TXT("Étapes","Steps"),244,336,F_SMALL,C_MUTED);
    LCD_text(String(size),244,360,F_MEDIUM,C_TEXT);
  }
  LCD_button("OK",12,382,SCREEN_W-24,56,!err,!err);
  LCD_text(TXT("Tournez : autre programme","Turn: other program"),12,451,F_SMALL,C_MUTED);
  LCD_text(TXT("Appui long : menu","Long press: menu"),12,469,F_SMALL,C_MUTED);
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
    if(Program_run_state==PR_NONE) LCD_Display_start(0,0,1);
    else LCD_display_main_view();   // loaded or started from the web page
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
    if(sel) lcd->fillSmoothRoundRect(8,y,SCREEN_W-20,row_h,6,C_HEAT);
    LCD_text(Menu_Names[a],20,y+row_h/2,F_MEDIUM,sel ? C_BG : C_TEXT);
  }
  LCD_scrollbar(start,M_END,rows,y0,rows*row_h);
  LCD_send();
}


// Display programs list
//
void LCD_display_programs(){
LCD_Lock lock;
const int rows=9,row_h=47,y0=LCD_HEADER_H+8;
int sel=Find_selected_program();

  LCD_State=SCR_PROGRAM_LIST;
  if(sel<0){
    LCD_State=SCR_OTHER;    // nothing to select here, a press goes back to the menu
    LCD_message(S_PROGRAMS,Menu_Names[M_LIST_PROGRAMS],TXT("Aucun programme enregistré. Ajoutez-en depuis la page web.","No program stored. Add some from the web page."),C_TEXT);
    return;
  }
  int start=LCD_list_start(sel,Programs_DIR_size,rows);
  LCD_header(S_PROGRAMS,Menu_Names[M_LIST_PROGRAMS]);
  for(int a=start; a<Programs_DIR_size && a<start+rows; a++){
    int y=y0+(a-start)*row_h;
    if(a==sel) lcd->fillSmoothRoundRect(8,y,SCREEN_W-20,row_h,6,C_HEAT);
    LCD_text(LCD_fit(LCD_program_title(Programs_DIR[a].filename),SCREEN_W-44,F_MEDIUM),20,y+row_h/2,F_MEDIUM,a==sel ? C_BG : C_TEXT);
  }
  LCD_scrollbar(start,Programs_DIR_size,rows,y0,rows*row_h);
  LCD_send();
}


// Display question if delete program
//
void LCD_Display_program_delete(int dir=0, boolean pressed=0){
LCD_Lock lock;
static boolean yes=false;
int sel=Find_selected_program();

  LCD_State=SCR_PROGRAM_DELETE;
  if(!dir && !pressed) yes=false; // reset to default
  if(sel<0){
    LCD_display_programs();
    return;
  }
  if(pressed){
    if(!yes){
      LCD_Display_program_summary();
      return;
    }
    boolean ok=Erase_program_file();
    LCD_message(S_DELETE,Menu_Names[M_LIST_PROGRAMS],ok ? TXT("Programme effacé","Program deleted") : TXT("Impossible d'effacer ce programme","Could not delete this program"),ok ? C_OK : C_ERROR);
    Cleanup_program();
    Load_programs_dir();
    delay(1500);
    LCD_display_programs(); // get back to program listing
    return;
  }
  if(dir) yes=(dir>0);
  LCD_confirm(S_DELETE,TXT("Effacer","Delete"),String(TXT("Effacer le programme ","Delete program "))+LCD_program_title(Programs_DIR[sel].filename)+" ?",
              TXT("Le fichier sera supprimé de la mémoire du four.","The file will be removed from the kiln's memory."),yes);
}


// Display full program, step by step
//
void LCD_Display_program_full(int dir=0){
LCD_Lock lock;
static int pos=0;
const int rows=11,row_h=36,y0=LCD_HEADER_H+36;
const int col[]={30,88,172,254};   // right edge of numbers, left to right: step, temperature, ramp, hold

  LCD_State=SCR_PROGRAM_FULL;
  if(!dir) pos=0;
  else if(dir>0 && pos+rows<Program_size) pos++;
  else if(dir<0 && pos>0) pos--;

  LCD_header(S_STEPS,LCD_program_title(Program_name.c_str()));
  LCD_text(TXT("N°","No"),col[0],LCD_HEADER_H+17,F_SMALL,C_MUTED,lgfx::middle_right);
  LCD_text("°C",col[1],LCD_HEADER_H+17,F_SMALL,C_MUTED,lgfx::middle_right);
  LCD_text(TXT("Durée","Ramp"),col[2],LCD_HEADER_H+17,F_SMALL,C_MUTED,lgfx::middle_right);
  LCD_text(TXT("Maintien","Hold"),col[3],LCD_HEADER_H+17,F_SMALL,C_MUTED,lgfx::middle_right);
  LCD_text("°C/h",SCREEN_W-12,LCD_HEADER_H+17,F_SMALL,C_MUTED,lgfx::middle_right);
  for(int a=pos;a<Program_size && a<pos+rows;a++){
    int y=y0+(a-pos)*row_h;
    if((a-pos)%2==0) lcd->fillRect(0,y,SCREEN_W-8,row_h,C_PANEL);
    y+=row_h/2;
    LCD_text(String(a+1),col[0],y,F_MEDIUM,C_MUTED,lgfx::middle_right);
    LCD_text(String(Program[a].temp),col[1],y,F_MEDIUM,C_TEXT,lgfx::middle_right);
    LCD_text(LCD_duration(Program[a].togo*60L),col[2],y,F_MEDIUM,C_TEXT,lgfx::middle_right);
    LCD_text(LCD_duration(Program[a].dwell*60L),col[3],y,F_MEDIUM,C_TEXT,lgfx::middle_right);
    if(a>0 && Program[a].togo) LCD_text(String(((int)Program[a].temp-(int)Program[a-1].temp)*60/(int)Program[a].togo),SCREEN_W-12,y,F_MEDIUM,C_SET,lgfx::middle_right);
  }
  LCD_scrollbar(pos,Program_size,rows,y0,rows*row_h);
  LCD_send();
}


// Display single program info and options
// Dir - if dial rotated, load_prg - 0 = yes (if first time showing program (from program list)), 1 = no (rotating encoder), 2 = encoder pressed
//
void LCD_Display_program_summary(int dir,byte load_prg){
LCD_Lock lock;
static int prog_menu=0;
int sel=Find_selected_program();
uint8_t err;

  LCD_State=SCR_PROGRAM_SHOW;
  if(sel<0){
    LCD_display_programs();
    return;
  }
  // If the button was pressed - redirect to other screen
  if(load_prg==2){
    if(prog_menu==P_EXIT){ // exit - unload program, go to list
      Cleanup_program();
      LCD_display_programs();
    }else if(prog_menu==P_SHOW) LCD_Display_program_full();
    else if(prog_menu==P_LOAD){
      if(LCD_refuse_if_active(TXT("Charger","Load"))) return;
      Load_program_to_run();
      LCD_loaded_at=millis();
      LCD_Main=MAIN_VIEW1;
      LCD_display_main_view();
    }else if(prog_menu==P_DELETE) LCD_Display_program_delete();
    return;
  }

  if(!load_prg){
    prog_menu=0;
    if((err=Load_program())){     // failed with error - see description in ESP32Kiln.h
      LCD_State=SCR_OTHER;
      LCD_message(S_PROGRAM,LCD_program_title(Programs_DIR[sel].filename),String(TXT("Programme illisible, erreur ","Program load failed, error "))+err,C_ERROR);
      return;
    }
  }
  prog_menu=constrain(prog_menu+dir,0,Prog_Menu_Size-1);

  int max_t=0;
  long total=0;
  for(int a=0;a<Program_size;a++){
    if(Program[a].temp>max_t) max_t=Program[a].temp;
    total+=(Program[a].togo+Program[a].dwell)*60L;
  }

  LCD_header(S_PROGRAM,LCD_program_title(Programs_DIR[sel].filename));
  LCD_text_wrap(Program_desc,12,46,SCREEN_W-24,3,F_SMALL,C_MUTED,23);
  LCD_graph(Program,Program_size,20,50,126,254,144,false);
  LCD_text(TXT("Maximum","Maximum"),12,312,F_SMALL,C_MUTED);
  LCD_text(String(max_t)+" °C",12,336,F_MEDIUM,C_TEXT);
  LCD_text(TXT("Durée","Duration"),130,312,F_SMALL,C_MUTED);
  LCD_text(LCD_duration(total),130,336,F_MEDIUM,C_TEXT);
  LCD_text(TXT("Étapes","Steps"),244,312,F_SMALL,C_MUTED);
  LCD_text(String(Program_size),244,336,F_MEDIUM,C_TEXT);
  for(int a=0;a<Prog_Menu_Size;a++) LCD_button(Prog_Menu_Names[a],12+(a%2)*152,364+(a/2)*56,144,48,a==prog_menu);
  LCD_send();
}


// Number with one digit being edited (digit: 0 = units, 1 = tens..., -1 = none), and its unit
//
void LCD_edit_number(int value, int digits, int digit, const char *unit, int x, int y){
char msg[8];
  snprintf(msg,sizeof(msg),"%0*d",digits,value);
  for(int a=0;a<digits;a++){
    boolean sel=(digits-1-a==digit);
    if(sel) lcd->fillSmoothRoundRect(x-2,y-22,24,44,5,C_HEAT);
    LCD_text(String(msg[a]),x+10,y,F_LARGE,sel ? C_BG : C_TEXT,lgfx::middle_center);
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
      if(LCD_refuse_if_active(Menu_Names[M_QUICK_PROGRAM])) return;
      Initialize_program_to_run();  // clear current program
      Program_run_desc=strdup("Manually created quick program.");
      Program_run_name=strdup("QuickProgram");
      Update_program_step(0, qp[0], qp[1], qp[2]);
      Program_error=0;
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


// Display information screen
//
void LCD_Display_info(){
LCD_Lock lock;
int y=58;
const int row=59;
wifi_mode_t mode=WiFi.getMode();

  LCD_State=SCR_OTHER;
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
  LCD_send();
}


// Display currently loaded preferences on LCD screen
//
void LCD_Display_prefs(int dir=0){
LCD_Lock lock;
static int pos=1;
const int rows=9,row_h=48,y0=LCD_HEADER_H+4;

  LCD_State=SCR_PREFERENCES;
  if(!dir) pos=1;
  pos=constrain(pos+dir,1,max(1,(int)PRF_end-rows));

  LCD_header(S_PREFS,Menu_Names[M_PREFERENCES]);
  for(int a=pos;a<PRF_end && a<pos+rows;a++){
    int y=y0+(a-pos)*row_h;
    String value;
    switch(Prefs[a].type){
      case STRING: value=Prefs[a].value.str ? Prefs[a].value.str : ""; break;
      case UINT8: value=String(Prefs[a].value.uint8); break;
      case UINT16: value=String(Prefs[a].value.uint16); break;
      case INT16: value=String(Prefs[a].value.int16); break;
      case INT32: value=String(Prefs[a].value.int32); break;
      case VFLOAT: value=String(Prefs[a].value.vfloat,2); break;
      default: value="—"; break;
    }
    if(strstr(PrefsName[a],"Pass") && value.length() && Prefs[a].type==STRING) value="••••••";
    if((a-pos)%2==0) lcd->fillRect(0,y,SCREEN_W-8,row_h,C_PANEL);
    LCD_text(LCD_fit(PrefsName[a],SCREEN_W-28,F_SMALL),12,y+14,F_SMALL,C_MUTED);
    LCD_text(LCD_fit(value,SCREEN_W-28,F_SMALL),12,y+35,F_SMALL,C_TEXT);
  }
  LCD_scrollbar(pos-1,PRF_end-1,rows,y0,rows*row_h);
  LCD_send();
}


// Display about screen
//
void LCD_Display_about(){
LCD_Lock lock;
  LCD_State=SCR_ABOUT;   // Update what are we showing on screen
  LCD_header(S_ABOUT,Menu_Names[M_ABOUT]);
  LCD_text(PVer,SCREEN_W/2,170,F_LARGE,C_HEAT,lgfx::middle_center);
  LCD_text(PDate,SCREEN_W/2,215,F_MEDIUM,C_TEXT,lgfx::middle_center);
  LCD_text("alejandro.md",SCREEN_W/2,300,F_SMALL,C_MUTED,lgfx::middle_center);
  LCD_text("github.com/amd989/ESP32Kiln",SCREEN_W/2,326,F_SMALL,C_MUTED,lgfx::middle_center);
  LCD_send();
}


// Display PID tuning screen
//
void LCD_Display_pid(int dir=0, boolean pressed=0){
LCD_Lock lock;
static boolean yes=false;
boolean is_calibrating=(Program_run_state==PR_CALIBRATE);

  LCD_State=SCR_PID;
  if(!dir && !pressed) yes=false; // reset to default on first entry
  if(pressed){
    if(yes){
      if(is_calibrating) CalibrateAbort();
      else if(LCD_refuse_if_active(Menu_Names[M_PID])) return;
      else CalibrateInit();
    }
    LCD_Main=MAIN_VIEW1;
    LCD_display_main_view();
    return;
  }
  if(dir) yes=(dir>0);
  LCD_confirm(S_PID,Menu_Names[M_PID],is_calibrating ? TXT("Arrêter l'auto-réglage ?","Stop auto-tune?") : TXT("Lancer l'auto-réglage ?","Start auto-tune?"),
              is_calibrating ? "" : TXT("Le four va chauffer pour mesurer sa réaction. Restez à côté.","The kiln will heat up to measure how it reacts. Stay next to it."),yes);
}


// Ask before restarting - it would stop a running program
//
void LCD_Display_restart(int dir=0, boolean pressed=0){
LCD_Lock lock;
static boolean yes=false;

  LCD_State=SCR_RESTART;
  if(!dir && !pressed) yes=false;
  if(pressed){
    if(yes) Restart_ESP();
    LCD_display_menu();
    return;
  }
  if(dir) yes=(dir>0);
  LCD_confirm(S_RESTART,Menu_Names[M_RESTART],TXT("Redémarrer le contrôleur ?","Restart the controller?"),
              LCD_program_active() ? TXT("Attention : la cuisson en cours sera perdue.","Warning: the current firing will be lost.") : "",yes);
}


// Bar at the bottom while the button is held, until the settings open
//
void LCD_hold_progress(int percent){
LCD_Lock lock;
  lcd->fillRect(0,SCREEN_H-50,SCREEN_W,50,C_PANEL);
  LCD_text(TXT("Maintenez : paramètres","Keep holding: settings"),SCREEN_W/2,SCREEN_H-31,F_SMALL,C_TEXT,lgfx::middle_center);
  lcd->fillRect(12,SCREEN_H-14,SCREEN_W-24,6,C_LINE);
  lcd->fillRect(12,SCREEN_H-14,(SCREEN_W-24)*min(percent,100)/100,6,C_HEAT);
  LCD_send();
}


// Thermocouple settings. First call without arguments: read current values
// Turning moves between lines, or changes the value of a line being edited; pressing edits/confirms
//
void LCD_Display_settings(int dir=0, boolean pressed=0){
LCD_Lock lock;
static int line=0;          // 0 = type, 1 = module, 2 = save, 3 = cancel
static boolean edit=false;
static int module=TC_MAX31856, type=TC_TYPE_K;
const char *modules[]={"MAX6675","MAX31855","MAX31856"};
const char *labels[]={TXT("Type de thermocouple","Thermocouple type"),TXT("Module de lecture","Reading module")};
const char *names[]={TXT("Enregistrer","Save"),TXT("Annuler","Cancel")};
const char *title=TXT("Paramètres sonde","Probe settings");

  if(LCD_refuse_if_active(title)) return;   // never change the probe during a firing
  LCD_State=SCR_SETTINGS;

  if(!dir && !pressed){
    line=0;
    edit=false;
    module=Prefs[PRF_TC_MODULE].value.uint8;
    type=Prefs[PRF_TC_TYPE].value.uint8;
    if(module>=TC_MODULE_end) module=TC_MAX31856;   // unreadable in the preferences file
    if(!tc_config_ok(module,type)) type=TC_TYPE_K;
  }else if(pressed){
    if(line<2) edit=!edit;
    else{
      LCD_State=SCR_OTHER;
      if(line==2){
        Prefs[PRF_TC_MODULE].value.uint8=module;
        Prefs[PRF_TC_TYPE].value.uint8=type;
        boolean ok=Save_prefs();
        LCD_message(S_SETTINGS,title,ok ? String(TXT("Enregistré : type ","Saved: type "))+TC_Type_Letters[type]+", "+modules[module]
                             : String(TXT("Utilisé maintenant, mais impossible de l'enregistrer : mémoire pleine ?","In use now, but could not be saved: storage full?")),ok ? C_OK : C_ERROR);
        delay(1500);
      }
      LCD_Main=MAIN_VIEW1;
      LCD_display_main_view();
      return;
    }
  }else if(!edit) line=constrain(line+dir,0,3);
  else if(line==1){
    module=constrain(module+dir,0,TC_MODULE_end-1);
    if(!tc_config_ok(module,type)) type=TC_TYPE_K;    // the other modules read only type K
  }else if(tc_config_ok(module,type+dir)) type+=dir;

  LCD_header(S_SETTINGS,title);
  for(int a=0;a<2;a++){
    int y=52+a*92;
    boolean sel=(a==line);
    lcd->fillSmoothRoundRect(12,y,SCREEN_W-24,84,8,(sel && !edit) ? C_HEAT : C_PANEL);
    LCD_text(labels[a],26,y+20,F_SMALL,(sel && !edit) ? C_BG : C_MUTED);
    if(sel && edit) lcd->fillSmoothRoundRect(20,y+36,SCREEN_W-40,42,6,C_HEAT);
    LCD_text(a ? String(modules[module]) : String(TXT("Type ","Type "))+TC_Type_Letters[type],SCREEN_W/2,y+57,F_MEDIUM,sel ? C_BG : C_SET,lgfx::middle_center);
  }
  LCD_text(String(TXT("Température maximale : ","Maximum temperature: "))+min(Prefs[PRF_MAX_TEMP].value.uint16,tc_max_temp(module,type))+" °C",16,254,F_SMALL,C_TEXT);
  if(edit) LCD_text_wrap(TXT("Tournez pour changer, appuyez pour valider","Turn to change, press to confirm"),16,274,SCREEN_W-32,2,F_SMALL,C_MUTED,24);
  else if(module!=TC_MAX31856) LCD_text_wrap(TXT("Ce module ne lit que le type K","This module reads only type K"),16,274,SCREEN_W-32,2,F_SMALL,C_WARN,24);
  else LCD_text_wrap(TXT("Choisissez le type marqué sur votre sonde","Choose the type marked on your probe"),16,274,SCREEN_W-32,2,F_SMALL,C_MUTED,24);
  LCD_button(names[0],12,346,SCREEN_W-24,56,line==2);
  LCD_button(names[1],12,410,SCREEN_W-24,56,line==3);
  LCD_send();
}


// Restart the ESP device
//
void Restart_ESP(){
  load_msg(TXT("Redémarrage…","Restarting…"));
  delay(1000);
  ESP.restart();
}


// Reconect to WiFi - if initial connection failed user may do it manually
//
void LCD_Reconect_WiFi(){
LCD_Lock lock;
String title=Menu_Names[M_CONNECT_WIFI];

  LCD_State=SCR_OTHER;
  if(!Prefs[PRF_WIFI_MODE].value.uint8){
    LCD_message(S_WIFI,title,TXT("Le WiFi est désactivé dans les réglages","WiFi is disabled in the preferences"),C_WARN);
    return;
  }
  LCD_message(S_WIFI,title,TXT("Connexion en cours…","Connecting…"),C_TEXT);
  if(Setup_WiFi()){    // !!! Wifi connection FAILED
    DBG dbgLog(LOG_INFO,"[LCD] WiFi connection failed\n");
    LCD_message(S_WIFI,title,TXT("Échec de connexion WiFi","WiFi connection failed"),C_ERROR);
  }else{
    IPAddress lips;
    Return_Current_IP(lips);
    LCD_message(S_WIFI,title,String(TXT("Connecté : http://","Connected: http://"))+lips.toString(),C_OK);
  }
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
