"""Owner-only USB UART publisher. No wireless ESP32. Guarded relay commands only; no fabricated samples."""
import argparse, getpass, json, os, queue, threading, time, urllib.request, urllib.error, urllib.parse
import serial

class NoRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        return None

def now_ms(): return int(time.time()*1000)

def main():
    ap=argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--port',required=True)
    ap.add_argument('--url',required=True,help='https://your-project.vercel.app/api/telemetry')
    ap.add_argument('--device-id',required=True)
    a=ap.parse_args()
    url=urllib.parse.urlsplit(a.url)
    if url.scheme!='https' or not url.hostname or url.username or url.password or url.path!='/api/telemetry' or url.query or url.fragment:
        ap.error('Use the exact HTTPS /api/telemetry endpoint')
    token=os.environ.get('DEVICE_WRITE_TOKEN') or getpass.getpass('Private publishing token (hidden): ')
    if len(token)<32: ap.error('Publishing token must contain at least 32 characters')
    opener=urllib.request.build_opener(NoRedirect())
    updates=queue.Queue(maxsize=1); commands=queue.Queue(maxsize=1); stopped=threading.Event()
    def enqueue(record):
        item={'device_id':a.device_id,'record':record,'captured_at':now_ms()}
        try: updates.put_nowait(item)
        except queue.Full:
            try: updates.get_nowait()
            except queue.Empty: pass
            print('Cloud queue busy; replaced an unsent record (gap possible).',flush=True)
            updates.put_nowait(item)
    def worker():
        while not stopped.is_set():
            try: item=updates.get(timeout=.5)
            except queue.Empty: continue
            if now_ms()-item['captured_at']>5000: continue
            try:
                req=urllib.request.Request(a.url,data=json.dumps(item,allow_nan=False).encode(),headers={'Authorization':'Bearer '+token,'Content-Type':'application/json'},method='POST')
                with opener.open(req,timeout=4) as res:
                    result=json.loads(res.read().decode('utf-8'))
                    print('Published',res.status,item['record'].get('window_seq','offline'),flush=True)
                    cmd=result.get('command')
                    if isinstance(cmd,dict) and cmd.get('op') in ('START','STOP') and cmd.get('nonce')==item['record'].get('control_nonce') and cmd.get('window_seq')==item['record'].get('window_seq'):
                        try: commands.put_nowait((cmd,item['captured_at']))
                        except queue.Full: print('Command dropped: pending local command',flush=True)
            except urllib.error.HTTPError as exc:
                print('Upload rejected: HTTP',exc.code,'(check device ID/token/configuration/clock)',flush=True)
                if exc.code in (401,403): stopped.set()
            except Exception as exc: print('Upload failed:',type(exc).__name__,flush=True)
    thread=threading.Thread(target=worker,daemon=True);thread.start()
    try:
        with serial.Serial(a.port,115200,timeout=.1,write_timeout=.2) as port:
            port.reset_input_buffer()
            print('USB UART',a.port,'at 115200 · device',a.device_id,'· Ctrl+C to stop.',flush=True)
            buffer=b'';last=time.monotonic();online=False;latest_record=None
            while not stopped.is_set():
                chunk=port.read(min(4096,port.in_waiting or 1));buffer+=chunk
                if len(buffer)>16384 and b'\n' not in buffer: buffer=b''
                while b'\n' in buffer:
                    line,buffer=buffer.split(b'\n',1)
                    try: record=json.loads(line.decode('utf-8'))
                    except (UnicodeError,ValueError): continue
                    if not isinstance(record,dict) or not isinstance(record.get('can_online'),bool): continue
                    last=time.monotonic();online=record['can_online'];latest_record=record;enqueue(record)
                try: cmd,captured=commands.get_nowait()
                except queue.Empty: cmd=None
                if cmd:
                    # The receiver and TX independently reject old sequence/session commands.
                    r=latest_record or {}; age=now_ms()-captured
                    if online and 0<=age<1500 and now_ms()<cmd.get('expires_at',0) and r.get('control_nonce')==cmd.get('nonce') and r.get('window_seq')==cmd.get('window_seq') and r.get('relay_mode')=='HARDWARE' and ((cmd['op']=='START' and r.get('remote_start_ready') is True and r.get('protection_state')=='DISARMED') or (cmd['op']=='STOP' and r.get('protection_state')=='ARMED')):
                        port.write(f"CTRL {cmd['nonce']} {cmd['window_seq']} {1 if cmd['op']=='START' else 2}\n".encode('ascii'))
                        print('Relay command forwarded:',cmd['op'],'(await live TX state)',flush=True)
                    else: print('Relay command expired or state changed; not forwarded',flush=True)
                if online and time.monotonic()-last>6.5:
                    online=False;enqueue({'can_online':False,'reason':'STALE_DATA'})
    except KeyboardInterrupt: print('\nPublisher stopped; dashboard will expire automatically.',flush=True)
    except serial.SerialException as exc: print('USB disconnected or unavailable:',exc,flush=True)
    finally: stopped.set();thread.join(timeout=4.5)
if __name__=='__main__':main()
