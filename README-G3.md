# Sitewatch G3 — camera CV integration

This add-on uses the existing repository's `Sitewatch-Vercel/index.html`, `app.js`, `style.css` and `site.jpg`. It serves them locally with a CV extension, leaving your original files and sensor firmware untouched. The deployment companion adds a local CV panel below the existing Vercel dashboard. The CV service receives frames directly from MQTT or webcam; you do not need to run `camera_stream.py` for this add-on.

## Install (Windows PowerShell, Python 3.10–3.12 recommended)

Extract this ZIP **into the root of your existing iot-project checkout**, merging the `Sitewatch` directory. Run from that root:

```powershell
py -3.11 -m venv .venv
.\.venv\Scripts\python.exe -m pip install -r Sitewatch/requirements-cv.txt
.\.venv\Scripts\python.exe Sitewatch/cv_service.py --source webcam --expected-count 1
```

Open http://127.0.0.1:5050 . The first model load downloads `yolo11n-pose.pt` and the tracker dependency may require internet. The service uses CPU by default; for CUDA-enabled PyTorch use `--device 0`. No model training required.

### Existing ESP32-CAM (consenting classroom demo only)

```powershell
.\.venv\Scripts\python.exe Sitewatch/cv_service.py --source mqtt --allow-public-demo --expected-count 1
```

The default camera topic is `felo_2006/camera/frame`, broker `broker.hivemq.com`, port 1883. These are public, unauthenticated and unencrypted; anyone can subscribe or inject messages. Only use this path for consented, staged tests. Never use it for real workplace monitoring. Prefer private broker with authenticated TLS, update the ESP32 firmware accordingly, and configure:

```powershell
$env:MQTT_USERNAME = 'your-user'
$env:MQTT_PASSWORD = 'your-password'
.\.venv\Scripts\python.exe Sitewatch/cv_service.py --source mqtt --broker YOUR_PRIVATE_BROKER --port 8883 --tls --expected-count 1
```

The original sensor dashboard JS still connects to its existing public sensor topics. The original dashboard is unchanged above the new CV analytics section, including its raw camera subscription. If moving all sensors to a private broker, change their firmware and dashboard MQTT settings too. Rotate any Wi-Fi credentials committed to the public repository and remove them from Git history.

## Camera tuning

The original firmware uses `FRAME_INTERVAL_MS = 1000`, QVGA when PSRAM exists, QQVGA otherwise, and `MAX_FRAME_BYTES = 40000`. For motion analysis, try `FRAME_INTERVAL_MS = 200` (5 FPS target), then measure achieved frame rate, skipped frames, and inference latency. Try VGA only if PSRAM, network bandwidth and maximum JPEG size permit. A faster frame interval is not a guarantee of achieved FPS. Keep the camera fixed, sufficiently lit, and facing the full body. At 1 FPS, falls can be missed. Use webcam for initial tuning. `--fps` limits maximum inference rate; `--imgsz 416` can reduce CPU load but may reduce accuracy.

## How it works

- `cv_engine.py`: per-track dwell, pose/motion rules, cropped photos, events and completed tracks. The count is current-frame detections returned by tracking (not cumulative visitor count). Unassigned detections are counted when returned, but have no dwell. A track missed for over 3 seconds is closed at its last seen timestamp; a 5-second camera gap closes outstanding tracks with `camera gap` rather than an asserted exit. Re-entry or ID switches may create separate tracks.
- `cv_service.py`: MQTT/webcam input, bounded latest-frame buffer, model inference, Flask routes. Same-origin local API. Stale CV data becomes unavailable instead of zero. A new model/tracker instance starts after a long camera gap.
- `cv_ui.js`/`cv_ui.css`: added to your existing dashboard when served by this service. Shows annotated feed, count, mean visible dwell, per-person images/IDs/times/confidence/flags, count deviation and completed visits. Expected count is configurable in the browser and deviation events are local to that browser session.
- Photos and event history are in process memory (not persisted, not uploaded to MQTT). Recent history expires after 10 minutes and is capped; active snapshots remain while tracked. A new event captures a new image. No identity recognition or cross-camera re-identification. Close the service to clear memory. Existing public raw camera transport remains a privacy concern until secured.

## Default behavior rules (calibration required)

`Rules` in cv_engine.py controls thresholds. Stillness: median valid keypoint speed at most 0.12 torso lengths/sec for 5 seconds. Irregular movement: at least two high-speed samples or three sharp direction reversals in a 3-second window. Possible fall: recent upright posture becomes horizontal, with torso angle >=55 degrees from vertical, box width/height >=0.85, held at least 0.6 seconds. Requires reliable shoulder/hip keypoints and frames close enough in time. Normal lying, intentional motion, occlusion and camera movement can cause errors. Detection confidence is not behavior confidence.

## G3 acceptance test

Use consented volunteers and manually log ground truth. For falls, use safe simulations (e.g., controlled transitions onto a padded surface) or prerecorded clips; never ask anyone to actually fall. Ground-truth count must be independent of predicted count.

1. Count: 10 independent scenes each with 1, 2, 3 people, fixed observation window, record one preselected frame per trial. Exact count accuracy = correct trials / total trials x 100; >=27/30 meets 90%. Set expected count to 1 then introduce a second person; confirm alert and recovery when count returns to 1. Do not adjust expected count to match model predictions.
2. Dwell: stopwatch on entry into and exit from the camera FOV for each person. Compare `Completed tracks` last-seen minus first-seen dwell to stopwatch elapsed. Report absolute errors and MAE; the supplied requirement does not state a tolerance. Include occlusion and re-entry tests. A camera cannot establish actual site-wide dwell outside its FOV.
3. Behavior: predefine 10 trials, e.g. three stillness, three irregular movements, four safe simulated falls. Count a trial correct only if intended flag appears during predefined time window, no incorrect flags appear during that window; >=9/10 required. Also test normal walking, sitting and bending as negatives, report false positives separately. Tune on separate calibration trials before acceptance testing. Save test evidence locally, not in a public repo.

## Deployment boundary

Local dashboard is fully integrated through the existing HTML served by Flask. Public Vercel is a static dashboard and cannot run your continuously listening Python model. Remote use requires an authenticated private HTTPS API and access-controlled dashboard; do not expose this unauthenticated local Flask development server to the internet. The user tested the original local CV implementation; this publishing package still needs end-to-end deployment verification.

## Publishing to GitHub and Vercel

The original camera, telemetry and activity log are preserved; G3 CV analytics appear below them. The Vercel deployment companion adds an explicit Connect live analytics button. With the updated Python service running on the same laptop, click that button to embed the loopback-only CV panel. If your browser requests loopback-network access, allow it for this trusted project. Otherwise open the local dashboard directly. The public deployment does not upload or store snapshots or CV history. Viewers on other computers cannot connect to this laptop's localhost; remote access requires an authenticated private backend. The legacy public camera feed is preserved as requested; secure camera transport before monitoring real people.

The publishing script changes the camera frame interval to 200 ms (5 FPS target). It saves the existing saved Wi-Fi network array to an ignored local wifi_secrets.h file, and commits a placeholder wifi_secrets.example.h instead. New clones should copy the example to wifi_secrets.h and enter authorized passwords locally. Old secrets remain in repository history; rotate exposed secrets. No actual passwords, photos, model weights or virtual environments are added by the script.

Stop the old Python service. In Git Bash, run **bash update-local.sh** to update the previously tested local setup and back up the old CV source. Then run **bash publish-sitewatch.sh**, review the changes, and confirm before pushing both repos. Restart the existing Python CV command. Vercel should deploy the linked production branch automatically if its Git integration is enabled. The embedding and production status must be tested live; the local backend remains necessary.
