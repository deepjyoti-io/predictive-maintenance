'use strict';
// Public live monitoring; distinct USB writer and shared demo passcode. No cloud start/reset.
const { timingSafeEqual, randomUUID } = require('node:crypto');
const LIMIT=1800, FRESH=6500;
const fields=['window_seq','condition','stable_class','health_status','health_index_pct','severity_pct','relative_performance_pct','vib_rms_g','audio_rms','rms_x_g','protection_state','relay_mode','trip_reason'];
function authorized(req,secret){const h=Buffer.from(typeof req.headers.authorization==='string'?req.headers.authorization:'');const expected=Buffer.from('Bearer '+(secret||''));return !!secret&&secret.length>=32&&h.length===expected.length&&timingSafeEqual(h,expected);}
function clean(d){
 if(!d||typeof d!=='object'||Array.isArray(d))return null;
 if(d.can_online===false)return {can_online:false,reason:'STALE_DATA'};
 if(d.can_online!==true||!Number.isInteger(d.window_seq)||d.window_seq<0||d.window_seq>65535)return null;
 const r={can_online:true};for(const k of fields)r[k]=d[k]??null;
 const enums={condition:['IDLE','NORMAL','ABNORMAL','INVALID'],stable_class:[-1,0,1,2],health_status:['IDLE','HEALTHY','WARNING','CRITICAL_INDEX','TRANSITION','INVALID','SENSOR_FAULT'],protection_state:['DISARMED','ARMED','TRIPPED'],relay_mode:['SIMULATION','HARDWARE'],trip_reason:['NONE','CRITICAL_INDEX','SENSOR_FAULT','STALE_DATA','MANUAL_STOP','TEST_TRIP','DEMO_TRIP']};
 for(const [k,a] of Object.entries(enums))if(!a.includes(r[k]))return null;
 for(const k of ['health_index_pct','severity_pct','relative_performance_pct','vib_rms_g','audio_rms','rms_x_g'])if(r[k]!==null&&(!Number.isFinite(r[k])||r[k]<0||r[k]>(k.endsWith('_pct')?100:10)))return null;
 if(r.stable_class<=0||['IDLE','TRANSITION','INVALID','SENSOR_FAULT'].includes(r.health_status))r.health_index_pct=r.severity_pct=r.relative_performance_pct=null;
 if(r.condition==='INVALID')r.vib_rms_g=r.audio_rms=r.rms_x_g=null;
 if(Number.isInteger(d.control_nonce)&&d.control_nonce>0&&d.control_nonce<4294967295){r.control_nonce=d.control_nonce;r.demo_ready=d.demo_ready===true;}else{r.control_nonce=null;r.demo_ready=false;}
 r.relay_gpio_level=d.relay_gpio_level===0||d.relay_gpio_level===1?d.relay_gpio_level:null;
 return r;
}
async function redis(command){const res=await fetch(process.env.UPSTASH_REDIS_REST_URL,{method:'POST',headers:{Authorization:'Bearer '+process.env.UPSTASH_REDIS_REST_TOKEN,'Content-Type':'application/json'},body:JSON.stringify(command),signal:AbortSignal.timeout(4000)});if(!res.ok)throw Error('Store unavailable');const j=await res.json();if(j.error)throw Error('Store error');return j.result;}
// Atomic ordering, replay rejection and bounded history. Offline markers update latest only.
const WRITE=`local old=redis.call('GET',KEYS[1]); local e=cjson.decode(ARGV[1]); if old then local o=cjson.decode(old); if e.captured_at<=o.captured_at then return {0,false} end end; local id=redis.call('INCR',KEYS[3]); e.id=id; local v=cjson.encode(e); redis.call('SET',KEYS[1],v); if e.record.can_online then redis.call('ZADD',KEYS[2],id,v); redis.call('ZREMRANGEBYRANK',KEYS[2],0,-tonumber(ARGV[2])-1); end; local cmd=redis.call('GET',KEYS[4]); if cmd then local c=cjson.decode(cmd); local r=e.record; if c.expires_at>=e.received_at and e.received_at-e.captured_at<=1500 and c.nonce==r.control_nonce and r.can_online and r.relay_mode=='HARDWARE' and r.demo_ready==true and r.protection_state=='ARMED' then redis.call('DEL',KEYS[4]); c.window_seq=r.window_seq; return {id,cjson.encode(c)} end; if c.nonce~=r.control_nonce or not r.can_online or not r.demo_ready then redis.call('DEL',KEYS[4]); end end; return {id,false}`;
// Save synthetic samples independently; only an explicit critical bench request can queue a stop-only command.
const DEMO=`local d=cjson.decode(ARGV[1]); local v=redis.call('GET',KEYS[1]); local queued=0; if d.bench_requested and d.health<=30 and v then local e=cjson.decode(v); local r=e.record; if d.ts-e.received_at<=6500 and d.ts-e.captured_at<=6500 and r.can_online and r.relay_mode=='HARDWARE' and r.demo_ready==true and r.protection_state=='ARMED' and type(r.control_nonce)=='number' then local c={op='DEMO_TRIP',health=d.health,nonce=r.control_nonce,expires_at=d.ts+5000}; if redis.call('SET',KEYS[2],cjson.encode(c),'NX','PX',5000) then queued=1 end end end; d.queued=queued==1; redis.call('LPUSH',KEYS[3],cjson.encode(d));redis.call('LTRIM',KEYS[3],0,99);return queued`;
const RATE=`local n=redis.call('INCR',KEYS[1]);if n==1 then redis.call('EXPIRE',KEYS[1],60) end;return n`;
const READ=`local latest=redis.call('GET',KEYS[1]); local rows=redis.call('ZRANGEBYSCORE',KEYS[2],'('..ARGV[1],'+inf','LIMIT',0,tonumber(ARGV[2])); return {latest or false,rows}`;
function demoAuthorized(req,secret){const a=Buffer.from(typeof req.headers.authorization==='string'?req.headers.authorization:'');const b=Buffer.from('Bearer '+(secret||''));return !!secret&&secret.length>=10&&a.length===b.length&&timingSafeEqual(a,b);}
function parse(v){return typeof v==='string'?JSON.parse(v):v;}
module.exports=async(req,res)=>{
 res.setHeader('Cache-Control','no-store, max-age=0');res.setHeader('X-Content-Type-Options','nosniff');
 if(!['GET','POST'].includes(req.method)){res.setHeader('Allow','GET, POST');return res.status(405).json({error:'Method not allowed'});}
 const write=req.method==='POST',device=process.env.DEVICE_ID;
 let body; if(write){try{body=typeof req.body==='string'?JSON.parse(req.body):req.body;}catch{return res.status(400).json({error:'Invalid JSON'});}}
 const demo=write&&['demo_auth','demo'].includes(body?.action);
 if(write&&!demo&&!authorized(req,process.env.DEVICE_WRITE_TOKEN))return res.status(401).json({error:'Unauthorized USB publisher'});
 if(!device||!/^[-A-Za-z0-9_]{3,64}$/.test(device)||!process.env.UPSTASH_REDIS_REST_URL||!process.env.UPSTASH_REDIS_REST_TOKEN)return res.status(503).json({error:'Cloud storage not configured'});
 const prefix='pulse:v2:{'+device+'}:',keys=[prefix+'latest',prefix+'history',prefix+'seq',prefix+'demo-command'];
 try{
  if(demo){
   if(!process.env.DEMO_UPLOAD_PASSCODE || process.env.DEMO_UPLOAD_PASSCODE.length<10)return res.status(503).json({error:'Demo passcode not configured'});
   const attempts=await redis(['EVAL',RATE,1,prefix+'demo-rate']);
   if(Number(attempts)>30)return res.status(429).json({error:'Demo rate limit; wait one minute'});
   if(!demoAuthorized(req,process.env.DEMO_UPLOAD_PASSCODE))return res.status(401).json({error:'Incorrect demo passcode'});
   if(body.action==='demo_auth')return res.status(200).json({authorized:true});
   const {health,vibration,audio,bench_requested}=body;
   if(!Number.isInteger(health)||health<0||health>100||!Number.isFinite(vibration)||vibration<0||vibration>10||!Number.isFinite(audio)||audio<0||audio>1||typeof bench_requested!=='boolean')return res.status(400).json({error:'Invalid demo values'});
   const sample={id:randomUUID(),ts:Date.now(),health,vibration,audio,bench_requested,source:'DEMO',status:health<=30?'CRITICAL_INDEX':health<80?'WARNING':'HEALTHY'};
   const queued=await redis(['EVAL',DEMO,3,keys[0],keys[3],prefix+'demo-history',JSON.stringify(sample)]);
   return res.status(200).json({sample:{...sample,queued:queued===1}});
  }
  if(write){
   if(!body||body.action!==undefined||body.device_id!==device)return res.status(403).json({error:'Wrong device ID'});
   const record=clean(body.record),captured=body.captured_at,now=Date.now();
   if(!record||!Number.isSafeInteger(captured)||Math.abs(now-captured)>10000)return res.status(400).json({error:'Invalid or old telemetry; check gateway clock'});
   const result=await redis(['EVAL',WRITE,4,...keys,JSON.stringify({record,received_at:now,captured_at:captured}),LIMIT]);
   if(!Array.isArray(result)||!result[0])return res.status(409).json({error:'Duplicate or out-of-order telemetry'});
   return res.status(200).json({ok:true,id:result[0],device_id:device,command:result[1]?parse(result[1]):null});
  }
  const raw=req.query?.after??'0';if(typeof raw!=='string'||!/^\d{1,16}$/.test(raw)||!Number.isSafeInteger(Number(raw)))return res.status(400).json({error:'Invalid cursor'});
  const [result,demos]=await Promise.all([redis(['EVAL',READ,2,...keys.slice(0,2),raw,LIMIT]),redis(['LRANGE',prefix+'demo-history',0,19])]);
  const latest=result[0]?parse(result[0]):null,history=(result[1]||[]).map(parse),now=Date.now();
  const live=!!(latest?.record?.can_online===true&&now-latest.received_at<=FRESH&&now-latest.captured_at<=FRESH);
  return res.status(200).json({device_id:device,latest,history,live,server_time:now,history_limit:LIMIT,demo_history:(demos||[]).map(parse)});
 }catch{return res.status(503).json({error:'Telemetry store unavailable'});}
};
