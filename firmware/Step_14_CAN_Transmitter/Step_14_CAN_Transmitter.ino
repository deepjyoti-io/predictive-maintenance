#include <Arduino.h>
#include <esp_system.h>
#include <driver/twai.h>
#include <Wire.h>
#include <driver/i2s_std.h>
#include <math.h>
#include <string.h>

// ==========================================
// PIN CONFIGURATION
// ==========================================

#define SDA_PIN 21
#define SCL_PIN 22

#define I2S_BCLK 14
#define I2S_WS   15
#define I2S_SD   32

#define ADXL_ADDRESS 0x53

// ==========================================
// SAMPLING CONFIGURATION
// ==========================================

#define ACCEL_RATE 400
#define AUDIO_RATE 16000
#define WINDOW_MS 2000
#define VIB_FFT 512
#define MIC_FFT 1024
const float VIB_FS = 407.7f; // measured estimate, not calibrated
const float VIB_HIGH_HZ = 100.0f;
const float MIC_HIGH_HZ = 2000.0f;

#define MAX_ACCEL_SAMPLES 1200

const float ACCEL_SCALE = 0.0039f;

// ==========================================
// GLOBAL VARIABLES
// ==========================================

i2s_chan_handle_t rxHandle = NULL;

int16_t accelX[MAX_ACCEL_SAMPLES];
int16_t accelY[MAX_ACCEL_SAMPLES];
int16_t accelZ[MAX_ACCEL_SAMPLES];

uint32_t accelCount = 0;
uint32_t audioCount = 0;

double audioSum = 0;
double audioSumSq = 0;
double audioPeak = 0;
uint32_t audioClipCount = 0;

uint32_t windowStart = 0;
uint32_t windowNumber = 0;

bool fifoFull = false;
bool accelBufferFull = false;
uint32_t i2cErrors = 0;
uint32_t audioErrors = 0;
uint32_t audioEmptyReads = 0;
volatile uint32_t audioOverflowTotal = 0;
uint32_t previousOverflowTotal = 0;
uint32_t windowOverflows = 0;

bool warmingUp = true;
uint32_t rateStart = 0;
uint32_t totalAccel = 0;
uint32_t totalAudio = 0;
uint32_t totalOverflows = 0;
uint32_t badWindows = 0;


// Shared FFT workspace; only the acquisition loop uses it.
static float re[MIC_FFT], im[MIC_FFT];
static float hannV[VIB_FFT], hannM[MIC_FFT];
static float micBlock[MIC_FFT], micPower[MIC_FFT/2+1];
static float vibPower[VIB_FFT/2+1];
static unsigned micFill=0, micBlocks=0, crossings=0, crossingPairs=0;
static double audioMin=1.0, audioMax=-1.0;

// In-place radix-2 FFT, forward transform.
void fft(unsigned n) {
  for (unsigned i=1,j=0; i<n; ++i) {
    unsigned bit=n>>1;
    for (; j & bit; bit>>=1) j ^= bit;
    j ^= bit;
    if (i<j) {
      float t=re[i]; re[i]=re[j]; re[j]=t;
      t=im[i]; im[i]=im[j]; im[j]=t;
    }
  }
  for (unsigned len=2; len<=n; len<<=1) {
    float a=-2.0f*PI/len, cr=cosf(a), ci=sinf(a);
    for (unsigned i=0; i<n; i+=len) {
      float wr=1, wi=0;
      for (unsigned j=0; j<len/2; ++j) {
        unsigned u=i+j, v=u+len/2;
        float tr=wr*re[v]-wi*im[v], ti=wr*im[v]+wi*re[v];
        re[v]=re[u]-tr; im[v]=im[u]-ti;
        re[u]+=tr; im[u]+=ti;
        float next=wr*cr-wi*ci;
        wi=wr*ci+wi*cr; wr=next;
      }
    }
  }
}
void addPower(unsigned n, float *power) {
  fft(n);
  for (unsigned k=1;k<=n/2;++k) {
    float weight=(k==n/2)?1.0f:2.0f;
    power[k]+=weight*(re[k]*re[k]+im[k]*im[k]);
  }
}
void processMicBlock() {
  double mean=0;
  for (unsigned i=0;i<MIC_FFT;++i) mean+=micBlock[i];
  mean/=MIC_FFT;
  for (unsigned i=0;i<MIC_FFT;++i) {
    float x=micBlock[i]-mean;
    if (i && ((x>=0)!=(micBlock[i-1]-mean>=0))) ++crossings;
    re[i]=x*hannM[i]; im[i]=0;
  }
  crossingPairs+=MIC_FFT-1;
  addPower(MIC_FFT,micPower);
  ++micBlocks;
  micFill=0;
}
void addVibSpectrum(const int16_t *axis, unsigned offset) {
  double mean=0;
  for (unsigned i=0;i<VIB_FFT;++i) mean+=axis[offset+i];
  mean/=VIB_FFT;
  for (unsigned i=0;i<VIB_FFT;++i) {
    re[i]=(axis[offset+i]-mean)*ACCEL_SCALE*hannV[i]; im[i]=0;
  }
  addPower(VIB_FFT,vibPower);
}
void spectrumStats(const float *p, unsigned n, float fs, float cutoff,
                   double &dominant, double &centroid, double &highRatio) {
  double total=0, weighted=0, high=0, peak=0;
  dominant=0;
  for (unsigned k=1;k<=n/2;++k) {
    double f=k*fs/n, e=p[k];
    total+=e; weighted+=f*e;
    if (f>=cutoff) high+=e;
    if (e>peak) { peak=e; dominant=f; }
  }
  centroid=total>0?weighted/total:0;
  highRatio=total>0?high/total:0;
}

// Called by the I2S driver if its receive queue overflows.
// Do not print or allocate memory inside this callback.
static bool IRAM_ATTR onAudioOverflow(i2s_chan_handle_t handle,
                                     i2s_event_data_t *event,
                                     void *userContext) {
  audioOverflowTotal++;
  return false;
}

// ==========================================
// ADXL345 REGISTER FUNCTIONS
// ==========================================

bool writeRegister(uint8_t reg, uint8_t value) {
  Wire.beginTransmission(ADXL_ADDRESS);
  Wire.write(reg);
  Wire.write(value);
  return Wire.endTransmission() == 0;
}

bool readRegisters(uint8_t reg,
                   uint8_t *buffer,
                   uint8_t length) {

  Wire.beginTransmission(ADXL_ADDRESS);
  Wire.write(reg);

  if (Wire.endTransmission(false) != 0) {
    return false;
  }

  if (Wire.requestFrom(
        (uint8_t)ADXL_ADDRESS, length) != length) {
    return false;
  }

  for (int i = 0; i < length; i++) {
    buffer[i] = Wire.read();
  }

  return true;
}

// ==========================================
// INITIALIZE ADXL345
// ==========================================

bool setupADXL345() {

  uint8_t deviceID;

  if (!readRegisters(0x00, &deviceID, 1)) {
    return false;
  }

  if (deviceID != 0xE5) {
    return false;
  }

  // Standby mode
  if (!writeRegister(0x2D, 0x00))
    return false;

  // Full resolution, +/- 4g range
  if (!writeRegister(0x31, 0x09))
    return false;

  // 400 Hz output data rate
  if (!writeRegister(0x2C, 0x0C))
    return false;

  // Reset FIFO
  if (!writeRegister(0x38, 0x00))
    return false;

  // FIFO stream mode
  if (!writeRegister(0x38, 0x80))
    return false;

  // Measurement mode
  if (!writeRegister(0x2D, 0x08))
    return false;

  return true;
}

// ==========================================
// INITIALIZE INMP441 MICROPHONE
// ==========================================

void setupMicrophone() {

  i2s_chan_config_t channelConfig =
      I2S_CHANNEL_DEFAULT_CONFIG(
        I2S_NUM_0, I2S_ROLE_MASTER);

  channelConfig.dma_desc_num = 16; // extra buffering for LCD and reporting

  ESP_ERROR_CHECK(
    i2s_new_channel(
      &channelConfig, NULL, &rxHandle)
  );

  i2s_std_config_t config = {};

  config.clk_cfg =
      I2S_STD_CLK_DEFAULT_CONFIG(AUDIO_RATE);

  config.slot_cfg =
      I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(
        I2S_DATA_BIT_WIDTH_32BIT,
        I2S_SLOT_MODE_STEREO);

  config.gpio_cfg.mclk = I2S_GPIO_UNUSED;
  config.gpio_cfg.bclk = (gpio_num_t)I2S_BCLK;
  config.gpio_cfg.ws   = (gpio_num_t)I2S_WS;
  config.gpio_cfg.dout = I2S_GPIO_UNUSED;
  config.gpio_cfg.din  = (gpio_num_t)I2S_SD;

  config.gpio_cfg.invert_flags.mclk_inv = false;
  config.gpio_cfg.invert_flags.bclk_inv = false;
  config.gpio_cfg.invert_flags.ws_inv   = false;

  ESP_ERROR_CHECK(
    i2s_channel_init_std_mode(
      rxHandle, &config)
  );

  i2s_event_callbacks_t callbacks = {};
  callbacks.on_recv_q_ovf = onAudioOverflow;
  ESP_ERROR_CHECK(i2s_channel_register_event_callback(
      rxHandle, &callbacks, NULL));

  ESP_ERROR_CHECK(
    i2s_channel_enable(rxHandle)
  );
}

// ==========================================
// COLLECT ACCELEROMETER DATA FROM FIFO
// ==========================================

void collectAcceleration() {

  uint8_t fifoStatus;

  if (!readRegisters(0x39, &fifoStatus, 1)) {
    i2cErrors++;
    return;
  }

  uint8_t samples = fifoStatus & 0x3F;

  if (samples >= 32) {
    fifoFull = true;
  }

  for (int i = 0; i < samples; i++) {

    uint8_t data[6];

    if (!readRegisters(0x32, data, 6)) {
      i2cErrors++;
      break;
    }

    int16_t x =
      (int16_t)((uint16_t)data[1] << 8 | data[0]);

    int16_t y =
      (int16_t)((uint16_t)data[3] << 8 | data[2]);

    int16_t z =
      (int16_t)((uint16_t)data[5] << 8 | data[4]);

    if (accelCount < MAX_ACCEL_SAMPLES) {

      accelX[accelCount] = x;
      accelY[accelCount] = y;
      accelZ[accelCount] = z;

      accelCount++;

    } else {
      accelBufferFull = true;
    }
  }
}

// ==========================================
// COLLECT MICROPHONE DATA
// ==========================================

void collectAudio() {

  // 64 stereo frames, 32-bit per channel
  int32_t audioBuffer[128];

  size_t bytesRead = 0;

  esp_err_t result = i2s_channel_read(
    rxHandle,
    audioBuffer,
    sizeof(audioBuffer),
    &bytesRead,
    5
  );

  if (result != ESP_OK &&
      result != ESP_ERR_TIMEOUT) {

    audioErrors++;
    return;
  }

  if (bytesRead == 0) {
    audioEmptyReads++;
    return;
  }
  if (bytesRead % 8 != 0) {
    audioErrors++;
  }
  int frames = bytesRead / 8;

  for (int i = 0; i < frames; i++) {

    // INMP441 L/R connected to GND:
    // use left channel of stereo frame

    int32_t raw = audioBuffer[i * 2];

    double sample = raw / 2147483648.0;

    double absoluteSample = fabs(sample);

    if (absoluteSample > audioPeak) {
      audioPeak = absoluteSample;
    }

    if (absoluteSample >= 0.98) {
      audioClipCount++;
    }

    audioMin=fmin(audioMin,sample);
    audioMax=fmax(audioMax,sample);
    micBlock[micFill++]=(float)sample;
    if (micFill==MIC_FFT) processMicBlock();
    audioSum += sample;
    audioSumSq += sample * sample;

    audioCount++;
  }
}

// Step 10: learned model exported from Step 9 (not hand-tuned).
// Match training CSV precision, then sklearn's float32 input conversion.
int predictCondition(double rmsX, double audioRMS) {
  const float x = (float)(round(rmsX * 1e6) / 1e6);
  const float a = (float)(round(audioRMS * 1e8) / 1e8);
  if ((double)x <= 0.1254460010677576) return 0;
  if ((double)a <= 0.07255011424422264) return 1;
  return 2;
}
const char* conditionName(int c) {
  switch (c) { case 0: return "IDLE"; case 1: return "NORMAL";
    case 2: return "ABNORMAL"; default: return "INVALID"; }
}

// ==========================================
// CALCULATE AND PRINT SENSOR RESULTS
// ==========================================


// STEP 11: prototype condition indices, not calibrated physical health or RUL.
static const double V_MED = 1.2440565000, A_MED = 0.0538226450;
static const double V_Q95 = 1.2910628000, A_Q95 = 0.0606418325;
static const double V_REF = 1.5247755000, A_REF = 0.0829257950;
static int stableClass=-1, pendingClass=-1;
static unsigned pendingCount=0, invalidCount=0;
static bool haveHealth=false;
static double smoothHealth=0, smoothPerf=0;
static const unsigned TREND_N=60;
static double trendH[TREND_N], trendT[TREND_N];
static unsigned trendCount=0, trendNext=0;
static uint32_t trendStart=0;
static void clearTrend() { trendCount=trendNext=0; trendStart=millis(); }
static double clamp01(double x) { return fmax(0.0,fmin(1.0,x)); }
// STEP 12: bench protection only. Verify polarity and contacts with motor supply disconnected.
static constexpr int RELAY_PIN=26;
static constexpr bool RELAY_OUTPUT_ENABLED=true; // verify with motor supply disconnected before use
static constexpr bool RELAY_ACTIVE_LOW=true; // requested active-high: HIGH energizes, LOW releases
static constexpr uint32_t GRACE_MS=10000;
static bool armed=false, tripped=false;
static const char *tripReason="NONE";
static uint32_t armedAt=0, lastReport=0;
static unsigned criticalCount=0;
static bool idleReady=false;
static uint32_t controlNonce=0, permitAt=0;
static bool startPermit=false;
static void renewNonce(){ do {controlNonce=esp_random();} while(!controlNonce || controlNonce==0xffffffffUL); }
static bool freshIdle(){return idleReady && (uint32_t)(millis()-lastReport)<3000;}
static bool remoteStartReady(){return RELAY_OUTPUT_ENABLED && startPermit && (uint32_t)(millis()-permitAt)<60000 && !armed && !tripped && freshIdle();}
static char commandBuffer[16];
static unsigned commandLen=0;
static bool commandOverflow=false;
static uint8_t lcdAddr=0;
static bool lcdOK=false;
static char lcdOld[2][17]={{0},{0}};
static char lcdTarget[2][17]={{0},{0}};
static uint32_t lcdLastService=0;
static void relayWrite(bool on) {
  if(RELAY_OUTPUT_ENABLED) digitalWrite(RELAY_PIN,(on==RELAY_ACTIVE_LOW)?LOW:HIGH);
}
static void trip(const char *why) {
  relayWrite(false); armed=false; startPermit=false; renewNonce(); tripped=true; tripReason=why; criticalCount=0;
}
static void protectionUpdate(int confirmed,const char *status) {
  lastReport=millis();
  idleReady=confirmed==0 && strcmp(status,"IDLE")==0;
  if(startPermit && !idleReady){startPermit=false;renewNonce();}
  if(!armed) { criticalCount=0; return; }
  if(strcmp(status,"SENSOR_FAULT")==0) { trip("SENSOR_FAULT"); return; }
  if((uint32_t)(millis()-armedAt)<GRACE_MS) { criticalCount=0; return; }
  if(strcmp(status,"CRITICAL_INDEX")==0) { if(++criticalCount>=3) trip("CRITICAL_INDEX"); }
  else criticalCount=0;
}
static void serviceCommands() {
  if(armed && (uint32_t)(millis()-lastReport)>6500) trip("STALE_DATA");
  if(startPermit && (uint32_t)(millis()-permitAt)>=60000){startPermit=false;renewNonce();}
  while(Serial.available()) {
    char ch=Serial.read();
    if(ch!='\r' && ch!='\n') {
      if(commandLen<sizeof(commandBuffer)-1) commandBuffer[commandLen++]=ch;
      else commandOverflow=true;
      continue;
    }
    if(commandLen==0 && !commandOverflow) continue;
    char c=(commandLen==1 && !commandOverflow)?commandBuffer[0]:'?';
    commandLen=0; commandOverflow=false;
    if(c=='S'||c=='s') { trip("MANUAL_STOP"); Serial.println("# STOP latched"); }
    else if(c=='E'||c=='e') { if(RELAY_OUTPUT_ENABLED && !armed && !tripped && freshIdle()){startPermit=true; permitAt=millis(); renewNonce(); Serial.println("# One dashboard START enabled for 60s");} else Serial.println("# Enable denied: fresh idle and no trip required"); }
    else if(c=='D'||c=='d') {startPermit=false;renewNonce(); Serial.println("# Dashboard START disabled");}
    else if(c=='T'||c=='t') { trip("TEST_TRIP"); Serial.println("# TEST trip latched"); }
    else if(c=='R'||c=='r') {
      if(!armed && idleReady && (uint32_t)(millis()-lastReport)<3000) { tripped=false; startPermit=false; renewNonce(); tripReason="NONE"; Serial.println("# RESET: disarmed"); }
      else Serial.println("# RESET denied: confirmed fresh idle required");
    } else if(c=='A'||c=='a') {
      if(!armed && !tripped && idleReady && (uint32_t)(millis()-lastReport)<3000) {
        startPermit=false; renewNonce(); armed=true; armedAt=millis(); criticalCount=0; relayWrite(true);
        Serial.println(RELAY_OUTPUT_ENABLED?"# ARMED: motor supply enabled":"# ARMED: simulation only");
      } else Serial.println("# ARM denied: fresh confirmed idle and no latch required");
    } else Serial.println("# Commands: A local arm, S stop, R reset, T test trip, E enable dashboard start, D disable");
  }
}
// Common PCF8574 backpack map: P0 RS, P1 RW, P2 E, P3 backlight, P4-P7 data.
static bool lcdPort(uint8_t b) {
  Wire.beginTransmission(lcdAddr); Wire.write(b|0x08);
  if(Wire.endTransmission()!=0) { lcdOK=false; return false; } return true;
}
static void lcdNibble(uint8_t b) {
  if(!lcdOK) return;
  // Batch the E pulse in one I2C transaction to minimize acquisition delay.
  Wire.beginTransmission(lcdAddr); Wire.write(b|0x08); Wire.write(b|0x0C); Wire.write(b|0x08);
  if(Wire.endTransmission()!=0) lcdOK=false;
}
static void lcdByte(uint8_t b,bool rs=false) {
  lcdNibble((b&0xF0)|(rs?1:0)); lcdNibble((b<<4)|(rs?1:0));
}
static void lcdLine(unsigned row,const char *s) {
  if(!lcdOK) return;
  char buf[17]; snprintf(buf,sizeof(buf),"%-16.16s",s);
  if(strcmp(buf,lcdOld[row])==0) return;
  lcdByte(row?0xC0:0x80);
  for(unsigned i=0;i<16 && lcdOK;++i) lcdByte(buf[i],true);
  if(lcdOK) memcpy(lcdOld[row],buf,17);
}
static void lcdInit() {
  const uint8_t addresses[]={0x27,0x3F};
  for(uint8_t a: addresses) { Wire.beginTransmission(a); if(Wire.endTransmission()==0){lcdAddr=a;break;} }
  if(!lcdAddr) { Serial.println("# LCD not found at 0x27/0x3F"); return; }
  lcdOK=true; lcdPort(0); delay(50);
  lcdNibble(0x30); delay(5); lcdNibble(0x30); delay(5); lcdNibble(0x30); delay(1); lcdNibble(0x20);
  lcdByte(0x28); lcdByte(0x08); lcdByte(0x01); delay(2); lcdByte(0x06); lcdByte(0x0C);
  lcdLine(0,"EDGE AI MONITOR"); lcdLine(1,"DISARMED");
  Serial.printf("# LCD address=0x%02X status=%s\n",lcdAddr,lcdOK?"OK":"ERROR");
}
static void lcdUpdate(const char *status,double health,double severity,double perf,double vib,double audio) {
  char a[32],b[32];
  if(tripped) { snprintf(a,sizeof(a),RELAY_OUTPUT_ENABLED?"TRIP: MOTOR OFF":"SIM TRIP"); snprintf(b,sizeof(b),"%s",tripReason); }
  else if(health<0) { snprintf(a,sizeof(a),"%s",status); snprintf(b,sizeof(b),"%s",armed?(RELAY_OUTPUT_ENABLED?"ARMED":"SIM ARMED"):"DISARMED"); }
  else if((windowNumber/3)%3==0) { snprintf(a,sizeof(a),"%s %s",status,armed?(RELAY_OUTPUT_ENABLED?"ARM":"SIM"):"OFF"); snprintf(b,sizeof(b),"Health %5.1f%%",health); }
  else if((windowNumber/3)%3==1) { snprintf(a,sizeof(a),"Severity %4.1f%%",severity); snprintf(b,sizeof(b),"Perf %7.1f%%",perf); }
  else { snprintf(a,sizeof(a),"Vib %6.3f g",vib); snprintf(b,sizeof(b),"Audio %8.5f",audio); }
  // Queue only; no I2C display writes at the measurement boundary.
  snprintf(lcdTarget[0],17,"%-16.16s",a);
  snprintf(lcdTarget[1],17,"%-16.16s",b);
}

// Service at most one changed character, after acquisition, every 10 ms.
// Set DDRAM address explicitly so partial updates cannot lose cursor position.
static void lcdService() {
  if(!lcdOK || !lcdTarget[0][0]) return;
  uint32_t now=millis();
  if((uint32_t)(now-lcdLastService)<10) return;
  lcdLastService=now;
  for(unsigned row=0;row<2;++row) {
    for(unsigned col=0;col<16;++col) {
      if(lcdOld[row][col]==lcdTarget[row][col]) continue;
      lcdByte((row?0xC0:0x80)+col);
      lcdByte((uint8_t)lcdTarget[row][col],true);
      if(lcdOK) lcdOld[row][col]=lcdTarget[row][col];
      return;
    }
  }
}


// Step 14: telemetry and bounded owner control, Classical CAN, standard identifiers.
static bool canReady=false;
static uint32_t canQueueDrops=0;
static void canInit() {
  twai_general_config_t g=TWAI_GENERAL_CONFIG_DEFAULT(GPIO_NUM_5,GPIO_NUM_4,TWAI_MODE_NORMAL);
  g.tx_queue_len=8; g.rx_queue_len=8;
  twai_timing_config_t t=TWAI_TIMING_CONFIG_125KBITS();
  twai_filter_config_t f=TWAI_FILTER_CONFIG_ACCEPT_ALL();
  if(twai_driver_install(&g,&t,&f)!=ESP_OK) {Serial.println("# CAN install failed"); return;}
  if(twai_start()!=ESP_OK) {twai_driver_uninstall(); Serial.println("# CAN start failed"); return;}
  canReady=true; Serial.println("# CAN ready 125 kbps TX5 RX4");
}
static void canService() {
  if(!canReady) return;
  twai_status_info_t st={};
  if(twai_get_status_info(&st)!=ESP_OK) return;
  if(st.state==TWAI_STATE_BUS_OFF) twai_initiate_recovery();
  else if(st.state==TWAI_STATE_STOPPED) twai_start();
  // A command must refer to the latest measurement and current one-shot session.
  twai_message_t m={}; for(int i=0;i<4 && twai_receive(&m,0)==ESP_OK;++i) {
    if(m.extd || m.rtr || m.identifier!=0x310 || m.data_length_code!=8 || m.data[7]!=0xA7) continue;
    uint32_t nonce=0; for(unsigned j=0;j<4;j++) nonce|=(uint32_t)m.data[j]<<(8*j);
    uint16_t seq=(uint16_t)m.data[4]|((uint16_t)m.data[5]<<8);
    if(nonce!=controlNonce || seq!=(uint16_t)windowNumber || (uint32_t)(millis()-lastReport)>=2500 || !RELAY_OUTPUT_ENABLED) continue;
    if(m.data[6]==1 && remoteStartReady()) {
      startPermit=false; renewNonce(); armed=true; armedAt=millis(); criticalCount=0; relayWrite(true);
      Serial.println("# Dashboard START accepted");
    } else if(m.data[6]==2) {
      relayWrite(false); armed=false; startPermit=false; renewNonce(); criticalCount=0;
      // Ordinary operator OFF does not clear any pre-existing protective latch.
      Serial.println("# Dashboard STOP accepted");
    }
  }
}
static uint16_t canValue(double v,double scale) {
  if(!isfinite(v)||v<0||v*scale>65534.0) return 65535;
  return (uint16_t)lround(v*scale);
}
static void canPut(uint8_t *p,uint16_t v) {p[0]=v&255;p[1]=v>>8;}
static void canFrame(uint32_t id,const uint8_t *payload) {
  if(!canReady) return;
  twai_message_t m={}; m.identifier=id; m.data_length_code=8;
  m.ss=1; // single shot: avoid indefinitely retrying old telemetry
  canPut(m.data,(uint16_t)windowNumber); memcpy(m.data+2,payload,6);
  if(twai_transmit(&m,0)!=ESP_OK) ++canQueueDrops;
}
static uint8_t canCode(const char *s,const char *const *names,unsigned n) {
  for(unsigned i=0;i<n;++i) if(strcmp(s,names[i])==0) return i;
  return 255;
}
static void canPublish(int raw,int confirmed,const char *status,double health,double severity,double perf,double vib,double audio,double rx) {
  const char *const statuses[]={"IDLE","HEALTHY","WARNING","CRITICAL_INDEX","TRANSITION","INVALID","SENSOR_FAULT"};
  const char *const reasons[]={"NONE","CRITICAL_INDEX","SENSOR_FAULT","STALE_DATA","MANUAL_STOP","TEST_TRIP"};
  uint8_t b[6]={uint8_t(raw+1),uint8_t(confirmed+1),canCode(status,statuses,7),uint8_t((tripped?2:armed?1:0)|(RELAY_OUTPUT_ENABLED?4:0)|(remoteStartReady()?8:0)),canCode(tripReason,reasons,6),uint8_t(criticalCount>255?255:criticalCount)};
  canFrame(0x301,b);
  canPut(b,canValue(health,100));canPut(b+2,canValue(severity,100));canPut(b+4,canValue(perf,100));canFrame(0x302,b);
  canPut(b,canValue(raw<0?-1:vib,1000));canPut(b+2,canValue(raw<0?-1:audio,100000));canPut(b+4,canValue(raw<0?-1:rx,1000));canFrame(0x303,b);
  for(unsigned j=0;j<4;j++) b[j]=(uint8_t)(controlNonce>>(8*j)); canPut(b+4,(uint16_t)canQueueDrops);canFrame(0x304,b);
}

static void monitorCondition(int raw, double vib, double audio, double rx) {
  const char *status="TRANSITION";
  double health=-1, severity=-1, perf=-1, proxy=-1, r2=-1;
  if(raw<0) {
    ++invalidCount; pendingCount=0; pendingClass=-1; stableClass=-1;
    haveHealth=false; clearTrend();
    status=invalidCount>=3?"SENSOR_FAULT":"INVALID";
  } else {
    invalidCount=0;
    if(raw!=pendingClass) { pendingClass=raw; pendingCount=1; }
    else if(pendingCount<3) ++pendingCount;
    if(pendingCount>=3 && stableClass!=raw) {
      stableClass=raw; haveHealth=false; clearTrend();
    }
    if(pendingCount<3) { haveHealth=false; clearTrend(); }
    else if(stableClass==0) { status="IDLE"; haveHealth=false; clearTrend(); }
    else {
      double dv=fmax(0.0,(vib-V_Q95)/(V_REF-V_Q95));
      double da=fmax(0.0,(audio-A_Q95)/(A_REF-A_Q95));
      double h=100.0*(1.0-clamp01((dv+da)/4.0));
      double p=100.0/(0.5*fmax(1.0,vib/V_MED)+0.5*fmax(1.0,audio/A_MED));
      if(!haveHealth) { smoothHealth=h; smoothPerf=p; haveHealth=true; }
      else { smoothHealth=0.25*h+0.75*smoothHealth; smoothPerf=0.25*p+0.75*smoothPerf; }
      health=smoothHealth; severity=100.0-health; perf=smoothPerf;
      status=health<=30?"CRITICAL_INDEX":(health<80 || stableClass==2)?"WARNING":"HEALTHY";
      // Least-squares trend over 60 consecutive valid confirmed running windows.
      if(trendCount==0) trendStart=millis();
      trendT[trendNext]=(uint32_t)(millis()-trendStart)/1000.0;
      trendH[trendNext]=health; trendNext=(trendNext+1)%TREND_N;
      if(trendCount<TREND_N) ++trendCount;
      if(trendCount==TREND_N && health>30) {
        double mt=0,mh=0; for(unsigned i=0;i<TREND_N;i++){mt+=trendT[i];mh+=trendH[i];}
        mt/=TREND_N; mh/=TREND_N;
        double xx=0,xy=0,yy=0;
        for(unsigned i=0;i<TREND_N;i++){double x=trendT[i]-mt,y=trendH[i]-mh;xx+=x*x;xy+=x*y;yy+=y*y;}
        if(xx>0 && yy>1e-6) {
          double slope=xy/xx; r2=clamp01(xy*xy/(xx*yy));
          if(slope<=-0.01 && r2>=0.7) proxy=(health-30)/(-slope)/60.0;
        }
      }
      if(health<=30) proxy=0; // index threshold already reached, NOT failure
    }
  }
  protectionUpdate((raw>=0 && pendingCount>=3)?stableClass:-1,status);
  Serial.printf("%d,%s,", (raw>=0 && pendingCount>=3)?stableClass:-1,status);
  if(health<0) Serial.print("NA,NA,NA,"); else Serial.printf("%.2f,%.2f,%.2f,",health,severity,perf);
  Serial.printf("%s,%s,%s,%u\n", tripped?"TRIPPED":armed?"ARMED":"DISARMED", RELAY_OUTPUT_ENABLED?"HARDWARE":"SIMULATION",tripReason,criticalCount);
  lcdUpdate(status,health,severity,perf,vib,audio);
  canPublish(raw,(raw>=0 && pendingCount>=3)?stableClass:-1,status,health,severity,perf,vib,audio,rx);
}

void processWindow(float elapsedSeconds) {
  ++windowNumber;
  if (accelCount<VIB_FFT || audioCount==0 || micBlocks==0) {
    Serial.printf("%lu,INVALID,-1,NA,NA,NA,NA,NA,NA,0,NA,NA,NA,%lu,%lu,NA,NA,",(unsigned long)windowNumber,(unsigned long)accelCount,(unsigned long)audioCount);
    monitorCondition(-1,0,0,0);
    return;
  }
  double mx=0,my=0,mz=0;
  for (unsigned i=0;i<accelCount;++i) {
    mx+=accelX[i]*ACCEL_SCALE; my+=accelY[i]*ACCEL_SCALE; mz+=accelZ[i]*ACCEL_SCALE;
  }
  mx/=accelCount; my/=accelCount; mz/=accelCount;
  double sx=0,sy=0,sz=0,y4=0,peak=0;
  double lo[3]={1e9,1e9,1e9}, hi[3]={-1e9,-1e9,-1e9};
  unsigned nearLimit=0;
  for (unsigned i=0;i<accelCount;++i) {
    double raw[3]={accelX[i]*ACCEL_SCALE,accelY[i]*ACCEL_SCALE,accelZ[i]*ACCEL_SCALE};
    if (fabs(raw[0])>=3.8 || fabs(raw[1])>=3.8 || fabs(raw[2])>=3.8) ++nearLimit;
    double x=raw[0]-mx,y=raw[1]-my,z=raw[2]-mz;
    sx+=x*x; sy+=y*y; sz+=z*z; y4+=y*y*y*y;
    peak=fmax(peak,sqrt(x*x+y*y+z*z));
    for (unsigned j=0;j<3;++j) {lo[j]=fmin(lo[j],raw[j]); hi[j]=fmax(hi[j],raw[j]);}
  }
  double rx=sqrt(sx/accelCount), ry=sqrt(sy/accelCount), rz=sqrt(sz/accelCount);
  double vr=sqrt(rx*rx+ry*ry+rz*rz);
  double pp=fmax(hi[0]-lo[0],fmax(hi[1]-lo[1],hi[2]-lo[2]));
  double kurt=ry>1e-9?(y4/accelCount)/pow(ry,4):0;
  memset(vibPower,0,sizeof(vibPower));
  // First and last 512-sample blocks; pool power over X,Y,Z.
  const int16_t *axes[]={accelX,accelY,accelZ};
  for (unsigned j=0;j<3;++j) {
    addVibSpectrum(axes[j],0);
    if (accelCount>VIB_FFT) addVibSpectrum(axes[j],accelCount-VIB_FFT);
  }
  double vd,vc,vh,ad,ac,ah;
  spectrumStats(vibPower,VIB_FFT,VIB_FS,VIB_HIGH_HZ,vd,vc,vh);
  spectrumStats(micPower,MIC_FFT,AUDIO_RATE,MIC_HIGH_HZ,ad,ac,ah);
  double am=audioSum/audioCount;
  double ar=sqrt(fmax(0.0,audioSumSq/audioCount-am*am));
  double ap=fmax(fabs(audioMin-am),fabs(audioMax-am));
  double db=20*log10(fmax(ar,1e-9));
  double af=accelCount/elapsedSeconds, mf=audioCount/elapsedSeconds;
  bool valid=!(fifoFull || accelBufferFull || i2cErrors || audioErrors || windowOverflows || nearLimit || audioClipCount)
    && af>=395 && af<=420 && mf>=15500 && mf<=16500 && micBlocks>=30;
  // Never classify an invalid acquisition window.
  valid = valid && isfinite(rx) && isfinite(ar) && isfinite(vr);
  int predicted = -1;
  uint32_t inferenceUs = 0;
  if (valid) {
    uint32_t start = micros();
    predicted = predictCondition(rx, ar);
    inferenceUs = micros() - start;
  }
  Serial.printf("%lu,%s,%d,%.6f,%.8f,%.6f,%.2f,%.2f,%.2f,%u,%lu,%lu,%lu,%lu,%lu,%u,%lu,",
    (unsigned long)windowNumber,conditionName(predicted),predicted,
    rx,ar,vr,db,af,mf,(unsigned)valid,(unsigned long)i2cErrors,
    (unsigned long)audioErrors,(unsigned long)windowOverflows,
    (unsigned long)accelCount,(unsigned long)audioCount,
    (unsigned)(fifoFull || accelBufferFull || nearLimit || audioClipCount),
    (unsigned long)inferenceUs);
  monitorCondition(predicted,vr,ar,rx);
}

// ==========================================
// RESET MEASUREMENT WINDOW
// ==========================================

void resetWindow(uint32_t boundary) {

  accelCount = 0;
  audioCount = 0;

  audioSum = 0;
  audioSumSq = 0;
  audioMin=1.0; audioMax=-1.0;
  micFill=micBlocks=crossings=crossingPairs=0;
  memset(micPower,0,sizeof(micPower));
  
  audioPeak = 0;
  audioClipCount = 0;
  
  fifoFull = false;
  accelBufferFull = false;

  i2cErrors = 0;
  audioErrors = 0;

  audioEmptyReads = 0;
  windowOverflows = 0;
  windowStart = boundary;
}

// ==========================================
// MAIN SETUP
// ==========================================

void setup() {

  if(RELAY_OUTPUT_ENABLED) { digitalWrite(RELAY_PIN,RELAY_ACTIVE_LOW?HIGH:LOW); pinMode(RELAY_PIN,OUTPUT); relayWrite(false); }
  Serial.setTxBufferSize(2048);
  Serial.begin(115200);

  delay(1000);

  Serial.println();
  Serial.println("EDGE AI PREDICTIVE MAINTENANCE");
  Serial.println("STEP 14: CAN TX + MONITORING");

  // Shared I2C bus with LCD
  Wire.begin(SDA_PIN, SCL_PIN);
  Wire.setClock(100000);
  Wire.setTimeOut(10);
  lcdInit();
  Serial.println("# Commands: A local arm, S stop, R reset, T test trip, E enable dashboard start, D disable");

  for (unsigned i=0;i<VIB_FFT;++i) hannV[i]=0.5f-0.5f*cosf(2*PI*i/(VIB_FFT-1));
  for (unsigned i=0;i<MIC_FFT;++i) hannM[i]=0.5f-0.5f*cosf(2*PI*i/(MIC_FFT-1));

  // Initialize ADXL345

  if (!setupADXL345()) {

    Serial.println("ERROR: ADXL345 not detected");

    while (true) {
      delay(1000);
    }
  }

  Serial.println("ADXL345 initialized");

  // Initialize microphone

  renewNonce();
  canInit();
  setupMicrophone();

  Serial.println("INMP441 I2S initialized");

  // Keep motor supply disconnected for initial tests. CAN telemetry and guarded operator commands active.

  Serial.println("Sampling started");

  Serial.println("Window,Condition,Class_ID,RMS_X,Audio_RMS,Vib_RMS,Audio_dBFS,Accel_Hz,Audio_Hz,Valid,I2C_Errors,Audio_Errors,I2S_Overflows,Accel_Samples,Audio_Samples,Limit_Flag,Inference_us,Stable_Class,Health_Status,Health_Index_pct,Severity_pct,Relative_Performance_pct,Protection_State,Relay_Mode,Trip_Reason,Critical_Count");

  previousOverflowTotal = audioOverflowTotal;
  resetWindow(millis());
}

// ==========================================
// MAIN LOOP
// ==========================================

void loop() {
  serviceCommands();
  canService();
  collectAcceleration();
  collectAudio();

  // Capture the boundary BEFORE processing/printing. The next window
  // starts at this same boundary, so no wall-clock time is omitted.
  uint32_t boundary = millis();
  uint32_t elapsed = boundary - windowStart;
  if (elapsed < WINDOW_MS) { lcdService(); return; }

  uint32_t overflowSnapshot = audioOverflowTotal;
  windowOverflows = overflowSnapshot - previousOverflowTotal;
  previousOverflowTotal = overflowSnapshot;

  // Discard the first window to reduce initialization/backlog effects.
  if (warmingUp) {
    warmingUp = false;
    rateStart = boundary;
    Serial.println("Warm-up window discarded");
    resetWindow(boundary);
    return;
  }

  totalAccel += accelCount;
  totalAudio += audioCount;
  totalOverflows += windowOverflows;
  if (fifoFull || accelBufferFull || i2cErrors || audioErrors ||
      windowOverflows || accelCount == 0 || audioCount == 0) {
    badWindows++;
  }

  processWindow(elapsed / 1000.0f);

  // Count all samples against the same continuous wall-clock interval.
  uint32_t rateElapsed = boundary - rateStart;
  if (rateElapsed >= 30000) {
    double seconds = rateElapsed / 1000.0;
    Serial.printf(" # LONG TERM RATE: Accel=%.2f Hz Audio=%.2f Hz "
                  "AcquisitionBadWindows=%lu I2SOverflows=%lu\n",
                  totalAccel / seconds, totalAudio / seconds,
                  (unsigned long)badWindows,
                  (unsigned long)totalOverflows);
    rateStart = boundary;
    totalAccel = 0;
    totalAudio = 0;
    totalOverflows = 0;
    badWindows = 0;
  }

  resetWindow(boundary);
}
