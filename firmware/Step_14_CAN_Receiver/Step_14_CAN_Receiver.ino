#include <Arduino.h>
#include <driver/twai.h>
// Receiver uses the same GPIO mapping as the transmitter; change if wired differently.
static constexpr int CAN_TX=5,CAN_RX=4;
static bool ready=false, haveSeq=false, online=false;
static uint16_t seq=0;
static uint8_t mask=0, parts[4][6];
static uint32_t firstAt=0,lastComplete=0,lastNonce=0;
static uint16_t lastSeq=0;
static char commandLine[64]; static unsigned commandLen=0; static bool commandOverflow=false;
static void controlService(){
  for(unsigned n=0;n<64 && Serial.available();n++){
    char c=Serial.read(); if(c=='\r')continue;
    if(c!='\n'){if(commandLen<sizeof(commandLine)-1)commandLine[commandLen++]=c;else commandOverflow=true;continue;}
    commandLine[commandLen]=0; unsigned long nonce=lastNonce;unsigned int sequence=lastSeq,action=0,health=0;char extra=0;
    if(!commandOverflow && commandLen==1){
      switch(commandLine[0]){case 'A':action=1;break;case 'S':action=2;break;case 'R':action=3;break;case 'E':action=4;break;case 'D':action=5;break;}
    }else if(!commandOverflow && sscanf(commandLine,"DEMO %lu %u %u %c",&nonce,&sequence,&health,&extra)==3 && health<=30){action=10+health;}
    commandLen=0;commandOverflow=false;
    if(!action || !online || !lastNonce || (uint32_t)(millis()-lastComplete)>=1800 || nonce!=lastNonce || sequence!=lastSeq){Serial.println("# RX command rejected: invalid or stale telemetry");continue;}
    twai_message_t m={};m.identifier=0x310;m.data_length_code=8;m.ss=1;
    for(unsigned j=0;j<4;j++)m.data[j]=(uint8_t)(nonce>>(8*j));m.data[4]=sequence&255;m.data[5]=sequence>>8;m.data[6]=action;m.data[7]=0xB8;
    if(twai_transmit(&m,0)==ESP_OK){lastNonce=0;Serial.println("# RX command queued; await TX telemetry");}
    else Serial.println("# CAN transmit failed; command not confirmed");
  }
}
static uint16_t get16(const uint8_t *p){return uint16_t(p[0])|(uint16_t(p[1])<<8);}
static const char *lookup(uint8_t c,const char *const *a,unsigned n){return c<n?a[c]:"UNKNOWN";}
static void val(const uint8_t *p,double scale,int digits){uint16_t v=get16(p);if(v==65535)Serial.print("null");else Serial.print(v/scale,digits);}
static void publish(){
  const char *const classes[]={"INVALID","IDLE","NORMAL","ABNORMAL"};
  const char *const statuses[]={"IDLE","HEALTHY","WARNING","CRITICAL_INDEX","TRANSITION","INVALID","SENSOR_FAULT"};
  const char *const protections[]={"DISARMED","ARMED","TRIPPED"};
  const char *const reasons[]={"NONE","CRITICAL_INDEX","SENSOR_FAULT","STALE_DATA","MANUAL_STOP","TEST_TRIP","DEMO_TRIP"};
  uint8_t *s=parts[0],*h=parts[1],*v=parts[2],*t=parts[3];
  Serial.printf("{\"can_online\":true,\"window_seq\":%u,\"condition\":\"%s\",\"class_id\":%d,\"stable_class\":%d,\"health_status\":\"%s\",\"protection_state\":\"%s\",\"relay_mode\":\"%s\",\"trip_reason\":\"%s\",\"critical_count\":%u,\"health_index_pct\":",seq,lookup(s[0],classes,4),int(s[0])-1,int(s[1])-1,lookup(s[2],statuses,7),lookup(s[3]&3,protections,3),(s[3]&4)?"HARDWARE":"SIMULATION",lookup(s[4],reasons,7),s[5]);
  val(h,100,2);Serial.print(",\"severity_pct\":");val(h+2,100,2);Serial.print(",\"relative_performance_pct\":");val(h+4,100,2);
  Serial.print(",\"vib_rms_g\":");val(v,1000,3);Serial.print(",\"audio_rms\":");val(v+2,100000,5);Serial.print(",\"rms_x_g\":");val(v+4,1000,3);
  lastNonce=0;for(unsigned j=0;j<4;j++)lastNonce|=(uint32_t)t[j]<<(8*j);lastSeq=seq;
  Serial.printf(",\"tx_queue_drops_mod65536\":%u,\"control_nonce\":%lu,\"demo_ready\":%s,\"relay_gpio_level\":%s}\n",get16(t+4),(unsigned long)lastNonce,(s[3]&8)?"true":"false",(s[3]&32)?((s[3]&16)?"1":"0"):"null");
  lastComplete=millis();online=true;
}
void setup(){Serial.begin(115200);twai_general_config_t g=TWAI_GENERAL_CONFIG_DEFAULT((gpio_num_t)CAN_TX,(gpio_num_t)CAN_RX,TWAI_MODE_NORMAL);g.rx_queue_len=32;twai_timing_config_t t=TWAI_TIMING_CONFIG_125KBITS();twai_filter_config_t f=TWAI_FILTER_CONFIG_ACCEPT_ALL();if(twai_driver_install(&g,&t,&f)!=ESP_OK){Serial.println("# CAN install failed");return;}if(twai_start()!=ESP_OK){twai_driver_uninstall();Serial.println("# CAN start failed");return;}ready=true;Serial.println("# CAN RX ready 125 kbps");Serial.println("{\"can_online\":false}");}
void loop(){
  if(!ready){delay(100);return;}
  controlService();
  twai_status_info_t st={};if(twai_get_status_info(&st)==ESP_OK){if(st.state==TWAI_STATE_BUS_OFF)twai_initiate_recovery();else if(st.state==TWAI_STATE_STOPPED)twai_start();}
  if(haveSeq && (uint32_t)(millis()-firstAt)>500){haveSeq=false;mask=0;}
  twai_message_t m={};
  if(twai_receive(&m,pdMS_TO_TICKS(10))==ESP_OK && !m.extd && !m.rtr && m.data_length_code==8 && m.identifier>=0x301 && m.identifier<=0x304){
    uint16_t n=get16(m.data);unsigned i=m.identifier-0x301;
    if(!haveSeq||n!=seq){seq=n;mask=0;haveSeq=true;firstAt=millis();}
    memcpy(parts[i],m.data+2,6);mask|=1u<<i;
    if(mask==15){publish();haveSeq=false;mask=0;}
  }
  if(online && (uint32_t)(millis()-lastComplete)>6500){online=false;haveSeq=false;mask=0;Serial.println("{\"can_online\":false,\"reason\":\"STALE_DATA\"}");}
}
