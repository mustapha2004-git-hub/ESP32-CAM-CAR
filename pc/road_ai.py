"""
road_ai.py - the trained model drives the car from START to A.

Run:  python road_ai.py --ip CAM_IP
Keys (click the video window): g = go, s = stop, q = quit
Start WITHOUT pressing g first and push the car by hand to check the predictions.
"""
import cv2, requests, threading, time, argparse
from collections import deque, Counter
from ultralytics import YOLO

p = argparse.ArgumentParser()
p.add_argument("--ip", required=True)
p.add_argument("--model", default="road_model.pt")
p.add_argument("--conf", type=float, default=0.5)    # below this the car stops
p.add_argument("--vote", type=int, default=3)        # smoothing over the last N frames
a = p.parse_args()

model = YOLO(a.model)
MAP = {"forward": "F", "left": "L", "right": "R", "stop": "S"}
shared = {"cmd": "S", "go": False, "run": True}


def sender():                                        # feeds the car's 300 ms safety timer
    s = requests.Session()
    while shared["run"]:
        c = shared["cmd"] if shared["go"] else "S"
        try:
            s.get(f"http://{a.ip}/cmd?d={c}", timeout=0.5)
        except Exception:
            pass
        time.sleep(0.12)


threading.Thread(target=sender, daemon=True).start()

cap = cv2.VideoCapture(f"http://{a.ip}:81/stream")
cap.set(cv2.CAP_PROP_BUFFERSIZE, 1)
hist = deque(maxlen=a.vote)
stop_run, arrived = 0, False

while True:
    ok, frame = cap.read()
    if not ok:
        time.sleep(0.2); continue

    r = model(frame, imgsz=224, verbose=False)[0]
    name, conf = r.names[r.probs.top1], float(r.probs.top1conf)

    raw = MAP.get(name, "S") if conf >= a.conf else "S"   # unsure -> stop
    hist.append(raw)
    if raw == "S":
        cmd = "S"                                         # stops are never delayed
    else:
        top, n = Counter(hist).most_common(1)[0]
        cmd = top if (n >= 2 or a.vote == 1) and top != "S" else shared["cmd"]
    shared["cmd"] = cmd

    # arrived at A: 3 confident "stop" frames in a row
    stop_run = stop_run + 1 if (name == "stop" and conf >= a.conf) else 0
    if stop_run >= 3 and shared["go"]:
        shared["go"], arrived = False, True
        print("ARRIVED at A")

    txt = f"{name} {conf:.2f} -> {cmd}  go={shared['go']}" + ("  ARRIVED" if arrived else "")
    cv2.putText(frame, txt, (5, 18), cv2.FONT_HERSHEY_SIMPLEX, 0.5, (0, 255, 0), 1)
    cv2.imshow("road_ai", frame)

    k = cv2.waitKey(1) & 0xFF
    if k == ord('g'): shared["go"], arrived, stop_run = True, False, 0
    elif k == ord('s'): shared["go"] = False
    elif k == ord('q'): break

shared["go"], shared["run"] = False, False
for _ in range(3):
    try: requests.get(f"http://{a.ip}/cmd?d=S", timeout=0.5)
    except Exception: pass
cap.release()
cv2.destroyAllWindows()
