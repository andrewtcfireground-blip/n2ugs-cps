// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 N2UGS
// The flashing site's own mirror and link code against the firmware's (mirrorTest serve), after EasyDV's
// tests/mirror.test.mjs by OE4JHW: the changed rows add up to the whole picture. The site is a checkout of its own:
//   make mirrorTest && node mirrorSite.test.mjs PATH/TO/site ./mirrorTest
import assert from "node:assert";
import { spawn } from "node:child_process";
import { resolve } from "node:path";
import { pathToFileURL } from "node:url";

const js = f => import(pathToFileURL(resolve(process.argv[2], "static/js", f)));
const { Mirror } = await js("mirror/link.js");
const { Link } = await js("flasher/link.js");

class Stream {
	constructor(p) { this.p = p; this.buf = new Uint8Array(0); this.total = 0; p.stdout.on("data", d => { this.total += d.length; this.buf = Buffer.concat([this.buf, d]); }); }
	clear() { this.buf = new Uint8Array(0); }
	take(n) { const r = this.buf.slice(0, n); this.buf = this.buf.slice(n); return r; }
	write(b) { return new Promise(r => this.p.stdin.write(b, r)); }
}
const p = spawn(resolve(process.argv[3]), ["serve"], { stdio: ["pipe", "pipe", "inherit"] });
const stream = new Stream(p), link = new Link(stream), m = new Mirror(link), whole = new Mirror(link);
const KEY = 6, NOISE = 255;	// the test radio draws scene n

assert.equal(await m.fast(), true);
while (await m.rows(false));
let n = 0;
for (const s of [0, 1, 2, 3, 4, 5, 8, 9, NOISE, 0, 1]) {
	await link.request(KEY, new Uint8Array([s]));
	const at = stream.total;
	while (await m.rows(false));
	const bytes = stream.total - at;
	assert.ok(await whole.picture());
	assert.deepEqual([m.width, m.height], [240, 320]);
	assert.deepEqual(m.px, whole.px);
	console.log(`scene ${s}: ${bytes} bytes, the same picture`);
	n++;
}
p.stdin.end();
console.log(`# mirrorSite: ${n} pictures, 0 failures`);
