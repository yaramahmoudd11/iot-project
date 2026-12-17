#include <WiFi.h>
#include <ArduinoMqttClient.h>
#include "esp_camera.h"

// ---------- Saved Wi-Fi networks ----------
struct WiFiCredentials {
  const char* ssid;
  const char* password;
};

#if __has_include("wifi_secrets.h")
#include "wifi_secrets.h"
#else
#include "wifi_secrets.example.h"
#endif

const size_t NETWORK_COUNT =
    sizeof(WIFI_NETWORKS) / sizeof(WIFI_NETWORKS[0]);

const uint32_t WIFI_TIMEOUT_MS = 15000;
size_t nextNetwork = 0;

// ---------- MQTT ----------
const char* MQTT_HOST = "broker.hivemq.com";
const int MQTT_PORT = 1883;

const char* TOPIC_FRAME  = "felo_2006/camera/frame";
const char* TOPIC_STATUS = "felo_2006/camera/status";

WiFiClient networkClient;
MqttClient mqtt(networkClient);

const uint32_t MQTT_RETRY_MS = 3000;
uint32_t lastMqttAttempt = 0;

// ---------- Camera ----------
const uint32_t FRAME_INTERVAL_MS = 200;
const size_t MAX_FRAME_BYTES = 40000;

uint32_t lastFrameTime = 0;
uint32_t frameCount = 0;
uint32_t skippedFrames = 0;

bool initCamera()
{
  camera_config_t config = {};

  config.ledc_channel = LEDC_CHANNEL_0;
  config.ledc_timer = LEDC_TIMER_0;

  // AI Thinker ESP32-CAM pin mapping
  config.pin_d0 = 5;
  config.pin_d1 = 18;
  config.pin_d2 = 19;
  config.pin_d3 = 21;
  config.pin_d4 = 36;
  config.pin_d5 = 39;
  config.pin_d6 = 34;
  config.pin_d7 = 35;

  config.pin_xclk = 0;
  config.pin_pclk = 22;
  config.pin_vsync = 25;
  config.pin_href = 23;
  config.pin_sccb_sda = 26;
  config.pin_sccb_scl = 27;
  config.pin_pwdn = 32;
  config.pin_reset = -1;

  config.xclk_freq_hz = 20000000;
  config.pixel_format = PIXFORMAT_JPEG;
  config.jpeg_quality = 12;
  config.fb_count = 1;

  if (psramFound()) {
    config.frame_size = FRAMESIZE_QVGA;
    config.fb_location = CAMERA_FB_IN_PSRAM;
  } else {
    Serial.println("PSRAM unavailable. Using smaller frames.");
    config.frame_size = FRAMESIZE_QQVGA;
    config.fb_location = CAMERA_FB_IN_DRAM;
  }

  esp_err_t result = esp_camera_init(&config);

  if (result != ESP_OK) {
    Serial.printf("Camera init failed: 0x%x\n", result);
    return false;
  }

  Serial.println("Camera initialized.");
  return true;
}

// Try one network. The next call tries the next saved network.
void connectWiFi()
{
  if (WiFi.status() == WL_CONNECTED) {
    return;
  }

  const WiFiCredentials& candidate = WIFI_NETWORKS[nextNetwork];
  nextNetwork = (nextNetwork + 1) % NETWORK_COUNT;

  // Close the old socket and stop the station before changing credentials.
  networkClient.stop();
  if (!WiFi.mode(WIFI_OFF)) {
    Serial.println("Could not stop Wi-Fi. Retrying.");
    delay(1000);
    return;
  }

  delay(200);

  if (!WiFi.mode(WIFI_STA)) {
    Serial.println("Could not start Wi-Fi station. Retrying.");
    delay(1000);
    return;
  }

  WiFi.setAutoReconnect(false);
  Serial.printf("Trying Wi-Fi: %s\n", candidate.ssid);
  WiFi.begin(candidate.ssid, candidate.password);

  const uint32_t started = millis();

  while (WiFi.status() != WL_CONNECTED &&
         millis() - started < WIFI_TIMEOUT_MS) {
    delay(100);
  }

  if (WiFi.status() == WL_CONNECTED) {
    WiFi.setSleep(false);
    Serial.print("Connected to Wi-Fi: ");
    Serial.println(WiFi.SSID());
    Serial.print("IP address: ");
    Serial.println(WiFi.localIP());
  } else {
    Serial.printf("Timed out on %s. Switching networks.\n", candidate.ssid);
  }
}

void connectMQTT()
{
  const uint32_t now = millis();
  if (now - lastMqttAttempt < MQTT_RETRY_MS) {
    return;
  }
  lastMqttAttempt = now;

  Serial.println("Connecting to MQTT...");

  if (!mqtt.connect(MQTT_HOST, MQTT_PORT)) {
    Serial.printf("MQTT failed. Error: %d\n", mqtt.connectError());
    return;
  }

  Serial.println("MQTT connected.");

  const char status[] = "{\"online\":true}";
  if (mqtt.beginMessage(TOPIC_STATUS, (unsigned long)(sizeof(status) - 1),
                        false, 1)) {
    mqtt.print(status);
    mqtt.endMessage();
  }
}

void publishFrame()
{
  camera_fb_t* frame = esp_camera_fb_get();

  if (frame == nullptr) {
    skippedFrames++;
    Serial.println("Camera capture failed.");
    return;
  }

  const size_t size = frame->len;

  // The dashboard expects one complete raw JPEG per MQTT message.
  const bool validJpeg =
      frame->format == PIXFORMAT_JPEG &&
      size >= 4 && size <= MAX_FRAME_BYTES &&
      frame->buf[0] == 0xFF && frame->buf[1] == 0xD8 &&
      frame->buf[size - 2] == 0xFF && frame->buf[size - 1] == 0xD9;

  if (!validJpeg) {
    skippedFrames++;
    Serial.printf("Frame skipped: %u bytes\n", (unsigned int)size);
    esp_camera_fb_return(frame);
    return;
  }

  bool sent = false;

  if (mqtt.beginMessage(TOPIC_FRAME, (unsigned long)size, false, 0)) {
    const size_t written = mqtt.write(frame->buf, size);

    if (written == size) {
      sent = mqtt.endMessage();
    }
  }

  esp_camera_fb_return(frame);

  if (sent) {
    frameCount++;
    Serial.printf("Frame #%lu sent | %u bytes\n",
                  (unsigned long)frameCount, (unsigned int)size);
  } else {
    skippedFrames++;
    Serial.println("Frame publish failed. Reconnecting to MQTT.");
    networkClient.stop();
  }
}

void setup()
{
  Serial.begin(115200);
  delay(1000);
  Serial.println("\nSITEWATCH CAM - DUAL WIFI V2");

  if (!initCamera()) {
    while (true) {
      delay(1000);
    }
  }

  WiFi.persistent(false);

  const uint64_t chipId = ESP.getEfuseMac();
  char clientId[32];
  snprintf(clientId, sizeof(clientId), "sitewatch-cam-%012llX",
           (unsigned long long)chipId);

  mqtt.setId(clientId);
  mqtt.setKeepAliveInterval(15000);
  mqtt.setConnectionTimeout(5000);
}

void loop()
{
  if (WiFi.status() != WL_CONNECTED) {
    connectWiFi();
    return;
  }

  if (!mqtt.connected()) {
    connectMQTT();
    delay(10);
    return;
  }

  mqtt.poll();

  const uint32_t now = millis();
  if (now - lastFrameTime >= FRAME_INTERVAL_MS) {
    lastFrameTime = now;
    publishFrame();
  }

  delay(1);
}