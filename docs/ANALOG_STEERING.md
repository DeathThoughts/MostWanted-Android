# Analog steering investigation
User: left stick navigates menus; in racing it does not steer with default bindings. Mapping stick to D-pad steers but becomes digital. Touch analog steering uses the same Pad.lx field. No evidence yet that guest steering code is defective.
This branch preserves existing subtitle work and does not modify the private CI pin. Fix raw SDL axis mappings that are known stick directions: read normalized logical stick values rather than interpreting a mid-motion initial position as a trigger rest. Add opt-in stage trace to Poll (SDL, merged Android input, remapped, touch, final guest state).
Test only after a build of this branch or cherry-pick:
  touch /sdcard/MostWanted/steering-debug
  Restart game, reset only D-pad/left-stick bindings to default (preserve other buttons), test menu and race with gradual left/right movement, then repeat workaround separately.
  su -c 'logcat -d' | grep steering-debug > /sdcard/Download/NFSMW-steering.log
  rm /sdcard/MostWanted/steering-debug
Expected at 0/25/50/75/100%: approximately 0/8192/16384/24575/32767 on positive guest LX, negative on left. If physical nonzero but mapped zero, inspect saved bindings; if touched or guest zero, inspect touch/app pad callback. If guest LX correct but car ignores it, inspect guest input/steering selection, do not map to digital D-pad. The source correction is experimental and not yet compiled/device-tested.