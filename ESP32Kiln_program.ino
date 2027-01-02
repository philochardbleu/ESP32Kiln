/*
** Pidkiln program routines - main program functions and all PID magic
**
*/
#include <PID_v1.h>
#include <SPI.h>
#include <Preferences.h>

// Other variables
//
hw_timer_t *timer = NULL;
volatile SemaphoreHandle_t timerSemaphore;
portMUX_TYPE timerMux = portMUX_INITIALIZER_UNLOCKED;

// Program task should be back every second - if it hangs, timer interrupt turns the heater off
#define PROGRAM_LOOP_TIMEOUT 20        // seconds
volatile uint8_t Program_loop_missed=0;


/*
** Core/main program functions
**
*/

// Setup timer function
//
void IRAM_ATTR onTimer(){
  // Increment the counter and set the time of ISR
  //portENTER_CRITICAL_ISR(&timerMux);
  //portEXIT_CRITICAL_ISR(&timerMux);
  // Give a semaphore that we can check in the loop
  xSemaphoreGiveFromISR(timerSemaphore, NULL);
  // It is safe to use digitalRead/Write here if you want to toggle an output
  if(Program_loop_missed<PROGRAM_LOOP_TIMEOUT) Program_loop_missed++;
  else{
    digitalWrite(SSR1_RELAY_PIN, LOW);
#ifdef SSR2_RELAY_PIN
    digitalWrite(SSR2_RELAY_PIN, LOW);
#endif
    SSR_On=false;
  }
}


// Load program from disk to memory - validate it
//
byte add_program_line(String& linia){
uint16_t prg[3];
uint8_t a=0,pos=2;
int multi=1;

  // Looking for line dddd:dddd:dddd (temperature:time in minutes:time in minutes) - assume max 1350:9999:9999
  char p_line[15];
  strcpy(p_line,linia.c_str());
  DBG dbgLog(LOG_DEBUG,"[PRG] Sanitizing line: '%s'\n",p_line);
  a=linia.length(); // going back to front
  prg[2]=0;prg[1]=prg[0]=0;
  while(a--){
    if(p_line[a]=='\0') continue;
    //DBG Serial.printf(" %d(%d)\n",(byte)p_line[a],a);
    if(p_line[a]<48 || p_line[a]>58) return 3;  // if this are not numbers or : - exit  
    if(p_line[a]==58){ // separator :
      multi=1;
      pos--;
    }else{
      //DBG Serial.printf("pos: %d, multi: %d, prg[%d] is %d, current value:%d\n",pos,multi,pos,prg[pos],p_line[a]-48);
      prg[pos]+=multi*(p_line[a]-48);
      multi*=10;
    }
  }
  if(prg[0]>Max_allowed_temp()) return 4;   // check if we do not exceed max temperature or thermocouple range
  Program[Program_size].temp=prg[0];
  Program[Program_size].togo=prg[1];
  Program[Program_size].dwell=prg[2];
  DBG dbgLog(LOG_DEBUG,"[PRG] Program_pos: %d, Temp: %dC Time to: %ds Dwell: %ds\n",Program_size,Program[Program_size].temp,Program[Program_size].togo,Program[Program_size].dwell);
  Program_size++;
  return 0;
}


// Load program from file to memory - return 0 if success
//
uint8_t Load_program(char *file){
String line;
char file_path[32];
uint8_t err=0;
uint16_t pos=0;
int sel;
File prg;

  if(file){  // if function got an argument - this can happen if you want to validate new program uploaded by http
    sprintf(file_path,"%s/%s",PRG_Directory,file);
    DBG dbgLog(LOG_DEBUG,"[PRG] Got pointer to load:'%s'\n",file);
    Program_name=String(file);
  }else{
    if((sel=Find_selected_program())<0) return Cleanup_program(1);
    sprintf(file_path,"%s/%s",PRG_Directory,Programs_DIR[sel].filename);
    Program_name=String(Programs_DIR[sel].filename);
  }
  DBG dbgLog(LOG_INFO,"[PRG] Load program name: '%s'\n",file_path);
  
  if(prg = SPIFFS.open(file_path,"r")){
    Program_desc="";  // erase current program
    Program_size=0;
    while(prg.available()){
      line=prg.readStringUntil('\n');
      line.trim();
      if(!line.length()) continue; // empty line - skip it
      
      DBG dbgLog(LOG_DEBUG,"[PRG] Raw line: '%s'\n",line.c_str());
      if(line.startsWith("#")){ // skip every comment line
        DBG dbgLog(LOG_DEBUG,"[PRG]  comment");
        if(!Program_desc.length()){
          line=line.substring(1);  // If it's the first line with comment - copy it without trailing #
          line.trim();
          Program_desc=line;
        }
      }else{
        // Sanitize every line - if it's have a comment - strip ip, then check if this are only numbers and ":" - otherwise fail
        if(pos=line.indexOf("#")){
          line=line.substring(0,pos);
          line.trim(); // trim again after removing comment
        }
        
        if(line.length()>15) return Cleanup_program(2);  // program line too long
        else if(err=add_program_line(line)) return Cleanup_program(err); // line adding failed!!
        
        DBG dbgLog(LOG_DEBUG,"[PRG] San line: '%s'\n",line.c_str());
      }
    }
    DBG dbgLog(LOG_DEBUG,"[PRG] Found description: %s\n",Program_desc.c_str());
    if(!Program_desc.length()) Program_desc="No description";   // if after reading file program still has no description - add it
    
    return 0;
  }return Cleanup_program(1);
}


// Load programs directory into memory - to sort it etc for easier processing
//
uint8_t Load_programs_dir(){
uint16_t count=0;
File dir,file;

  dir = SPIFFS.open(PRG_Directory);
  if(!dir) return 1;  // directory open failed
  DBG dbgLog(LOG_INFO,"[PRG] Loading directory...\n");
  while(dir.openNextFile()) count++;  // not the prettiest - but we count files first to do proper malloc without fragmenting memory
  DBG dbgLog(LOG_DEBUG,"[PRG]\tcounted %d files\n",count);
  char selected[MAX_PROGNAME+1]="";   // keep the current selection when the list is reloaded
  if(Programs_DIR){
    int s=Find_selected_program();
    if(s>=0) strcpy(selected,Programs_DIR[s].filename);
    free(Programs_DIR);
    Programs_DIR=NULL;
  }
  Programs_DIR=(DIRECTORY*)MALLOC(sizeof(DIRECTORY)*count);
  Programs_DIR_size=0;
  dir.rewindDirectory();
  while((file=dir.openNextFile()) && Programs_DIR_size<=count){    // now we do actual loading into memory
    char tmp[32];
    uint8_t len2;
    
    strcpy(tmp,file.name());
    len2=strlen(tmp);
    if(len2>31 || len2<2) return 2; // file name with dir too long or just /
    DBG dbgLog(LOG_DEBUG,"[PRG] Processing filename: %s\n",tmp);
/* Outdated with ESP32 IC 2.0+
    fname=strchr(tmp+1,'/');        // seek for the NEXT directory separator...
    fname++;                        //  ..and skip it
*/
    if(!strcmp(tmp,"index.html")) continue;   // skip index file
    strcpy(Programs_DIR[Programs_DIR_size].filename,tmp);
    Programs_DIR[Programs_DIR_size].filesize=file.size();
    Programs_DIR[Programs_DIR_size].sel=0;
    
    DBG dbgLog(LOG_DEBUG,"[PRG] FName: %s\t FSize:%d\tSel:%d\n",Programs_DIR[Programs_DIR_size].filename,Programs_DIR[Programs_DIR_size].filesize,Programs_DIR[Programs_DIR_size].sel);
    
    Programs_DIR_size++;
  }
  dir.close();

  // sorting... slooow but easy
  bool nok=true;
  while(nok){
    nok=false;
    if(Programs_DIR_size>1) // if we have at least 2 progs
      for(int a=0; a<Programs_DIR_size-1; a++){
        DIRECTORY tmp;
        if(strcmp(Programs_DIR[a].filename,Programs_DIR[a+1].filename)>0){
          tmp=Programs_DIR[a];
          Programs_DIR[a]=Programs_DIR[a+1];
          Programs_DIR[a+1]=tmp;
          nok=true;
        }
      }    
   }

  if(Programs_DIR_size){  // select the same program as before, or the first one
    int s=0;
    for(int a=0; a<Programs_DIR_size; a++) if(!strcmp(Programs_DIR[a].filename,selected)) s=a;
    Programs_DIR[s].sel=1;
  }
  return 0;
}


// Remember the last started program over a restart. Kept in NVS, so uploading new SPIFFS data does not erase it
//
void Save_last_program(const char *name){
char path[32+MAX_PROGNAME];
Preferences nvs;

  if(!name) return;
  snprintf(path,sizeof(path),"%s/%s",PRG_Directory,name);
  if(!SPIFFS.exists(path)) return;    // quick program - there is no file to load next time
  if(!nvs.begin("kiln",false)) return;
  if(nvs.getString("last_prog","")!=name) nvs.putString("last_prog",name);
  nvs.end();
}


// Load list of programs and select the last started one, or the first one if it's gone
//
void Select_last_program(){
Preferences nvs;
String last;

  if(Load_programs_dir() || !Programs_DIR_size) return;
  if(!nvs.begin("kiln",true)) return;   // nothing saved yet
  last=nvs.getString("last_prog","");
  nvs.end();
  for(int a=0;a<Programs_DIR_size;a++)
    if(last==Programs_DIR[a].filename){
      int sel=Find_selected_program();
      if(sel>=0) Programs_DIR[sel].sel=0;
      Programs_DIR[a].sel=1;
      return;
    }
}


// Edit program step
//
void Update_program_step(uint8_t sstep, uint16_t stemp, uint16_t stime, uint16_t sdwell){
  if(Program_run_size<=sstep)
    if(Program_run_size==sstep){ // we are out of the program - but this is just NEXT step, we can add
      Program_run_size++;
      Program_run=(PROGRAM *)REALLOC(Program_run,sizeof(PROGRAM)*Program_run_size);
    }else return;   // we are out of the program - we can edit it

  Program_run[sstep].temp=stemp;
  Program_run[sstep].togo=stime;
  Program_run[sstep].dwell=sdwell;
}


// Initizalize program - clear memory
//
void Initialize_program_to_run(){
  if(!Program_run_size) return;
  if(Program_run!=NULL){
    free(Program_run);
    Program_run=NULL;
  }
  if(Program_run_desc!=NULL){
    free(Program_run_desc);
    Program_run_desc=NULL;
  }
  if(Program_run_name!=NULL){
    free(Program_run_name);
    Program_run_name=NULL;
  }
  Program_run_size=0;
  DBG dbgLog(LOG_INFO,"[PRG] Initialized new in-memory program\n");
}


// Copy selected/loaded program to RUN program memory
//
void Load_program_to_run(){

  if(Program_active()) return;  // never replace a program that is being fired
  Initialize_program_to_run();
  Program_run=(PROGRAM *)MALLOC(sizeof(PROGRAM)*Program_size);
  for(uint8_t a=0;a<Program_size;a++) Program_run[a]=Program[a];
  
  Program_run_desc=(char *)MALLOC((Program_desc.length()+1)*sizeof(char));
  strcpy(Program_run_desc,Program_desc.c_str());
  Program_run_name=(char *)MALLOC((Program_name.length()+1)*sizeof(char));
  strcpy(Program_run_name,Program_name.c_str());
  Program_run_size=Program_size;
  Program_error=Fault_lock;   // another program does not make a fault go away
  Program_run_state=PR_READY;
}


/*
** Helping functions
**
*/

// Are we (possibly) heating?
//
boolean Program_active(){
  return Program_run_state==PR_RUNNING || Program_run_state==PR_PAUSED || Program_run_state==PR_THRESHOLD || Program_run_state==PR_CALIBRATE;
}


// Go to a state that heats (start of a program or of the PID tuning). Refused during an update, and after a fault until the power is cut
//
boolean Claim_run(PROGRAM_RUN_STATE state){
boolean ok;
  portENTER_CRITICAL(&Claim_mux);
  ok=!Update_running && !Program_active() && !Fault_lock;
  if(ok) Program_run_state=state;
  portEXIT_CRITICAL(&Claim_mux);
  return ok;
}


// Reserve the controller for an update. Refused if the kiln is running (also paused or tuning) or if there is already an update
//
boolean Claim_update(){
boolean ok;
  portENTER_CRITICAL(&Claim_mux);
  ok=!Update_running && !Program_active();
  if(ok) Update_running=true;
  portEXIT_CRITICAL(&Claim_mux);
  return ok;
}


// Description of the last program error or of current thermocouple problem - empty if everything is fine
//
const char *Program_error_text(){
  return Error_text(Program_error);
}


const char *Error_text(uint8_t error){
  switch(error){
    case PR_ERR_TOO_HOT: return TXT("Température de sécurité dépassée. Mettez le bouton général sur 0 !","Safety temperature exceeded. Set the main switch to 0!");
    case PR_ERR_TOO_COLD: return TXT("Température sous le minimum","Temperature below minimum");
    case PR_ERR_TOO_HOT_HOUSING: return TXT("Carter du four trop chaud","Housing too hot");
    case PR_ERR_MAX31A_NC: return TXT("Le module de la sonde du four ne répond plus","Kiln thermocouple module stopped responding");
    case PR_ERR_MAX31A_INT_ERR:
    case PR_ERR_MAX31A_KPROBE: return TXT("Sonde du four en défaut","Kiln thermocouple failed");
    case PR_ERR_MAX31B_NC: return TXT("Le module de la sonde du carter ne répond plus","Housing thermocouple module stopped responding");
    case PR_ERR_MAX31B_INT_ERR:
    case PR_ERR_MAX31B_KPROBE: return TXT("Sonde du carter en défaut","Housing thermocouple failed");
    case PR_ERR_USER_ABORT: return TXT("Abandonné par l'utilisateur","Aborted by user");
    case PR_ERR_NO_RISE: return TXT("Le four chauffe mais la température ne monte pas","Heating, but temperature does not rise");
    case PR_ERR_HEATER_STUCK: return TXT("Chauffe coupée mais la température monte : SSR bloqué ? Mettez le bouton général sur 0 !","Heater is off, but temperature keeps rising - SSR stuck? Set the main switch to 0!");
    case PR_ERR_PROGRAM_TOO_HOT: return TXT("Non démarré : programme au-dessus du maximum autorisé ou de la plage de la sonde","Not started: program is hotter than the maximum temperature or the thermocouple range");
    case PR_ERR_UPDATE: if(Update_running) return TXT("Non démarré : mise à jour en cours","Not started: update in progress"); break;
    case PR_ERR_INTERRUPTED: return TXT("Cuisson précédente interrompue. Vérifiez le four avant de continuer.","Previous firing was interrupted. Check the kiln before you go on.");
    case PR_ERR_NO_SENSOR: if(TempA_status==TC_OK) return TXT("Non démarré : la sonde n'était pas prête","Not started: thermocouple was not ready"); break;
  }
  return TC_status_text(TempA_status);
}

// Find selected program
//
int Find_selected_program(){
  for(uint16_t a=0; a<Programs_DIR_size; a++) if(Programs_DIR[a].sel>0) return a;
  return -1;  // in case there is NO selected program or there can be no programs at all
}


// Move program selection up/down
//
void rotate_selected_program(int dir){
int a = Find_selected_program();

  DBG dbgLog(LOG_INFO,"[PRG] Rotating programs. For a:%d, dir: %d, selected?:%d, dir_size:%d\n",a,dir,Programs_DIR[a].sel,Programs_DIR_size);
  if(dir<0 && a>0){   // if we are DOWN down and we can a>0 - do it, if we can't - do nothing
    Programs_DIR[a].sel=0;  // delete old selection
    Programs_DIR[a-1].sel=1;
  }else if(dir>0 && a<(Programs_DIR_size-1)){   // if we are going UP and there is more programs - do it, if it's the end of program list, do nothing
    Programs_DIR[a].sel=0;  // delete old selection
    Programs_DIR[a+1].sel=1;
  }
}


// Short function to cleanup program def. after failed load
//
byte Cleanup_program(byte err){
  Program_size=0;
  Program_desc="";
  Program_name="";
  for(byte a=0;a<MAX_PRG_LENGTH;a++) Program[a].temp=Program[a].togo=Program[a].dwell=0;
  DBG dbgLog(LOG_INFO,"[PRG] Cleaning up program with error %d\n",err);
  return err;
}


// Erase program from disk
//
boolean Erase_program_file(){
char file[32];

  sprintf(file,"%s/%s",PRG_Directory,Programs_DIR[Find_selected_program()].filename);
  DBG dbgLog(LOG_INFO,"[PRG] !!! Erasing file from disk: %s",file);
  return SPIFFS.remove(file);
}


// Cleanly end program
//
void END_Program(){

  DBG dbgLog(LOG_INFO,"[PRG] Ending program cleanly\n");
  Program_run_state=PR_ENDED;
  KilnPID.SetMode(MANUAL);
  Disable_SSR();
  Disable_EMR();
  Program_run_end=time(NULL);
  Close_log_file();
  set_temp=0;
  pid_out=0;
  Program_run_step=-1;
}


// Abort program if something goes wrong - this has no real meaning now - perhaps later...
//
// Everything but an abort asked by the user is a fault: no heating any more until the power is cut, so that its cause is looked for
//
void ABORT_Program(uint8_t error){

  if(Program_active() && error!=PR_ERR_USER_ABORT) Fault_lock=error;    // before the state changes: nothing can start in between
  if(Program_run_state==PR_CALIBRATE){
    Program_error=error;
    CalibrateAbort();
    START_Alarm();
  }else if(Program_active()){
    Program_error=error;
    DBG dbgLog(LOG_INFO,"[PRG] Aborting program with error: %d\n",Program_error);
    END_Program();
    Program_run_state=PR_ABORTED;
    //Program_run_start=0;
    START_Alarm();
  }
}


// Pause program. We are keeping current temperature and wait until it's resumed
//
void PAUSE_Program(){
  if(Program_run_state==PR_RUNNING) Program_run_state=PR_PAUSED;
}


// Resume pasued program.
//
void RESUME_Program(){
  if(Program_run_state==PR_PAUSED) Program_run_state=PR_RUNNING;
}


// Seconds since the controller was started. Goes on regularly when the clock is set
//
uint32_t Uptime(){
  return esp_timer_get_time()/1000000;
}


// Called every second. The WiFi can come long after the start of a program, and NTP then sets the clock:
// move the start and the end of the program by the same time, they are shown and sent as dates
//
void Clock_check(){
static time_t offset=0;       // clock when the controller was started
time_t now_offset=time(NULL)-Uptime(), jump=now_offset-offset;

  if(jump>-3 && jump<3) return;     // rounding
  if(offset){
    if(Program_run_start) Program_run_start+=jump;
    if(Program_run_end) Program_run_end+=jump;
  }
  offset=now_offset;
}


// Recalculate ETA based on current step
//
void Program_recalculate_ETA(boolean dwell=false){

  Program_run_end=time(NULL);
  for(uint16_t a=Program_run_step; a<Program_run_size;a++){
    if(!dwell) Program_run_end+=Program_run[a].togo*60;
    else dwell=false;   // If we start counting with dwell=true - next step shoud start as a normal step, so dwell=fasle;
    Program_run_end+=Program_run[a].dwell*60;
  }
}


// This is functional called every second - if program is running. It calculates temperature grow, sets targets etc.
//
void Program_calculate_steps(boolean prg_start=false){
static uint32_t next_step_end;     // on Uptime(): the clock can be set by NTP during the program
static uint16_t cnt1=1,cnt2=1;
static boolean is_it_dwell=false;

  if(prg_start){  // starting program - do some startup stuff
    Program_run_step=-1; cnt1=0;
    next_step_end=0;         // there was no previous step - so it has ended NOW
    cnt2=999;                // make sure we will parse first step
    is_it_dwell=false;        // last step was dwell
  }

  // Logging stuff - cnt1 - counter for this. If Prefs[PRF_LOG_WINDOW].value.uint16 == 0 - no logging
  cnt1++;
  if(Prefs[PRF_LOG_WINDOW].value.uint16 && cnt1>Prefs[PRF_LOG_WINDOW].value.uint16){
    cnt1=1;
    Add_log_line();
  }
    
  // Program recalc stuff - cnt2 - counter for it
  cnt2++;
  if(cnt2>10){
    cnt2=1;

    if(Program_run_state==PR_PAUSED){   // if we are paused - calculate new ETA end exit
      Program_recalculate_ETA(false);
      next_step_end+=10;                // this is not precise but should be enough
      return;
    }

    if(Prefs[PRF_PID_TEMP_THRESHOLD].value.int16>-1 && set_temp){       // check if we are in threshold window and there is temperature set already - if not, pause
      //DBG Serial.printf("[PRG] Temperature in TEMP_THRESHOLD. Kiln_temp:%.1f Set_temp:%.1f Window:%d\n",kiln_temp,set_temp,Prefs[PRF_PID_TEMP_THRESHOLD].value.int16);
      if(kiln_temp+Prefs[PRF_PID_TEMP_THRESHOLD].value.int16 < set_temp || kiln_temp-Prefs[PRF_PID_TEMP_THRESHOLD].value.int16 > set_temp){   // set_temp must be between kiln_temp +/- temp_threshold 
        DBG dbgLog(LOG_INFO,"[PRG] Temperature in TEMP_THRESHOLD. Kiln_temp:%.1f Set_temp:%.1f Window:%d\n",kiln_temp,set_temp,(int)Prefs[PRF_PID_TEMP_THRESHOLD].value.int16);
        //PAUSE_Program();
        Program_run_state=PR_THRESHOLD;
        Program_recalculate_ETA(false);
        next_step_end+=10; 
        return;
      }else if(Program_run_state==PR_THRESHOLD) Program_run_state=PR_RUNNING;     
    }

    // calculate next step
    if(Uptime()>next_step_end){
      DBG dbgLog(LOG_DEBUG,"[DBG] Calculating new step!\n");
      if(!is_it_dwell){  // we have finished full step togo+dwell (or this is first step)
        Program_run_step++; // lets icrement step
        
        if(Program_run_step>=Program_run_size){  //we have passed the last step - end program
          END_Program();
          return;
        }
        DBG dbgLog(LOG_DEBUG,"[PRG] Calculating new NORMAL step!\n");
        is_it_dwell=true;   // next step will be dwell
        next_step_end=Uptime()+Program_run[Program_run_step].togo*60;
        DBG dbgLog(LOG_DEBUG,"[PRG] Next step:%d Now:%d Togo:%d Run_step:%d/%d Set_temp:%.3f\n",next_step_end,Uptime(),Program_run[Program_run_step].togo,Program_run_step,Program_run_size,set_temp);
        
        if(Program_run_step>0){ // is this a next step?
          temp_incr=Program_run[Program_run_step].togo ? (float)(Program_run[Program_run_step].temp-Program_run[Program_run_step-1].temp)/(Program_run[Program_run_step].togo*60) : 0; // no ramp time - dwell part will set the temperature
          DBG dbgLog(LOG_DEBUG,"[PRG] temp_inc:%f Step_temp:%d Step-1_temp:%d\n",temp_incr,Program_run[Program_run_step].temp,Program_run[Program_run_step-1].temp);
        }else{      // or this is teh first one?
          DBG dbgLog(LOG_DEBUG,"[DBG] First step.\n");
          set_temp=kiln_temp;
          temp_incr=Program_run[Program_run_step].togo ? (float)(Program_run[Program_run_step].temp-kiln_temp)/(Program_run[Program_run_step].togo*60) : 0;
        }
        Program_recalculate_ETA(false);   // recalculate ETA for normal step
      }else{
        DBG dbgLog(LOG_DEBUG,"[DBG] Calculating new DWELL step!");
        is_it_dwell=false;      // next step will be normal
        temp_incr=0;
        next_step_end=Uptime()+Program_run[Program_run_step].dwell*60;
        set_temp=Program_run[Program_run_step].temp;
        DBG dbgLog(LOG_DEBUG,"[PRG] Next step:%d Now:%d Togo:%d Run_step:%d/%d Set_temp:%f\n",next_step_end,Uptime(),Program_run[Program_run_step].dwell,Program_run_step,Program_run_size,set_temp);
        Program_recalculate_ETA(true);  // recalculate ETA for dwell
      }
    }
    DBG dbgLog(LOG_INFO,"[PRG] Curr temp: %.0f, Set_temp: %.0f, Incr: %.2f Pid_out:%.2f Step: %d\n", kiln_temp, set_temp, temp_incr, pid_out*PID_WINDOW_DIVIDER, Program_run_step);
  }

  if(Program_run_state!=PR_PAUSED && Program_run_state!=PR_THRESHOLD) set_temp+=temp_incr;  // increase desire temperature...
}


// Start running the in memory program
//
void START_Program(){

  if(Program_run_state==PR_NONE || Program_active() || !Program_run_size) return; // check if program is ready (we can start also from ended,failed etc,) and not already running

  if(Fault_lock){
    DBG dbgLog(LOG_ERR,"[PRG] Not starting - locked after error %d, cut the power first\n",Fault_lock);
    Program_error=Fault_lock;
    return;
  }
  if(TempA_status!=TC_OK){
    DBG dbgLog(LOG_ERR,"[PRG] Not starting - %s\n",TC_status_text(TempA_status));
    Program_error=PR_ERR_NO_SENSOR;
    return;
  }
  if(kiln_temp<Prefs[PRF_MIN_TEMP].value.uint8){    // a cold room is not a fault: refuse now, rather than abort and lock one second later
    DBG dbgLog(LOG_ERR,"[PRG] Not starting - under MIN temperature\n");
    Program_error=PR_ERR_TOO_COLD;
    return;
  }
  // Limits could have changed since program was loaded
  for(uint8_t a=0;a<Program_run_size;a++)
    if(Program_run[a].temp>Max_allowed_temp()){
      DBG dbgLog(LOG_ERR,"[PRG] Not starting - step %d is over %dC\n",a+1,Max_allowed_temp());
      Program_error=PR_ERR_PROGRAM_TOO_HOT;
      return;
    }
  
  if(!Claim_run(PR_RUNNING)){
    DBG dbgLog(LOG_ERR,"[PRG] Not starting - update in progress\n");
    Program_error=PR_ERR_UPDATE;
    return;
  }
  DBG dbgLog(LOG_INFO,"[PRG] Starting new program!");
  Program_start_temp=kiln_temp;
  Energy_Usage=0;
  Program_error=0;
  Fault_last=0;
  TempA_errors=TempB_errors=0;  // Reset temperature errors
  pid_out=0;
  
  Enable_EMR();

  KilnPID.SetTunings(Prefs[PRF_PID_KP].value.vfloat,Prefs[PRF_PID_KI].value.vfloat,Prefs[PRF_PID_KD].value.vfloat,Prefs[PRF_PID_POE].value.uint8); // set actual PID parameters
  Clock_check();
  Program_run_start=time(NULL);
  Program_start_uptime=Uptime();
  Program_calculate_steps(true);
  windowStartTime=millis();

  //tell the PID to range between 0 and the full window size/PID_WINDOW_DIVIDER. It's divided by 100 (default value of PID_WINDOW_DIVIDER) to have minimal window size faster above 1/25s - so SSR will be able to switch (zero switch)
  KilnPID.SetOutputLimits(0, Prefs[PRF_PID_WINDOW].value.uint16/PID_WINDOW_DIVIDER);
  KilnPID.SetMode(AUTOMATIC);

  DBG dbgLog(LOG_INFO,"[PRG] Trying to start log - window size:%d\n",Prefs[PRF_LOG_WINDOW].value.uint16);
  if(Prefs[PRF_LOG_WINDOW].value.uint16){ // if we should create log file
    DBG dbgLog(LOG_INFO,"[PRG] Trying to create logs");
    Init_log_file();
    Add_log_line();
  }
  Save_last_program(Program_run_name);
}


#define FAULT_MARGIN 10   // C over the hottest point of the program. The thermostat of the kiln, set by hand about 20 C over it, comes next

// Temperature that aborts the firing. Programs are limited to Max_allowed_temp(), so the margin is added after: a program may use the whole range
//
double Cutoff_temp(){
double top=Program_start_temp;    // a program can start in a hot kiln and only go down

  if(Program_run_state==PR_CALIBRATE) return Max_allowed_temp();
  for(uint8_t a=0;a<Program_run_size;a++) if(Program_run[a].temp>top) top=Program_run[a].temp;
  return min(top,(double)Max_allowed_temp())+FAULT_MARGIN;
}


// Mark kept in flash while the kiln is fired. Found at start, it means that the firing did not reach its end.
// Written after one minute and removed once, so two flash writes for each firing and none when the board is just turned on and off.
// Removed when another program is loaded. After a fault, the memory of faults below takes its place
//
boolean Firing_mark=false;
FAULT_MEMORY Fault_saved={0,0};   // what is in the flash

void Load_firing_mark(){
Preferences nvs;

  DBG dbgLog(LOG_INFO,"[PRG] Reset reason: %d\n",(int)esp_reset_reason());
  if(!nvs.begin("kiln",true)) return;   // nothing saved yet
  Firing_mark=nvs.isKey("firing");
  Fault_saved.lock=nvs.getUChar("fault",0);
  Fault_saved.last=nvs.getUChar("fault_last",0);
  nvs.end();

  // The reset button of the board and the USB tools look like a power-on too. The restart of the menu and the one after an update do not
  esp_reset_reason_t reason=esp_reset_reason();
  FAULT_MEMORY f=fault_at_start(Fault_saved,reason==ESP_RST_POWERON,Firing_mark && reason!=ESP_RST_SW,PR_ERR_INTERRUPTED);
  Fault_lock=f.lock;
  Fault_last=f.last;
  Save_faults();
  if(Fault_lock) Program_error=Fault_lock;
  else if(Fault_last) Program_error=Fault_last;
  else if(Firing_mark) Program_error=PR_ERR_INTERRUPTED;
}


// Keep the faults in flash. Called every second by the program task, writes only when something has changed
//
void Save_faults(){
Preferences nvs;
uint8_t lock=Fault_lock,last=Fault_last;

  if(lock==Fault_saved.lock && last==Fault_saved.last) return;
  if(!nvs.begin("kiln",false)) return;
  // First the one that is added: a power cut before the other is removed must not lose the cause
  if(last && last!=Fault_saved.last) nvs.putUChar("fault_last",last);
  if(lock!=Fault_saved.lock){
    if(lock) nvs.putUChar("fault",lock);
    else nvs.remove("fault");
  }
  if(!last && Fault_saved.last) nvs.remove("fault_last");
  nvs.end();
  Fault_saved.lock=lock;
  Fault_saved.last=last;
}

// Called every second by the program task
//
void Update_firing_mark(){
static uint8_t seconds=0;
boolean want=Firing_mark;
Preferences nvs;

  if(Program_active()){
    if(seconds<60) seconds++;
    else want=true;
  }else{
    seconds=0;
    if(!Program_error || Program_error==PR_ERR_USER_ABORT || Fault_saved.lock) want=false;
  }
  if(want==Firing_mark) return;
  Firing_mark=want;
  if(!nvs.begin("kiln",false)) return;
  if(want) nvs.putBool("firing",true);
  else nvs.remove("firing");
  nvs.end();
}


// Check all possible safety measures - if something is wrong - abort
//
void SAFETY_Check(){
  if(kiln_temp<Prefs[PRF_MIN_TEMP].value.uint8){
    DBG dbgLog(LOG_ERR,"[PRG] Safety check failed - MIN temperature < %d\n",Prefs[PRF_MIN_TEMP].value.uint8);
    ABORT_Program(PR_ERR_TOO_COLD);
  }else if(kiln_temp>Cutoff_temp()){
    DBG dbgLog(LOG_ERR,"[PRG] Safety check failed - MAX temperature > %.0f\n",Cutoff_temp());
    ABORT_Program(PR_ERR_TOO_HOT);  
  }
  if(case_temp>Prefs[PRF_MAX_HOUSING_TEMP].value.uint16){
    DBG dbgLog(LOG_ERR,"[PRG] Safety check failed - MAX housing temperature > %d\n",Prefs[PRF_MAX_HOUSING_TEMP].value.uint16);
    ABORT_Program(PR_ERR_TOO_HOT_HOUSING);
  }

  if(!Program_active()) return;
  boolean ramp_up=(Program_run_state==PR_CALIBRATE) || (Program_run_state!=PR_PAUSED && temp_incr>0);
  switch(Heat_guard.update(millis(),kiln_temp,set_temp,ramp_up,pid_out>0,Prefs[PRF_THERMAL_RUN].value.uint16)){
    case HEAT_NO_RISE:
      DBG dbgLog(LOG_ERR,"[PRG] Safety check failed - no temperature rise in %d minutes\n",Prefs[PRF_THERMAL_RUN].value.uint16);
      ABORT_Program(PR_ERR_NO_RISE);
      break;
    case HEAT_STUCK:
      DBG dbgLog(LOG_ERR,"[PRG] Safety check failed - temperature is rising with heater off\n");
      ABORT_Program(PR_ERR_HEATER_STUCK);
      break;
    default:
      break;
  }
}


// Function that create task to handle program running
//
void Program_Loop(void *parameter)
{
  static uint16_t cnt1 = 0;
  static boolean fired = false;   // has something been heated since the start

  for (;;)
  {

    now = millis();

    // Updates over the network - never while the kiln is running, they block this loop
    OTA_loop();

    // Interrupts triggered ones per second
    //
    if (xSemaphoreTake(timerSemaphore, 0) == pdTRUE)
    {

      Program_loop_missed = 0;
      Clock_check();

      // Update temperature readout
      Update_TemperatureA();

#ifdef SSR_TEMP_PIN
      Update_SSR_temp();
#endif
#ifdef SSR_FAN_PIN
      Control_SSR_fan();
#endif

      // Check if there is Alarm ON - if so, lower time and call STOP
      if (ALARM_countdown > 0)
      {
        if (ALARM_countdown <= 1)
          STOP_Alarm();
        ALARM_countdown--;
      }

      // Do slow stuff every 10th second - cnt1=[0..9]
      //
      if (cnt1 > 9)
        cnt1 = 0;
      else
        cnt1++;
#ifdef MAXCS2
      if (cnt1 == 3)
      {                        // just to make it in other time then next if cnt1
        Update_TemperatureB(); // this does not have to be updated so often as kiln temp
      }
#endif
#ifdef ENERGY_MON_PIN
      if (cnt1 == 4)
      {
        Read_Energy_INPUT();
      }
#endif
      // Calibrate
      if (Program_run_state == PR_CALIBRATE)
      {
        HandleCalibration(now);
      }
      else
      {

        if (Program_run_state == PR_RUNNING || Program_run_state == PR_PAUSED || Program_run_state == PR_THRESHOLD)
        {
          // Do all the program recalc
          Program_calculate_steps();

          if (cnt1 == 9)
          {
            cnt1 = 0;
            DBG dbgLog(LOG_INFO, "[PRG] Pid_out RAW:%.2f Pid_out:%.2f Now-window:%d WindowSize:%d Prg_state:%d\n", pid_out, pid_out * PID_WINDOW_DIVIDER, (now - windowStartTime), Prefs[PRF_PID_WINDOW].value.uint16, (byte)Program_run_state);
          }
        }
      }

      // Every second, also during calibration
      if (Program_active())
      {
        fired = true;
        SAFETY_Check();
      }
      Save_faults();    // first: it replaces the mark after a fault
      Update_firing_mark();

      // Do the PID stuff
      if (!Program_active())
      { // nothing to run - whatever has happened before, do not heat
        // The ESP32 cuts the heater only with the SSR, so a stuck one has to be noticed after the firing too. Repeated every HEAT_STUCK_RISE
        // Not before the first firing: in manual mode the SSR is bypassed, and the kiln heats with the ESP32 powered but idle
        if (fired && Heat_guard.update(now, kiln_temp, 0, false, false, 0) == HEAT_STUCK)
        {
          DBG dbgLog(LOG_ERR, "[PRG] Temperature is rising and no program is running - SSR stuck?\n");
          Program_error = PR_ERR_HEATER_STUCK;
          Fault_lock = PR_ERR_HEATER_STUCK;
          START_Alarm();
          Heat_guard.reset();
        }
        KilnPID.SetMode(MANUAL);
        pid_out = 0;
        Disable_SSR();
        Disable_EMR();
      }
      else if (Program_run_state != PR_CALIBRATE)
      {
        // Program can be started from another task, just when we were turning everything off above
        if (KilnPID.GetMode() != AUTOMATIC) KilnPID.SetMode(AUTOMATIC);
        Enable_EMR();
        KilnPID.Compute();
        Control_heater(now);
      }
    }

    // Process WebSocket commands in the program task context
    // Free the place first: starting a program takes time (log files), and an abort sent meanwhile must not be lost
    WS_COMMAND ws_cmd = ws_pending_cmd.exchange(WS_CMD_NONE);
    if (ws_cmd != WS_CMD_NONE) {
      switch (ws_cmd) {
        case WS_CMD_START:  START_Program(); break;
        case WS_CMD_RESUME: RESUME_Program(); break;
        case WS_CMD_PAUSE:  PAUSE_Program(); break;
        case WS_CMD_STOP:   if(Program_active()) END_Program(); break;   // it can end while the LCD asks for confirmation
        case WS_CMD_ABORT:  ABORT_Program(PR_ERR_USER_ABORT); break;
        default: break;
      }
    }

    // MQTT commands and data for the MQTT task
    mqtt_loop();

    // WebSocket periodic push
    ws_loop();

    // yield();
    vTaskDelay(10); // This should enable to run other tasks on this core
  }
}

/*
** Main setup function for programs module
*/
void Program_Setup(){
 
  Load_firing_mark();

  // Start interupt timer handler - 1s
  // Create semaphore to inform us when the timer has fired
  timerSemaphore = xSemaphoreCreateBinary();

  // has now only 1 parameter (frequency). There is an automatic calculation of the divider using different clock sources to achieve the selected frequency.
  timer = timerBegin(1000000);

  // Attach onTimer function to our timer.
  timerAttachInterrupt(timer, &onTimer);

  // Set alarm to call onTimer function every second (value in microseconds).
  // Repeat the alarm (third parameter)
  timerAlarm(timer, 1000000, true, 0);


// For testing!!!
//  Load_program("test_up_down.txt");
//  Load_program_to_run();

  xTaskCreatePinnedToCore(
//  xTaskCreate(
              Program_Loop,    /* Task function. */
              "Program_loop",  /* String with name of task. */
              8192,            /* Stack size in bytes. */
              NULL,            /* Parameter passed as input of the task */
              1,               /* Priority of the task. */
              NULL,0);         /* Task handle. */
                    
}
