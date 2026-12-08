#!/usr/bin/env python3
"""Wi-Fi Direct bring-up test for luxmiracast, step by step, with the device-side guard armed.
Run from the repo root on the laptop, holding the screen lock for step 4:

  VF320_HOST=luxmips.local python3 luxmips/src/luxmiracast/tools/p2p_test.py STEP

  1  start a second wpa_supplicant on p2p0 (no listening), 60 s of ping to the gateway, stop
  2  as 1, then extended listen (250 ms / 1.5 s) for 60 s while pinging; laptop searches meanwhile
  3  luxmiracast --p2p for SECONDS (default 150): discoverable, connect with GNOME Network Displays
     or Windows Win+K and accept on the projector with OK

wlan0's own wpa_supplicant and configuration are never touched. p2p-guard.sh (armed for every step)
ends Wi-Fi Direct when this script stops confirming or the gateway stops answering, and restarts
the station like /etc/lux.d/20-net.sh if the link is still down afterwards.
"""
import os, subprocess, sys, tempfile, threading, time

ROOT = os.path.abspath(os.path.dirname(__file__) + "/../../../..")
sys.path.insert(0, ROOT + "/scripts")
import vf320sh  # noqa: E402

H = os.environ.get("VF320_HOST", "luxmips.local")
MC = ROOT + "/luxmips/src/luxmiracast"
CONF = """ctrl_interface=/run/luxmiracast
update_config=0
country=US
device_name=VF320 LuxMIPS
device_type=7-0050F204-1
config_methods=virtual_push_button physical_display keypad display
p2p_no_group_iface=1
persistent_reconnect=0
p2p_listen_reg_class=81
p2p_listen_channel=6
"""


def sh(cmd, t=40):
    o = vf320sh.ssh_checked_command(H, cmd, timeout=t).stdout
    return o.decode(errors="replace") if isinstance(o, bytes) else o


def put(local, remote):
    vf320sh._ssh_retry(vf320sh.ssh_verified_put_file, H, local, remote, timeout=300, attempts=4)


def arm(seconds):
    sh("mkdir -p /root/mc /run/luxmiracast; chmod +x /root/mc/p2p-guard.sh; rm -f /run/luxmiracast/guard-stop; "
       "setsid /root/mc/p2p-guard.sh %d </dev/null >/dev/null 2>&1 & echo armed" % seconds)
    stop = threading.Event()

    def confirm():
        while not stop.wait(10):
            try:
                sh("touch /run/luxmiracast/guard-ok", 15)
            except Exception as e:  # a lost link is exactly what the guard is for
                print("confirm failed:", e, flush=True)
    threading.Thread(target=confirm, daemon=True).start()
    return stop


def ping_report(seconds):
    return sh("gw=$(ip route | awk '/^default/ {print $3; exit}'); ping -c %d -i 1 -W 2 $gw | tail -2" % seconds, seconds + 20)


def main():
    step = sys.argv[1] if len(sys.argv) > 1 else "1"
    put(MC + "/p2p-guard.sh", "/root/mc/p2p-guard.sh")
    print("before:", sh("ip -br addr; uptime"))
    print("baseline ping:", ping_report(10))
    if step in ("1", "2"):
        stop = arm(45)
        with tempfile.NamedTemporaryFile("w", suffix=".conf") as f:
            f.write(CONF)
            f.flush()
            put(f.name, "/run/luxmiracast/p2p.conf")
        W = "wpa_cli -p /run/luxmiracast -i p2p0 "
        print(sh("wpa_supplicant -B -t -Dnl80211 -ip2p0 -c/run/luxmiracast/p2p.conf -P /run/luxmiracast/wpa_p2p.pid "
                 "-f /run/luxmiracast/wpa_p2p.log 2>&1 || wpa_supplicant -B -Dnl80211 -ip2p0 -c/run/luxmiracast/p2p.conf "
                 "-P /run/luxmiracast/wpa_p2p.pid; sleep 2; " + W + "status; " + W + "driver_flags"))
        print("ping with p2p0 supplicant idle:", ping_report(30 if step == "2" else 60))
        if step == "2":
            print(sh(W + "set wifi_display 1; " + W + "wfd_subelem_set 0 000600111c440032; " +
                     W + "p2p_ext_listen 250 1500; " + W + "p2p_listen"))
            lap = subprocess.Popen([sys.executable, MC + "/tools/p2p_peers.py", "45"])
            print("ping while listening:", ping_report(60))
            lap.wait(30)
        print(sh(W + "terminate; sleep 1; ip link set p2p0 down; dmesg | tail -15"))
        stop.set()
        sh("touch /run/luxmiracast/guard-stop")
    elif step == "3":
        secs = int(sys.argv[2]) if len(sys.argv) > 2 else 150
        put(MC + "/build/luxmiracast", "/root/mc/luxmiracast")
        stop = arm(45)
        sh("chmod +x /root/mc/luxmiracast; rm -f /root/mc/p2p.done; setsid sh -c 'chvt 1; sleep 0.3; "
           "timeout -k 5 -s INT %d /root/mc/luxmiracast --p2p --no-sound -v --log-frames > /root/mc/p2p.log 2>&1; "
           "echo $? > /root/mc/p2p.done; chvt 2' </dev/null >/dev/null 2>&1 & echo started" % secs)
        print("luxmiracast --p2p running for %d s: connect now (GNOME Network Displays / Win+K), OK on the remote" % secs)
        t0 = time.time()
        while time.time() - t0 < secs + 30 and not sh("cat /root/mc/p2p.done 2>/dev/null || true").strip():
            time.sleep(10)
        stop.set()
        sh("touch /run/luxmiracast/guard-stop")
        log = sh("cat /root/mc/p2p.log | grep -v '^F ' | tail -150; grep -c '^F ' /root/mc/p2p.log; dmesg | tail -10", 60)
        print(log)
    print("after:", ping_report(5), sh("ip -br addr; cat /run/luxmiracast/guard.log 2>/dev/null | tail -5"))


if __name__ == "__main__":
    main()
