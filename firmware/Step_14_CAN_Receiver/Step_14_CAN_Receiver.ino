#include <Arduino.h>
#include <driver/twai.h>
// Receiver uses the same GPIO mapping as the transmitter; change if wired differently.
static constexpr int CAN_TX=5,CAN_RX=4;
static bool ready=false, haveSeq=false, online=false;
static uint16_t seq=0;
static uint8_t mask=0, parts[4][6];
static uint32_t firstAt=0,lastComplete=0;
static uint16_t get16(const uint8_t *p){return uint16_t(p[0])|(uint16_t(p[1])<<8);}
static const char *lookup(uint8_t c,const char *const *a,unsigned n){return c<n?a[c]:"UNKNOWN";}
static void val(const uint8_t *p,double scale,int digits){uint16_t v=get16(p);if(v==65535)Serial.print("null");else Serial.print(v/scale,digits);}
static void publish(){
  const char *const classes[]={"INVALID","IDLE","NORMAL","ABNORMAL"};
  const char *const statuses[]={"IDLE","HEALTHY","WARNING","CRITICAL_INDEX","TRANSITION","INVALID","SENSOR_FAULT"};
  const char *const protections[]={"DISARMED","ARMED","TRIPPED"};
  const char *const reasons[]={"NONE","CRITICAL_INDEX","SENSOR_FAULT","STALE_DATA","MANUAL_STOP","TEST_TRIP"};
  uint8_t *s=parts[0],*h=parts[1],*v=parts[2],*t=parts[3];
  Serial.printf("{\"can_online\":true,\"window_seq\":%u,\"condition\":\"%s\",\"class_id\":%d,\"stable_class\":%d,\"health_status\":\"%s\",\"protection_state\":\"%s\",\"relay_mode\":\"%s\",\"trip_reason\":\"%s\",\"critical_count\":%u,\"health_index_pct\":",seq,lookup(s[0],classes,4),int(s[0])-1,int(s[1])-1,lookup(s[2],statuses,7),lookup(s[3]&3,protections,3),(s[3]&4)?"HARDWARE":"SIMULATION",lookup(s[4],reasons,6),s[5]);
  val(h,100,2);Serial.print(",\"severity_pct\":");val(h+2,100,2);Serial.print(",\"relative_performance_pct\":");val(h+4,100,2);
  Serial.print(",\"vib_rms_g\":");val(v,1000,3);Serial.print(",\"audio_rms\":");val(v+2,100000,5);Serial.print(",\"rms_x_g\":");val(v+4,1000,3);
  Serial.printf(",\"tx_queue_drops_mod65536\":%u}\n",get16(t+4));
  lastComplete=millis();online=true;
}
void setup(){Serial.begin(115200);twai_general_config_t g=TWAI_GENERAL_CONFIG_DEFAULT((gpio_num_t)CAN_TX,(gpio_num_t)CAN_RX,TWAI_MODE_NORMAL);g.rx_queue_len=32;twai_timing_config_t t=TWAI_TIMING_CONFIG_125KBITS();twai_filter_config_t f=TWAI_FILTER_CONFIG_ACCEPT_ALL();if(twai_driver_install(&g,&t,&f)!=ESP_OK){Serial.println("# CAN install failed");return;}if(twai_start()!=ESP_OK){twai_driver_uninstall();Serial.println("# CAN start failed");return;}ready=true;Serial.println("# CAN RX ready 125 kbps");Serial.println("{\"can_online\":false}");}
void loop(){
  if(!ready){delay(100);return;}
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
