#!/bin/sh
set -eu

STREAM_KEY="${STREAM_KEY:-ps4}"
RTMP_PORT="${RTMP_PORT:-1935}"

cat > /tmp/mediamtx.yml <<EOF
logLevel: info
logDestinations: [stdout]

api: true
apiAddress: 127.0.0.1:9997

rtsp: false
webrtc: false
srt: false

rtmp: true
rtmpAddress: :${RTMP_PORT}
rtmpEncryption: "no"

hls: true
hlsAddress: 127.0.0.1:8888
hlsAlwaysRemux: true
hlsVariant: mpegts
hlsSegmentCount: 5
hlsSegmentDuration: 1s

paths:
  "live/${STREAM_KEY}":
    source: publisher
EOF

: > /tmp/mtx.log
echo "[PS4 AirCast Cloud] Starting MediaMTX supervisor (RTMP :${RTMP_PORT} direct -> MPEG-TS HLS 127.0.0.1:8888, path=live/${STREAM_KEY})..."
(
  while true; do
    /usr/local/bin/mediamtx /tmp/mediamtx.yml 2>&1 | while IFS= read -r line; do
      printf '%s\n' "$line"
      printf '%s\n' "$line" >> /tmp/mtx.log
    done || true
    echo "[PS4 AirCast Cloud] MediaMTX exited; restarting in 2s..."
    sleep 2
  done
) &
SUP_PID=$!

trap 'kill "$SUP_PID" 2>/dev/null || true; pkill -f mediamtx 2>/dev/null || true; exit 0' TERM INT

echo "[PS4 AirCast Cloud] Starting Web Viewer on PORT=${PORT:-8080}..."
exec node /app/cloud/server.mjs
