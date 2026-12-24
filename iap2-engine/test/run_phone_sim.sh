#!/bin/sh
# Engine (C, behind TCP) vs the independent Python phone. Each scenario must end with PHONE-SIM PASS and HOST DONE.
cd "$(dirname "$0")/.."
fail=0
run() {   # name port host-args phone-args
  name=$1; port=$2; hargs=$3; pargs=$4
  ./out-host/iap2_bt_host $port $hargs --timeout 90 > out-host/host_$port.log 2>&1 &
  hp=$!
  n=0; while ! grep -q listening out-host/host_$port.log 2>/dev/null && [ $n -lt 100 ]; do sleep 0.1; n=$((n+1)); done
  python3 test/phone_sim.py $port $pargs > out-host/phone_$port.log 2>&1; pr=$?
  ( sleep 10; kill $hp 2>/dev/null ) & wd=$!
  wait $hp; hr=$?; kill $wd 2>/dev/null
  if [ $pr -eq 0 ] && [ $hr -eq 0 ] && grep -q "PHONE-SIM PASS" out-host/phone_$port.log && grep -q "HOST DONE" out-host/host_$port.log; then
    echo "PASS  $name"; grep -h -E "PHONE-SIM PASS|HOST DONE" out-host/phone_$port.log out-host/host_$port.log | sed 's/^/        /'
  else
    echo "FAIL  $name (phone rc=$pr host rc=$hr)"; tail -n 5 out-host/phone_$port.log out-host/host_$port.log; fail=1
  fi
  if grep -q "TESTPASS" out-host/host_$port.log out-host/phone_$port.log; then echo "FAIL  $name: passphrase leaked into a log"; fail=1; fi
}
echo "[python phone simulator vs C engine over TCP]"
run "classic flow"                       47101 ""               ""
run "simplified flow (4300/4301)"        47102 "--simplified"   "--simplified"
run "phone sends detect first"           47103 ""               "--phone-detect-first"
run "classic, 15% packet loss both ways" 47104 "--fast"         "--drop 15 --seed 5"
run "simplified, 20% loss"               47105 "--fast --simplified" "--simplified --drop 20 --seed 9"
[ $fail -eq 0 ] && echo "phone simulator: ALL PASS" || { echo "phone simulator: FAILURES"; exit 1; }
