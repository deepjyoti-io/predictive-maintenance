# PULSE — Step 14B: USB UART to shared cloud monitoring

This is an update to the existing Step 14 project. All existing file and folder names are retained. The TX/RX firmware is byte-for-byte unchanged: both ESP32s use CAN and receiver USB UART, not Wi-Fi. The dashboard has two separate modes: public cloud monitoring (default) and direct local USB fallback. The Python gateway is the only provided publisher; the dashboard has no upload or motor-control functions. RUL, efficiency and R² remain omitted. Health and performance are relative baseline indices.

## 1. Replace existing GitHub files

Extract this ZIP. In your existing repository, replace the files at their original paths (not inside an extra enclosing folder): `api/telemetry.js`, `dashboard/index.html`, `dashboard/css/style.css`, `dashboard/js/app.js`, `gateway/serial_to_cloud.py`, `README.md`, `TEST_NOTES.md`. Other files are unchanged. Use GitHub Desktop or drag the extracted folders and root files into GitHub's upload page; verify paths before committing. Never upload secrets. Commit to the production branch (normally main). Vercel settings stay Framework Other, root `./`, output `dashboard`, no build command. `vercel.json` is unchanged. No new Arduino upload is needed if Step 14 already works.

## 2. Configure cloud storage and your unique publisher credential

Create a Redis database at https://console.upstash.com/ (or use your existing one). Find its REST URL and REST token in the database details. Generate a fresh private publishing secret in Windows CMD:

```cmd
python -c "import secrets; print(secrets.token_urlsafe(32))"
```

Copy the generated value privately. In Vercel > your project > Settings > Environment Variables, add these four variables to Production:

| Name | Value |
|---|---|
| DEVICE_ID | PULSE-DJ-01 (example; choose your own unique 3–64 character ID with letters, numbers, hyphens or underscores) |
| DEVICE_WRITE_TOKEN | Your freshly generated secret (at least 32 characters) |
| UPSTASH_REDIS_REST_URL | REST URL from your Upstash database |
| UPSTASH_REDIS_REST_TOKEN | REST token from your Upstash database |

Use the read/write REST token, not a read-only Redis token. Do not add these values to GitHub, dashboard JS, or firmware. `DASHBOARD_READ_TOKEN` from the old version is no longer needed; remove it if present. Redeploy after saving environment variables. Use your real **production** Vercel URL. Anyone who visits it can read the telemetry, including history; do not use this public design for confidential equipment data. The public ID is an identifier, not a password. The write secret is a bearer credential: anyone with it can publish; rotate it immediately if exposed. The server validates structure, timestamps, device ID and token, but does not attest the physical origin of a measurement.

Open `https://YOUR-PROJECT.vercel.app/api/telemetry` in a browser. It should show JSON with your device_id, latest:null, history:[], live:false for a new database. A 503 means storage/environment configuration needs checking. A 404 means routing/deployment needs checking.

## 3. Owner: publish data from USB UART

On the equipment laptop connect the **receiver ESP32** by USB. Close Arduino Serial Monitor and any browser USB connection. In Windows CMD open the extracted project folder:

```cmd
python -m pip install -r gateway\requirements.txt
python gateway\serial_to_cloud.py --port COM4 --device-id PULSE-DJ-01 --url https://YOUR-PROJECT.vercel.app/api/telemetry
```

Replace COM4 with the receiver port, the ID with the exact Vercel DEVICE_ID, and the URL with your production URL. When prompted, paste your DEVICE_WRITE_TOKEN and press Enter. The input is hidden. It is not stored by the script; alternatively supply it as a private environment variable. Successful records show `Published 200 <sequence>` every ~2 seconds. The laptop must remain powered, connected by USB, and connected to the internet; Ethernet can be used if you want a completely wired path. No Python program is needed on any viewer device. Do not run multiple publishers for the same unit. Keep the laptop clock synchronized. If the network fails the script continues reading USB and discards stale unsent records instead of replaying them as current. A loss of USB may require restarting the script. Stop with Ctrl+C. The dashboard marks data stale after approximately 6.5 seconds plus polling delay.

## 4. Viewers: open the dashboard URL

Cloud monitoring starts automatically, with no sign-in, token, or USB required. Public viewers may view measurements and export reports; the API rejects unauthorized writes. The cloud polls every 3 seconds and loads new records using a cursor, including history that existed before the viewer opened the page. The latest 1,800 successfully published CAN records are shared across devices (~one hour at a 2-second cadence). This is a rolling record count, not permanent archival storage; outages or dropped records mean gaps. Report time filters use local time, exports use ISO timestamps. PDF uses browser Print / Save PDF. Export CSV regularly. No simulated data is substituted. Cloud usage and costs depend on Vercel/Upstash plans; monitor the quotas, stop the publisher when not testing, and close unused viewer tabs. For continuous use, plan storage, rate limiting and monitoring accordingly.

## 5. Separate local USB fallback

If cloud or internet is unavailable, stop the Python publisher (Ctrl+C), close the receiver Serial Monitor, and use the Local USB fallback button in Chrome or Edge. To use it without any internet, run from the extracted project root:

```cmd
python -m http.server 8000 --bind 127.0.0.1 --directory dashboard
```

Open http://localhost:8000 and choose Local USB fallback, then select the receiver COM port. The cloud request may initially fail on localhost; that is expected. Local mode stores up to 10,000 records in this browser, subject to quota, separately from cloud history. No POST or upload occurs in browser USB mode. To switch back, click Cloud monitoring (which releases the browser serial port), then restart the Python publisher. A different viewer can remain in cloud mode. Only one program can use the receiver COM port at once.

## 6. Step 15: final system validation

Test idle/normal/abnormal states with fresh labelled sessions; calculate live accuracy and abnormal recall; compare sensor/health values at TX, RX, LCD, USB and cloud; measure inference and end-to-end latency; verify invalid data handling, CAN disconnect/recovery, publisher stop/restart, unauthorized writes, report contents and browser fallback. Test relay polarity, contact ratings, safe boot behavior and manual latch/reset only with motor supply disconnected first, then use the existing test-trip command with safe bench conditions. Never deliberately damage a motor. Relay remains a prototype, not a certified safety system. Report actual memory usage, test counts and results; do not claim unmeasured metrics. RUL/efficiency remain outside the displayed outputs. No retraining required for this update.
