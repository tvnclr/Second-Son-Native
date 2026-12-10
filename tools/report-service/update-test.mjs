// SPDX-License-Identifier: GPL-3.0-or-later
// Tests worker.js off the air: its update list route with a stand-in for Workers KV that holds
// out\release\latest.json (the list tools\package.ps1 made).
//
//   node tools\report-service\update-test.mjs check [<version>]
//     asks /update/list with v=0.2.0, 0.2.1, 0.1.0b, 0.1.0, 0.1.2, 0.2.2, none and an invalid one: each must
//     get the list exactly as published, and its version must be <version> (default: latest.json's);
//     exit 1 otherwise.
//   node tools\report-service\update-test.mjs serve <port> [--cut <n>] [--fail <n>] [--as-is]
//     an HTTP server on 127.0.0.1:<port> for a launcher test (SECONDSON_UPDATE_URL=
//     http://127.0.0.1:<port>/update/list): /update/list goes through worker.js, with the zips'
//     addresses turned to this server; /update/file/<name> sends out\release\<name>. Every request
//     is printed. --cut <n>: the first n zip downloads end after 1 MiB, as the receiver sometimes
//     did on 10/12/2026 (an answer of 200 cut short), to test the launcher's retries. --fail <n>: the
//     first n zip downloads get an answer of 503 before any body. --as-is: the list's zip addresses
//     are left as they are (GitHub's, since 10/12/2026), so the launcher downloads from there.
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
  const base = JSON.parse(published);
  const expected = process.argv[3] || base.version;
  const queries = ["?v=0.2.0", "?v=0.2.1", "?v=0.1.0b", "?v=0.1.0", "?v=0.1.2", "?v=0.2.2", "", "?v=banana"];
  let failures = 0;
  for (const query of queries) {
    const { status, body } = await ask(published, query);
    const ok = status === 200 && JSON.stringify(body) === JSON.stringify(base) && body.version === expected;
    failures += ok ? 0 : 1;
    console.log(`${ok ? "ok  " : "FAIL"} ${query || "(no v)"}: ${status}, version ${body.version}, ` +
                `testers zip ${path.basename(body.testers?.url ?? "")}, release zip ${path.basename(body.release?.url ?? "")}`);
  }
  console.log(`${failures} failure(s)`);
  process.exit(failures ? 1 : 0);
} else if (mode === "serve") {
  const port = Number(process.argv[3] || 8787);
  const cutAt = process.argv.indexOf("--cut");
  let cuts = cutAt > 0 ? Number(process.argv[cutAt + 1] || 0) : 0;
  const failAt = process.argv.indexOf("--fail");
  let fails = failAt > 0 ? Number(process.argv[failAt + 1] || 0) : 0;
  const local = JSON.parse(published);
  for (const edition of process.argv.includes("--as-is") ? [] : ["release", "testers"]) {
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
      if (fails > 0) {
        fails--;
        console.log("  -> 503 before the body");
        res.writeHead(503);
        res.end();
        return;
      }
      try {
        const size = statSync(file).size;
        res.writeHead(200, { "content-type": "application/zip", "content-length": size });
        if (cuts > 0) {
          cuts--;
          console.log("  -> cut short after 1 MiB");
          createReadStream(file, { start: 0, end: (1 << 20) - 1 }).on("end", () => res.destroy()).pipe(res, { end: false });
          return;
        }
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
  console.log("usage: node tools\\report-service\\update-test.mjs check [<version>] | serve <port>");
  process.exit(2);
}
