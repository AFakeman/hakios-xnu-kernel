import argparse,subprocess,time,sys
p=argparse.ArgumentParser()
p.add_argument('--serial',required=True)
p.add_argument('--adb',default='/tmp/hakios-phone-tools/platform-tools/adb')
a=p.parse_args()
adb=[a.adb,'-s',a.serial]
end=time.monotonic()+120
while time.monotonic()<end:
 try:
  r=subprocess.run(adb+['shell','getprop','sys.boot_completed'],capture_output=True,text=True,timeout=4)
  if r.returncode==0 and r.stdout.strip()=='1':
   r=subprocess.run(adb+['shell','su','-c','id'],capture_output=True,text=True,timeout=5)
   if r.returncode==0 and 'uid=0' in r.stdout:
    print('Android boot complete; root shell ready.');sys.exit(0)
 except subprocess.TimeoutExpired: pass
 time.sleep(2)
print('Android not ready after 120 seconds.');sys.exit(1)
