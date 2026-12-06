# ESP32-CAM Self-Driving Car (imitation learning)

A mini car with an ESP32-CAM (OV5640) that follows a road painted on the floor from **START** to **A**.
The camera streams video over WiFi to a PC. A small AI model on the PC looks at each frame and answers
**forward / left / right / stop**. The PC sends that command back, and the same ESP32-CAM board drives the motors
through an L298N.

The model is trained by **imitation (behaviour cloning)**: we drive the car by hand from a phone, the PC saves every frame
together with the button that was pressed, and a pretrained image classifier is fine-tuned on those frames.
It is supervised learning, not reinforcement learning.

```
 Phone (hand driving)          PC (Python)                    Car
 ┌────────────┐  /cmd       ┌──────────────────┐   /stream   ┌─────────────────────┐
 │ web page   │────────────▶│ collect_drive.py │◀────────────│ ESP32-CAM (camera)  │
 └────────────┘             │ road_ai.py       │   /cmd      │   ├─ L298N ─ 2 motors│
                            │  YOLOv8n-cls     │────────────▶│   └─ safety timer    │
                            └──────────────────┘             └─────────────────────┘
```

---

## 1. Hardware

| Part | Notes |
|---|---|
| ESP32-CAM (AI-Thinker, PSRAM) + OV5640 | on an ESP32-CAM-MB USB programmer (CH340) |
| L298N motor driver + 2 DC motors | **ENA and ENB jumpers stay ON**; speed is set by PWM on the IN pins |
| Motor battery (about 6.5 V) | only to the L298N 12V terminal, negative to the L298N GND |
| Li-ion 3.7 V + boost converter set to 5.0 V | feeds the ESP32-CAM 5V pin, 470 uF capacitor across 5V and GND |
| Phone hotspot (2.4 GHz) | the PC, the phone and the car must be on the same network |

Only the **grounds** of the two batteries are joined (ESP32-CAM GND to L298N GND).

### Motor wiring

| ESP32-CAM pin | L298N | Motor |
|---|---|---|
| GPIO 13 | IN1 | left |
| GPIO 15 | IN2 | left |
| GPIO 14 | IN3 | right |
| GPIO 2 | IN4 | right |

The camera uses GPIO 5, 18, 19, 21, 22, 23, so these are the free pins.
GPIO 15 and 2 are boot pins: **unplug IN2 and IN4 if an upload fails**.
GPIO 4 is the flash LED (controlled by PWM from the firmware).

---

## 2. Repository layout

```
esp32-cam-car/
├── README.md
├── .gitignore
├── firmware/
│   └── esp32_cam_car/
│       └── esp32_cam_car.ino
├── docs/
│   └── project_record.pdf
└── pc/
    ├── requirements.txt
    ├── collect_drive.py      record training frames while you drive from the phone
    ├── split_data.py         build data/road/train and data/road/val
    ├── road_ai.py            the trained model drives the car
    ├── road_model.pt         trained model (not required in git)
    ├── car_ai.py             older version: YOLO objects + ArUco marker
    ├── stream_reader.py
    ├── record_dataset.py
    ├── evaluate_clips.py
    └── data/
        ├── raw/              old videos (git-ignored)
        ├── samples/          shared clips + labels.csv
        └── road/             road dataset: all/, train/, val/ (git-ignored)
```

Suggested `.gitignore`:

```
venv/
data/raw/
data/road/
runs/
__pycache__/
```

---

## 3. Firmware (Arduino IDE)

Settings: board **AI Thinker ESP32-CAM**, PSRAM **Enabled**, Partition **Huge APP**, esp32 core 3.3.x.

1. Open `esp32_cam_car.ino` and set your WiFi name and password in the two placeholder lines.
   **Never commit your real credentials.**
2. Upload (unplug IN2 and IN4 if the upload fails).
3. Open the Serial Monitor and read the car's IP address (`CAM_IP` below).

What the firmware does:

- Streams MJPEG video on port 81 with heat-friendly settings: XCLK 10 MHz, QVGA 320x240, JPEG quality 12,
  1 frame buffer, 40 ms pause between frames, reduced sensor IO drive, WiFi TX 15 dBm. Horizontal mirror is ON.
- Serves a **phone driving page** on port 80 with hold-to-drive buttons and sliders for speed, turn and pulse.
- Makes the car slow with **PWM on the four IN pins** plus an on/off **pulse** (a percentage of every 200 ms).
- **Safety:** the motors stop if no command arrives for 300 ms or if WiFi is lost.

### HTTP endpoints

| URL | Purpose |
|---|---|
| `http://CAM_IP/` | phone driving page |
| `http://CAM_IP/view` | simple camera page |
| `http://CAM_IP:81/stream` | MJPEG video (one viewer at a time) |
| `/cmd?d=F\|B\|L\|R\|S` | drive command (must be repeated, see safety) |
| `/action=FORWARD\|BACKWARD\|LEFT\|RIGHT\|STOP` | same, long form |
| `/now` | command being given right now (used to label frames) |
| `/set?speed=150&turn=160&pulse=60` | live speed settings (no query returns the current values) |
| `/led?v=0..255` | flash LED brightness (keep low, it gets hot) |
| `/on`, `/off`, `/status`, `/capture` | camera on/off, status JSON, one photo |

### Speed settings

| Setting | Meaning |
|---|---|
| `speed` / `turn` | PWM duty 0 to 255. Below about 100 the motors only hum. |
| `pulse` | percent of each 200 ms the motors are ON (100 = continuous). Lower = slower. |

Find good values with the phone sliders, then write them in `SPEED_DEFAULT`, `TURN_DEFAULT` and `PULSE_DEFAULT`
at the top of the sketch. The sliders reset when the car reboots.

---

## 4. PC setup (Windows, PowerShell, Python 3.12)

```
cd pc
python -m venv venv
venv\Scripts\activate
python -m pip install -r requirements.txt
```

`requirements.txt`: opencv-python, ultralytics, requests, numpy.
Activate the venv (`venv\Scripts\activate`, the prompt shows `(venv)`) in every new terminal before running Python scripts.
Always run the commands from the `pc` folder, because the scripts use relative paths.

---

## 5. Workflow

### Step 1: Record training data

Drive by hand from the phone (`http://CAM_IP/`) while the PC records. The camera allows only one viewer, so the
phone page has no video: watch the car directly.

```
python collect_drive.py --ip CAM_IP
```

| Key (click the video window) | Action |
|---|---|
| `r` | start / stop recording |
| `e` | end mode: unpressed frames are saved as `stop`. Turn it on **only when the car is parked at A** |
| `q` | quit |

Frames are saved in `data/road/all/forward|left|right|stop`. Backward is never saved.

Good data:

- 10 to 15 runs START to A, around 1000 to 1500 frames, and at least 60 clean `stop` frames at A.
- Include **recovery runs**: start off-centre or at an angle and steer back.
- Vary the light (sun patch, shade). Drive slowly and smoothly.
- Open the folders and delete bad frames, especially any `stop` frame that was not taken at A.

### Step 2: Split and train

```
python split_data.py
yolo classify train data=data/road model=yolov8n-cls.pt imgsz=224 epochs=30 fliplr=0.0 name=road
```

- `fliplr=0.0` is important: the default left-right flip would swap the meaning of left and right.
- `split_data.py` splits by blocks of consecutive frames, because random splitting would give a falsely high score.
- Delete `data/road/train`, `data/road/val` and the `*.cache` files before splitting again.
- If Windows complains about workers, add `workers=0`.
- Copy the result: find `best.pt` (see the `Results saved to ...` line) and copy it to `pc/road_model.pt`.
- To continue from your own model on slightly new data, use `model=road_model.pt epochs=15`.

### Step 3: Let the AI drive

```
python road_ai.py --ip CAM_IP
```

Do not press `g` at first: push the car by hand and check that the label on the video matches what you would press.

| Key | Action |
|---|---|
| `g` / `s` | go / stop |
| `u` / `j` | speed +10 / -10 |
| `i` / `k` | turn +10 / -10 |
| `o` / `l` | pulse +10 / -10 |
| `q` | quit |

Options: `--model PATH`, `--conf 0.5` (below this the car stops), `--vote 3` (smoothing), `--arm 4` (seconds after `g`
during which "stop" is ignored), `--stale 1.0` (no new frame for this long means the car stops).

How it decides: the best class of each frame becomes a command; forward/left/right are smoothed by a 3-frame vote and
`stop` is never delayed. Three confident `stop` frames in a row after the arming delay means **ARRIVED at A**.
If the video freezes, the script sends stop and shows `NO VIDEO`.

---

## 6. How the AI works

- **Model:** YOLOv8n-cls (YOLOv8 nano, classification), pretrained on ImageNet.
- **Fine-tuning:** the pretrained backbone (edges, lines, shapes) is kept. The last 1000-class layer is replaced by a new
  4-class layer (forward, left, right, stop). The whole network is then trained on our own frames.
- **Learning type:** supervised imitation. The car copies the human driver and never explores on its own.
- **Limits of this design:** one frame per decision (no memory), only as good as the driving data, and it knows only the
  places and light it was trained on.

---

## 7. Troubleshooting

| Problem | Fix |
|---|---|
| `ModuleNotFoundError: cv2` | the venv is not active: `venv\Scripts\activate` |
| `Stream timeout triggered after 30 s` | another viewer holds the stream (old Python process or browser tab). Close it, check `http://CAM_IP/status`, and check the IP in the Serial Monitor. |
| `overread 8` in the terminal | harmless damaged frame; if constant, the WiFi is weak (check `rssi` in `/status`) |
| Wheels do not move | raise `speed`; below about 100 the motors only hum. Check the Serial Monitor for `CMD:` lines. |
| Wheels spin the wrong way | set `SWAP_MOTOR_DIRECTION` to 1, or swap that motor's wires |
| Car stops right at START | `stop` folder contains frames that are not at A. Clean it and retrain. |
| Car drifts off the road | record more recovery runs |
| Car resets when the LED is bright | lower `/led`; the 5 V supply browns out |
| Upload fails | unplug IN2 and IN4 (GPIO 15 and 2 are boot pins) |
| Router WiFi gives about 1 fps | use the phone hotspot (about 5.6 fps) |

---

## 8. Known limits

- About 5 fps at 320x240, so the car must move slowly.
- Camera is slow in dim light and the OV5640 runs hot (the heat settings keep it normal).
- The model decides from a single frame and was trained on one track.
- Possible next steps: steering value instead of 4 classes, several frames as input, more varied data,
  or road segmentation instead of button classification.
