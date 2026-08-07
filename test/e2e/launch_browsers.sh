#!/usr/bin/env bash
# Launch Firefox, Brave and Chrome each playing a distinct tone video.
# Firefox uses a throwaway profile that allows autoplay-with-sound.

# --- Firefox: temporary profile allowing autoplay ---
FFPROF=/tmp/ff-autoplay-profile
mkdir -p "$FFPROF"
cat > "$FFPROF/user.js" <<'EOF'
user_pref("media.autoplay.default", 0);
user_pref("media.autoplay.blocking_policy", 0);
EOF
pkill -f "$FFPROF" 2>/dev/null
(setsid firefox -new-instance -profile "$FFPROF" -no-remote \
    "file:///tmp/avtest/firefox.html" >/tmp/firefox-e2e.log 2>&1 &)
echo "Firefox lanzado (perfil: $FFPROF)"

# --- Brave ---
pkill -f "avtest/brave.html" 2>/dev/null
(setsid brave-browser --new-window --autoplay-policy=no-user-gesture-required \
    "file:///tmp/avtest/brave.html" >/tmp/brave-e2e.log 2>&1 &)
echo "Brave lanzado"

# --- Chrome ---
pkill -f "avtest/chrome.html" 2>/dev/null
(setsid google-chrome --new-window --autoplay-policy=no-user-gesture-required \
    "file:///tmp/avtest/chrome.html" >/tmp/chrome-e2e.log 2>&1 &)
echo "Chrome lanzado"

sleep 12
echo "=== procesos navegador ==="
pgrep -af "firefox|brave|chrome" | grep -v grep | grep -E "avtest|firefox-bin|brave|chrome" | head -8
