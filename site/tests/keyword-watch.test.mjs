// SPDX-License-Identifier: MIT
// Keyword Watch's per-channel codeplug metadata: save, reload, and stale-channel protection.

import { test } from "node:test";
import assert from "node:assert/strict";

import { CodeplugImage } from "../static/js/codeplug/image.js";
import { decodeModes, modeEntries, KEYWORD_WATCH_BASE } from "../static/js/codeplug/channelmodes.js";
import { decodeArea, getValue, putArea } from "../static/js/codeplug/kv.js";
import { nameCheck } from "../static/js/codeplug/modebytes.js";

const modelFor = (channel) => ({ channels: [channel], systems: [], keyring: [], orphanEntries: [] });

test("Keyword Watch saves and reloads per channel, defaulting off", () => {
	const channel = { number: 1, name: "Fire Dispatch", mode: "fm", kind: 0, keywordWatch: true };
	const entries = modeEntries(modelFor(channel), []);
	const record = getValue(entries, KEYWORD_WATCH_BASE);
	assert.deepEqual([...record], [1, nameCheck(channel.name) & 0xFF, nameCheck(channel.name) >> 8]);

	const image = CodeplugImage.blank();
	assert.equal(putArea(image.bytes, entries), true);
	const decoded = { channels: [{ number: 1, name: "Fire Dispatch", mode: "fm" }], systems: [] };
	decodeModes(decoded, image.bytes);
	assert.equal(decoded.channels[0].keywordWatch, true);

	decoded.channels[0].keywordWatch = false;
	const off = modeEntries(modelFor(decoded.channels[0]), decodeArea(image.bytes).entries);
	assert.equal(getValue(off, KEYWORD_WATCH_BASE), null);
});

test("Keyword Watch does not follow a reused channel number", () => {
	const original = { number: 1, name: "Fire Dispatch", mode: "fm", kind: 0, keywordWatch: true };
	const entries = modeEntries(modelFor(original), []);
	const image = CodeplugImage.blank();
	putArea(image.bytes, entries);

	const replacement = { number: 1, name: "New Channel", mode: "fm" };
	const decoded = { channels: [replacement], systems: [] };
	decodeModes(decoded, image.bytes);
	assert.equal(replacement.keywordWatch, false);

	const cleaned = modeEntries(modelFor(replacement), decodeArea(image.bytes).entries,
		() => new Map([[1, "Fire Dispatch"]]));
	assert.equal(getValue(cleaned, KEYWORD_WATCH_BASE), null);
});
