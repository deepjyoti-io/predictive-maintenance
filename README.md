# PULSE — Step 14B relay-control update

Updated from the uploaded working project, keeping all 13 original paths and filenames. Sensor acquisition, TinyML, health indices, LCD rotation, CAN telemetry, public cloud history and report export are retained. RUL, efficiency and R² remain excluded from visible monitoring. No ESP32 Wi-Fi is used. Both firmware files, the Python gateway, API and dashboard must be updated together.

## 1. Electrical verification — before connecting motor power

The transmitter now has `RELAY_OUTPUT_ENABLED=true`, `RELAY_ACTIVE_LOW=false`, `RELAY_PIN=26`: HIGH commands coil energization and LOW releases it. This inverts the previous firmware assumption. It does not change the electrical behavior of a physical relay board: verify that your module actually operates active-high and accepts safe 3.3 V control. If it does not, do not connect motor power; use the correct trigger configuration/interface. Use COM and NO (normally open), verify DC inductive load and starting-current contact ratings, suitable flyback suppression, common reference as applicable, and appropriate hardware input bias so the coil stays de-energized during boot/reset/power loss. Do not rely on software to hold a floating pin safe. Keep a physical power disconnect accessible, secure the bench and keep the shaft clear. This is supervised prototype control, not an industrial safety system or emergency stop. Commands indicate requested coil state, not measured contact position or proof of motor rotation. Network loss does not necessarily stop a running motor; local protection remains autonomous.

Disconnect 12 V motor power before uploading or testing. Compile and upload both unchanged-name sketches in `firmware/Step_14_CAN_Transmitter/` and `firmware/Step_14_CAN_Receiver/` to their respective ESP32s. Keep 125 kbps, GPIO 5/4 CAN and 115200 USB baud. In TX Arduino Serial Monitor at 115200, select Newline, wait for confirmed IDLE. Use A (local arm) and S (latched stop); measure COM–NO continuity: open at boot and stop, closed after arm. After S, R resets the latch without starting. Test reset/power cycling with motor supply disconnected. Verify the relay is physically off before reconnecting the supply with power off. Do not proceed with live motor testing if any result is unexpected.

## 2. GitHub and Vercel redeployment

Stop the old gateway with Ctrl+C. Extract this archive, then replace the contents of your existing project root. Do not add an extra nested `predictive-maintenance` folder. All file names remain unchanged. The files that changed are the two `.ino` files, `api/telemetry.js`, `dashboard/index.html`, `dashboard/css/style.css`, `dashboard/js/app.js`, `gateway/serial_to_cloud.py`, `README.md`, and `TEST_NOTES.md`. Keep your existing repository and Vercel domain; `vercel.json`, package.json, requirements and .gitignore are unchanged.

Keep the existing production environment variables DEVICE_ID, DEVICE_WRITE_TOKEN, UPSTASH_REDIS_REST_URL and UPSTASH_REDIS_REST_TOKEN. Keep the existing Redis database and history. Generate a separate control token in CMD:

```cmd
python -c "import secrets; print(secrets.token_urlsafe(32))"
```

Add `RELAY_CONTROL_TOKEN` in Vercel project Settings > Environment Variables, Production. Use a distinct random value; never commit it to GitHub. Public visitors need no token to read. Control and telemetry credentials have different privileges. The control token is entered into the dashboard password field and used only in an authenticated HTTPS request; it is not saved by the app. Anyone who possesses this token can request commands, so keep it private and rotate it if exposed. The existing publisher token remains only in the gateway. Commit the updated files to the existing production branch, normally main, and ensure Vercel creates a fresh production deployment after the variable change. If needed use Deployments > Redeploy. Keep existing Framework Other, root `./`, output `dashboard`, no build command. Open the production URL and refresh (Ctrl+F5). No new database required.

## 3. Start the updated USB gateway

Open CMD inside the extracted `predictive-maintenance` root. Close the receiver's Serial Monitor and browser USB session first. Install the existing requirement if needed:

```cmd
python -m pip install -r gateway\requirements.txt
python gateway\serial_to_cloud.py --port COM11 --device-id PULSE-DJ-01 --url https://predictive-maintenance-xi.vercel.app/api/telemetry
```

Use the actual receiver COM port, current device ID and production URL. At the hidden prompt paste your existing DEVICE_WRITE_TOKEN (not RELAY_CONTROL_TOKEN) and press Enter. Successful telemetry shows `Published 200 <sequence>`. The computer stays connected by USB and online; Ethernet is supported. No wireless on either ESP32.

## 4. Dashboard controls (supervised, beside bench)

Open the hosted dashboard, in Cloud monitoring. In Motor relay control enter the separate RELAY_CONTROL_TOKEN. Only the authenticated owner can queue START/STOP. Public visitors can see monitoring and reports; no control without token. The UI only enables requests on fresh live hardware telemetry.

- Wait until TX and dashboard show IDLE / DISARMED. With the motor supply initially disconnected, send `E` (Newline) in the **transmitter** Serial Monitor. This gives one START permission for 60 s. TX's own USB serial is separate from receiver COM11; leave the gateway running on receiver. If using a different TX USB port, choose the correct port.
- Wait for `LOCAL START PERMITTED` in the dashboard. Click Motor ON and confirm that you are physically beside the bench and it is safe. START consumes the permission and is rejected by TX if stale, not idle, already armed or latched. The relay is initially OFF and no automatic restart occurs.
- The dashboard queues the request for at most 5 seconds and waits for new telemetry. The gateway receives it in a fresh telemetry POST response, forwards it via USB UART, RX sends one CAN command frame 0x310, and TX validates the current sequence/session before switching. A queued or forwarded request is not confirmation. Verify the physical relay and the reported ARMED state. If no state change is observed, inspect locally; never rely on a remote button to stop a hazard. No automatic retries.
- Motor OFF disarms an armed relay without creating a new fault latch, preserving any existing protective latch. To start again, wait for fresh confirmed idle and send E again. `D` disables start permission. Local `S` and `T` latch stop/test trip; `R` only clears a latch while confirmed idle, and does not restart. `A` remains local arming. No cloud reset or test-trip command is implemented. Lock clears the input; it does not cancel already queued commands or stop the motor.
- Existing critical-index protection: 3 consecutive critical confirmed windows after the 10 s startup grace period; sensor fault after 3 consecutive invalid windows; local stale-data watchdog while the main loop runs. Thresholds remain prototype indices, not certified safety limits. The remote permit is revoked on trip, unexpected loss of confirmed idle, timeout, or local disable. The new nonce prevents ordinary stale command delivery across resets and accepted operations. CAN itself is not cryptographically authenticated; keep the physical bus and USB port trusted. A holder of the cloud control token can request control; no physical-origin attestation or independent contact feedback exists.

## 5. Local fallback and reports

Local USB fallback remains monitoring-only; stop the Python gateway and close receiver Serial Monitor first. For offline monitoring run `python -m http.server 8000 --bind 127.0.0.1 --directory dashboard`, open http://localhost:8000 in Chrome or Edge and choose Local USB fallback. Relay control remains available locally through TX Serial Monitor or physical disconnect, not from the fallback website. Public cloud viewers need no hardware. Existing cloud Redis keys and rolling 1,800-record history are retained. Local browser history is separate. CSV / Print PDF remain available; report columns do not include the control token or protocol nonce. No demo data is inserted.

## 6. Verification and troubleshooting

- No token: public buttons disabled. Wrong control token: HTTP 401. Existing writer token cannot queue relay requests; controller token cannot upload telemetry (configure distinct secrets). Wrong device ID: HTTP 403. HTTP 409: stale state, no local enable, wrong session, or pending command. Wait for current live state, do not repeatedly click. A slow network may cause a command to expire without delivery; inspect the bench. If START fails, issue E locally only when safe. If control remains unavailable, verify both new firmware sketches, gateway, deployed code, production env var and live HARDWARE mode.
- Test with motor supply disconnected: boot/off, local arm/stop/reset, dashboard E/ON/OFF, wrong token, no E, trip prevents restart, local reset only, lost connection. Test actual motor with safe mounting, appropriate DC-rated hardware and local disconnect only after passing dry checks. Test Motor A normal and Motor B warning. A test trip can demonstrate protective cutoff without damaging the motor.
- Step 15 remains end-to-end validation: count fresh labelled predictions, compare TX/RX/cloud, measure latencies and reliability, verify physical shutdown, unauthorized control rejection, shared monitoring, fallback and reports. Arduino compilation and real cloud/hardware integration still need validation; see TEST_NOTES.md.
