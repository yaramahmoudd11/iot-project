#include <ArduinoMqttClient.h>
#include <ArduinoJson.h>
#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <WiFiClientSecure.h>
#include <bearssl/bearssl_hmac.h> // ESP8266 only
#include "alert_secret.h"
static_assert(sizeof(SIGNING_KEY_HEX) == 65, "Paste SIGNING_KEY into alert_secret.h");

#if defined(ESP32)
#include <WiFi.h>
HardwareSerial stmSerial(2);
#elif defined(ESP8266)
#include <ESP8266WiFi.h>
#include <SoftwareSerial.h>
SoftwareSerial stmSerial(D6, D7); // RX, TX
#else
#error Select an ESP32 board or the NodeMCU ESP8266 board.
#endif

// ========================= USER CONFIGURATION =========================

#define TOPIC_PREFIX "felo_2006/"

const char *const WIFI_SSID = "iPhone (2)";
const char *const WIFI_PASSWORD = "CHANGE_ME";
const struct {
  const char *ssid;
  const char *password;
} networks[] = {
  {"AMA", "$$123Four5$$"},
  {WIFI_SSID, WIFI_PASSWORD}  // iPhone (2)
};
struct EmailAlert;

void tryNextWiFi() {
  static size_t next = 0;
  Serial.print("Trying WiFi: ");
  Serial.println(networks[next].ssid);
  WiFi.begin(networks[next].ssid, networks[next].password);
  next = (next + 1) % (sizeof(networks) / sizeof(networks[0]));
}
const char *const MQTT_HOST = "broker.hivemq.com";
const char *const MQTT_USER = "";
const char *const MQTT_PASSWORD = "";

// Gmail SMTP settings for the iotproject application.
const char *const SMTP_HOST = "smtp.gmail.com";
constexpr uint16_t SMTP_PORT = 465; // Implicit SSL/TLS
const char *const SENDER_EMAIL = "hagaratallah3@gmail.com";
const char *const RECIPIENT_EMAILS[] = {
  "s-hagar.atallah@zewailcity.edu.eg",
  "s-yassin.elbedwihy@zewailcity.edu.eg",
  "s-yara.abdalrazek@zewailcity.edu.eg",
  "s-filopater.talaat@zewailcity.edu.eg"
};
constexpr size_t RECIPIENT_COUNT = sizeof(RECIPIENT_EMAILS) / sizeof(RECIPIENT_EMAILS[0]);
// Extra recipients added from the dashboard
constexpr size_t MAX_EXTRA = 5;
char extraEmails[MAX_EXTRA][65];
size_t extraCount;
uint32_t recipientsVersion;

size_t totalRecipients() { return RECIPIENT_COUNT + extraCount; }
const char *recipientAt(size_t i)
{
  return i < RECIPIENT_COUNT ? RECIPIENT_EMAILS[i] : extraEmails[i - RECIPIENT_COUNT];
}

const char *const GMAIL_APP_PASSWORD = "CHANGE_ME";

// Gmail App Password label in Google is: iotproject
// The label is not the password. Generate an App Password at:
// https://myaccount.google.com/apppasswords

// ============================== SETTINGS ==============================

constexpr size_t FRAME_BYTES = 256;
constexpr unsigned int QUEUE_SIZE = 32;
constexpr uint32_t REPORT_INTERVAL = 15000;
constexpr uint32_t SERIAL_TIMEOUT = 60000;
constexpr unsigned int EMAIL_QUEUE_SIZE = 8;
constexpr uint32_t EMAIL_COOLDOWN = 300000; // 5 minutes between attempts
constexpr uint32_t SMTP_TIMEOUT = 10000;

enum Kind { TELEMETRY, EVENT, ACK };
struct Record {
  Kind kind;
  time_t receivedAt;
  char body[FRAME_BYTES];
};

struct EmailAlert {
  char state[32];
  char priority[16];
  char door[12];
  uint16_t gas;
  bool flame;
  bool confirmed;
  bool smoke;
  uint32_t sequence;
  time_t timestamp;
  bool recovery;
};

Record queue[QUEUE_SIZE];
unsigned int queued;
uint32_t badFrames, droppedFrames, lastValid, lastWifi, lastConnect, lastReport;
bool serialSeen, frameOverflow, statusPublished, serialStatus;
char frame[FRAME_BYTES];
size_t frameLength;

EmailAlert emailQueue[EMAIL_QUEUE_SIZE];
unsigned int emailHead, emailCount;
uint32_t emailQueueDrops;
uint32_t lastEmailAttempt;
bool alarmStateKnown;
char previousAlarmState[32];

WiFiClient network;
MqttClient mqtt(network);
WiFiClientSecure smtpClient;

// ============================== CRC ====================================

uint16_t frameCrc(const char *text)
{
  uint16_t crc = 0xFFFF;
  while (*text)
  {
    crc ^= static_cast<uint16_t>(static_cast<uint8_t>(*text++)) << 8;
    for (unsigned int bit = 0; bit < 8; bit++)
      crc = static_cast<uint16_t>((crc & 0x8000U) ? (static_cast<uint32_t>(crc) << 1) ^ 0x1021U
                                                  : static_cast<uint32_t>(crc) << 1);
  }
  return crc;
}

// ========================== EMAIL QUEUE =================================

void queueEmail(const EmailAlert &alert)
{
  if (emailCount == EMAIL_QUEUE_SIZE)
  {
    // Preserve the newest state transition if the email queue becomes full.
    emailHead = (emailHead + 1U) % EMAIL_QUEUE_SIZE;
    emailCount--;
    emailQueueDrops++;
  }

  unsigned int tail = (emailHead + emailCount) % EMAIL_QUEUE_SIZE;
  emailQueue[tail] = alert;
  emailCount++;
}

bool isKnownAlarmState(const char *state)
{
  return strcmp(state, "NORMAL") == 0 ||
         strcmp(state, "GAS_SMOKE_WARNING") == 0 ||
         strcmp(state, "FLAME_WARNING") == 0 ||
         strcmp(state, "ESCALATED_FIRE") == 0 ||
         strcmp(state, "URGENT_GAS_LEAK") == 0;
}

void processAlarmState(const char *json)
{
  StaticJsonDocument<512> doc;
  DeserializationError error = deserializeJson(doc, json);
  if (error)
    return;

  const char *type = doc["type"] | "";
  if (strcmp(type, "telemetry") != 0 && strcmp(type, "alarm") != 0)
    return;

  const char *state = doc["state"] | "";
  if (!isKnownAlarmState(state))
    return;

  if (alarmStateKnown && strcmp(state, previousAlarmState) == 0)
    return;

  bool recovery = alarmStateKnown &&
                  strcmp(state, "NORMAL") == 0 &&
                  strcmp(previousAlarmState, "NORMAL") != 0;
  bool abnormal = strcmp(state, "NORMAL") != 0;

  // Do not send a recovery email just because the ESP has restarted
  // and its first received state happens to be NORMAL.
  if (!alarmStateKnown && !abnormal)
  {
    strncpy(previousAlarmState, state, sizeof(previousAlarmState) - 1);
    previousAlarmState[sizeof(previousAlarmState) - 1] = '\0';
    alarmStateKnown = true;
    return;
  }

  EmailAlert alert = {};
  strncpy(alert.state, state, sizeof(alert.state) - 1);
  alert.state[sizeof(alert.state) - 1] = '\0';

  const char *priority = doc["priority"] | "none";
  strncpy(alert.priority, priority, sizeof(alert.priority) - 1);
  alert.priority[sizeof(alert.priority) - 1] = '\0';

  const char *door = doc["door"] | "unknown";
  strncpy(alert.door, door, sizeof(alert.door) - 1);
  alert.door[sizeof(alert.door) - 1] = '\0';

  alert.gas = doc["gas"] | 0;
  alert.flame = doc["flame"] | false;
  alert.confirmed = doc["confirmed"] | false;
  alert.smoke = doc["smoke"] | false;
  alert.sequence = doc["seq"] | 0;
  alert.timestamp = time(nullptr);
  alert.recovery = recovery;

  queueEmail(alert);

  strncpy(previousAlarmState, state, sizeof(previousAlarmState) - 1);
  previousAlarmState[sizeof(previousAlarmState) - 1] = '\0';
  alarmStateKnown = true;

  Serial.print("Alarm state changed: ");
  Serial.println(state);
  if (recovery)
    Serial.println("Recovery email queued.");
  else
    Serial.println("Alert email queued.");
}

// ======================== SMTP / BASE64 =================================

String base64Encode(const char *input)
{
  static const char table[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  String output;
  size_t length = strlen(input);
  output.reserve(((length + 2U) / 3U) * 4U);

  for (size_t i = 0; i < length; i += 3U)
  {
    uint32_t value = static_cast<uint8_t>(input[i]) << 16;
    bool haveSecond = (i + 1U) < length;
    bool haveThird = (i + 2U) < length;
    if (haveSecond)
      value |= static_cast<uint8_t>(input[i + 1U]) << 8;
    if (haveThird)
      value |= static_cast<uint8_t>(input[i + 2U]);

    output += table[(value >> 18) & 0x3F];
    output += table[(value >> 12) & 0x3F];
    output += haveSecond ? table[(value >> 6) & 0x3F] : '=';
    output += haveThird ? table[value & 0x3F] : '=';
  }
  return output;
}

int readSmtpResponse()
{
  uint32_t startedAt = millis();
  String line;
  int responseCode = -1;

  while (static_cast<uint32_t>(millis() - startedAt) < SMTP_TIMEOUT)
  {
    while (smtpClient.available())
    {
      char c = static_cast<char>(smtpClient.read());
      if (c == '\n')
      {
        line.trim();
        Serial.print("SMTP: ");
        Serial.println(line);

        if (line.length() >= 3 && isDigit(line[0]) && isDigit(line[1]) && isDigit(line[2]))
        {
          responseCode = line.substring(0, 3).toInt();
          // A space after the code marks the final line of a multiline reply.
          if (line.length() == 3 || line[3] == ' ')
            return responseCode;
        }
        line = "";
      }
      else if (c != '\r')
      {
        if (line.length() < 250)
          line += c;
      }
    }

    if (!smtpClient.connected() && !smtpClient.available())
      break;
    delay(1);
  }

  Serial.println("SMTP response timeout or connection closed.");
  return responseCode;
}

bool smtpCommand(const String &command, int expectedCode)
{
  smtpClient.print(command);
  smtpClient.print("\r\n");
  int code = readSmtpResponse();
  if (code != expectedCode)
  {
    Serial.print("Unexpected SMTP response. Expected ");
    Serial.print(expectedCode);
    Serial.print(", received ");
    Serial.println(code);
    return false;
  }
  return true;
}

String makeEmailBody(const EmailAlert &alert)
{
  String body;
  body.reserve(600);

  if (alert.recovery)
    body += "The IoT monitoring system has returned to NORMAL.\r\n\r\n";
  else
    body += "WARNING: An abnormal system state has been detected.\r\n\r\n";

  body += "Project: iotproject\r\n";
  body += "\r\nThis is an automated notification from iotproject.\r\n";
  body += "\r\n\r\nFor further monitoring, visit: https://sitewatch-dashboard-gamma.vercel.app/\r\n";
  body += "Current state: "; body += alert.state; body += "\r\n";
  body += "Priority: "; body += alert.priority; body += "\r\n";
  body += "Gas reading: "; body += String(alert.gas); body += "\r\n";
  body += "Flame detected: "; body += alert.flame ? "YES" : "NO"; body += "\r\n";
  body += "Flame confirmed: "; body += alert.confirmed ? "YES" : "NO"; body += "\r\n";
  body += "Smoke detected: "; body += alert.smoke ? "YES" : "NO"; body += "\r\n";
  body += "Door status: "; body += alert.door; body += "\r\n";
  body += "STM32 sequence: "; body += String(alert.sequence); body += "\r\n";

  if (alert.timestamp >= 1700000000)
  {
    body += "Unix timestamp: ";
    body += String(static_cast<unsigned long>(alert.timestamp));
    body += "\r\n";
  }
  else
  {
    body += "Timestamp: unavailable (NTP not synchronized)\r\n";
  }

  return body;
}

bool sendAlertEmail(const EmailAlert &alert)
{
  if (WiFi.status() != WL_CONNECTED)
  {
    Serial.println("Email postponed: Wi-Fi is disconnected.");
    return false;
  }

  if (strlen(GMAIL_APP_PASSWORD) < 16 ||
      strcmp(GMAIL_APP_PASSWORD, "YOUR_16_CHARACTER_GMAIL_APP_PASSWORD") == 0)
  {
    Serial.println("Email not sent: configure GMAIL_APP_PASSWORD first.");
    return false;
  }

  if (time(nullptr) < 1700000000)
  {
    Serial.println("Email postponed: waiting for NTP time synchronization.");
    return false;
  }

smtpClient.stop();
smtpClient.setTimeout(SMTP_TIMEOUT);

// TEMPORARY TESTING ONLY: disables certificate verification.
smtpClient.setInsecure();

#if defined(ESP8266)
// FIX: reduce TLS buffer sizes so the handshake fits in ESP8266 RAM.
smtpClient.setBufferSizes(512, 512);
#endif

Serial.println("================================");
Serial.println("GMAIL SMTP CONNECTION TEST");
Serial.println("================================");

Serial.print("WiFi status: ");
Serial.println(WiFi.status());

Serial.print("ESP8266 IP: ");
Serial.println(WiFi.localIP());

Serial.print("Free heap: ");
Serial.println(ESP.getFreeHeap());

IPAddress smtpIP;

Serial.println("Resolving Gmail SMTP hostname...");

if (WiFi.hostByName(SMTP_HOST, smtpIP) != 1)
{
    Serial.println("DNS FAILED: Cannot resolve smtp.gmail.com");
    return false;
}

Serial.print("Gmail SMTP IP: ");
Serial.println(smtpIP);

Serial.println("Starting TLS connection...");

if (!smtpClient.connect(SMTP_HOST, SMTP_PORT))
{
    Serial.println("SMTP TLS CONNECTION FAILED");

#if defined(ESP8266)
    char sslError[160] = {0};

    int sslErrorCode = smtpClient.getLastSSLError(
        sslError,
        sizeof(sslError)
    );

    Serial.print("SSL error code: ");
    Serial.println(sslErrorCode);

    Serial.print("SSL error details: ");
    Serial.println(sslError);
#endif

    smtpClient.stop();
    return false;
}

Serial.println("TLS CONNECTION SUCCESSFUL!");
  bool ok = (readSmtpResponse() == 220);
  if (ok)
    ok = smtpCommand("EHLO iotproject", 250);
  if (ok)
    ok = smtpCommand("AUTH LOGIN", 334);
  if (ok)
    ok = smtpCommand(base64Encode(SENDER_EMAIL), 334);
  if (ok)
    ok = smtpCommand(base64Encode(GMAIL_APP_PASSWORD), 235);

  if (ok)
  {
    String command = "MAIL FROM:<";
    command += SENDER_EMAIL;
    command += ">";
    ok = smtpCommand(command, 250);
  }

  if (ok)
  {
    // Send one RCPT TO per recipient; succeed if at least one is accepted.
    size_t accepted = 0;
    for (size_t i = 0; i < totalRecipients(); i++)
    {
      String command = "RCPT TO:<";
      command += recipientAt(i);
      command += ">";
      smtpClient.print(command);
      smtpClient.print("\r\n");
      int code = readSmtpResponse();
      if (code == 250 || code == 251)
        accepted++;
      else
      {
        Serial.print("Recipient rejected: ");
        Serial.println(recipientAt(i));
      }
    }
    ok = (accepted > 0);
  }

  if (ok)
    ok = smtpCommand("DATA", 354);

  if (ok)
  {
    String subject;
    if (alert.recovery)
      subject = "[iotproject] System Recovered - NORMAL";
    else
    {
      subject = "[iotproject] ALERT - ";
      subject += alert.state;
    }

    String body = makeEmailBody(alert);
    smtpClient.print("From: iotproject <");
    smtpClient.print(SENDER_EMAIL);
    smtpClient.print(">\r\nTo: ");
    for (size_t i = 0; i < totalRecipients(); i++)
    {
      if (i > 0)
        smtpClient.print(", ");
      smtpClient.print(recipientAt(i));
    }
    smtpClient.print("\r\nSubject: ");
    smtpClient.print(subject);
    smtpClient.print("\r\nMIME-Version: 1.0\r\n");
    smtpClient.print("Content-Type: text/plain; charset=UTF-8\r\n");
    smtpClient.print("Content-Transfer-Encoding: 8bit\r\n\r\n");
    smtpClient.print(body);
    smtpClient.print(".\r\n");
    ok = (readSmtpResponse() == 250);
  }

  if (ok)
  {
    Serial.println("Email accepted by Gmail SMTP.");
    smtpClient.print("QUIT\r\n");
    readSmtpResponse();
  }
  else
  {
    Serial.println("SMTP email transaction failed.");
  }

  smtpClient.stop();
  return ok;
}

void serviceEmailQueue()
{
  if (!emailCount || WiFi.status() != WL_CONNECTED)
    return;

  uint32_t now = millis();
  if (static_cast<uint32_t>(now - lastEmailAttempt) < EMAIL_COOLDOWN)
    return;

  // Apply cooldown to both successful and failed attempts to avoid flooding.
  lastEmailAttempt = now;

  EmailAlert &alert = emailQueue[emailHead];
  if (sendAlertEmail(alert))
  {
    emailHead = (emailHead + 1U) % EMAIL_QUEUE_SIZE;
    emailCount--;
  }
}

// =========================== UART / MQTT ================================

void acceptFrame()
{
  char *separator = strrchr(frame, '*');
  if (!separator || strlen(separator + 1) != 4 ||
      strspn(separator + 1, "0123456789abcdefABCDEF") != 4)
  {
    badFrames++;
    return;
  }

  unsigned long crc = strtoul(separator + 1, nullptr, 16);
  *separator = '\0';
  const size_t length = strlen(frame);
  if (length < 2 || frame[0] != '{' || frame[length - 1] != '}' || frameCrc(frame) != crc)
  {
    badFrames++;
    return;
  }

  Kind kind = EVENT;
  if (strncmp(frame, "{\"type\":\"telemetry\",", 20) == 0)
    kind = TELEMETRY;
  else if (strncmp(frame, "{\"type\":\"ack\",", 14) == 0)
    kind = ACK;
  else if (strncmp(frame, "{\"type\":\"heartbeat\",", 20) != 0 &&
           strncmp(frame, "{\"type\":\"door_", 14) != 0 &&
           strncmp(frame, "{\"type\":\"alarm\",", 16) != 0)
  {
    badFrames++;
    return;
  }

  serialSeen = true;
  lastValid = millis();
  Serial.println(frame);

  if (strncmp(frame, "{\"type\":\"heartbeat\",", 20) == 0)
    return;

  // Detect actual STM32 alarm-state transitions from telemetry/alarm frames.
  processAlarmState(frame);

  if (queued == QUEUE_SIZE)
  {
    unsigned int discard = 0;
    while (discard < queued && queue[discard].kind != TELEMETRY)
      discard++;
    droppedFrames++;
    if (discard == queued)
      return;
    memmove(&queue[discard], &queue[discard + 1], (queued - discard - 1) * sizeof(Record));
    queued--;
  }

  queue[queued].kind = kind;
  queue[queued].receivedAt = time(nullptr);
  memcpy(queue[queued++].body, frame, length + 1);
}

void receiveSerial()
{
  while (stmSerial.available() > 0)
  {
    int byte = stmSerial.read();
    if (byte == '\n')
    {
      if (frameOverflow)
        badFrames++;
      else if (frameLength)
      {
        frame[frameLength] = '\0';
        acceptFrame();
      }
      frameLength = 0;
      frameOverflow = false;
    }
    else if (byte >= 0 && byte != '\r' && !frameOverflow)
    {
      if (frameLength < sizeof(frame) - 1)
        frame[frameLength++] = static_cast<char>(byte);
      else
        frameOverflow = true;
    }
  }
}

bool publish(const char *topic, const char *body, bool retained, uint8_t qos)
{
  const size_t length = strlen(body);
  if (!mqtt.beginMessage(topic, static_cast<unsigned long>(length), retained, qos))
    return false;
  const size_t written = mqtt.print(body);
  return mqtt.endMessage() && written == length;
}

// Message: version|email1,email2|HMAC-SHA256 hex
void updateRecipients(const String &message)
{
  const int first = message.indexOf('|');
  const int last = message.lastIndexOf('|');
  if (first < 1 || last <= first)
    return;

  uint8_t key[32], mac[32];
  for (int i = 0; i < 32; i++)
  {
    char pair[3] = {SIGNING_KEY_HEX[i * 2], SIGNING_KEY_HEX[i * 2 + 1], '\0'};
    key[i] = strtoul(pair, nullptr, 16);
  }

  const String signedText = "recipients|" + message.substring(0, last);
  br_hmac_key_context keyContext;
  br_hmac_context context;
  br_hmac_key_init(&keyContext, &br_sha256_vtable, key, sizeof(key));
  br_hmac_init(&context, &keyContext, 0);
  br_hmac_update(&context, signedText.c_str(), signedText.length());
  br_hmac_out(&context, mac);

  char expected[65];
  for (int i = 0; i < 32; i++)
    snprintf(expected + i * 2, 3, "%02x", mac[i]);
  if (message.substring(last + 1) != expected)
    return;

  const uint32_t version = strtoul(message.c_str(), nullptr, 10);
  if (version < recipientsVersion)
    return;
  recipientsVersion = version;

  extraCount = 0;
  int start = first + 1;
  while (start < last && extraCount < MAX_EXTRA)
  {
    int end = message.indexOf(',', start);
    if (end < 0 || end > last)
      end = last;
    const String email = message.substring(start, end);
    if (email.length() < 65 && email.indexOf('@') > 0 &&
        email.indexOf('\r') < 0 && email.indexOf('\n') < 0 && email.indexOf('>') < 0)
      strcpy(extraEmails[extraCount++], email.c_str());
    start = end + 1;
  }

  const String applied(version);
  publish(TOPIC_PREFIX "site/recipients/applied", applied.c_str(), true, 0);
  Serial.print("Extra email recipients: ");
  Serial.println(extraCount);
}

void onCommand(int size)
{
  const String topic = mqtt.messageTopic();
  if (topic == TOPIC_PREFIX "site/recipients")
  {
    String message;
    while (mqtt.available())
    {
      const int byte = mqtt.read();
      if (byte >= 0 && message.length() < 512)
        message += static_cast<char>(byte);
    }
    updateRecipients(message);
    return;
  }
  char payload[12];
  int length = 0;
  while (mqtt.available())
  {
    int byte = mqtt.read();
    if (length < static_cast<int>(sizeof(payload)) - 1 && byte >= 0)
      payload[length++] = static_cast<char>(byte);
  }
  payload[length] = '\0';

  char command[32];
  if (topic == TOPIC_PREFIX "site/cmd/calibrate")
    strcpy(command, "calibrate");
  else if (topic == TOPIC_PREFIX "site/cmd/selftest")
    strcpy(command, "selftest");
  else if (topic == TOPIC_PREFIX "site/cmd/threshold" || topic == TOPIC_PREFIX "site/cmd/rise")
  {
    if (length == 0 || length != size || length > 4 ||
        strspn(payload, "0123456789") != static_cast<size_t>(length) ||
        strtoul(payload, nullptr, 10) > 4095)
      return;
    snprintf(command, sizeof(command), "%s=%s",
             topic == TOPIC_PREFIX "site/cmd/threshold" ? "threshold" : "rise", payload);
  }
  else
    return;

  char line[40];
  snprintf(line, sizeof(line), "%s*%04X\n", command, static_cast<unsigned int>(frameCrc(command)));
  stmSerial.print(line);
}

bool publishQueued()
{
  if (!queued)
    return true;

  // Send events and replies ahead of routine telemetry.
  unsigned int index = 0;
  while (index < queued && queue[index].kind == TELEMETRY)
    index++;
  if (index == queued)
    index = 0;

  const Record &record = queue[index];
  char timestamp[24] = "null";
  if (record.receivedAt >= 1700000000)
    snprintf(timestamp, sizeof(timestamp), "%lld", static_cast<long long>(record.receivedAt));

  char body[FRAME_BYTES + 40];
  const size_t length = strlen(record.body);
  snprintf(body, sizeof(body), "%.*s,\"timestamp\":%s}",
           static_cast<int>(length - 1), record.body, timestamp);

  const char *topic = record.kind == ACK ? TOPIC_PREFIX "site/cmd/ack" :
                      record.kind == EVENT ? TOPIC_PREFIX "site/events" : TOPIC_PREFIX "site/telemetry";
  if (!publish(topic, body, false, record.kind == TELEMETRY ? 0 : 1))
    return false;

  memmove(&queue[index], &queue[index + 1], (queued - index - 1) * sizeof(Record));
  queued--;
  return true;
}

// ================================ SETUP =================================

void setup()
{
  Serial.begin(115200);

#if defined(ESP32)
  stmSerial.setRxBufferSize(2048);
  stmSerial.begin(9600, SERIAL_8N1, 16, 17);
#else
  stmSerial.begin(9600, SWSERIAL_8N1, D6, D7, false, 512, 2048);
#endif

  WiFi.mode(WIFI_STA);
    while (WiFi.status() != WL_CONNECTED) {
    tryNextWiFi();
    uint32_t started = millis();

    while (WiFi.status() != WL_CONNECTED && millis() - started < 10000) {
      delay(100);
    }
  }

  Serial.print("Connected to WiFi: ");
  Serial.println(WiFi.SSID());

  Serial.print("\nWiFi OK, IP: ");
  Serial.println(WiFi.localIP());

  configTime(0, 0, "pool.ntp.org", "time.nist.gov");

  mqtt.setId("renovation-bridge-felo2006");
  mqtt.setKeepAliveInterval(15000);
  mqtt.setConnectionTimeout(1500);
  if (*MQTT_USER)
    mqtt.setUsernamePassword(MQTT_USER, MQTT_PASSWORD);

  mqtt.beginWill(TOPIC_PREFIX "site/status/bridge", true, 1);
  mqtt.print("{\"online\":false}");
  mqtt.endWill();
  mqtt.onMessage(onCommand);

  lastWifi = millis();
  lastConnect = millis() - 3000;
  lastEmailAttempt = millis() - EMAIL_COOLDOWN;

  Serial.println("IoTProject ESP bridge initialized.");
  Serial.println("SMTP sender: hagaratallah3@gmail.com");
  Serial.println("SMTP recipient: s-hagar.atallah@zewailcity.edu.eg");
  Serial.println("Alarm states: NORMAL, GAS_SMOKE_WARNING, FLAME_WARNING, ESCALATED_FIRE, URGENT_GAS_LEAK");
}

// ================================= LOOP =================================

void loop()
{
  receiveSerial();
  const uint32_t now = millis();

  if (WiFi.status() != WL_CONNECTED)
  {
    if (now - lastWifi >= 10000)
    {
      lastWifi = now;
      tryNextWiFi();
    }
    return;
  }

  if (!mqtt.connected())
  {
    if (now - lastConnect < 3000)
      return;

    lastConnect = now;
    if (!mqtt.connect(MQTT_HOST, 1883))
    {
      Serial.print("MQTT fail, error = ");
      Serial.println(mqtt.connectError());
      return;
    }

    Serial.println("MQTT connected");
    mqtt.subscribe(TOPIC_PREFIX "site/cmd/threshold", 1);
    mqtt.subscribe(TOPIC_PREFIX "site/cmd/rise", 1);
    mqtt.subscribe(TOPIC_PREFIX "site/cmd/calibrate", 1);
    mqtt.subscribe(TOPIC_PREFIX "site/cmd/selftest", 1);
    mqtt.subscribe(TOPIC_PREFIX "site/recipients", 1);

    statusPublished = false;
    lastReport = now - REPORT_INTERVAL;
  }

  mqtt.poll();
  receiveSerial();

  const uint32_t linkNow = millis();
  if (serialSeen && linkNow - lastValid >= SERIAL_TIMEOUT)
    serialSeen = false;

  const bool online = serialSeen;
  if (!statusPublished || online != serialStatus || now - lastReport >= REPORT_INTERVAL)
  {
    if (!publish(TOPIC_PREFIX "site/status/stm32",
                 online ? "{\"online\":true}" : "{\"online\":false}", true, 1))
      return;

    char status[120];
    snprintf(status, sizeof(status),
             "{\"online\":true,\"bad_frames\":%lu,\"queue_drops\":%lu}",
             static_cast<unsigned long>(badFrames),
             static_cast<unsigned long>(droppedFrames));

    if (!publish(TOPIC_PREFIX "site/status/bridge", status, true, 1))
      return;

    lastReport = now;
    serialStatus = online;
    statusPublished = true;
  }

  publishQueued();

  // Send at most one queued email per cooldown interval.
  serviceEmailQueue();
}