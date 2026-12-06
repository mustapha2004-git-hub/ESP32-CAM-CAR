/*
  esp32_cam_car.ino  (v2: phone driving page + slow PWM motors)
  ESP32-CAM (AI-Thinker pinout) + OV5640 mini car

  - Phone driving page:    http://<ip>/            (hold the buttons to drive, sliders = speed)
  - Old camera page:       http://<ip>/view
  - Video stream (MJPEG):  http://<ip>:81/stream   (one viewer at a time: use it from the PC)
  - Drive command:         http://<ip>/cmd?d=F|B|L|R|S
  - AI / L298N commands:   http://<ip>/action=FORWARD|BACKWARD|LEFT|RIGHT|STOP
  - Current command:       http://<ip>/now         (the PC reads it to label the training frames)
  - Speed settings:        http://<ip>/set?speed=150&turn=160&pulse=60
  - Camera on/off:         /on  /off      Status: /status      Photo: /capture

  SLOW MOTORS (ENA/ENB jumpers stay ON):
    PWM is applied on the 4 IN pins (GPIO 13, 15, 14, 2).
    speed / turn = PWM duty 0..255 (lower = slower, below ~100 motors just hum)
    pulse        = % of every 200 ms the motors are ON (100 = continuous, 50 = half speed on average)

  The car stops by itself if no command arrives for CMD_TIMEOUT_MS, or if WiFi is lost.
  IMPORTANT: never commit your real WiFi name/password to GitHub.
*/

#include <Arduino.h>
#include "esp_camera.h"
#include <WiFi.h>
#include "esp_http_server.h"

// ===========================
// WiFi credentials (2.4 GHz only)
// ===========================
const char* ssid     = "ESPCAR";
const char* password = "00000000";

// ===========================
// Camera / heat settings
// ===========================
#define XCLK_FREQ          10000000
#define STREAM_FRAME_SIZE  FRAMESIZE_QVGA   // 320x240
#define JPEG_QUALITY       12
#define FRAME_DELAY_MS     40
#define LOW_IO_DRIVE       1
#define WIFI_TX_POWER      WIFI_POWER_15dBm

// ===========================
// Image orientation
// ===========================
#define IMAGE_HMIRROR      1
#define IMAGE_VFLIP        0

// ===========================
// Motors (L298N, PWM on the 4 IN pins)
// ===========================
#define LEFT_IN1    13
#define LEFT_IN2    15
#define RIGHT_IN1   14
#define RIGHT_IN2    2
#define SWAP_MOTOR_DIRECTION 0
#define CMD_TIMEOUT_MS      300

#define SPEED_DEFAULT   170     // forward / backward PWM duty (0-255)
#define TURN_DEFAULT    170     // turning PWM duty (0-255)
#define PULSE_DEFAULT   60      // % ON time inside each pulse period (100 = no pulsing)
#define PULSE_PERIOD_MS 200
#define PWM_FREQ        1000
#define PWM_BITS        8

// ===========================
// AI-Thinker ESP32-CAM pins
// ===========================
#define PWDN_GPIO_NUM     32
#define RESET_GPIO_NUM    -1
#define XCLK_GPIO_NUM      0
#define SIOD_GPIO_NUM     26
#define SIOC_GPIO_NUM     27
#define Y9_GPIO_NUM       35
#define Y8_GPIO_NUM       34
#define Y7_GPIO_NUM       39
#define Y6_GPIO_NUM       36
#define Y5_GPIO_NUM       21
#define Y4_GPIO_NUM       19
#define Y3_GPIO_NUM       18
#define Y2_GPIO_NUM        5
#define VSYNC_GPIO_NUM    25
#define HREF_GPIO_NUM     23
#define PCLK_GPIO_NUM     22
#define FLASH_LED_GPIO     4

httpd_handle_t ctrl_httpd   = NULL;
httpd_handle_t stream_httpd = NULL;

camera_config_t camConfig;
volatile bool cameraOn = false;
volatile bool moving = false;
volatile bool motorsOn = false;
volatile char curCmd = 'S';
volatile unsigned long lastCmdMs = 0;
volatile int speedPwm = SPEED_DEFAULT;
volatile int turnPwm  = TURN_DEFAULT;
volatile int pulsePct = PULSE_DEFAULT;

// ---------------------------------------------------------
// Motors
// ---------------------------------------------------------
void setMotor(int in1, int in2, int dir, int duty) {   // dir: 1 forward, -1 backward, 0 stop
#if SWAP_MOTOR_DIRECTION
  dir = -dir;
#endif
  ledcWrite(in1, dir > 0 ? duty : 0);
  ledcWrite(in2, dir < 0 ? duty : 0);
}

void applyMotors(char d, bool on) {
  if (!on) d = 'S';
  int sp = speedPwm, tp = turnPwm;
  switch (d) {
    case 'F': setMotor(LEFT_IN1, LEFT_IN2,  1, sp); setMotor(RIGHT_IN1, RIGHT_IN2,  1, sp); break;
    case 'B': setMotor(LEFT_IN1, LEFT_IN2, -1, sp); setMotor(RIGHT_IN1, RIGHT_IN2, -1, sp); break;
    case 'L': setMotor(LEFT_IN1, LEFT_IN2, -1, tp); setMotor(RIGHT_IN1, RIGHT_IN2,  1, tp); break;  // spin left
    case 'R': setMotor(LEFT_IN1, LEFT_IN2,  1, tp); setMotor(RIGHT_IN1, RIGHT_IN2, -1, tp); break;  // spin right
    default:  setMotor(LEFT_IN1, LEFT_IN2,  0, 0);  setMotor(RIGHT_IN1, RIGHT_IN2,  0, 0);  break;
  }
}

void driveCar(char dir) {
  if (dir != 'F' && dir != 'B' && dir != 'L' && dir != 'R') dir = 'S';
  lastCmdMs = millis();               // every command refreshes the safety timer
  if (dir == curCmd) return;          // same command again: keep the pulse rhythm
  curCmd = dir;
  moving = (dir != 'S');
  motorsOn = (dir != 'S');
  applyMotors(dir, true);
  Serial.printf("CMD: %c\n", dir);
}

// ---------------------------------------------------------
// Camera on / off
// ---------------------------------------------------------
bool cameraStart() {
  if (cameraOn) return true;

  pinMode(PWDN_GPIO_NUM, OUTPUT);
  digitalWrite(PWDN_GPIO_NUM, LOW);
  delay(50);

  esp_err_t err = esp_camera_init(&camConfig);
  if (err != ESP_OK) {
    Serial.printf("Camera init failed: 0x%x\n", err);
    return false;
  }

  sensor_t *s = esp_camera_sensor_get();
  Serial.printf("Sensor PID: 0x%x (OV5640 = 0x5640)\n", s->id.PID);

  s->set_framesize(s, STREAM_FRAME_SIZE);
  s->set_quality(s, JPEG_QUALITY);
  s->set_whitebal(s, 1);
  s->set_awb_gain(s, 1);
  s->set_exposure_ctrl(s, 1);
  s->set_gain_ctrl(s, 1);
  s->set_lenc(s, 1);
  s->set_bpc(s, 1);
  s->set_wpc(s, 1);

  s->set_hmirror(s, IMAGE_HMIRROR);
  s->set_vflip(s, IMAGE_VFLIP);

#if LOW_IO_DRIVE
  if (s->id.PID == OV5640_PID) {
    s->set_reg(s, 0x302C, 0xC0, 0x00);
  }
#endif

  cameraOn = true;
  Serial.println("Camera ON");
  return true;
}

void cameraStop() {
  if (!cameraOn) return;
  esp_camera_deinit();
  pinMode(PWDN_GPIO_NUM, OUTPUT);
  digitalWrite(PWDN_GPIO_NUM, HIGH);
  cameraOn = false;
  Serial.println("Camera OFF");
}

// ---------------------------------------------------------
// Phone driving page
// ---------------------------------------------------------
static const char DRIVE_PAGE[] PROGMEM = R"rawliteral(
<!DOCTYPE html><html><head>
<meta name='viewport' content='width=device-width,initial-scale=1,user-scalable=no'>
<title>Car</title>
<style>
body{margin:0;background:#111;color:#eee;font-family:sans-serif;text-align:center;
     user-select:none;-webkit-user-select:none;-webkit-touch-callout:none;touch-action:none}
h3{margin:10px 0 4px}
.pad{display:grid;grid-template-columns:repeat(3,1fr);gap:10px;padding:10px;max-width:420px;margin:auto}
button{height:92px;font-size:34px;border:0;border-radius:14px;background:#2c2c2c;color:#fff;touch-action:none}
button.on{background:#0a8}
.stop{background:#a22}
.sl{max-width:420px;margin:6px auto;padding:0 14px;text-align:left;font-size:15px}
.sl input{width:100%}
</style></head><body>
<h3>ESP32-CAM car</h3>
<div class='pad'>
  <span></span><button data-d='F'>&#9650;</button><span></span>
  <button data-d='L'>&#9664;</button><button class='stop' data-d='S'>STOP</button><button data-d='R'>&#9654;</button>
  <span></span><button data-d='B'>&#9660;</button><span></span>
</div>
<div class='sl'>Speed <b id='vs'></b><input type='range' id='sp' min='60' max='255'></div>
<div class='sl'>Turn <b id='vt'></b><input type='range' id='tn' min='60' max='255'></div>
<div class='sl'>Pulse ON % <b id='vp'></b> (lower = slower)<input type='range' id='pl' min='20' max='100'></div>
<script>
const $=id=>document.getElementById(id);
let t=null,busy=false;
function send(d,force){
  if(busy&&!force)return; busy=true;
  fetch('/cmd?d='+d).catch(()=>{}).finally(()=>{busy=false});
}
function press(d){clearInterval(t);send(d,true);t=setInterval(()=>send(d,false),100);}
function release(){clearInterval(t);t=null;send('S',true);}
document.querySelectorAll('button[data-d]').forEach(b=>{
  b.addEventListener('pointerdown',e=>{e.preventDefault();b.setPointerCapture(e.pointerId);b.classList.add('on');press(b.dataset.d);});
  ['pointerup','pointercancel'].forEach(ev=>b.addEventListener(ev,()=>{b.classList.remove('on');release();}));
});
document.addEventListener('contextmenu',e=>e.preventDefault());
function labels(){$('vs').textContent=$('sp').value;$('vt').textContent=$('tn').value;$('vp').textContent=$('pl').value;}
function upd(){labels();fetch('/set?speed='+$('sp').value+'&turn='+$('tn').value+'&pulse='+$('pl').value);}
['sp','tn','pl'].forEach(i=>{$(i).addEventListener('input',labels);$(i).addEventListener('change',upd);});
fetch('/set').then(r=>r.text()).then(s=>{const v=s.split(',');$('sp').value=v[0];$('tn').value=v[1];$('pl').value=v[2];labels();});
</script></body></html>
)rawliteral";

// ---------------------------------------------------------
// Web handlers
// ---------------------------------------------------------
static esp_err_t index_handler(httpd_req_t *req) {
  httpd_resp_set_type(req, "text/html");
  return httpd_resp_send(req, DRIVE_PAGE, strlen(DRIVE_PAGE));
}

static esp_err_t view_handler(httpd_req_t *req) {
  const char* html =
    "<!DOCTYPE html><html><head><meta name='viewport' content='width=device-width,initial-scale=1'>"
    "<title>ESP32-CAM Car</title></head>"
    "<body style='margin:0;background:#000;color:#0f0;text-align:center;font-family:monospace'>"
    "<p><a style='color:#0f0' href='/on'>camera ON</a> | <a style='color:#0f0' href='/off'>camera OFF</a> | "
    "<a style='color:#0f0' href='/status'>status</a></p>"
    "<img id='v' style='max-width:100%;height:auto'>"
    "<script>document.getElementById('v').src='http://'+location.hostname+':81/stream';</script>"
    "</body></html>";
  httpd_resp_set_type(req, "text/html");
  return httpd_resp_send(req, html, strlen(html));
}

static esp_err_t on_handler(httpd_req_t *req) {
  bool ok = cameraStart();
  httpd_resp_send(req, ok ? "camera on" : "camera init failed", HTTPD_RESP_USE_STRLEN);
  return ESP_OK;
}

static esp_err_t off_handler(httpd_req_t *req) {
  cameraStop();
  httpd_resp_send(req, "camera off", HTTPD_RESP_USE_STRLEN);
  return ESP_OK;
}

static esp_err_t status_handler(httpd_req_t *req) {
  char buf[220];
  snprintf(buf, sizeof(buf),
           "{\"camera\":%s,\"moving\":%s,\"uptime_s\":%lu,\"rssi\":%d,\"heap_kb\":%u}",
           cameraOn ? "true" : "false",
           moving ? "true" : "false",
           millis() / 1000, WiFi.RSSI(),
           (unsigned)(ESP.getFreeHeap() / 1024));
  httpd_resp_set_type(req, "application/json");
  return httpd_resp_send(req, buf, strlen(buf));
}

static esp_err_t capture_handler(httpd_req_t *req) {
  if (!cameraOn && !cameraStart()) { httpd_resp_send_500(req); return ESP_FAIL; }
  camera_fb_t *fb = esp_camera_fb_get();
  if (!fb) { httpd_resp_send_500(req); return ESP_FAIL; }
  httpd_resp_set_type(req, "image/jpeg");
  esp_err_t res = httpd_resp_send(req, (const char *)fb->buf, fb->len);
  esp_camera_fb_return(fb);
  return res;
}

static esp_err_t cmd_handler(httpd_req_t *req) {
  char query[32], val[8];
  if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK &&
      httpd_query_key_value(query, "d", val, sizeof(val)) == ESP_OK) {
    driveCar(val[0]);
    httpd_resp_send(req, "OK", 2);
    return ESP_OK;
  }
  httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "use /cmd?d=F|B|L|R|S");
  return ESP_FAIL;
}

// The PC reads this while recording: the command the driver is giving right now
static esp_err_t now_handler(httpd_req_t *req) {
  char b[2] = { (char)curCmd, 0 };
  httpd_resp_set_type(req, "text/plain");
  return httpd_resp_send(req, b, 1);
}

// /set?speed=150&turn=160&pulse=60   (no query = just return the current values)
static esp_err_t set_handler(httpd_req_t *req) {
  char q[80], v[8];
  if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK) {
    if (httpd_query_key_value(q, "speed", v, sizeof(v)) == ESP_OK) speedPwm = constrain(atoi(v), 0, 255);
    if (httpd_query_key_value(q, "turn",  v, sizeof(v)) == ESP_OK) turnPwm  = constrain(atoi(v), 0, 255);
    if (httpd_query_key_value(q, "pulse", v, sizeof(v)) == ESP_OK) pulsePct = constrain(atoi(v), 10, 100);
  }
  char buf[32];
  snprintf(buf, sizeof(buf), "%d,%d,%d", (int)speedPwm, (int)turnPwm, (int)pulsePct);
  httpd_resp_set_type(req, "text/plain");
  return httpd_resp_send(req, buf, strlen(buf));
}

static esp_err_t action_handler(httpd_req_t *req) {
  const char *uri = req->uri;
  char dir = 0;
  if      (strstr(uri, "/action=FORWARD"))  dir = 'F';
  else if (strstr(uri, "/action=BACKWARD")) dir = 'B';
  else if (strstr(uri, "/action=LEFT"))     dir = 'L';
  else if (strstr(uri, "/action=RIGHT"))    dir = 'R';
  else if (strstr(uri, "/action=STOP"))     dir = 'S';

  if (!dir) {
    httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "use /action=FORWARD|BACKWARD|LEFT|RIGHT|STOP");
    return ESP_FAIL;
  }
  driveCar(dir);
  httpd_resp_send(req, "OK", 2);
  return ESP_OK;
}

static esp_err_t stream_handler(httpd_req_t *req) {
  if (!cameraOn && !cameraStart()) { httpd_resp_send_500(req); return ESP_FAIL; }

  camera_fb_t *fb = NULL;
  esp_err_t res = ESP_OK;
  char part_buf[64];

  res = httpd_resp_set_type(req, "multipart/x-mixed-replace;boundary=frame");
  if (res != ESP_OK) return res;
  httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");

  int frames = 0;
  unsigned long lastPrint = millis();

  while (cameraOn) {
    fb = esp_camera_fb_get();
    if (!fb) {
      Serial.println("Camera capture failed");
      res = ESP_FAIL;
      break;
    }

    size_t len = fb->len;
    size_t hlen = snprintf(part_buf, sizeof(part_buf),
                           "Content-Type: image/jpeg\r\nContent-Length: %u\r\n\r\n", (unsigned)len);

    res = httpd_resp_send_chunk(req, "--frame\r\n", 9);
    if (res == ESP_OK) res = httpd_resp_send_chunk(req, part_buf, hlen);
    if (res == ESP_OK) res = httpd_resp_send_chunk(req, (const char *)fb->buf, len);
    if (res == ESP_OK) res = httpd_resp_send_chunk(req, "\r\n", 2);

    esp_camera_fb_return(fb);
    fb = NULL;

    if (res != ESP_OK) break;

    frames++;
    if (millis() - lastPrint >= 3000) {
      Serial.printf("FPS: %.1f | last frame: %u KB\n",
                    frames * 1000.0 / (millis() - lastPrint), (unsigned)(len / 1024));
      frames = 0;
      lastPrint = millis();
    }

    if (FRAME_DELAY_MS > 0) vTaskDelay(pdMS_TO_TICKS(FRAME_DELAY_MS));
  }
  return res;
}

void startServers() {
  httpd_config_t config = HTTPD_DEFAULT_CONFIG();
  config.server_port = 80;
  config.stack_size  = 8192;
  config.max_uri_handlers = 16;                      // we register more than the default 8
  config.uri_match_fn = httpd_uri_match_wildcard;

  httpd_uri_t uris[] = {
    { "/",        HTTP_GET, index_handler,   NULL },
    { "/view",    HTTP_GET, view_handler,    NULL },
    { "/on",      HTTP_GET, on_handler,      NULL },
    { "/off",     HTTP_GET, off_handler,     NULL },
    { "/status",  HTTP_GET, status_handler,  NULL },
    { "/capture", HTTP_GET, capture_handler, NULL },
    { "/cmd",     HTTP_GET, cmd_handler,     NULL },
    { "/now",     HTTP_GET, now_handler,     NULL },
    { "/set",     HTTP_GET, set_handler,     NULL },
    { "/action=*", HTTP_GET, action_handler, NULL },
  };
  if (httpd_start(&ctrl_httpd, &config) == ESP_OK) {
    for (auto &u : uris) httpd_register_uri_handler(ctrl_httpd, &u);
  }

  config.server_port += 1;   // 81
  config.ctrl_port   += 1;
  httpd_uri_t stream_uri = { "/stream", HTTP_GET, stream_handler, NULL };
  if (httpd_start(&stream_httpd, &config) == ESP_OK) {
    httpd_register_uri_handler(stream_httpd, &stream_uri);
  }
}

// ---------------------------------------------------------
// Setup / loop
// ---------------------------------------------------------
void setup() {
  Serial.begin(115200);
  Serial.println();

  // Motors: PWM on the 4 IN pins, always stopped at boot
  int motorPins[] = { LEFT_IN1, LEFT_IN2, RIGHT_IN1, RIGHT_IN2 };
  for (int p : motorPins) { ledcAttach(p, PWM_FREQ, PWM_BITS); ledcWrite(p, 0); }

  pinMode(FLASH_LED_GPIO, OUTPUT);
  digitalWrite(FLASH_LED_GPIO, LOW);

  pinMode(PWDN_GPIO_NUM, OUTPUT);
  digitalWrite(PWDN_GPIO_NUM, HIGH);

  // Camera clock uses LEDC channel 7 / timer 3 so it never clashes with the motor PWM (channels 0-3)
  camConfig.ledc_channel = LEDC_CHANNEL_7;
  camConfig.ledc_timer   = LEDC_TIMER_3;
  camConfig.pin_d0 = Y2_GPIO_NUM;
  camConfig.pin_d1 = Y3_GPIO_NUM;
  camConfig.pin_d2 = Y4_GPIO_NUM;
  camConfig.pin_d3 = Y5_GPIO_NUM;
  camConfig.pin_d4 = Y6_GPIO_NUM;
  camConfig.pin_d5 = Y7_GPIO_NUM;
  camConfig.pin_d6 = Y8_GPIO_NUM;
  camConfig.pin_d7 = Y9_GPIO_NUM;
  camConfig.pin_xclk     = XCLK_GPIO_NUM;
  camConfig.pin_pclk     = PCLK_GPIO_NUM;
  camConfig.pin_vsync    = VSYNC_GPIO_NUM;
  camConfig.pin_href     = HREF_GPIO_NUM;
  camConfig.pin_sccb_sda = SIOD_GPIO_NUM;
  camConfig.pin_sccb_scl = SIOC_GPIO_NUM;
  camConfig.pin_pwdn     = PWDN_GPIO_NUM;
  camConfig.pin_reset    = RESET_GPIO_NUM;
  camConfig.xclk_freq_hz = XCLK_FREQ;
  camConfig.pixel_format = PIXFORMAT_JPEG;
  camConfig.jpeg_quality = JPEG_QUALITY;
  camConfig.frame_size   = FRAMESIZE_UXGA;
  camConfig.fb_location  = CAMERA_FB_IN_PSRAM;
  camConfig.fb_count     = 1;
  camConfig.grab_mode    = CAMERA_GRAB_WHEN_EMPTY;

  if (!psramFound()) {
    Serial.println("WARNING: PSRAM not found! Tools -> PSRAM -> Enabled");
    camConfig.frame_size  = FRAMESIZE_QVGA;
    camConfig.fb_location = CAMERA_FB_IN_DRAM;
  }

  // ---------- WiFi (connect before the camera starts) ----------
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.setTxPower(WIFI_POWER_19_5dBm);

  Serial.printf("Connecting to \"%s\"", ssid);
  WiFi.begin(ssid, password);

  int tries = 0;
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
    if (++tries % 20 == 0) {
      Serial.printf("\nStatus code: %d, retrying...\n", WiFi.status());
      WiFi.disconnect();
      delay(100);
      WiFi.begin(ssid, password);
    }
  }
  Serial.println("\nWiFi connected");
  WiFi.setTxPower(WIFI_TX_POWER);
  Serial.printf("RSSI: %d dBm\n", WiFi.RSSI());

  startServers();

  Serial.print("Ready: http://");
  Serial.println(WiFi.localIP());
  Serial.println("Phone page: http://<ip>/");
  Serial.println("Stream:     http://<ip>:81/stream");
  Serial.println("Serial keys: u = camera ON, d = camera OFF");
}

void loop() {
  // Failsafe + pulse rhythm
  if (curCmd != 'S') {
    if (millis() - lastCmdMs > CMD_TIMEOUT_MS) {
      driveCar('S');
    } else if (pulsePct < 100) {
      bool on = (millis() % PULSE_PERIOD_MS) < (unsigned long)(PULSE_PERIOD_MS * pulsePct / 100);
      if (on != motorsOn) { motorsOn = on; applyMotors(curCmd, on); }
    } else if (!motorsOn) {
      motorsOn = true; applyMotors(curCmd, true);
    }
  }

  // WiFi lost: stop and try to reconnect
  if (WiFi.status() != WL_CONNECTED) {
    driveCar('S');
    WiFi.reconnect();
    delay(1000);
  }

  if (Serial.available()) {
    char c = Serial.read();
    if (c == 'u') cameraStart();
    if (c == 'd') cameraStop();
  }

  delay(5);
}
