/*
** Filesystems: what belongs to the user (SPIFFS) and what comes with the firmware (Web_part)
**
*/
#include <esp_partition.h>

#define STORAGE_TMP "/etc/copy.tmp"
#define PROGRAMS_COPIED "/etc/programs.ok"    // default programs were copied once: do not bring back the deleted ones


// Was a file completely written? Only its size once closed tells it: File does not report a full disk
//
boolean File_has_size(const char *path, size_t size){
  if(!SPIFFS.exists(path)) return false;
  File f=SPIFFS.open(path,"r");
  boolean ok=f && f.size()==size;
  if(f) f.close();
  return ok;
}


// Copy a file from the web partition to the same place for the user, never over an existing one
//
boolean Copy_default_file(const char *path){
uint8_t buf[256];
size_t len,size;
File src,dst;

  if(SPIFFS.exists(path)) return true;
  if(!Web_part.exists(path) || !(src=Web_part.open(path,"r"))) return false;
  if(!(dst=SPIFFS.open(STORAGE_TMP,"w"))) return false;
  size=src.size();
  while((len=src.read(buf,sizeof(buf)))>0) if(dst.write(buf,len)!=len) break;
  dst.close();
  src.close();
  // The file gets its name only when complete, so a power cut can't leave half of it
  boolean ok=File_has_size(STORAGE_TMP,size) && SPIFFS.rename(STORAGE_TMP,path);
  if(!ok) SPIFFS.remove(STORAGE_TMP);
  DBG dbgLog(ok ? LOG_INFO : LOG_ERR,"[FS] Default file %s: %s\n",path,ok ? "copied" : "NOT copied");
  return ok;
}


// Put a complete new program in place of the old one: SPIFFS can't rename over an existing file
//
boolean Install_program(const char *name){
char from[MAX_FILENAME+3],to[MAX_FILENAME+3];

  snprintf(from,sizeof(from),"%s/%s",PRG_NEW_DIRECTORY,name);
  snprintf(to,sizeof(to),"%s/%s",PRG_Directory,name);
  if(SPIFFS.exists(to)) SPIFFS.remove(to);
  return SPIFFS.rename(from,to);      // power cut just before: see Finish_programs()
}


// Write a program already checked by profile_check(). The old file with this name is removed only once the new one is
// complete, so a power cut or a full disk can't lose it. Returns false if it was not saved
//
boolean Save_program(const char *name, const uint8_t *data, size_t len){
char path[MAX_FILENAME+3];
File f;

  if(snprintf(path,sizeof(path),"%s/%s",PRG_NEW_DIRECTORY,name)>=(int)sizeof(path)) return false;
  if(f=SPIFFS.open(STORAGE_TMP,"w")){
    f.write(data,len);
    f.close();
  }
  if(SPIFFS.exists(path)) SPIFFS.remove(path);
  if(!File_has_size(STORAGE_TMP,len) || !SPIFFS.rename(STORAGE_TMP,path)){
    SPIFFS.remove(STORAGE_TMP);
    return false;
  }
  return Install_program(name);
}


// The last save was cut by a restart: what is in this folder is complete
//
void Finish_programs(){
char name[MAX_FILENAME+3];

  for(int a=0;a<10;a++){    // the folder changes at each pass, so it is opened again
    File dir=SPIFFS.open(PRG_NEW_DIRECTORY);
    if(!dir) return;
    File file=dir.openNextFile();
    if(!file) return;
    strlcpy(name,file.name(),sizeof(name));
    file.close();
    dir.close();
    if(!Install_program(name)) return;
    DBG dbgLog(LOG_INFO,"[FS] Program %s: save finished\n",name);
  }
}


// First start: take the preferences and programs of the data folder
//
void Copy_defaults(){
  Copy_default_file(PREFS_FILE);

  if(SPIFFS.exists(PROGRAMS_COPIED)) return;
  boolean ok=true;
  uint16_t count=0;
  File dir,file;
  if(!(dir=Web_part.open(PRG_Directory))) return;
  while(file=dir.openNextFile()){
    char path[MAX_FILENAME+3];
    count++;
    if(snprintf(path,sizeof(path),"%s/%s",PRG_Directory,file.name())>=(int)sizeof(path)) continue;
    file.close();
    if(!Copy_default_file(path)) ok=false;
  }
  dir.close();
  if(ok && count){
    File mark=SPIFFS.open(PROGRAMS_COPIED,"w");
    if(mark){
      mark.print("1");
      mark.close();
    }
  }
}


// Mount both filesystems. Returns false if there is no place for the preferences and programs
//
boolean Setup_storage(){
  if(!SPIFFS.begin(FORMAT_SPIFFS_IF_FAILED,"/spiffs",10,USER_PARTITION)) return false;

  // The last save was cut by a restart
  if(SPIFFS.exists(PREFS_FILE_NEW)){
    if(SPIFFS.exists(PREFS_FILE)) SPIFFS.remove(PREFS_FILE_NEW);      // while writing: maybe incomplete
    else SPIFFS.rename(PREFS_FILE_NEW,PREFS_FILE);                    // after removing the old file: complete
  }

  if(SPIFFS.exists(STORAGE_TMP)) SPIFFS.remove(STORAGE_TMP);          // maybe incomplete
  Finish_programs();

  // Never formatted: without web pages the kiln works normally from the LCD
  if(Web_part.begin(false,"/web",10,WEB_PARTITION)){
    Web_FS=&Web_part;
    Copy_defaults();
  }else{
    DBG dbgLog(LOG_ERR,"[FS] No web partition - web pages searched with the user files\n");
  }
  return true;
}


// Can the data image be received over the network? The updater writes to the first SPIFFS partition, whatever its name:
// with the partition table of older versions this is the one with the preferences and programs
//
boolean Web_partition_updatable(){
  const esp_partition_t *p=esp_partition_find_first(ESP_PARTITION_TYPE_DATA,ESP_PARTITION_SUBTYPE_DATA_SPIFFS,NULL);
  return p && !strcmp(p->label,WEB_PARTITION);
}
