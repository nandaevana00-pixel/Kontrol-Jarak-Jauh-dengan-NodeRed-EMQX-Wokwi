#include <WiFi.h>
#include <PubSubClient.h>
#include <DHT.h>
#include <ESP32Servo.h>

#define DHTPIN 15
#define DHTTYPE DHT22
#define LED_PIN 2
#define BUZZER_PIN 4
#define SERVO_PIN 13

#define PWM_FREQ 5000
#define PWM_RES  8
#define TEMP_THRESHOLD 35.0

const char* NIM = "2310020085";
const char* ssid = "Wokwi-GUEST";
const char* password = "";
const char* mqtt_server = "broker.emqx.io";
const int mqtt_port = 1883;

// Topik MQTT
String topicTemp       = "iot/" + String(NIM) + "/sensor/suhu";
String topicAlarm      = "iot/" + String(NIM) + "/alarm/suhu";
String topicModeCmd    = "iot/" + String(NIM) + "/mode";
String topicLedCmd     = "iot/" + String(NIM) + "/aktuator/led";
String topicPwmCmd     = "iot/" + String(NIM) + "/aktuator/pwm";
String topicBuzzerCmd  = "iot/" + String(NIM) + "/aktuator/buzzer";
String topicServoCmd   = "iot/" + String(NIM) + "/aktuator/servo";

String topicModeSt     = "iot/" + String(NIM) + "/status/mode";
String topicLedSt      = "iot/" + String(NIM) + "/status/led";
String topicBuzzerSt   = "iot/" + String(NIM) + "/status/buzzer";
String topicServoSt    = "iot/" + String(NIM) + "/status/servo";

WiFiClient espClient;
PubSubClient client(espClient);
DHT dht(DHTPIN, DHTTYPE);
Servo ventilasiServo;

unsigned long lastPublish = 0;
unsigned long lastMqttAttempt = 0;
unsigned long lastWifiAttempt = 0;

const unsigned long publishInterval = 5000;
const unsigned long mqttRetryInterval = 3000;
const unsigned long wifiRetryInterval = 2000;

String currentMode = "AUTO"; // "AUTO" atau "MANUAL"
String ledState = "OFF";
String buzzerState = "OFF";
int pwmValue = 0;
int servoAngle = 0;
float lastTemp = NAN;

void writeLedPwm(int duty) {
#if defined(ESP_ARDUINO_VERSION_MAJOR) && (ESP_ARDUINO_VERSION_MAJOR >= 3)
  ledcWrite(LED_PIN, duty);
#else
  analogWrite(LED_PIN, duty);
#endif
}

void setupLedPwm() {
#if defined(ESP_ARDUINO_VERSION_MAJOR) && (ESP_ARDUINO_VERSION_MAJOR >= 3)
  ledcAttach(LED_PIN, PWM_FREQ, PWM_RES);
#else
  pinMode(LED_PIN, OUTPUT);
#endif
  writeLedPwm(0);
}

void setBuzzer(bool on) {
  buzzerState = on ? "ON" : "OFF";
  digitalWrite(BUZZER_PIN, on ? HIGH : LOW);
  Serial.println("Buzzer -> " + buzzerState);
  if (client.connected()) {
    client.publish(topicBuzzerSt.c_str(), buzzerState.c_str(), true);
  }
}

void setServoAngle(int angle) {
  servoAngle = constrain(angle, 0, 180);
  ventilasiServo.write(servoAngle);
  Serial.println("Servo -> " + String(servoAngle) + " deg");
  if (client.connected()) {
    String payload = String(servoAngle) + "°";
    client.publish(topicServoSt.c_str(), payload.c_str(), true);
  }
}

void applyPwm(int val) {
  pwmValue = constrain(val, 0, 255);
  writeLedPwm(pwmValue);
  ledState = (pwmValue > 0) ? "ON" : "OFF";
  Serial.println("Set PWM LED -> " + String(pwmValue));
  if (client.connected()) {
    client.publish(topicLedSt.c_str(), ledState.c_str(), true);
  }
}

void applyAutoLogic(float temp) {
  if (isnan(temp)) return;
  if (temp > TEMP_THRESHOLD) {
    setBuzzer(true);
    setServoAngle(90);
  } else {
    setBuzzer(false);
    setServoAngle(0);
  }
}

void setMode(String newMode) {
  newMode.toUpperCase();
  newMode.trim();
  if (newMode != "AUTO" && newMode != "MANUAL") {
    Serial.println("Mode tidak dikenali: " + newMode);
    return;
  }
  currentMode = newMode;
  Serial.println("Mode aktif -> " + currentMode);
  if (client.connected()) {
    client.publish(topicModeSt.c_str(), currentMode.c_str(), true);
  }
  if (currentMode == "AUTO" && !isnan(lastTemp)) {
    applyAutoLogic(lastTemp);
  }
}

void publishAllStatus() {
  if (!client.connected()) return;
  client.publish(topicModeSt.c_str(), currentMode.c_str(), true);
  client.publish(topicLedSt.c_str(), ledState.c_str(), true);
  client.publish(topicBuzzerSt.c_str(), buzzerState.c_str(), true);
  String servoPayload = String(servoAngle) + "°";
  client.publish(topicServoSt.c_str(), servoPayload.c_str(), true);
}

void callback(char* topic, byte* payload, unsigned int length) {
  String rawMsg = "";
  for (unsigned int i = 0; i < length; i++) {
    rawMsg += (char)payload[i];
  }
  rawMsg.trim();

  String upperMsg = rawMsg;
  upperMsg.toUpperCase();
  String t = String(topic);

  Serial.println("Terima [" + t + "]: '" + rawMsg + "'");

  if (t == topicModeCmd) {
    setMode(upperMsg);
  } else if (t == topicLedCmd) {
    if (upperMsg == "ON") applyPwm(255);
    else if (upperMsg == "OFF") applyPwm(0);
  } else if (t == topicPwmCmd) {
    int parsed = rawMsg.toInt();
    if (parsed > 0 || rawMsg == "0") {
      applyPwm(parsed);
    }
  } else if (t == topicBuzzerCmd) {
    if (currentMode == "MANUAL") {
      if (upperMsg == "ON") setBuzzer(true);
      else if (upperMsg == "OFF") setBuzzer(false);
    } else {
      Serial.println("Abaikan perintah buzzer: mode sedang AUTO");
    }
  } else if (t == topicServoCmd) {
    if (currentMode == "MANUAL") {
      int deg = rawMsg.toInt();
      if (deg > 0 || rawMsg == "0") {
        setServoAngle(deg);
      }
    } else {
      Serial.println("Abaikan perintah servo: mode sedang AUTO");
    }
  }
}

void ensureWiFi() {
  if (WiFi.status() == WL_CONNECTED) return;
  unsigned long now = millis();
  if (now - lastWifiAttempt >= wifiRetryInterval || lastWifiAttempt == 0) {
    lastWifiAttempt = now;
    if (WiFi.getMode() != WIFI_STA) {
      WiFi.mode(WIFI_STA);
      WiFi.setSleep(false);
    }
    Serial.println("Menghubungkan ke WiFi " + String(ssid) + "...");
    WiFi.begin(ssid, password);
  }
}

void ensureMQTT() {
  if (WiFi.status() != WL_CONNECTED || client.connected()) return;
  unsigned long now = millis();
  if (now - lastMqttAttempt >= mqttRetryInterval || lastMqttAttempt == 0) {
    lastMqttAttempt = now;
    String clientId = "ESP32-L3-" + String(NIM) + "-" + String(random(0x1000, 0xFFFF), HEX);
    Serial.print("Menghubungkan ke EMQX (" + clientId + ")... ");
    if (client.connect(clientId.c_str())) {
      Serial.println("terhubung!");
      client.subscribe(topicModeCmd.c_str());
      client.subscribe(topicLedCmd.c_str());
      client.subscribe(topicPwmCmd.c_str());
      client.subscribe(topicBuzzerCmd.c_str());
      client.subscribe(topicServoCmd.c_str());
      publishAllStatus();
    } else {
      Serial.println("gagal (rc=" + String(client.state()) + ")");
    }
  }
}

void setup() {
  Serial.begin(115200);
  delay(200);

  pinMode(BUZZER_PIN, OUTPUT);
  digitalWrite(BUZZER_PIN, LOW);

  setupLedPwm();
  ventilasiServo.setPeriodHertz(50);
  ventilasiServo.attach(SERVO_PIN, 500, 2400);
  ventilasiServo.write(0);

  dht.begin();
  client.setServer(mqtt_server, mqtt_port);
  client.setCallback(callback);
  ensureWiFi();
}

void loop() {
  ensureWiFi();
  ensureMQTT();
  if (client.connected()) {
    client.loop();
  }

  unsigned long now = millis();
  if (now - lastPublish >= publishInterval) {
    lastPublish = now;
    float temp = dht.readTemperature();
    if (!isnan(temp)) {
      lastTemp = temp;
      String tempStr = String(temp, 1);

      if (client.connected()) {
        client.publish(topicTemp.c_str(), tempStr.c_str(), false);
        Serial.println("Publish suhu -> " + tempStr + " C");

        String alarmMsg = (temp > TEMP_THRESHOLD)
          ? ("ALARM: Suhu tinggi " + tempStr + " C (> 35.0 C)")
          : ("NORMAL: " + tempStr + " C");
        client.publish(topicAlarm.c_str(), alarmMsg.c_str(), true);
      }

      if (currentMode == "AUTO") {
        applyAutoLogic(temp);
      }
    } else {
      Serial.println("Gagal membaca DHT22!");
    }
  }
}