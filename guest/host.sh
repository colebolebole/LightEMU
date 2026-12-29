# Talks with the Android app, and sets the T399 up for it, once. The "lightemu" pipe leads to the engine
# (android/qemu/pipe.c), the same one on Android and Windows.
tune() {
  [ -e /data/lightemu.off ] && return
  # Android 4.2's pm always ends with 0, so go by what it says.
  while :; do case `pm path android 2>&1` in package:*) break ;; esac; sleep 2; done
  # Carrier IQ's phone-home diagnostics crash, S Voice needs Bluetooth, and the last one waits for a security
  # chip on the SIM card, which keeps all of Android waiting.
  for p in com.carrieriq.tmobile com.carrieriq.tmobile.IQOOB com.carrieriq.tmobile.IQToggle \
           com.vlingo.midas org.simalliance.openmobileapi.service; do
    case `pm disable $p 2>&1` in *disabled*) ;; *) return ;; esac
  done
  echo > /data/lightemu.off
}
# The T399 starts at half volume, and the app has no volume keys for it: this phone's own do that.
loud() {
  [ -e /data/lightemu.loud ] && return
  until [ "`getprop sys.boot_completed`" = 1 ]; do sleep 2; done
  sleep 5
  for v in "1 7" "2 7" "3 15" "5 7"; do
    # AudioService.setStreamVolume(stream, index, flags): system, ringing, media, notifications
    set -- $v
    service call audio 7 i32 $1 i32 $2 i32 0
  done
  echo > /data/lightemu.loud
}
# Takes files from the app, and lets Gallery, Music and so on know of them.
files() {
  /lightemu/receive || return
  until [ "`getprop sys.boot_completed`" = 1 ]; do sleep 2; done
  am startservice -n com.android.providers.media/.MediaScannerService -e volume external
}
# 1 if a music player is at work, else 0: one app has both the sound (the last entry of Android's list) and the buttons for
# music on headphones and the lock screen. Games may have the sound, but not those buttons.
music() {
  dumpsys audio | {
    part= app= is=0
    while read -r line; do
      case $line in
      'Audio Focus stack'*) part=sound ;;
      'Remote Control stack'*) part=buttons ;;
      'Remote Control Client stack'*) part= ;;
      *'-- pack: '*)
        case $part in
        sound) app=${line#*-- pack: }; app=${app%% *} ;;
        buttons) [ -n "$app" ] && case $line in *"ComponentInfo{$app/"*) is=1 ;; esac ;;
        esac ;;
      esac
    done
    echo $is
  }
}
tune &
loud &
exec 3<>/dev/qemu_pipe || exit
print -n -u3 'pipe:lightemu\0000' || exit
while read -r what value <&3; do
  case $what in
  time) /lightemu/settime $value ;;
  files) files & ;;
  music) print -u3 "music `music`" ;;
  wake) case "`dumpsys power`" in *mScreenOn=false*) input keyevent 26 ;; esac ;;
  off)
    sync
    stop
    sleep 1
    sync
    echo u > /proc/sysrq-trigger # disks read-only
    sleep 1
    print -u3 off ;;
  esac
done
