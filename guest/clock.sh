i=0
while [ $i -lt 40 ]; do
t=`getprop qemu.le.time`
if [ -n "$t" ]; then /lightemu/settime $t; exit; fi
sleep 0.1 || sleep 1
i=$((i+1))
done
