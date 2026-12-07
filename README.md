# PULSE — Step 14C · RX-operated predictive maintenance + shared demo lab

This update preserves all 13 original filenames/paths, sensor acquisition, TinyML model, CAN telemetry, LCD, actual health/severity/relative performance, the existing public cloud monitoring and reports, and separate local USB fallback. There is no ESP32 Wi-Fi. The transmitter does not need a USB connection in normal operation. Its USB is diagnostic-only. No dashboard motor ON/OFF or reset buttons, and no cloud START command, remain.

## 1. Safety and first electrical test

TX uses GPIO 26, `RELAY_OUTPUT_ENABLED=true`, `RELAY_ACTIVE_LOW=true`. LOW commands relay energization; HIGH commands release. COM–NO contacts are intended for a normally-off motor. Use the correct relay module power and logic-level interface, appropriate DC inductive/motor starting-current contact rating, transient suppression, and safe input bias at boot/reset. Disconnect motor power before flashing or verifying relay contacts. Keep a physical disconnect available at the motor; ensure the motor is secured and a person is present at the motor bench for any start or physical demo. The RX terminal and cloud are not safety-rated emergency stops. A distant receiver cannot establish that the motor area is safe. No automatic restart is implemented. GPIO readback is not measured contact feedback and does not prove actual motor motion or shutdown.

Flash both sketches under `firmware/` once. TX and RX keep CAN 125 kbps and the original pin mapping (5/4). RX USB is 115200 baud. The two new sketches must be used together; the new command marker rejects the previous cloud relay protocol. Thereafter TX may run from its appropriate independent power source, with CAN connected; only RX needs USB to the operator computer. Verify relay state using COM–NO continuity with motor supply disconnected: boot/off must be open, arm must close, trip must open. Verify safe boot/reset/power-loss state. If GPIO26 changes but the relay does not switch, diagnose the actual relay input voltage, GPIO mapping, driver/logic compatibility and module; do not connect the motor until this is resolved.

## 2. GitHub / Vercel

Stop the old gateway with Ctrl+C. Extract the updated archive and replace the contents at the existing `predictive-maintenance` repository root, not with a nested folder. All filenames remain the same. Replace both firmware files, API, gateway, dashboard files, README and TEST_NOTES. Keep `vercel.json`, `package.json`, requirements, `.gitignore`, existing domain and Upstash database. Keep these production environment variables:

- `DEVICE_ID` (existing value, e.g. PULSE-DJ-01)
- `DEVICE_WRITE_TOKEN` (existing private random USB publisher token, at least 32 characters)
- `UPSTASH_REDIS_REST_URL`
- `UPSTASH_REDIS_REST_TOKEN`
- NEW: `DEMO_UPLOAD_PASSCODE` (shared passcode, minimum 10 characters). Enter the chosen demonstration passcode directly in Vercel; it is not included in source files. Use a stronger random passcode for deployment beyond a controlled classroom demonstration. Never reuse the publisher or database secrets.

Remove the obsolete `RELAY_CONTROL_TOKEN` variable from the project environments. It is no longer used. Old deployment URLs can retain their historical environment/configuration: disable/protect old deployments if necessary; the updated TX and gateway reject the old relay protocol. The old queued relay command key is no longer read and expires naturally. Do not delete the Redis database or historical telemetry.

Commit to the existing production branch. Verify a fresh Vercel production deployment after changing environment variables and code. Keep the existing build settings (Framework Other, root `./`, output `dashboard`, no build command). Refresh the website with Ctrl+F5. No extra cloud service is required.

## 3. Run the receiver gateway

Connect RX USB only, close Arduino Serial Monitor or Web Serial on that COM port, and run from the extracted project root:

```cmd
python -m pip install -r gateway\requirements.txt
python gateway\serial_to_cloud.py --port COM11 --device-id PULSE-DJ-01 --url https://predictive-maintenance-xi.vercel.app/api/telemetry
```

Replace COM11, device ID or URL only if different. Enter existing `DEVICE_WRITE_TOKEN` at hidden prompt (not the demo passcode). Wait for `Live publisher authenticated.` and fresh online telemetry. CMD displays state, trip reason, demo readiness and GPIO readback whenever these change. Keep CMD and internet active. The gateway is the only normal trusted live publishing path. It accepts a separate set of operator commands in the same CMD, with explicit safety confirmation for A/R/E, after successful cloud authentication. Type a letter and Enter even while telemetry is printing.

| RX terminal command | Action |
|---|---|
| A | Arm/start if confirmed fresh idle and no protective latch. Type YES when prompted, only with a supervised safe motor area. |
| S | Stop and latch; does not restart. |
| R | Clear latch only when stopped and confirmed fresh idle, after inspection; does not start. |
| E | Enable one stop-only physical demo trip for 120 seconds while already armed. Type YES when prompted. |
| D | Disable demo permission without starting/stopping. |

Wait for the subsequent TX telemetry before issuing another command. A queued/sent message is not confirmation. If RX says command rejected or it times out, check fresh CAN state and inspect the bench before deciding whether to retry. No automated retry. The receiver and TX validate a fresh sequence, nonce and new CAN marker. A CAN or internet failure can prevent delivery. Actual local protection continues independently; network loss is not an emergency stop. If cloud publishing cannot run, the trusted RX Arduino Serial Monitor can send uppercase A/S/R/E/D with Newline at 115200 (gateway must be closed). This is a local wired bypass, so only trusted operators with physical access may use it, under the same supervision/inspection rules. The browser local USB fallback remains monitoring-only.

## 4. Demo Lab: viewer and contributor

Public visitors open the same site and can view actual measurements, reports and the latest shared demo samples without credentials. The `Demo lab` navigation link opens a distinct synthetic section. Anyone with `DEMO_UPLOAD_PASSCODE` can click Unlock uploads and submit health (integer 0–100%), vibration RMS (0–10 g), acoustic RMS (0–1 normalized). Presets fill example values; they do not issue a command. Authentication is checked on the server for every submission; passcode stays only in the browser's memory for that page and is cleared by Lock or refresh. A shared passcode does not identify individual users. The API limits the whole device's demo auth/submission attempts to 30 per minute, independent of live telemetry. A weak/shared passcode is not strong security; anyone who knows it can submit demo records. Do not give the live publisher token to viewers. A passcode contributor cannot write actual measurements or request start/reset.

Demo samples are visibly labelled, in a separate Redis list (100 saved, latest 20 displayed), and never overwrite the actual sensor history or reports. This is a synthetic threshold demonstration, not ML inference from the entered vibration/acoustic values. Demo health is the entered number; thresholds: <=30 critical, 31–79 warning, >=80 healthy. The real TX continues calculating health using sensor features and its unchanged protection rule (3 consecutive critical windows following startup grace, sensor-fault and stale-data protection).

### Physical demonstration (supervised motor test only)

1. Initially perform the entire test with motor supply disconnected; verify GPIO and relay contact continuity. At RX gateway wait for fresh IDLE / DISARMED. Type `A`, confirm YES, and verify ARMED and GPIO LOW. (If TRIPPED, inspect then R and confirm; wait for DISARMED before A.)
2. Type `E` and confirm YES. Wait for the dashboard badge `PHYSICAL DEMO READY`. This permission is one-shot and expires in 120 s, on a trip, or when disabled. It cannot energize the relay.
3. In Demo lab unlock with the shared passcode. Select Healthy or Warning, upload; no trip. Select Critical (e.g. 20%) and tick `Request physical test trip if critical`; upload and confirm the request. The website saves the demo sample, and queues a short-lived stop-only command if TX is armed and its demo permit is current. Synthetic-only submissions never affect the motor, even if critical.
4. A queued command may expire or be dropped if the state/nonce/connection changes. If delivered, TX validates the critical value (<=30), permission and current sequence, then de-energizes the relay and latches `DEMO_TRIP`. One explicit critical demo sample trips the test; actual AI protection still requires its normal persistence rule. Website and RX terminal show live TRIPPED / DEMO_TRIP / GPIO HIGH. Physically verify COM–NO open. No relay contact sensor is present.
5. Only after all dry checks pass, a supervised motor test with an available local physical disconnect may be performed. Do not deliberately damage the motor or simulate faults by modifying live measurements. After a trip, inspect, wait for IDLE, issue R and confirm, then A and confirm to start again. For another physical demo, issue E again. No website control can reset or start the motor. D disables demo; use the physical disconnect for urgent stop.

## 5. Reports, viewing and fallback

Share https://predictive-maintenance-xi.vercel.app with teachers/viewers. They do not require hardware or accounts. As long as RX gateway is publishing, actual monitoring is shared; offline shows historical charts but not stale readings as live. Real reports include only selected cloud or local USB history. For fully offline monitoring, stop gateway, close Serial Monitor and run `python -m http.server 8000 --bind 127.0.0.1 --directory dashboard`, open http://localhost:8000 in Chrome/Edge and choose Local USB fallback. Cloud demo submissions require internet. The local fallback does not accept demo submissions without a cloud backend and cannot control the motor. No RUL, efficiency or R² is displayed. No retraining or new database is required.

## 6. Test limitations

See TEST_NOTES.md. Logic and browser tests use mocked hardware/cloud; full Arduino builds and actual relay/contact operation, real Vercel/Upstash, CAN timing and end-to-end demo delivery must be verified by the project operator. The original reported relay actuation issue is not proven resolved by software changes; new GPIO26 telemetry helps isolate it. The physical system is a supervised academic prototype, not an industrial safety controller.
