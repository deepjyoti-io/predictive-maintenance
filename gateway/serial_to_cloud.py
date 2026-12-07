"""Optional USB-to-HTTPS gateway. Only the newest record is sent; no motor commands."""
import argparse, json, os, queue, threading, time, urllib.request, urllib.error
import serial

def now_ms(): return int(time.time()*1000)

def main():
    ap=argparse.ArgumentParser();ap.add_argument('--port',required=True);ap.add_argument('--url',required=True,help='https://your-project.vercel.app/api/telemetry');a=ap.parse_args()
    token=os.environ.get('DEVICE_WRITE_TOKEN','')
    if not token or not a.url.startswith('https://'): ap.error('Set DEVICE_WRITE_TOKEN and use an HTTPS endpoint')
    updates=queue.Queue(maxsize=1); stopped=threading.Event()
    def enqueue(record):
        item={'record':record,'captured_at':now_ms()}
        try: updates.put_nowait(item)
        except queue.Full:
            try: updates.get_nowait()
            except queue.Empty: pass
            updates.put_nowait(item)
    def worker():
        while not stopped.is_set():
            try: item=updates.get(timeout=.5)
            except queue.Empty: continue
            if now_ms()-item['captured_at']>5000: continue
            try:
                req=urllib.request.Request(a.url,data=json.dumps(item,allow_nan=False).encode(),headers={'Authorization':'Bearer '+token,'Content-Type':'application/json'},method='POST')
                with urllib.request.urlopen(req,timeout=4) as res: print('Uploaded',res.status,item['record'].get('window_seq','offline'),flush=True)
            except Exception as exc: print('Upload failed:',exc,flush=True)
    threading.Thread(target=worker,daemon=True).start()
    try:
        with serial.Serial(a.port,115200,timeout=.3) as port:
            print('Reading',a.port,'at 115200; Ctrl+C to stop.',flush=True)
            buffer=b'';last=time.monotonic();online=False
            while True:
                chunk=port.read(port.in_waiting or 1);buffer+=chunk
                if len(buffer)>16384 and b'\n' not in buffer: buffer=b''
                while b'\n' in buffer:
                    line,buffer=buffer.split(b'\n',1)
                    try: record=json.loads(line.decode('utf-8'))
                    except (UnicodeError,ValueError): continue
                    if not isinstance(record,dict) or not isinstance(record.get('can_online'),bool): continue
                    last=time.monotonic();online=record['can_online'];enqueue(record)
                if online and time.monotonic()-last>6.5: online=False;enqueue({'can_online':False,'reason':'STALE_DATA'})
    except KeyboardInterrupt: pass
    finally: stopped.set()
if __name__=='__main__':main()
