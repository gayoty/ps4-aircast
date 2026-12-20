// SPDX-License-Identifier: GPL-3.0-or-later
// PS4 AirCast Cloud Relay & Viewer Server (Zero-dependency Node 22)
import http from 'node:http';
import fs from 'node:fs';
import path from 'node:path';
import crypto from 'node:crypto';
import { fileURLToPath } from 'node:url';

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const PORT = Number(process.env.PORT || 8080);
const STREAM_KEY = (process.env.STREAM_KEY || 'ps4').replace(/[^a-zA-Z0-9_-]/g, '') || 'ps4';
const VIEW_PIN = (process.env.VIEW_PIN || '').trim();
const MTX_API = process.env.MTX_API || 'http://127.0.0.1:9997';
const MTX_HLS_HOST = process.env.MTX_HLS_HOST || '127.0.0.1';
const MTX_HLS_PORT = Number(process.env.MTX_HLS_PORT || 8888);
const INDEX_HTML = fs.readFileSync(path.join(__dirname, 'public', 'index.html'));

const PIN_TOKEN = VIEW_PIN
  ? crypto.createHmac('sha256', VIEW_PIN).update('ps4-aircast-cloud-v1').digest('hex').slice(0, 32)
  : '';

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

function proxyHls(req, res, subpath) {
  const safeSub = subpath.replace(/\.\./g, '');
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
        'cache-control': safeSub.endsWith('.m3u8')
          ? 'no-store, no-cache, must-revalidate'
          : 'public, max-age=10',
      };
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
    sendJson(res, 200, { ok: true, service: 'ps4-aircast-cloud', port: PORT, streamPath: `live/${STREAM_KEY}` });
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
    sendJson(res, 200, {
      ok: true,
      live: st.live,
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
