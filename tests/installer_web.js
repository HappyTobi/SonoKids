"use strict";
const assert = require("node:assert/strict");
const fs = require("node:fs");
const vm = require("node:vm");
const code = fs.readFileSync("site/app.js", "utf8");

async function fixture({supported = true, ok = true, valid = true, library = true} = {}) {
  const elements = Object.fromEntries(
    ["installer", "acknowledge", "buildStatus", "browserStatus", "downloads"].map(id =>
      [id, {hidden: id === "installer" || id === "downloads", checked: false,
        textContent: "", addEventListener(name, callback) { this[name] = callback; }}]));
  vm.runInNewContext(code, {
    document: {getElementById: id => elements[id]},
    window: {isSecureContext: supported}, navigator: supported ? {serial: {}} : {},
    customElements: {whenDefined: () => library ? Promise.resolve() : Promise.reject(new Error("Library unavailable"))},
    fetch: async () => ({ok, json: async () => ({version: valid ? "0.2.2" : "<invalid>",
      commit: "a".repeat(40)})}),
    setTimeout, clearTimeout
  });
  await new Promise(resolve => setImmediate(resolve));
  return elements;
}

(async () => {
  const ready = await fixture();
  assert(ready.installer.hidden, "Factory flashing must require explicit backup acknowledgement");
  ready.acknowledge.checked = true; ready.acknowledge.change();
  assert(!ready.installer.hidden);
  ready.acknowledge.checked = false; ready.acknowledge.change();
  assert(ready.installer.hidden);
  assert.match(ready.buildStatus.textContent, /0\.2\.2.*aaaaaaa/);
  for (const options of [{supported: false}, {ok: false}, {valid: false}, {library: false}]) {
    const failed = await fixture(options);
    failed.acknowledge.checked = true; failed.acknowledge.change();
    assert(failed.installer.hidden, "Unsupported or failed installers must remain disabled");
    assert(failed.buildStatus.textContent || failed.browserStatus.textContent);
  }
  console.log("Browser installer: acknowledgement, unsupported browsers and load failures passed");
})().catch(error => { console.error(error); process.exitCode = 1; });
