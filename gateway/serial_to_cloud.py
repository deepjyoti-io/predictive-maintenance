"""Trusted USB UART publisher and RX operator terminal. Cloud commands can only request a demo trip."""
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
    updates=queue.Queue(maxsize=1); commands=queue.Queue(maxsize=1); local=queue.Queue(maxsize=4); stopped=threading.Event(); authenticated=threading.Event()
    def console():
        print('RX terminal: A = arm, S = latched stop, R = reset, E = enable demo trip for 120s, D = disable demo. Enter a command and press Enter.',flush=True)
        while not stopped.is_set():
            try: choice=input().strip().upper()
            except (EOFError,KeyboardInterrupt): return
            if choice not in ('A','S','R','E','D'):
                print('Use A, S, R, E, or D.',flush=True);continue
            if choice in ('A','R','E'):
                if not authenticated.is_set(): print('Wait for the first successful cloud publication before using A/R/E.',flush=True);continue
                try: confirm=input('Confirm a supervised safe bench, clear shaft and accessible physical disconnect (type YES): ').strip().upper()
                except (EOFError,KeyboardInterrupt): return
                if confirm!='YES': print('Cancelled.',flush=True);continue
            try: local.put_nowait((choice,time.monotonic()))
            except queue.Full: print('Local command queue full; not sent.',flush=True)
    threading.Thread(target=console,daemon=True).start()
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
                    if not authenticated.is_set(): print('Live publisher authenticated.',flush=True);authenticated.set()
                    print('Published',res.status,item['record'].get('window_seq','offline'),flush=True)
                    cmd=result.get('command')
                    if isinstance(cmd,dict) and cmd.get('op')=='DEMO_TRIP' and type(cmd.get('health')) is int and 0<=cmd['health']<=30 and cmd.get('nonce')==item['record'].get('control_nonce') and cmd.get('window_seq')==item['record'].get('window_seq'):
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
            buffer=b'';last=time.monotonic();online=False;latest_record=None;pending_local=None;last_state=None
            while not stopped.is_set():
                chunk=port.read(min(4096,port.in_waiting or 1));buffer+=chunk
                if len(buffer)>16384 and b'\n' not in buffer: buffer=b''
                while b'\n' in buffer:
                    line,buffer=buffer.split(b'\n',1)
                    if line.startswith(b'#'):
                        print(line.decode('utf-8',errors='replace').strip(),flush=True);continue
                    try: record=json.loads(line.decode('utf-8'))
                    except (UnicodeError,ValueError): continue
                    if not isinstance(record,dict) or not isinstance(record.get('can_online'),bool): continue
                    last=time.monotonic();online=record['can_online'];latest_record=record;enqueue(record)
                    state=(record.get('protection_state'),record.get('trip_reason'),record.get('demo_ready'),record.get('relay_gpio_level'))
                    if state!=last_state:
                        print('TX:',state[0], '| trip:',state[1], '| demo ready:',state[2], '| GPIO26:',state[3],flush=True);last_state=state
                # Local RX commands take priority; no browser request can start/reset/arm.
                if pending_local is None:
                    try: pending_local=local.get_nowait()
                    except queue.Empty: pass
                choice=None
                if pending_local is not None:
                    requested,issued=pending_local
                    if time.monotonic()-issued>=3.5:
                        print('RX command expired: check fresh CAN and retry if safe.',flush=True);pending_local=None
                    elif online and time.monotonic()-last<1.5:
                        choice=requested;pending_local=None
                        port.write((choice+'\n').encode('ascii'))
                        print('RX command sent:',choice,'(await updated live protection state)',flush=True)
                try: cmd,captured=commands.get_nowait()
                except queue.Empty: cmd=None
                if cmd:
                    r=latest_record or {}; age=now_ms()-captured
                    if not choice and pending_local is None and online and 0<=age<1500 and now_ms()<cmd.get('expires_at',0) and r.get('control_nonce')==cmd.get('nonce') and r.get('window_seq')==cmd.get('window_seq') and r.get('relay_mode')=='HARDWARE' and r.get('demo_ready') is True and r.get('protection_state')=='ARMED' and cmd.get('op')=='DEMO_TRIP' and type(cmd.get('health')) is int and 0<=cmd['health']<=30:
                        port.write(f"DEMO {cmd['nonce']} {cmd['window_seq']} {cmd['health']}\n".encode('ascii'))
                        print('Critical demo sample forwarded (await live TX DEMO_TRIP).',flush=True)
                    else: print('Demo trip not forwarded: expired or state changed; no retry.',flush=True)
                if online and time.monotonic()-last>6.5:
                    online=False;enqueue({'can_online':False,'reason':'STALE_DATA'})
    except KeyboardInterrupt: print('\nPublisher stopped; dashboard will expire automatically.',flush=True)
    except serial.SerialException as exc: print('USB disconnected or unavailable:',exc,flush=True)
    finally: stopped.set();thread.join(timeout=4.5)
if __name__=='__main__':main()
