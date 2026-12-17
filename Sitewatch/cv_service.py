"""Run locally from the repository root; no public upload of CV results."""
import argparse
import os
from pathlib import Path
import threading
import time
import uuid
import cv2
import numpy as np
from flask import Flask, Response, jsonify, send_from_directory, abort, request
from ultralytics import YOLO
import paho.mqtt.client as mqtt
from cv_engine import Engine, Rules

ROOT=Path(__file__).resolve().parents[1]
DASH=ROOT/'Sitewatch-Vercel'
parser=argparse.ArgumentParser()
parser.add_argument('--source',choices=['webcam','mqtt'],default='webcam')
parser.add_argument('--camera-index',type=int,default=0)
parser.add_argument('--broker',default=os.getenv('MQTT_HOST','broker.hivemq.com'))
parser.add_argument('--port',type=int,default=int(os.getenv('MQTT_PORT','1883')))
parser.add_argument('--topic',default=os.getenv('CAMERA_TOPIC','felo_2006/camera/frame'))
parser.add_argument('--tls',action='store_true')
parser.add_argument('--allow-public-demo',action='store_true')
parser.add_argument('--model',default='yolo11n-pose.pt')
parser.add_argument('--device',default='cpu')
parser.add_argument('--imgsz',type=int,default=640)
parser.add_argument('--fps',type=float,default=5)
parser.add_argument('--still-seconds',type=float,default=5)
parser.add_argument('--expected-count',type=int,default=None)
parser.add_argument('--http-port',type=int,default=5050)
args=parser.parse_args()
if args.fps<=0 or args.still_seconds<=0 or (args.expected_count is not None and args.expected_count<0): parser.error('invalid settings')
if args.source=='mqtt' and args.broker=='broker.hivemq.com' and not args.allow_public_demo:
    parser.error('Public MQTT exposes camera images. Use private broker or --allow-public-demo only with consenting staged subjects.')
if not (DASH/'index.html').is_file(): parser.error('Extract the ZIP into the original iot-project repository root.')
app=Flask(__name__,static_folder=None)
app.config['TRUSTED_HOSTS']=['127.0.0.1','localhost']
HOSTED_ORIGIN='https://sitewatch-dashboard-gamma.vercel.app'
engine=Engine(Rules(still_seconds=args.still_seconds))
lock=threading.Lock(); inbox=threading.Condition(); pending=None
model=None; error=None; model_ready=False; input_time=None

@app.after_request
def headers(response):
    response.headers['Cache-Control']='no-store'
    response.headers['X-Content-Type-Options']='nosniff'
    if request.path == '/cv-panel':
        response.headers['Content-Security-Policy'] = f"frame-ancestors 'self' {HOSTED_ORIGIN}"
    else:
        response.headers['Content-Security-Policy'] = "frame-ancestors 'self'"
        response.headers['Cross-Origin-Resource-Policy'] = 'same-origin'
    return response

@app.get('/cv-panel')
def standalone_panel():
    # Only the frame document is embeddable. The API and photos stay same-origin.
    return Response('''<!doctype html>
<html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width, initial-scale=1">
<title>Sitewatch CV analytics</title><link rel="stylesheet" href="/cv-ui.css">
<style>
:root{color-scheme:dark} :root[data-theme="light"]{color-scheme:light}
body{margin:0;color:CanvasText;background:Canvas;font:15px system-ui,sans-serif}
.cv-panel{margin:0;padding:16px;box-sizing:border-box}.eyebrow{font-size:11px;letter-spacing:1px;font-weight:600}
</style></head><body><main></main><script src="/cv-ui.js"></script><script src="/cv-panel-bridge.js"></script></body></html>''',mimetype='text/html')

@app.get('/cv-panel-bridge.js')
def panel_bridge():
    return send_from_directory(Path(__file__).parent,'cv_panel_bridge.js')

@app.get('/')
def dashboard():
    html=(DASH/'index.html').read_text(encoding='utf-8')
    html=html.replace('</body>','<link rel="stylesheet" href="/cv-ui.css"><script src="/cv-ui.js"></script></body>')
    return Response(html,mimetype='text/html')

@app.get('/cv-ui.js')
def ui_js(): return send_from_directory(Path(__file__).parent,'cv_ui.js')
@app.get('/cv-ui.css')
def ui_css(): return send_from_directory(Path(__file__).parent,'cv_ui.css')
@app.get('/app.js')
def original_js():
    # Keep the original dashboard unchanged; CV analytics are appended separately.
    js=(DASH/'app.js').read_text(encoding='utf-8')
    return Response(js,mimetype='application/javascript')
@app.get('/<path:name>')
def assets(name):
    if name not in ('style.css','site.jpg','cv-embed.js'): abort(404)
    return send_from_directory(DASH,name)

@app.get('/api/cv')
def state():
    with lock:
        now=time.monotonic()
        engine.prune(now)
        fresh=engine.last_frame is not None and now-engine.last_frame<=5
        data=engine.state()
        if not fresh:
            data.update(count=None,untracked=0,people=[])
        data.update(online=fresh, model_ready=model_ready,error=error,source=args.source,
                    expected_count=args.expected_count,server_time=time.time(),
                    available_photos=list(engine.photos))
    return jsonify(data)

@app.get('/api/cv/photo/<key>')
def photo(key):
    with lock: item=engine.photos.get(key)
    if not item: abort(404)
    return Response(item[1],mimetype='image/jpeg')
@app.get('/api/cv/frame')
def frame():
    with lock:
        if engine.last_frame is None or time.monotonic()-engine.last_frame>5 or engine.annotated is None: abort(404)
        data=engine.annotated
    return Response(data,mimetype='image/jpeg')

def submit(image):
    global pending,input_time
    now=time.monotonic()
    with inbox:
        pending=(image,now,time.time()); input_time=now; inbox.notify()

def on_connect(client,userdata,flags,reason_code,properties):
    if not reason_code.is_failure: client.subscribe(args.topic,qos=0)
    else: print('MQTT connection rejected:',reason_code)

def on_message(client,userdata,message):
    if message.retain or not 4<len(message.payload)<=500_000: return
    if not message.payload.startswith(b'\xff\xd8'): return
    frame=cv2.imdecode(np.frombuffer(message.payload,dtype=np.uint8),cv2.IMREAD_COLOR)
    if frame is not None: submit(frame)

def mqtt_start():
    c=mqtt.Client(mqtt.CallbackAPIVersion.VERSION2,client_id='sitewatch-cv-'+uuid.uuid4().hex[:10])
    c.on_connect=on_connect; c.on_message=on_message
    if os.getenv('MQTT_USERNAME'): c.username_pw_set(os.environ['MQTT_USERNAME'],os.getenv('MQTT_PASSWORD'))
    if args.tls: c.tls_set()
    c.connect_async(args.broker,args.port,60); c.loop_start()
    return c

def webcam():
    global error
    cap=cv2.VideoCapture(args.camera_index)
    if not cap.isOpened():
        with lock: error='Cannot open webcam. Check camera index and permissions.'
        return
    try:
        while True:
            ok,frame=cap.read()
            if ok: submit(frame)
            time.sleep(1/args.fps)
    finally: cap.release()

def worker():
    global model,model_ready,error,pending
    try:
        model=YOLO(args.model)
        with lock: model_ready=True
    except Exception as exc:
        with lock: error=f'Model load failed: {exc}'
        return
    last=None
    while True:
        with inbox:
            if pending is None: inbox.wait(timeout=.25)
            item=pending; pending=None
        if item is None:
            if last is not None and time.monotonic()-last>5:
                with lock: engine.reset()
                last=None
                # Fresh tracker after camera outage; weights are cached locally.
                model=YOLO(args.model)
            continue
        image,now,wall=item
        if time.monotonic()-now>5: continue
        if last is not None and now-last>5:
            with lock: engine.reset()
            model=YOLO(args.model)
        if last is not None and now-last<1/args.fps: continue
        try:
            result=model.track(image,persist=True,tracker='bytetrack.yaml',classes=[0],
                               conf=.35,imgsz=args.imgsz,device=args.device,verbose=False)[0]
            with lock:
                engine.update(image,result,now,wall); error=None
            last=now
        except Exception as exc:
            with lock: error=f'Inference error: {exc}'; engine.reset()
            last=None
            time.sleep(1)

if __name__=='__main__':
    threading.Thread(target=worker,daemon=True).start()
    client=None
    if args.source=='mqtt': client=mqtt_start()
    else: threading.Thread(target=webcam,daemon=True).start()
    try: app.run(host='127.0.0.1',port=args.http_port,threaded=True,use_reloader=False)
    finally:
        if client: client.disconnect(); client.loop_stop()
