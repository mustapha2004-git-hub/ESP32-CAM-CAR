"""
collect_drive.py - record training frames while you drive from the phone page.

The car is driven from the phone (http://CAM_IP/). This script only watches:
it reads the video stream and asks the car which button you are holding (/now),
then saves each frame in a folder named after that command.

Keys (click the video window first):
  r = start / stop recording
  e = "end mode" ON/OFF: while ON, frames where you are NOT pressing anything are saved
      as class "stop". Turn it ON only when the car is parked at A.
  q = quit

Run:  python collect_drive.py --ip CAM_IP
Close any other stream viewer first (the camera allows only one).
"""
import cv2, requests, threading, time, os, argparse

p = argparse.ArgumentParser()
p.add_argument("--ip", required=True)
p.add_argument("--out", default="data/road/all")
a = p.parse_args()

NAMES = {"F": "forward", "L": "left", "R": "right"}   # backward (B) is never saved
state = {"cmd": "S"}
running = True


def poll():
    s = requests.Session()
    while running:
        try:
            t = s.get(f"http://{a.ip}/now", timeout=0.5).text.strip()
            state["cmd"] = t[:1] if t else "S"
        except Exception:
            state["cmd"] = "S"
        time.sleep(0.05)


threading.Thread(target=poll, daemon=True).start()


def open_cap():
    c = cv2.VideoCapture(f"http://{a.ip}:81/stream")
    c.set(cv2.CAP_PROP_BUFFERSIZE, 1)
    return c


cap = open_cap()
recording, end_mode = False, False
counts = {n: 0 for n in list(NAMES.values()) + ["stop"]}

while True:
    ok, frame = cap.read()
    if not ok:
        cap.release(); time.sleep(0.5); cap = open_cap(); continue

    cmd = state["cmd"]
    label = NAMES.get(cmd)
    if label is None and cmd == "S" and end_mode:
        label = "stop"

    if recording and label:
        d = f"{a.out}/{label}"
        os.makedirs(d, exist_ok=True)
        cv2.imwrite(f"{d}/{int(time.time() * 1000)}.jpg", frame)
        counts[label] += 1

    view = frame.copy()
    color = (0, 0, 255) if recording else (0, 255, 0)
    cv2.putText(view, f"{'REC' if recording else 'paused'}  cmd={cmd}  end_mode={end_mode}",
                (5, 18), cv2.FONT_HERSHEY_SIMPLEX, 0.5, color, 1)
    cv2.putText(view, "  ".join(f"{k}:{v}" for k, v in counts.items()),
                (5, 38), cv2.FONT_HERSHEY_SIMPLEX, 0.5, (255, 255, 0), 1)
    cv2.imshow("collect", view)

    k = cv2.waitKey(1) & 0xFF
    if k == ord('r'): recording = not recording
    elif k == ord('e'): end_mode = not end_mode
    elif k == ord('q'): break

running = False
cap.release()
cv2.destroyAllWindows()
print("Saved:", counts)
