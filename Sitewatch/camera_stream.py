
import json
import time
import threading

import paho.mqtt.client as mqtt
from flask import Flask, Response, jsonify

# --------------------------------------------------
# MQTT CONFIGURATION
# --------------------------------------------------

MQTT_BROKER = "broker.hivemq.com"
MQTT_PORT = 1883

CAMERA_FRAME_TOPIC = "felo_2006/camera/frame"
CAMERA_STATUS_TOPIC = "felo_2006/camera/status"

# --------------------------------------------------
# CAMERA STATE
# --------------------------------------------------

app = Flask(__name__)
@app.after_request
def add_cors_headers(response):
    response.headers["Access-Control-Allow-Origin"] = "*"
    response.headers["Access-Control-Allow-Headers"] = "Content-Type"
    response.headers["Access-Control-Allow-Methods"] = "GET, OPTIONS"
    return response
    
frame_lock = threading.Lock()

latest_frame = None
frame_count = 0
last_frame_time = None

camera_status_message = None
mqtt_connected = False

FRAME_TIMEOUT = 5  # seconds


# --------------------------------------------------
# MQTT CALLBACKS
# --------------------------------------------------

def on_connect(client, userdata, flags, reason_code, properties):
    global mqtt_connected

    if reason_code.is_failure:
        mqtt_connected = False
        print("MQTT connection failed:", reason_code)
        return

    mqtt_connected = True
    print("Connected to HiveMQ")

    client.subscribe(CAMERA_FRAME_TOPIC)
    client.subscribe(CAMERA_STATUS_TOPIC)

    print("Subscribed to camera topics")


def on_disconnect(client, userdata, disconnect_flags, reason_code, properties):
    global mqtt_connected

    mqtt_connected = False
    print("MQTT disconnected:", reason_code)


def on_message(client, userdata, message):
    global latest_frame
    global frame_count
    global last_frame_time
    global camera_status_message

    if message.topic == CAMERA_FRAME_TOPIC:

        # ESP32-CAM publishes raw JPEG bytes.
        # Do NOT decode this payload as JSON.

        image_data = message.payload

        # Basic JPEG validation
        if (
            len(image_data) > 4
            and image_data.startswith(b"\xff\xd8")
            and image_data.endswith(b"\xff\xd9")
        ):
            with frame_lock:
                latest_frame = image_data
                frame_count += 1
                last_frame_time = time.time()

            print(
                f"Camera frame received: "
                f"{len(image_data)} bytes | "
                f"Frame #{frame_count}"
            )

        else:
            print("Invalid JPEG frame received")

    elif message.topic == CAMERA_STATUS_TOPIC:

        try:
            camera_status_message = json.loads(
                message.payload.decode("utf-8")
            )

            print("Camera status:", camera_status_message)

        except (UnicodeDecodeError, json.JSONDecodeError):
            print("Invalid camera status message")


# --------------------------------------------------
# MQTT CLIENT
# --------------------------------------------------

mqtt_client = mqtt.Client(
    callback_api_version=mqtt.CallbackAPIVersion.VERSION2,
    client_id="sitewatch-camera-viewer"
)

mqtt_client.on_connect = on_connect
mqtt_client.on_disconnect = on_disconnect
mqtt_client.on_message = on_message


# --------------------------------------------------
# CAMERA STREAM
# --------------------------------------------------

def generate_frames():

    last_sent_count = -1

    while True:

        with frame_lock:
            frame = latest_frame
            current_count = frame_count
            frame_time = last_frame_time

        if frame is None:
            time.sleep(0.1)
            continue

        # Only send a new frame when one arrives.
        if current_count == last_sent_count:
            time.sleep(0.02)
            continue

        # Do not continue streaming stale frames.
        if frame_time is None or time.time() - frame_time > FRAME_TIMEOUT:
            time.sleep(0.1)
            continue

        last_sent_count = current_count

        yield (
            b"--frame\r\n"
            b"Content-Type: image/jpeg\r\n"
            b"Content-Length: " + str(len(frame)).encode() + b"\r\n"
            b"\r\n" + frame + b"\r\n"
        )


@app.route("/video_feed")
def video_feed():

    return Response(
        generate_frames(),
        mimetype="multipart/x-mixed-replace; boundary=frame",
        headers={
            "Cache-Control": "no-cache, no-store, must-revalidate",
            "Pragma": "no-cache",
            "X-Accel-Buffering": "no"
        }
    )


# --------------------------------------------------
# CAMERA STATUS API
# --------------------------------------------------

@app.route("/status")
def camera_status():

    with frame_lock:
        received = latest_frame is not None
        count = frame_count
        frame_time = last_frame_time

    age = (
        round(time.time() - frame_time, 2)
        if frame_time is not None
        else None
    )

    online = (
        received
        and age is not None
        and age <= FRAME_TIMEOUT
    )

    return jsonify({
        "mqtt_connected": mqtt_connected,
        "camera_online": online,
        "frame_received": received,
        "frame_count": count,
        "last_frame_age_seconds": age,
        "camera_status_message": camera_status_message
    })


# --------------------------------------------------
# HOME / TEST PAGE
# --------------------------------------------------

@app.route("/")
def home():

    return """
    <!DOCTYPE html>
    <html>
    <head>
        <title>Sitewatch Camera</title>
        <style>
            body {
                background: #111;
                color: white;
                font-family: Arial;
                text-align: center;
            }

            img {
                width: 80%;
                max-width: 800px;
                border: 2px solid #444;
            }
        </style>
    </head>

    <body>
        <h1>Sitewatch Live Camera</h1>
        <img src="/video_feed">
    </body>
    </html>
    """


# --------------------------------------------------
# START SERVER
# --------------------------------------------------

if __name__ == "__main__":

    print("Connecting to HiveMQ...")

    mqtt_client.connect(
        MQTT_BROKER,
        MQTT_PORT,
        keepalive=60
    )

    mqtt_client.loop_start()

    print("Camera server starting on port 5000")

    app.run(
        host="127.0.0.1",
        port=5000,
        threaded=True,
        debug=False,
        use_reloader=False
    )
