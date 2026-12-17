# Sitewatch

Sitewatch is a construction-site monitoring prototype developed for **CIE448 — IoT Systems Engineering** at Zewail City. It combines door, flame and gas/smoke sensing with camera frames, MQTT communication, email alerts and a web dashboard for mobile and laptop users.

The STM32 collects sensor readings and controls the flame output. An ESP8266 forwards the readings to HiveMQ, while an ESP32-CAM publishes JPEG frames. The dashboard displays sensor states, connection status, recent activity and the camera feed. G3 adds pretrained person detection, dwell-time tracking and behavior flagging on the laptop.

[Open the deployed dashboard](https://sitewatch-dashboard-gamma.vercel.app/) · [Main project repository](https://github.com/yaramahmoudd11/iot-project) · [Dashboard deployment repository](https://github.com/yaramahmoudd11/sitewatch-dashboard)

## System architecture

```mermaid
flowchart TD
    Sensors[Door, flame and MQ-2 sensors] --> STM[STM32F103]
    STM -->|USART2| Bridge[ESP8266 MQTT bridge]
    STM --> Output[PB15 flame output]
    Bridge --> Broker[HiveMQ broker]
    Bridge --> Mail[Email alerts through SMTP]
    Camera[ESP32-CAM] -->|JPEG frames| Broker
    Broker -->|Secure WebSocket| Hosted[Browser dashboard hosted on Vercel]
    Broker --> Python[Python camera receiver on laptop]
    Python -->|HTTP MJPEG| Local[Local camera view]
```

The repository contains two dashboard versions. `Sitewatch/` uses a Python service on the laptop to validate incoming JPEGs, count frames, track their age and serve an MJPEG stream. `Sitewatch-Vercel/` receives JPEG messages directly in the browser through MQTT over secure WebSockets. Vercel hosts the HTML, CSS and JavaScript used by that browser dashboard.

The current Python receiver performs frame validation and streaming. The G3 CV service adds people counting, dwell-time tracking and behavior analysis on the laptop. See [G3 CV setup](README-G3.md).

## Repository structure

| Path | Purpose |
| --- | --- |
| `STM32/` | STM32CubeIDE project for the sensor node. |
| `STM32/Core/Src/main.c` | Sensor sampling, door debouncing, PB15 control, alarm logic, timing variables, UART messages and commands. |
| `STM32/Core/Src/stm32f1xx_it.c` | Interrupt handlers. |
| `STM32/Core/Src/stm32f1xx_hal_msp.c` | Peripheral support initialization. |
| `STM32/Core/Inc/` | Application and HAL configuration headers. |
| `STM32/Core/Startup/` | MCU startup code. |
| `STM32/Drivers/` | STM32 HAL and CMSIS dependencies. |
| `STM32/IoT Systems Engineering-CIE448.ioc` | STM32CubeMX peripheral configuration. |
| `STM32/Debug/` | Generated build outputs included in the repository. |
| `iotproject_esp8266/iotproject_esp8266.ino` | Wi-Fi connection, UART frame validation, MQTT publishing, command forwarding and SMTP email alerts. |
| `sketch_nov24a/sketch_nov24a.ino` | AI Thinker ESP32-CAM firmware for capturing and publishing JPEG frames. |
| `Sitewatch/` | Local dashboard files and the Python camera service. |
| `Sitewatch/camera_stream.py` | MQTT camera receiver with `/video_feed` and `/status` HTTP endpoints. |
| `Sitewatch-Vercel/` | Dashboard version prepared for static hosting on Vercel. |
| `Sitewatch-Vercel/app.js` | MQTT subscriptions, sensor cards, activity display, camera rendering and theme controls. |
| `Sitewatch-Vercel/index.html` | Dashboard page structure. |
| `Sitewatch-Vercel/style.css` | Responsive layout and light/dark styling. |
| `Sitewatch-Vercel/site.jpg` | Dashboard image asset. |
| `Sitewatch-Vercel.zip` | Archived dashboard package. |

## Embedded behavior

| Signal | Behavior in the STM32 firmware |
| --- | --- |
| PB12 | HIGH indicates flame. LOW indicates no flame. |
| PB15 | Follows PB12 directly. HIGH activates the flame output and LOW clears it. |
| PB13 | HIGH indicates a closed door. LOW indicates an open door. Changes are debounced before door events are queued. |
| PB14 | LOW indicates smoke. HIGH indicates no smoke. |
| PA0 | ADC input for the MQ-2 analog reading. |
| USART2 | Exchanges messages with the ESP bridge at 9600 baud. |

Door and smoke inputs contribute readings and events. PB15 is controlled by the flame input. The alarm logic also uses confirmed flame readings and configurable analog gas thresholds. The gas and rise thresholds start at zero, which disables their corresponding rules until configured. The firmware applies a 180-second software warm-up interval to the analog gas logic.

`flameTiming`, `doorTiming`, `smokeTiming` and `gasTiming` expose reading times and state-change timing in STM32CubeIDE Live Expressions. Their time values use milliseconds since startup. `gasTiming.state` tracks the gas-threshold condition.

## Communication

Embedded nodes connect to `broker.hivemq.com` on port `1883`. The hosted dashboard uses `wss://broker.hivemq.com:8884/mqtt`.

| MQTT topic | Content |
| --- | --- |
| `felo_2006/site/telemetry` | Sensor readings, door state, PB15 and alarm state. |
| `felo_2006/site/events` | Sensor and alarm events forwarded by the bridge. |
| `felo_2006/site/status/stm32` | STM32 serial-link availability. |
| `felo_2006/site/status/bridge` | Bridge availability and frame/queue counters. |
| `felo_2006/site/cmd/threshold` | Gas-threshold setting. |
| `felo_2006/site/cmd/rise` | Gas-rise threshold setting. |
| `felo_2006/site/cmd/calibrate` | Baseline calibration command. |
| `felo_2006/site/cmd/selftest` | Self-test command. |
| `felo_2006/site/cmd/ack` | Command response. |
| `felo_2006/camera/frame` | One raw JPEG frame per message. |
| `felo_2006/camera/status` | Camera status message. |

The bridge checks the CRC attached to each STM32 serial frame before forwarding it. The camera targets five frames per second and skips JPEGs larger than 40,000 bytes. Actual delivery depends on the connection. The hosted dashboard marks the camera unavailable after five seconds without an accepted frame.

## Running the prototype

1. Import `STM32/` into STM32CubeIDE, build the project and program the STM32 through ST-LINK.
2. Open `iotproject_esp8266/iotproject_esp8266.ino` in Arduino IDE. Install the ESP8266 board package and the required ArduinoMqttClient and ArduinoJson libraries. Configure Wi-Fi and email settings, select the NodeMCU board and upload.
3. Open `sketch_nov24a/sketch_nov24a.ino`. Install the Espressif ESP32 board package and ArduinoMqttClient, configure Wi-Fi, select **AI Thinker ESP32-CAM** and upload.
4. Power the nodes and use the serial monitors at 115200 baud to inspect connection and publishing messages.
5. Open the deployed dashboard to view incoming MQTT data, or serve the hosted-dashboard folder locally from the repository root.

```bash
python -m http.server 8000 --directory Sitewatch-Vercel
```

Open `http://localhost:8000` in a browser. For the local Python camera route, run the following from the repository root.

```bash
python -m pip install Flask "paho-mqtt>=2,<3"
python Sitewatch/camera_stream.py
```

The camera test page is available at `http://127.0.0.1:5000`. To open the local dashboard, run the following in a second terminal and visit `http://localhost:8000` on the same laptop.

```bash
python -m http.server 8000 --directory Sitewatch
```

## Team contributions

| Member | Contribution |
| --- | --- |
| **Yara Mahmoud** | Reviewed component datasheets and planned the hardware connections. Developed the dashboard and deployed it on Vercel. |
| **Felopater** | Performed hardware and firmware testing and captured the test screenshots used as evidence. |
| **Hagar** | Configured and integrated MQTT connectivity for the ESP8266 bridge and ESP32-CAM. |
| **Yassin** | Developed the email-alert functionality. |
| **All team members** | Assembled the hardware connections together and collaboratively developed, edited and integrated the STM32, ESP8266 and ESP32-CAM firmware during implementation. |

These contributions describe the team's division of work. Firmware development and integration were shared activities.

## Course work and verification

New work completed for this course includes integrating the sensors and embedded nodes, adding sensor timing variables, configuring MQTT telemetry and camera delivery, implementing email alerts, and developing and deploying the dashboard.

The team's G2 evidence includes STM32CubeIDE Live Expressions screenshots, serial-monitor output and a demonstration video. The screenshots document sensor values, timing variables, counters and serial messages. The submitted video demonstrates door movement, MQTT communication and the resulting dashboard update.

These records support the demonstrated functions. Full requirement acceptance still requires the specified trial counts and timing measurements. G3 work includes implementing and evaluating the camera CV model, measuring event-to-screen latency, testing the 60-second outage requirement, and verifying authentication, recovery and sustained operation. The dashboard's activity list currently stores recent entries in browser memory; persistent audit logging remains a separate requirement to verify.

## Reused components and AI assistance

The project uses STM32 HAL and CMSIS, Arduino board cores, ArduinoMqttClient, ArduinoJson, MQTT.js, Espressif's camera driver, Flask and Paho MQTT.

AI assistance covered firmware edits, troubleshooting and dashboard integration. The team assembled the hardware, integrated the components and checked the demonstrated outputs using the submitted test evidence.


## G3 computer vision

The local prototype adds YOLO pose tracking, per-person dwell estimates, behavior rules, snapshots, count deviation alerts and activity history. Original sensor cards, raw camera view and activity log are retained. See [README-G3.md](README-G3.md) for installation, local dashboard access, Vercel connection and acceptance tests. Meeting the stated accuracy targets still requires formal trials.


### Activate live CV analytics on Vercel

**Requirements:** Python 3.11, Git, a powered ESP32-CAM with the Sitewatch firmware, and a working network connection. The pretrained YOLO pose model runs on the laptop, not on Vercel.

1. Clone the main repository (or pull the latest changes). Open Git Bash in the repository root.

   ```bash
   git clone https://github.com/yaramahmoudd11/iot-project.git
   cd iot-project
   ```

2. Set up the virtual environment once, if it is not already installed:

   ```bash
   py -3.11 -m venv .venv
   source .venv/Scripts/activate
   python -m pip install -r Sitewatch/requirements-cv.txt
   ```

3. Start the CV service from the repository root. For a controlled classroom test using the existing public MQTT broker:

   ```bash
   source .venv/Scripts/activate
   python Sitewatch/cv_service.py --source mqtt --allow-public-demo
   ```

   Keep this terminal running. The first run may download the pretrained model. For a webcam-only test, use `python Sitewatch/cv_service.py --source webcam` instead.

4. Open the [deployed Sitewatch dashboard](https://sitewatch-dashboard-gamma.vercel.app/) on the same laptop. Scroll below the existing Activity log to **People & safety analytics** and select **Connect live analytics**. If Chrome requests loopback/local-network access, allow it for this trusted project. Alternatively, open the [local CV dashboard](http://127.0.0.1:5050/) directly.

5. Check that the CV panel reports `Live · MQTT`, shows the annotated camera, and updates the people count, individual dwell times, behavior flags, snapshots, recent CV activity and completed tracks. Set the manual expected count to test count-deviation alerts.

**Troubleshooting:** If the panel does not connect, verify `http://127.0.0.1:5050/` opens, the correct version of the CV service is running, and the camera's Serial Monitor shows published frames. Restart the service after updating its files. The Vercel frontend does not run the Python model; remote devices cannot access another laptop's localhost.

**Privacy and validation:** CV snapshots and tracking history remain in local process memory. The existing public MQTT camera transport is suitable only for controlled, consented demonstrations; use a private authenticated camera broker and an access-controlled backend for real monitoring. Behavior flags require human review; the 90% counting target and 9/10 behavior target must be verified through acceptance tests.

See [README-G3.md](README-G3.md) for camera configuration, behavior rules, setup and acceptance-test details.
