// SPDX-License-Identifier: GPL-3.0-or-later
// PS4 AirCast Cloud Relay & Viewer Server (Zero-dependency Node 22)
import http from 'node:http';
import net from 'node:net';
import fs from 'node:fs';
import path from 'node:path';
import crypto from 'node:crypto';
import { fileURLToPath } from 'node:url';

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const PORT = Number(process.env.PORT || 8080);
const RTMP_PORT = Number(process.env.RTMP_PORT || 1935);
const MTX_RTMP_HOST = process.env.MTX_RTMP_HOST || '127.0.0.1';
const MTX_RTMP_PORT = Number(process.env.MTX_RTMP_PORT || 1936);
const STREAM_KEY = (process.env.STREAM_KEY || 'ps4').replace(/[^a-zA-Z0-9_-]/g, '') || 'ps4';
const VIEW_PIN = (process.env.VIEW_PIN || '').trim();
const MTX_API = process.env.MTX_API || 'http://127.0.0.1:9997';
const MTX_HLS_HOST = process.env.MTX_HLS_HOST || '127.0.0.1';
const MTX_HLS_PORT = Number(process.env.MTX_HLS_PORT || 8888);
const INDEX_HTML = fs.readFileSync(path.join(__dirname, 'public', 'index.html'));

const PIN_TOKEN = VIEW_PIN
  ? crypto.createHmac('sha256', VIEW_PIN).update('ps4-aircast-cloud-v1').digest('hex').slice(0, 32)
  : '';

const rtmpEvents = [];
let rtmpConnSeq = 0;
function recordRtmpEvent(ev) {
  rtmpEvents.push({ ts: new Date().toISOString(), ...ev });
  if (rtmpEvents.length > 25) rtmpEvents.shift();
}

// Track unique viewers active in the last 15 seconds
const activeViewers = new Map();
function touchViewer(req) {
  const fwd = (req.headers['x-forwarded-for'] || '').toString().split(',')[0].trim();
  const ip = fwd || req.socket.remoteAddress || 'unknown';
  const ua = (req.headers['user-agent'] || '').toString().slice(0, 48);
  activeViewers.set(`${ip}|${ua}`, Date.now());
}
function getViewerCount() {
  const cutoff = Date.now() - 15000;
  for (const [k, ts] of activeViewers.entries()) {
    if (ts < cutoff) activeViewers.delete(k);
  }
  return activeViewers.size;
}

function parseCookies(req) {
  const out = {};
  const raw = req.headers.cookie || '';
  for (const part of raw.split(';')) {
    const eq = part.indexOf('=');
    if (eq > 0) {
      out[part.slice(0, eq).trim()] = decodeURIComponent(part.slice(eq + 1).trim());
    }
  }
  return out;
}

function isAuthorized(req, urlObj) {
  if (!VIEW_PIN) return true;
  const cookies = parseCookies(req);
  if (cookies.ac_pin === PIN_TOKEN) return true;
  const qp = urlObj.searchParams.get('pin');
  if (qp && qp === VIEW_PIN) return true;
  return false;
}

function sendJson(res, status, obj) {
  const body = JSON.stringify(obj);
  res.writeHead(status, {
    'Content-Type': 'application/json; charset=utf-8',
    'Cache-Control': 'no-store',
    'Access-Control-Allow-Origin': '*',
    'Content-Length': Buffer.byteLength(body),
  });
  res.end(body);
}

let lastBytes = 0;
let lastBytesTs = 0;
let liveKbps = 0;

async function fetchMediaMtxStatus() {
  const endpoint = `${MTX_API}/v3/paths/get/live/${encodeURIComponent(STREAM_KEY)}`;
  try {
    const ac = new AbortController();
    const timer = setTimeout(() => ac.abort(), 1500);
    const r = await fetch(endpoint, { signal: ac.signal });
    clearTimeout(timer);
    if (!r.ok) {
      lastBytes = 0;
      liveKbps = 0;
      return { live: false, tracks: [], bytesReceived: 0, liveKbps: 0, readyTime: null };
    }
    const j = await r.json();
    const live = Boolean(j.ready);
    const bytes = Number(j.bytesReceived || 0);
    const now = Date.now();
    if (live && lastBytesTs > 0 && bytes >= lastBytes && now > lastBytesTs) {
      const dt = (now - lastBytesTs) / 1000;
      if (dt >= 0.4) {
        liveKbps = Math.round(((bytes - lastBytes) * 8) / dt / 1000);
        lastBytes = bytes;
        lastBytesTs = now;
      }
    } else {
      lastBytes = bytes;
      lastBytesTs = now;
      if (!live) liveKbps = 0;
    }
    return {
      live,
      tracks: Array.isArray(j.tracks) ? j.tracks : [],
      bytesReceived: bytes,
      liveKbps,
      readyTime: j.readyTime || null,
    };
  } catch {
    return { live: false, tracks: [], bytesReceived: 0, liveKbps: 0, readyTime: null };
  }
}

async function checkHlsReady() {
  const base = `http://${MTX_HLS_HOST}:${MTX_HLS_PORT}/live/${encodeURIComponent(STREAM_KEY)}`;
  try {
    const ac = new AbortController();
    const timer = setTimeout(() => ac.abort(), 1200);
    const r = await fetch(`${base}/index.m3u8`, { signal: ac.signal });
    clearTimeout(timer);
    if (!r.ok) return { ready: false, status: r.status, master: '', media: '' };
    const master = await r.text();
    if (master.includes('#EXTINF:')) {
      return { ready: true, status: 200, master: master.slice(0, 400), media: '' };
    }
    const lines = master.split(/\r?\n/).map((s) => s.trim()).filter(Boolean);
    const child = lines.find((l) => !l.startsWith('#') && l.includes('.m3u8'));
    if (!child) {
      return { ready: false, status: 200, master: master.slice(0, 400), media: '' };
    }
    const ac2 = new AbortController();
    const timer2 = setTimeout(() => ac2.abort(), 1200);
    const r2 = await fetch(`${base}/${child.replace(/^\/+/, '')}`, { signal: ac2.signal });
    clearTimeout(timer2);
    if (!r2.ok) return { ready: false, status: r2.status, master: master.slice(0, 400), media: '' };
    const media = await r2.text();
    return {
      ready: media.includes('#EXTINF:'),
      status: 200,
      master: master.slice(0, 400),
      media: media.slice(0, 500),
    };
  } catch (err) {
    return { ready: false, status: 0, master: '', media: String(err && err.message || err) };
  }
}

function proxyHls(req, res, subpath) {
  const safeSub = subpath.replace(/\.\./g, '');
  const cleanFile = safeSub.split('?')[0].toLowerCase();
  const isPlaylist = cleanFile.endsWith('.m3u8');
  const targetPath = `/live/${encodeURIComponent(STREAM_KEY)}/${safeSub}`;
  const proxyReq = http.request(
    {
      hostname: MTX_HLS_HOST,
      port: MTX_HLS_PORT,
      path: targetPath,
      method: req.method === 'HEAD' ? 'HEAD' : 'GET',
      headers: {
        host: `${MTX_HLS_HOST}:${MTX_HLS_PORT}`,
        accept: req.headers.accept || '*/*',
        ...(req.headers.range ? { range: req.headers.range } : {}),
      },
      timeout: 15000,
    },
    (proxyRes) => {
      const headers = {
        ...proxyRes.headers,
        'access-control-allow-origin': '*',
        'cache-control': isPlaylist
          ? 'no-store, no-cache, must-revalidate, max-age=0'
          : 'public, max-age=10',
      };
      if (isPlaylist && !headers['content-type']) {
        headers['content-type'] = 'application/vnd.apple.mpegurl';
      } else if (cleanFile.endsWith('.ts') && !headers['content-type']) {
        headers['content-type'] = 'video/mp2t';
      }
      res.writeHead(proxyRes.statusCode || 502, headers);
      proxyRes.pipe(res);
    },
  );
  proxyReq.on('error', () => {
    if (!res.headersSent) {
      res.writeHead(503, { 'Content-Type': 'text/plain; charset=utf-8', 'Cache-Control': 'no-store' });
    }
    res.end('Stream offline');
  });
  proxyReq.on('timeout', () => {
    proxyReq.destroy();
  });
  req.on('close', () => proxyReq.destroy());
  proxyReq.end();
}

const requestHandler = async (req, res) => {
  const host = req.headers.host || `localhost:${PORT}`;
  let urlObj;
  try {
    urlObj = new URL(req.url || '/', `http://${host}`);
  } catch {
    urlObj = new URL('/', 'http://localhost');
  }
  const pathname = urlObj.pathname;

  if (req.method === 'OPTIONS') {
    res.writeHead(204, {
      'Access-Control-Allow-Origin': '*',
      'Access-Control-Allow-Methods': 'GET, POST, HEAD, OPTIONS',
      'Access-Control-Allow-Headers': 'Content-Type, Range',
    });
    res.end();
    return;
  }

  if (pathname === '/healthz') {
    sendJson(res, 200, { ok: true, service: 'ps4-aircast-cloud', port: PORT, rtmpPort: RTMP_PORT, streamPath: `live/${STREAM_KEY}` });
    return;
  }

  if (pathname === '/api/debug') {
    const [st, hlsChk] = await Promise.all([fetchMediaMtxStatus(), checkHlsReady()]);
    sendJson(res, 200, {
      ok: true,
      uptimeSec: Math.round(process.uptime()),
      rtmpPort: RTMP_PORT,
      mtxRtmpPort: MTX_RTMP_PORT,
      live: st.live,
      hlsReady: hlsChk.ready,
      hlsStatus: hlsChk.status,
      hlsMaster: hlsChk.master,
      hlsMedia: hlsChk.media,
      tracks: st.tracks,
      bytesReceived: st.bytesReceived,
      rtmpEvents: rtmpEvents.slice(-15),
    });
    return;
  }

  if (pathname === '/favicon.ico') {
    res.writeHead(204);
    res.end();
    return;
  }

  if (pathname === '/api/auth' && req.method === 'POST') {
    let body = '';
    for await (const chunk of req) {
      body += chunk;
      if (body.length > 2048) break;
    }
    let pin = '';
    try {
      pin = String(JSON.parse(body).pin || '').trim();
    } catch {
      pin = body.trim();
    }
    if (!VIEW_PIN || pin === VIEW_PIN) {
      res.writeHead(200, {
        'Content-Type': 'application/json; charset=utf-8',
        'Set-Cookie': `ac_pin=${PIN_TOKEN}; Path=/; HttpOnly; SameSite=Lax; Max-Age=2592000`,
        'Cache-Control': 'no-store',
      });
      res.end(JSON.stringify({ ok: true }));
    } else {
      sendJson(res, 403, { ok: false, error: 'Wrong PIN' });
    }
    return;
  }

  if (pathname === '/api/status') {
    touchViewer(req);
    const authed = isAuthorized(req, urlObj);
    const st = await fetchMediaMtxStatus();
    const hlsChk = st.live ? await checkHlsReady() : { ready: false };
    sendJson(res, 200, {
      ok: true,
      live: st.live,
      hlsReady: Boolean(st.live && hlsChk.ready),
      tracks: authed ? st.tracks : [],
      hasAudio: st.tracks.some((t) => /aac|opus|mp3|audio|mpeg-4 audio/i.test(String(t))),
      liveKbps: authed ? st.liveKbps : 0,
      readyTime: st.readyTime,
      viewers: getViewerCount(),
      pinRequired: Boolean(VIEW_PIN),
      authorized: authed,
      streamKeyHint: `live/${STREAM_KEY}`,
    });
    return;
  }

  if (pathname.startsWith('/hls/')) {
    if (!isAuthorized(req, urlObj)) {
      sendJson(res, 401, { ok: false, error: 'PIN required' });
      return;
    }
    touchViewer(req);
    const sub = pathname.slice('/hls/'.length) + (urlObj.search || '');
    proxyHls(req, res, sub || 'index.m3u8');
    return;
  }

  if (pathname === '/' || pathname === '/index.html') {
    touchViewer(req);
    res.writeHead(200, {
      'Content-Type': 'text/html; charset=utf-8',
      'Cache-Control': 'no-store',
      'Content-Length': INDEX_HTML.length,
    });
    if (req.method === 'HEAD') res.end();
    else res.end(INDEX_HTML);
    return;
  }

  res.writeHead(404, { 'Content-Type': 'text/plain; charset=utf-8' });
  res.end('Not found');
};

const PROXY_V2_SIG = Buffer.from([0x0d, 0x0a, 0x0d, 0x0a, 0x00, 0x0d, 0x0a, 0x51, 0x55, 0x49, 0x54, 0x0a]);

function handleRtmpClient(client) {
  const id = ++rtmpConnSeq;
  const remote = `${client.remoteAddress || '?'}:${client.remotePort || 0}`;
  const t0 = Date.now();
  let upstream = null;
  let bytesIn = 0;
  let bytesOut = 0;
  let firstHex = '';
  let note = 'open';
  let gotData = false;
  let clientEnded = false;

  client.setNoDelay(true);

  const connectUpstream = (initialBuf) => {
    upstream = net.createConnection({ host: MTX_RTMP_HOST, port: MTX_RTMP_PORT }, () => {
      upstream.setNoDelay(true);
      if (initialBuf && initialBuf.length > 0) {
        upstream.write(initialBuf);
      }
      if (clientEnded) {
        upstream.end();
      } else {
        client.on('data', (d) => {
          bytesIn += d.length;
        });
        client.pipe(upstream);
      }
      upstream.pipe(client);
    });
    upstream.on('data', (d) => {
      bytesOut += d.length;
    });
    upstream.on('error', (err) => {
      note = `upstream_err:${err.code || err.message}`;
      client.destroy();
    });
    upstream.on('close', () => {
      client.end();
    });
  };

  client.once('data', (buf) => {
    gotData = true;
    bytesIn += buf.length;
    client.pause();

    firstHex = buf.subarray(0, 48).toString('hex');
    const ascii = buf
      .subarray(0, 32)
      .toString('ascii')
      .replace(/[^\x20-\x7e]/g, '.');
    console.log(`[RTMP-PROXY] #${id} from ${remote} chunk1 len=${buf.length} hex=${firstHex} ascii="${ascii}"`);

    let forwardBuf = buf;
    // Strip HAProxy PROXY protocol v2 header if Railway TCP proxy ever prepends one
    if (buf.length >= 16 && buf.subarray(0, 12).equals(PROXY_V2_SIG)) {
      const hdrLen = 16 + buf.readUInt16BE(14);
      note = `stripped_proxy_v2(${hdrLen})`;
      console.log(`[RTMP-PROXY] #${id} stripping PROXY v2 header (${hdrLen} bytes)`);
      forwardBuf = buf.subarray(hdrLen);
    } else if (buf.length >= 32 && buf[0] === 0x00) {
      // Auto-recover if a leading 0x00 framing prefix precedes RTMP C0 (0x03)
      let idx = 0;
      while (idx < 16 && idx < buf.length && buf[idx] === 0x00) idx++;
      if (idx > 0 && idx < buf.length && buf[idx] === 0x03) {
        note = `stripped_leading_zeros(${idx})`;
        console.log(`[RTMP-PROXY] #${id} stripping ${idx} leading 0x00 byte(s) before RTMP C0=0x03`);
        forwardBuf = buf.subarray(idx);
      } else {
        note = `byte0=0x${buf[0].toString(16).padStart(2, '0')}`;
      }
    } else {
      note = `byte0=0x${buf[0].toString(16).padStart(2, '0')}`;
    }

    connectUpstream(forwardBuf);
  });

  client.on('end', () => {
    clientEnded = true;
  });

  client.on('error', (err) => {
    note = `client_err:${err.code || err.message}`;
    if (upstream) upstream.destroy();
  });

  client.on('close', () => {
    const durMs = Date.now() - t0;
    if (!gotData) note = 'eof_0bytes';
    console.log(`[RTMP-PROXY] #${id} closed remote=${remote} in=${bytesIn}B out=${bytesOut}B dur=${durMs}ms note=${note}`);
    recordRtmpEvent({ id, remote, bytesIn, bytesOut, durMs, note, firstHex: firstHex.slice(0, 64) });
    if (upstream) upstream.destroy();
  });
}

function bindRtmpProxy(port) {
  const r4 = net.createServer(handleRtmpClient);
  r4.on('error', (err) => console.error(`[RTMP-PROXY] IPv4 :${port} error:`, err.code || err.message));
  r4.listen(port, '0.0.0.0', () => {
    console.log(`[RTMP-PROXY] Listening IPv4 0.0.0.0:${port} -> ${MTX_RTMP_HOST}:${MTX_RTMP_PORT}`);
  });

  const r6 = net.createServer(handleRtmpClient);
  r6.on('error', (err) => {
    if (err.code !== 'EADDRINUSE' && err.code !== 'EAFNOSUPPORT') {
      console.error(`[RTMP-PROXY] IPv6 :${port} error:`, err.code || err.message);
    }
  });
  r6.listen({ port, host: '::', ipv6Only: true }, () => {
    console.log(`[RTMP-PROXY] Listening IPv6 [::]:${port} -> ${MTX_RTMP_HOST}:${MTX_RTMP_PORT}`);
  });
}

function bindPort(port) {
  const s4 = http.createServer(requestHandler);
  s4.on('error', (err) => console.error(`[PS4 AirCast Cloud] IPv4 :${port} error:`, err.code || err.message));
  s4.listen(port, '0.0.0.0', () => {
    console.log(`[PS4 AirCast Cloud] Listening IPv4 on 0.0.0.0:${port} (stream=live/${STREAM_KEY}, pin=${VIEW_PIN ? 'ON' : 'OFF'})`);
  });

  const s6 = http.createServer(requestHandler);
  s6.on('error', (err) => {
    if (err.code !== 'EADDRINUSE' && err.code !== 'EAFNOSUPPORT') {
      console.error(`[PS4 AirCast Cloud] IPv6 :${port} error:`, err.code || err.message);
    }
  });
  s6.listen({ port, host: '::', ipv6Only: true }, () => {
    console.log(`[PS4 AirCast Cloud] Listening IPv6 on [::]:${port}`);
  });
}

bindPort(PORT);
if (PORT !== 8080) bindPort(8080);
bindRtmpProxy(RTMP_PORT);
