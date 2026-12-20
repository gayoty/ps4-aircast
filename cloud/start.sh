#!/bin/sh
set -eu

STREAM_KEY="${STREAM_KEY:-ps4}"
RTMP_PORT="${RTMP_PORT:-1935}"
MTX_RTMP_PORT="${MTX_RTMP_PORT:-1936}"
export RTMP_PORT MTX_RTMP_PORT

cat > /tmp/mediamtx.yml <<EOF
logLevel: info
logDestinations: [stdout]

api: true
apiAddress: 127.0.0.1:9997

rtsp: false
webrtc: false
srt: false

rtmp: true
rtmpAddress: 127.0.0.1:${MTX_RTMP_PORT}
rtmpEncryption: "no"

hls: true
hlsAddress: 127.0.0.1:8888
hlsAlwaysRemux: true
hlsVariant: lowLatency
hlsSegmentCount: 7
hlsSegmentDuration: 1s
hlsPartDuration: 200ms

paths:
  "live/${STREAM_KEY}":
    source: publisher
EOF

echo "[PS4 AirCast Cloud] Starting MediaMTX supervisor (RTMP 127.0.0.1:${MTX_RTMP_PORT} <- Proxy :${RTMP_PORT}, LL-HLS 127.0.0.1:8888, path=live/${STREAM_KEY})..."
(
  while true; do
    /usr/local/bin/mediamtx /tmp/mediamtx.yml || true
    echo "[PS4 AirCast Cloud] MediaMTX exited; restarting in 2s..."
    sleep 2
  done
) &
SUP_PID=$!

trap 'kill "$SUP_PID" 2>/dev/null || true; pkill -f mediamtx 2>/dev/null || true; exit 0' TERM INT

echo "[PS4 AirCast Cloud] Starting Web Viewer on PORT=${PORT:-8080}..."
exec node /app/cloud/server.mjs
