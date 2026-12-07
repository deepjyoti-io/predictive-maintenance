# PULSE — Edge AI predictive maintenance (Step 14)

A responsive dark monitoring dashboard adapted from the original project and the supplied visual reference. Live values originate from the Step 13 CAN system, not from synthetic defaults. No RUL, projected threshold, efficiency, or regression score is displayed or exported. The internal experimental regression is retained in TX for future research, but its outputs are suppressed. Health and relative performance are baseline-derived indicators, not physical calibration.

## 1. Firmware update

Upload `firmware/Step_14_CAN_Receiver/Step_14_CAN_Receiver.ino` to the receiver ESP32, then `firmware/Step_14_CAN_Transmitter/Step_14_CAN_Transmitter.ino` to the transmitter with motor supply disconnected. Use the existing board settings and libraries. CAN remains 125 kbps, TX GPIO5/RX GPIO4, four frames per window. Frame 0x304's former trend fields are reserved (0xFFFF); its queue-drop diagnostic is preserved. Update both nodes. LCD cycles health, severity/performance and vibration/acoustic readings. TX CSV and RX JSON no longer print the omitted metrics. Sensor and protection code and the improved LCD/I2S scheduling are unchanged. Default `RELAY_OUTPUT_ENABLED=false` is intentional: retain simulation until relay polarity, contact ratings, boot behavior and safe cutoff have been independently verified. No remote motor control is provided. For a previously verified physical relay, restore only your verified configuration after reviewing the firmware, with motor power disconnected. Bench protection is not an industrial safety system.

## 2. Local dashboard — recommended first test

On Windows, extract the ZIP and open Command Prompt in the `predictive-maintenance` folder. Run:

```cmd
python -m http.server 8000 --bind 127.0.0.1 --directory dashboard
```

Open `http://localhost:8000` in desktop Google Chrome or Microsoft Edge. Connect the **receiver** ESP32 by USB. Close its Arduino Serial Monitor (only one program can own a COM port). Scroll to Connection, click **Connect USB receiver**, choose the receiver COM port, and approve access. Baud is fixed at 115200. No Wi-Fi credentials, npm install, or external JS CDN are needed for this mode. A new complete CAN record appears approximately every two seconds. Start Demo is optional and visibly labelled; it never auto-starts. Browser serial requires a supported secure context (localhost or HTTPS). Other browsers and phones should use optional cloud mode below.

## 3. Reports

The report section filters received telemetry by local date/time. Preview shows up to 12 latest selected records; CSV and Print / Save PDF include all selected records. For PDF choose Save as PDF in the browser print dialog. A range with no data does not silently export other dates. Report summary includes average available health and counts of warning, critical and tripped windows (not unique trips). Null health values remain blank in CSV. Live history is stored in this browser's localStorage, capped at 10,000 records (roughly 5.5 hours of continuous two-second records); browser quota and clearing storage can reduce availability. Demo history is separate and in memory. Event list records state changes in the current connection session; CSV retains states for recorded windows. Reports do not estimate operating hours from missing data. Export regularly for archival records.

## 4. Vercel hosting later

Push the **project root** containing `vercel.json`, `dashboard/`, `api/`, and `package.json` to a Git repository, then import that root in Vercel. Framework: Other; no build command; output directory: `dashboard` (already configured). The HTTPS dashboard can use direct USB from the equipment laptop, without any cloud storage. Hosting the page does not by itself make hardware reachable from a remote phone. No insecure WebSocket to a local address is used.

### Optional remote monitoring (phone / another computer)

A small authenticated Vercel Function and an optional Python USB gateway are included. They use Upstash Redis REST as a latest-record mailbox; the ESP32 still sends CAN data to the receiver. The laptop must stay connected to the receiver and online. This is not direct ESP32 Wi-Fi and not continuous cloud history. Each viewer's browser saves only the samples it receives while connected. A mobile user can view the responsive page by entering the hosted read token. Hosting/storage usage limits and costs may apply, especially for continuous two-second traffic.

1. Create an Upstash Redis database and configure these Vercel environment variables: `UPSTASH_REDIS_REST_URL`, `UPSTASH_REDIS_REST_TOKEN`, `DEVICE_WRITE_TOKEN`, `DASHBOARD_READ_TOKEN`. Generate two distinct long random tokens (e.g. `python -c "import secrets; print(secrets.token_urlsafe(32))"` twice). Keep write and Redis tokens secret. Do not commit tokens. Redeploy after changes.
2. On the equipment laptop, close Arduino Serial Monitor and disconnect any browser USB session. In Command Prompt from the project root:

```cmd
python -m pip install -r gateway\requirements.txt
set DEVICE_WRITE_TOKEN=YOUR_PRIVATE_DEVICE_WRITE_TOKEN
python gateway\serial_to_cloud.py --port COM4 --url https://YOUR-PROJECT.vercel.app/api/telemetry
```

Replace COM4 with the **receiver** port and the URL/token with your actual values. Keep the laptop clock synchronized. Use HTTPS. The script posts only the latest record; network failures do not stop local motor monitoring. Never share the write token with dashboard viewers. The API accepts only authenticated reads/writes and validates the visible fields; data expires after 20 seconds, and the page considers data stale after 6.5 seconds.
3. Open the Vercel URL on a desktop or phone. Enter the separate read token in Connection, click Connect cloud feed. It polls the same-origin HTTPS API every two seconds. No gateway software is needed on the viewing device. Stop the gateway with Ctrl+C when finished.

## 5. Verification checklist

- Idle: motor state IDLE; health, severity, performance unavailable, sensor measurements remain visible.
- Motor A: NORMAL / HEALTHY. Motor B: ABNORMAL / WARNING (depending on measured indices).
- Transition/invalid: no fabricated health or performance; invalid signals blank.
- With motor power off, use existing TX test-trip command `T` to verify receiver and dashboard show TRIPPED / TEST_TRIP; confirm simulation vs hardware indicator. No remote restart.
- With motor off, disconnect CAN and confirm offline state after timeout; reconnect and verify restoration.
- Generate report for recorded time range, export CSV and print PDF; verify no omitted metrics or demo data mixed into live report.
- Compilation/flash memory and physical hardware behavior require Arduino IDE testing; optional Vercel/Redis deployment requires real credentials and has not been performed.
