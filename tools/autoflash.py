#!/usr/bin/env python3
"""Flash an image and bring the board back up, with as little hand work as the
hardware allows.  Only the app window is written (tools/play_flash.py);
the bootloader is never modified.

    build/flashenv/bin/python tools/autoflash.py build/soak/moth-soakNN.ppf

Steps
  1. App running (1209:0002)?  Send UPD over the SOAK link and wait for update
     mode (16d0:0ea0).  Already in update mode: skip.
  2. Flash with --no-verify (the flasher's own verify needs the app first).
  3. Restart.  The Play does not self-reset after a flash.  Tried in order:
       a. wait a few seconds: some images enumerate on their own;
       b. a USB port reset;
       c. $MOTH_POWER_CMD (for example a USB relay on the board's supply:
          `MOTH_POWER_CMD="usbrelay HW348_1=1; sleep 1; usbrelay HW348_1=0"`);
       d. otherwise ask for one manual power-cycle.
  4. Wait for the app and read STATS to prove it runs.
"""
import os, subprocess, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import usb.core

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
APP, BOOT = (0x1209, 0x0002), (0x16D0, 0x0EA0)


def find(ids):
    return usb.core.find(idVendor=ids[0], idProduct=ids[1])


def wait_for(ids, secs):
    t0 = time.time()
    while time.time() - t0 < secs:
        if find(ids) is not None:
            return True
        time.sleep(0.3)
    return False


def main(img):
    py = sys.executable
    if find(BOOT) is None:
        if find(APP) is None:
            print("neither the app nor update mode is on USB")
            return 2
        from board_link import Board
        print("app running: asking it for update mode (UPD)")
        try:
            b = Board()
            b.text("UPD")
        except Exception as e:
            print("UPD not delivered:", e)
        if not wait_for(BOOT, 12):
            print("the board did not enter update mode by itself (UPD is not honoured "
                  "on this hardware); put it in update mode by hand and rerun")
            return 3
    print("update mode: flashing the app window")
    r = subprocess.run([py, os.path.join(ROOT, "sdk", "tools", "play_flash.py"),
                        os.path.abspath(img), "--no-verify", "--results", "none"],
                       cwd=os.path.join(ROOT, "sdk"), capture_output=True, text=True)
    out = r.stdout + r.stderr
    if "flash: PASS" not in out:
        print(out[-1500:])
        print("flash did not pass")
        return 4
    print("flash passed; restarting")
    if wait_for(APP, 6):
        print("the app came up by itself")
    else:
        d = find(BOOT)
        if d is not None:
            try:
                d.reset()
            except Exception:
                pass
        if not wait_for(APP, 6):
            cmd = os.environ.get("MOTH_POWER_CMD")
            if cmd:
                print("power-cycling with $MOTH_POWER_CMD")
                subprocess.run(cmd, shell=True)
                wait_for(APP, 20)
    if find(APP) is None:
        print("the board needs one manual power-cycle (set MOTH_POWER_CMD to automate it)")
        if not wait_for(APP, 120):
            return 5
    time.sleep(3)
    from board_link import Board
    b = Board()
    b.pump(2)
    b.text("STATS")
    b.pump(2)
    print("running:", b.stat, b.soak)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1]))
