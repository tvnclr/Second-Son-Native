// SPDX-License-Identifier: GPL-3.0-or-later
// The receiver of testers' reports: a Cloudflare Worker with one Workers KV namespace (bound as
// REPORTS). The launcher of a testers' package sends a report zip here in parts; the developer's
// PC fetches the reports and deletes them (tools\reports.ps1). Free plan only: no payment method,
// so nothing here can cost money; when a free limit is reached the Worker refuses and the launcher
// keeps the zip for the tester to send by hand.
//
// Anyone may PUT a report (there is no key in the package). What limits abuse: the size of a part,
// the parts of a report, the reports one sender may send a day, the room all waiting reports may
// take, and everything expiring by itself after 30 days. Nobody but the holder of ADMIN_KEY (a
// secret of the Worker, never in the repository or a package) can list, read or delete.
//
//   PUT    /report/<id>/<n>     one part (n = 0..7), at most 21 MiB; header X-SSN-Report: 1
//   POST   /report/<id>/done    {"parts": n, "size": bytes, "name": "...", "version": "..."}
//   GET    /admin/list          Authorization: Bearer <ADMIN_KEY>
//   GET    /admin/part/<id>/<n>
//   DELETE /admin/report/<id>
//
// <id> is 32 hex characters chosen by the sender.

const PART_LIMIT = 21 * 1024 * 1024; // the launcher cuts at 20 MiB; a KV value holds 25 MiB
const MAX_PARTS = 8; // 160 MiB a report at most
const ROOM_LIMIT = 800 * 1024 * 1024; // of the free plan's 1 GB
const PER_SENDER_A_DAY = 10;
const KEEP_SECONDS = 30 * 24 * 3600;

const json = (body, status = 200) =>
  new Response(JSON.stringify(body), { status, headers: { "content-type": "application/json" } });

// A sender is told apart by a hash of the address, so that no address is kept.
async function senderOf(request) {
  const address = request.headers.get("CF-Connecting-IP") || "unknown";
  const digest = await crypto.subtle.digest("SHA-256", new TextEncoder().encode("ssn-reports:" + address));
  return [...new Uint8Array(digest).slice(0, 8)].map((b) => b.toString(16).padStart(2, "0")).join("");
}

// Every finished report's record (its metadata), from the keys "meta:<id>".
async function finished(env) {
  const reports = [];
  let cursor;
  do {
    const page = await env.REPORTS.list({ prefix: "meta:", cursor });
    for (const key of page.keys) {
      if (key.metadata) reports.push({ id: key.name.slice(5), ...key.metadata });
    }
    cursor = page.list_complete ? undefined : page.cursor;
  } while (cursor);
  return reports;
}

async function partsOf(env, id) {
  const page = await env.REPORTS.list({ prefix: `part:${id}:` });
  return page.keys.map((key) => ({ n: Number(key.name.split(":")[2]), size: key.metadata?.size ?? 0 }));
}

function sameText(a, b) {
  if (typeof a !== "string" || typeof b !== "string" || a.length !== b.length) return false;
  let different = 0;
  for (let i = 0; i < a.length; i++) different |= a.charCodeAt(i) ^ b.charCodeAt(i);
  return different === 0;
}

function admin(request, env) {
  const key = env.ADMIN_KEY;
  const given = (request.headers.get("Authorization") || "").replace(/^Bearer\s+/i, "");
  return typeof key === "string" && key.length >= 24 && sameText(given, key);
}

async function handle(request, env) {
  const url = new URL(request.url);
  const path = url.pathname;
  if (path === "/" && request.method === "GET") return json({ service: "ssn-reports", ok: true });

  let match = path.match(/^\/report\/([0-9a-f]{32})\/([0-7])$/);
  if (match && request.method === "PUT") {
    const [, id, n] = match;
    if (request.headers.get("X-SSN-Report") !== "1") return json({ error: "not a report" }, 400);
    const size = Number(request.headers.get("content-length"));
    if (!Number.isInteger(size) || size < 1 || size > PART_LIMIT) return json({ error: "size" }, 413);
    const sender = await senderOf(request);
    const reports = await finished(env);
    if (reports.some((r) => r.id === id)) return json({ error: "already sent" }, 409);
    const waiting = reports.reduce((sum, r) => sum + (r.size || 0), 0);
    if (waiting + size > ROOM_LIMIT) return json({ error: "full" }, 507);
    const day = Date.now() - 24 * 3600 * 1000;
    if (reports.filter((r) => r.sender === sender && r.received > day).length >= PER_SENDER_A_DAY) {
      return json({ error: "too many today" }, 429);
    }
    await env.REPORTS.put(`part:${id}:${n}`, request.body, {
      expirationTtl: KEEP_SECONDS,
      metadata: { size, sender },
    });
    return json({ ok: true });
  }

  match = path.match(/^\/report\/([0-9a-f]{32})\/done$/);
  if (match && request.method === "POST") {
    const id = match[1];
    if (request.headers.get("X-SSN-Report") !== "1") return json({ error: "not a report" }, 400);
    const text = await request.text();
    if (text.length > 2048) return json({ error: "size" }, 413);
    let said;
    try {
      said = JSON.parse(text);
    } catch {
      return json({ error: "not json" }, 400);
    }
    // Each part is looked up by its own key. A list of the keys must not be used here: KV lists lag
    // behind writes (seconds to half a minute), and a sender that keeps its connection open asks
    // "done" before the list shows its last part (the launcher's first try, 05/12/2026).
    const count = Number(said.parts);
    if (!Number.isInteger(count) || count < 1 || count > MAX_PARTS) return json({ error: "parts" }, 400);
    const parts = [];
    let total = 0;
    for (let n = 0; n < count; n++) {
      const part = await env.REPORTS.getWithMetadata(`part:${id}:${n}`, { type: "stream" });
      if (part.value === null) return json({ error: "part missing", part: n }, 400);
      await part.value.cancel();
      total += part.metadata?.size ?? 0;
      parts.push(n);
    }
    if (said.size !== total) return json({ error: "parts do not add up" }, 400);
    const clean = (value, length) => String(value ?? "").replace(/[^A-Za-z0-9_. ()+-]/g, "").slice(0, length);
    await env.REPORTS.put(`meta:${id}`, "1", {
      expirationTtl: KEEP_SECONDS,
      metadata: {
        parts: parts.length,
        size: total,
        name: clean(said.name, 80),
        version: clean(said.version, 90),
        received: Date.now(),
        sender: await senderOf(request),
      },
    });
    return json({ ok: true, id });
  }

  if (path.startsWith("/admin/")) {
    if (!admin(request, env)) return json({ error: "no" }, 403);
    if (path === "/admin/list" && request.method === "GET") return json({ reports: await finished(env) });
    match = path.match(/^\/admin\/part\/([0-9a-f]{32})\/([0-7])$/);
    if (match && request.method === "GET") {
      const value = await env.REPORTS.get(`part:${match[1]}:${match[2]}`, { type: "stream" });
      return value === null
        ? json({ error: "no such part" }, 404)
        : new Response(value, { headers: { "content-type": "application/octet-stream" } });
    }
    match = path.match(/^\/admin\/report\/([0-9a-f]{32})$/);
    if (match && request.method === "DELETE") {
      const id = match[1];
      // The parts the record names, and any the list shows (a report never finished has no record).
      const record = await env.REPORTS.getWithMetadata(`meta:${id}`);
      const numbers = new Set((await partsOf(env, id)).map((part) => part.n));
      for (let n = 0; n < (record.metadata?.parts ?? 0); n++) numbers.add(n);
      for (const n of numbers) await env.REPORTS.delete(`part:${id}:${n}`);
      await env.REPORTS.delete(`meta:${id}`);
      return json({ ok: true });
    }
  }
  return json({ error: "not found" }, 404);
}

export default {
  async fetch(request, env) {
    try {
      return await handle(request, env);
    } catch (error) {
      return json({ error: "internal", what: String(error && error.message ? error.message : error).slice(0, 200) }, 500);
    }
  },
};
