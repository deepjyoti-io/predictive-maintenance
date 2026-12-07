# Step 14C validation notes

Performed locally on extracted source, not on real hardware or deployed Vercel:

- Node syntax check: API and dashboard JS passed.
- Python bytecode compilation: gateway passed (pyserial runtime/hardware not available in the test environment).
- C++ mock GPIO/CAN harness extracted from the updated TX protection and CAN command functions: boot OFF active-low; fresh-IDLE arm; rejection of old protocol marker; critical demo denied without local permission; noncritical input denied; enabled critical demo latches DEMO_TRIP and sets GPIO HIGH; start blocked after trip; reset does not start; stale nonce rejected; disable/expiry prevents demo; three real critical windows still trip. Passed.
- Lua 5.4 execution of extracted Redis scripts with mocked Redis and cjson: simulation-only samples and noncritical samples never queue; live bench permission and armed state required; queued critical sample consumed only once; nonce changes and expiration block delivery; out-of-order telemetry rejected; rate counter works. Passed. Redis TTL and actual Upstash REST semantics have not been tested.
- Node HTTP handler with mocked REST store: wrong/no passcode rejected; correct passcode unlocks; demo code cannot upload live telemetry; USB token cannot unlock demo; old relay API rejected; value validation; demo and live histories separated; rate limit. Passed.
- Headless Chromium with mocked API: public viewer fields locked; wrong/correct code; upload simulation separately from actual health; physical demo request waits for live TX trip confirmation; GPIO readback display; lock; offline indication; mobile layout. Passed.
- Full Arduino compilation/flash, physical motor/relay switching, RX/gateway serial behavior, actual Vercel/Upstash integration and real-time CAN latency: pending. No physical success claimed.

Required bench tests: motor supply disconnected; measure COM–NO open at boot/reset/power loss; arm at RX only; verify GPIO LOW / contact closed, S / GPIO HIGH / contact open; R leaves motor off; confirm E only when armed; submit 90, 55, 20 simulation-only, then explicit critical test trip with E active; verify contact opens and DEMO_TRIP latch; A rejected until inspection/reset; test expired/disabled permission; test wrong passcode, gateway disconnect, CAN interruption and stale command handling. Verify no demo appears in real reports. A qualified supervisor should be present for any powered motor demonstration. Never rely on the web application or CAN/USB stop command as an emergency stop.
