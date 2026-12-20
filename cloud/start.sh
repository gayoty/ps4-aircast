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
hlsVariant: lowLatency
hlsSegmentCount: 5
hlsSegmentDuration: 1s
hlsPartDuration: 250ms

paths:
  "live/${STREAM_KEY}":
    source: publisher
EOF

echo "[PS4 AirCast Cloud] Starting MediaMTX (RTMP :${RTMP_PORT} -> LL-HLS 127.0.0.1:8888, path=live/${STREAM_KEY})..."
/usr/local/bin/mediamtx /tmp/mediamtx.yml &
MTX_PID=$!

echo "[PS4 AirCast Cloud] Starting Web Viewer on PORT=${PORT:-8080}..."
node /app/cloud/server.mjs &
NODE_PID=$!

trap 'kill "$NODE_PID" "$MTX_PID" 2>/dev/null || true; exit 0' TERM INT

while kill -0 "$MTX_PID" 2>/dev/null && kill -0 "$NODE_PID" 2>/dev/null; do
  sleep 2
done

echo "[PS4 AirCast Cloud] A child process exited; shutting down container..."
kill "$NODE_PID" "$MTX_PID" 2>/dev/null || true
wait || true
exit 1
