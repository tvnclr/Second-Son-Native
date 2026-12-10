// SPDX-License-Identifier: GPL-3.0-or-later
// Tests worker.js off the air: its update list route with a stand-in for Workers KV that holds
// out\release\latest.json (the list tools\package.ps1 made).
//
//   node tools\report-service\bridge-test.mjs check
//     asks /update/list with v=0.2.0, 0.2.1, 0.1.0b, 0.1.0, 0.1.2, none and an invalid one, and says
//     which version each gets; exit 1 unless only 0.2.0 and 0.2.1 get 0.2.2 (the bridge for them).
//   node tools\report-service\bridge-test.mjs serve <port>
//     an HTTP server on 127.0.0.1:<port> for a launcher test (SECONDSON_UPDATE_URL=
//     http://127.0.0.1:<port>/update/list): /update/list goes through worker.js, with the zips'
//     addresses turned to this server; /update/file/<name> sends out\release\<name>. Every request
//     is printed.
import { readFileSync, createReadStream, statSync } from "node:fs";
import { createServer } from "node:http";
import { fileURLToPath } from "node:url";
import path from "node:path";

const here = path.dirname(fileURLToPath(import.meta.url));
const root = path.resolve(here, "..", "..");
const release = path.join(root, "out", "release");
const worker = (await import("./worker.js")).default;

function kvWith(list) {
  return {
    async get(key, options) {
      if (key === "upd:list") return list;
      if (key === "upd:files") return options && options.type === "json" ? {} : "{}";
      return null;
    },
    async put() {},
    async delete() {},
    async list() { return { keys: [], list_complete: true }; },
    async getWithMetadata() { return { value: null, metadata: null }; },
  };
}

const published = readFileSync(path.join(release, "latest.json"), "utf8").replace(/^﻿/, "");

async function ask(list, query) {
  const env = { REPORTS: kvWith(list), ADMIN_KEY: "test" };
  const response = await worker.fetch(new Request("https://receiver.test/update/list" + query), env, {});
  return { status: response.status, body: JSON.parse(await response.text()) };
}

const mode = process.argv[2];
if (mode === "check") {
  const cases = [
    ["?v=0.2.0", true], ["?v=0.2.1", true], ["?v=0.1.0b", false], ["?v=0.1.0", false],
    ["?v=0.1.2", false], ["", false], ["?v=banana", false], ["?v=0.2.1&v=0.2.0", true],
  ];
  const base = JSON.parse(published);
  let failures = 0;
  for (const [query, bridged] of cases) {
    const { status, body } = await ask(published, query);
    const ok = status === 200 && (bridged
      ? body.version === "0.2.2" && body.notes_en.startsWith("This is the 0.1.0b fix") &&
        body.notes_pt.startsWith("Esta é a correção 0.1.0b") &&
        body.testers.sha256 === base.testers.sha256 && body.release.sha256 === base.release.sha256 &&
        body.testers.url === base.testers.url && body.release.url === base.release.url
      : JSON.stringify(body) === JSON.stringify(base));
    failures += ok ? 0 : 1;
    console.log(`${ok ? "ok  " : "FAIL"} ${query || "(no v)"}: ${status}, version ${body.version}, ` +
                `testers zip ${path.basename(body.testers?.url ?? "")}, ${bridged ? "the bridge" : "the list as it is"}`);
  }
  // Once a version above 0.2.1 is published, 0.2.x launchers get it as it is.
  const later = JSON.stringify({ ...base, version: "0.3.0" });
  const { body } = await ask(later, "?v=0.2.1");
  const okLater = body.version === "0.3.0" && body.notes_en === base.notes_en;
  failures += okLater ? 0 : 1;
  console.log(`${okLater ? "ok  " : "FAIL"} ?v=0.2.1 with 0.3.0 published: version ${body.version} (no bridge)`);
  console.log(`${failures} failure(s)`);
  process.exit(failures ? 1 : 0);
} else if (mode === "serve") {
  const port = Number(process.argv[3] || 8787);
  const local = JSON.parse(published);
  for (const edition of ["release", "testers"]) {
    local[edition].url = `http://127.0.0.1:${port}/update/file/${path.basename(local[edition].url)}`;
  }
  const list = JSON.stringify(local);
  createServer(async (req, res) => {
    console.log(`${new Date().toISOString()} ${req.method} ${req.url}`);
    const url = new URL(req.url, `http://127.0.0.1:${port}`);
    if (url.pathname === "/update/list") {
      const env = { REPORTS: kvWith(list), ADMIN_KEY: "test" };
      const response = await worker.fetch(new Request("https://receiver.test" + req.url), env, {});
      const text = await response.text();
      console.log(`  -> version ${JSON.parse(text).version}`);
      res.writeHead(response.status, { "content-type": "application/json" });
      res.end(text);
      return;
    }
    const m = /^\/update\/file\/([A-Za-z0-9._-]{1,80})$/.exec(url.pathname);
    if (m) {
      const file = path.join(release, m[1]);
      try {
        const size = statSync(file).size;
        res.writeHead(200, { "content-type": "application/zip", "content-length": size });
        createReadStream(file).pipe(res);
      } catch {
        res.writeHead(404);
        res.end();
      }
      return;
    }
    res.writeHead(404);
    res.end();
  }).listen(port, "127.0.0.1", () => console.log(`serving on 127.0.0.1:${port}`));
} else {
  console.log("usage: node tools\\report-service\\bridge-test.mjs check | serve <port>");
  process.exit(2);
}
