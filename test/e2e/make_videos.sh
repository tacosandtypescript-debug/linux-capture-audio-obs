#!/usr/bin/env bash
# Generate 3 short videos, each with a distinct continuous tone, plus an
# HTML page per tone that autoplays + loops the video.
set -e
mkdir -p /tmp/avtest
# Firefox: 440 Hz, Brave: 554 Hz, Chrome: 659 Hz
gen() {
  local f="$1" tone="$2"
  ffmpeg -y -f lavfi -i "sine=frequency=$tone:duration=120" \
    -f lavfi -i "color=c=0x224466:s=320x180:d=120" \
    -vf "drawtext=text='$3 - $tone Hz':fontcolor=white:fontsize=24:x=10:y=10" \
    -c:v libx264 -preset ultrafast -c:a aac -shortest "/tmp/avtest/$f.mp4" >/dev/null 2>&1
  cat > "/tmp/avtest/$f.html" <<EOF
<!doctype html><html><head><meta charset="utf-8">
<title>$3</title></head>
<body style="background:#111;color:#fff;font-family:sans-serif">
<h1>$3 — $tone Hz</h1>
<video src="$f.mp4" autoplay loop controls playsinline></video>
<p>Reproduciendo tono continuo de $tone Hz. No cerrar esta pestaña.</p>
</body></html>
EOF
  echo "generado: /tmp/avtest/$f (tono $tone Hz)"
}
gen firefox 440 "Firefox"
gen brave 554 "Brave"
gen chrome 659 "Chrome"
ls -la /tmp/avtest/
