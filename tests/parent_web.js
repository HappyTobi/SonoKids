'use strict';
const assert = require('node:assert/strict');
const fs = require('node:fs');
const vm = require('node:vm');

const html = fs.readFileSync('components/parent/web/index.html', 'utf8');
const source = fs.readFileSync('components/parent/web/app.js', 'utf8');

async function check(failStartup) {
  const nodes = new Map();
  function node(tagName = 'DIV') {
    return {
      tagName, value: '', checked: false, disabled: false, textContent: '', children: [],
      listeners: {}, classList: { add() {}, remove() {} },
      append(...items) { this.children.push(...items); },
      replaceChildren(...items) { this.children = items; },
      setAttribute() {}, remove() {},
      addEventListener(event, callback) { this.listeners[event] = callback; }
    };
  }
  for (const match of html.matchAll(/<(\w+)[^>]*\bid="([^"]+)"[^>]*>/g)) {
    const element = node(match[1].toUpperCase());
    element.hidden = /\bhidden\b/.test(match[0]);
    nodes.set(match[2], element);
  }
  const calls = [];
  const config = {
    wifi_ssid: 'Synthetic LAN', ma_url: 'http://ma.invalid:8095', output_id: 'group-one', auto_update: false,
    release_repo: '', display_rotation: 90, max_volume: 30, display_brightness: 100,
    has_wifi_password: false, has_ma_token: false,
    has_ma_ca: false, tiles: [{
      id: 'one', title: 'Canonical title', custom_title: 'My music',
      uri: 'mock-provider://playlist/one', media_type: 'playlist'
    }]
  };
  let interval;
  let releaseBrowse;
  let failBrowse = false;
  let failScan = false;
  const status = { connected: true, error: '', volume: 40, can_volume: true };
  let failLogs = false;
  const entries = [
    { time_ms: 1000, last_ms: 2000, count: 2, level: 'error', source: 'Music Assistant',
      message: 'Unavailable <script>untrusted text</script>' },
    { time_ms: 3000, last_ms: 3000, count: 1, level: 'info', source: 'Music Assistant',
      message: 'Connected and authenticated' }
  ];
  const context = {
    document: {
      hidden: false, body: node('BODY'),
      getElementById(id) { assert(nodes.has(id), `Missing DOM node ${id}`); return nodes.get(id); },
      createElement: node
    },
    Option: function(text, value) { return { text, value }; },
    setInterval(callback, milliseconds) { assert.equal(milliseconds, 5000); interval = callback; return 1; },
    clearInterval() {},
    async fetch(path, options) {
      calls.push({ path, options });
      assert.equal(options.headers['X-Sonokids-Request'], '1');
      assert.equal(options.credentials, 'omit');
      assert(!('X-CSRF-Token' in options.headers));
      let data;
      if (path === '/api/config') {
        if (failStartup) return { ok: false, status: 503, json: async () => ({ error: 'Device unavailable' }) };
        if (options.method === 'POST') Object.assign(config, JSON.parse(options.body));
        data = config;
      } else if (path === '/api/status') {
        data = { ...status };
      } else if (path === '/api/logs') {
        if (failLogs) return { ok: false, status: 503, json: async () => ({ error: 'History unavailable' }) };
        data = { uptime_ms: 10000, entries };
      } else if (path === '/api/wifi/scan') {
        assert.equal(options.method, 'POST');
        assert.equal(options.body, '{}');
        if (failScan) return { ok: false, status: 503, json: async () => ({ error: 'Wi-Fi busy' }) };
        data = { networks: [
          { ssid: 'Synthetic LAN', rssi: -45, secured: true },
          { ssid: '<untrusted network>', rssi: -83, secured: false }
        ] };
      } else if (path === '/api/browse') {
        const request = JSON.parse(options.body);
        assert.equal(request.offset, 0);
        assert.equal(request.limit, 12);
        if (failBrowse) return { ok: false, status: 502, json: async () => ({ error: 'Provider unavailable' }) };
        if (request.search) {
          assert.equal(request.search, 'Catalogue-only');
          assert.equal(request.type, 'playlist');
          await new Promise(resolve => { releaseBrowse = resolve; });
        }
        data = { items: request.search ? [{
          id: 'mock-provider://playlist/catalogue-only', uri: 'mock-provider://playlist/catalogue-only',
          title: 'Catalogue-only playlist', media_type: 'playlist', has_artwork: false
        }] : [], has_more: false };
      } else {
        assert.fail(`Unexpected endpoint: ${path}`);
      }
      return { ok: true, json: async () => data };
    }
  };
  vm.runInNewContext(source, context);
  const flush = () => new Promise(resolve => setImmediate(resolve));
  await flush();
  assert.equal(nodes.get('application').hidden, false);
  assert.equal(nodes.has('loginForm'), false);
  assert.equal(nodes.has('passwordForm'), false);
  if (failStartup) {
    assert.equal(nodes.get('notice').textContent, 'Device unavailable');
    assert.equal(nodes.get('notice').className, 'error');
    return;
  }
  assert.deepEqual(calls.map(call => call.path), ['/api/config', '/api/status', '/api/logs']);
  assert.equal(nodes.has('volume'), false);
  assert.match(html.match(/<fieldset id="volumeSettings">[\s\S]*?<\/fieldset>/)[0], /id="maxVolume"/);
  assert(!html.match(/<fieldset id="displaySettings">[\s\S]*?<\/fieldset>/)[0].includes('maxVolume'));
  assert.equal(nodes.get('eventLog').children.length, 2);
  assert.match(nodes.get('eventLog').children[0].textContent, /00:00:03.*Connected and authenticated/);
  assert.equal(nodes.get('eventLog').children[0].className, 'log-info');
  assert.match(nodes.get('eventLog').children[1].textContent, /<script>untrusted text<\/script>.*2 occurrences, last 00:00:02/);
  assert.equal(nodes.get('eventLog').children[1].children.length, 0); // Remote text is not parsed as HTML.
  assert.equal(typeof interval, 'function');
  const statusCalls = calls.filter(call => call.path === '/api/status').length;
  interval(); await flush();
  assert.equal(calls.filter(call => call.path === '/api/status').length, statusCalls + 1);
  assert.match(nodes.get('statusUpdated').textContent, /Auto-refresh every 5 seconds.*Last updated/);
  assert.equal(nodes.get('displayRotation').value, '90');
  assert.equal(nodes.get('maxVolume').value, 30);
  assert.equal(nodes.get('maxVolumeValue').textContent, '30%');
  assert.equal(nodes.get('displayBrightness').value, 100);
  assert.equal(nodes.get('displayBrightnessValue').textContent, '100%');
  nodes.get('scanWifi').listeners.click(); await flush();
  assert.equal(nodes.get('wifiNetworks').children.length, 3);
  assert.match(nodes.get('wifiNetworks').children[1].text, /Excellent.*-45 dBm.*secured/);
  assert.match(nodes.get('wifiNetworks').children[2].text, /<untrusted network>.*Weak.*-83 dBm.*open/);
  assert.equal(config.wifi_ssid, 'Synthetic LAN');
  nodes.get('wifiNetworks').value = '<untrusted network>';
  nodes.get('wifiNetworks').listeners.change();
  assert.equal(nodes.get('wifiSsid').value, '<untrusted network>');
  assert.match(nodes.get('wifiScanStatus').textContent, /Weak.*open/);
  assert.equal(config.wifi_ssid, 'Synthetic LAN'); // Selecting never saves/connects by itself.
  failScan = true;
  nodes.get('scanWifi').listeners.click(); await flush();
  assert.equal(nodes.get('wifiScanStatus').textContent, 'Scan failed: Wi-Fi busy');
  assert.equal(nodes.get('wifiSsid').value, '<untrusted network>');
  assert.equal(nodes.get('curated').children[0].children[1].textContent, 'My music');
  let actions = nodes.get('curated').children[0].children[3];
  assert.equal(actions.children[2].className, 'tile-order-controls');
  assert.deepEqual(actions.children[2].children.map(child => child.textContent), ['↑', '↓', 'Remove']);
  actions.children.find(child => child.textContent === 'Edit title').listeners.click();
  await flush();
  let form = actions.children.find(child => child.tagName === 'form');
  assert(form);
  assert.equal(form.className, 'title-editor');
  assert.equal(form.children[1].className, 'controls');
  assert.deepEqual(form.children[1].children.map(child => child.textContent), ['Save title', 'Cancel']);
  form.children[0].children[0].value = 'New custom title';
  form.listeners.submit({ preventDefault() {} });
  await flush();
  assert.equal(config.tiles[0].custom_title, 'New custom title');
  assert.equal(config.tiles[0].title, 'Canonical title');
  assert.equal(config.tiles[0].uri, 'mock-provider://playlist/one');
  actions = nodes.get('curated').children[0].children[3];
  actions.children.find(child => child.textContent === 'Edit title').listeners.click();
  await flush();
  form = actions.children.find(child => child.tagName === 'form');
  form.children[0].children[0].value = '';
  form.listeners.submit({ preventDefault() {} });
  await flush();
  assert.equal(config.tiles[0].custom_title, '');
  assert.equal(nodes.get('curated').children[0].children[1].textContent, 'Canonical title');
  nodes.get('wifiSsid').value = 'New synthetic LAN';
  nodes.get('displayRotation').value = '270';
  nodes.get('maxVolume').value = '25';
  nodes.get('displayBrightness').value = '40';
  nodes.get('displayBrightness').listeners.input();
  assert.equal(nodes.get('displayBrightnessValue').textContent, '40%');
  nodes.get('maxVolume').listeners.input();
  assert.equal(nodes.get('maxVolumeValue').textContent, '25%');
  nodes.get('configForm').listeners.submit({ preventDefault() {} });
  await flush();
  assert.equal(config.wifi_ssid, 'New synthetic LAN');
  assert.equal(config.display_rotation, 270);
  assert.equal(config.max_volume, 25);
  assert.equal(config.display_brightness, 40);
  assert(!calls.some(call => call.path === '/api/action'));
  assert.equal(nodes.get('notice').textContent, 'Settings saved.');
  nodes.get('mediaType').value = 'album';
  nodes.get('browseForm').listeners.submit({ preventDefault() {} });
  await flush();
  assert.equal(nodes.get('page').textContent, 'No results');
  assert.match(nodes.get('browseStatus').textContent, /No saved library items/);
  nodes.get('mediaType').value = 'playlist';
  nodes.get('search').value = '  Catalogue-only  ';
  nodes.get('browseForm').listeners.submit({ preventDefault() {} });
  await flush();
  assert.match(nodes.get('browseStatus').textContent, /Searching Music Assistant/);
  releaseBrowse();
  await flush();
  assert.equal(nodes.get('results').children.length, 1);
  assert.equal(nodes.get('page').textContent, 'Top matches');
  assert.match(nodes.get('browseStatus').textContent, /1 catalogue matches.*12/);
  assert.equal(nodes.get('previous').disabled, true);
  assert.equal(nodes.get('next').disabled, true);
  failBrowse = true;
  nodes.get('browseForm').listeners.submit({ preventDefault() {} });
  await flush();
  assert.equal(nodes.get('browseStatus').textContent, 'Could not load results: Provider unavailable');
  assert.equal(nodes.get('notice').textContent, 'Provider unavailable');
  context.document.hidden = true;
  const before = calls.length;
  entries.push({ time_ms: 4000, last_ms: 7000, count: 4, level: 'error', source: 'Display',
    message: 'Music Assistant is offline' });
  interval(); await flush();
  assert.equal(calls.length, before);
  context.document.hidden = false;
  interval(); await flush();
  assert.match(nodes.get('eventLog').children[0].textContent, /Display: Music Assistant is offline.*4 occurrences/);
  assert.equal(nodes.get('eventLog').children[0].className, 'log-error');
  failLogs = true;
  interval(); await flush();
  assert.equal(nodes.get('logStatus').textContent, 'Event history refresh failed: History unavailable');
  assert.equal(nodes.get('eventLog').children.length, 3); // Retain already-fetched history on errors.
  failLogs = false;
  interval(); await flush();
  assert.equal(nodes.get('logStatus').textContent, '3 recent events · device uptime 00:00:10');
  assert(!calls.some(call => call.path === '/api/action'));
}

async function checkBackends() {
  const nodes = new Map();
  function node(tagName = 'DIV') {
    return {
      tagName, value: '', checked: false, disabled: false, textContent: '', children: [], placeholder: '',
      listeners: {}, classList: { add() {}, remove() {} },
      append(...items) { this.children.push(...items); },
      replaceChildren(...items) { this.children = items; },
      setAttribute() {}, remove() {},
      addEventListener(event, callback) { this.listeners[event] = callback; }
    };
  }
  for (const match of html.matchAll(/<(\w+)[^>]*\bid="([^"]+)"[^>]*>/g)) {
    const element = node(match[1].toUpperCase());
    element.hidden = /\bhidden\b/.test(match[0]);
    nodes.set(match[2], element);
  }
  const ma = { id: 'music_assistant', name: 'Music Assistant', discovery: false, tiles: 1, has_output: true,
    sources: [{ id: 'album', label: 'Albums', searchable: true }, { id: 'playlist', label: 'Playlists', searchable: true },
      { id: 'track', label: 'Tracks', searchable: true }] };
  const sonos = { id: 'sonos', name: 'Sonos', discovery: true, tiles: 0, has_output: false,
    sources: [{ id: 'favorites', label: 'Sonos favourites', searchable: true },
      { id: 'sonos_playlists', label: 'Sonos playlists', searchable: true },
      { id: 'album', label: 'Library albums', searchable: true },
      { id: 'track', label: 'Library tracks', searchable: true },
      { id: 'playlist', label: 'Library playlists', searchable: true }] };
  const profiles = {
    music_assistant: { output_id: 'ma-out', tiles: [{ id: 'one', title: 'MA music', uri: 'library://1', media_type: 'album' }] },
    sonos: { output_id: '', tiles: [] }
  };
  const config = {
    wifi_ssid: 'Synthetic LAN', ma_url: 'http://ma.invalid:8095', auto_update: false, release_repo: '',
    display_rotation: 0, max_volume: 30, display_brightness: 100, has_wifi_password: false, has_ma_token: true,
    has_ma_ca: false, backend: 'music_assistant', sonos_host: '', backends: [ma, sonos],
    output_id: 'ma-out', tiles: profiles.music_assistant.tiles
  };
  const posts = [];
  const waits = [];
  let restarting = false;
  const context = {
    document: { hidden: false, body: node('BODY'), getElementById: id => {
      assert(nodes.has(id), `Missing DOM node ${id}`); return nodes.get(id);
    }, createElement: node },
    Option: function(text, value) { return { text, value }; },
    setInterval() { return 1; }, clearInterval() {},
    setTimeout(callback, milliseconds) { waits.push(milliseconds); setImmediate(callback); return 1; },
    async fetch(path, options) {
      let data;
      const body = options.body ? JSON.parse(options.body) : undefined;
      if (body) posts.push({ path, body });
      if (restarting) { restarting = false; throw new TypeError('Failed to fetch'); } // Display rebooting.
      if (path === '/api/config') {
        if (body && body.backend && body.backend !== config.backend) {
          assert.deepEqual(Object.keys(body), ['backend']); // A switch is never mixed with other changes.
          profiles[config.backend] = { output_id: config.output_id, tiles: config.tiles };
          config.backend = body.backend;
          Object.assign(config, profiles[body.backend]);
          restarting = true;
        } else if (body) Object.assign(config, body);
        data = { ...config, backends: config.backends.map(item => ({ ...item })) };
      } else if (path === '/api/status') {
        data = { connected: false, error: '', service: config.backend === 'sonos' ? 'Sonos' : 'Music Assistant' };
      } else if (path === '/api/logs') {
        data = { uptime_ms: 1, entries: [] };
      } else if (path === '/api/discover') {
        assert.deepEqual(body, { backend: 'sonos' });
        data = { hosts: ['192.168.1.20', '192.168.1.21'], names: { '192.168.1.21': 'Kitchen & Dining' } };
      } else if (path === '/api/browse') {
        assert.equal(body.type, 'favorites');
        assert.equal(body.search, '');
        const tile = (id, title) => ({
          id: `sonos:${id}`, title, uri: `sonos-content://house/favorites/FV%3A2%2F${id}`, media_type: 'playlist'
        });
        if (body.offset === 0) data = { items: [tile(1, 'Broilers')], has_more: true, next_offset: 2 };
        else if (body.offset === 2) data = { items: [], has_more: true, next_offset: 6 };
        else {
          assert.equal(body.offset, 6);
          data = { items: [tile(2, 'Bedtime')], has_more: false };
        }
      } else assert.fail(`Unexpected endpoint: ${path}`);
      return { ok: true, json: async () => data };
    }
  };
  vm.runInNewContext(source, context);
  const flush = async () => { for (let i = 0; i < 6; ++i) await new Promise(resolve => setImmediate(resolve)); };
  await flush();
  assert.equal(nodes.get('backend').value, 'music_assistant');
  assert.equal(nodes.get('backend').disabled, false);
  assert.equal(nodes.get('maSettings').hidden, false);
  assert.equal(nodes.get('sonosSettings').hidden, true);
  assert.deepEqual(nodes.get('mediaType').children.map(option => option.value), ['album', 'playlist', 'track']);
  assert.match(nodes.get('status').textContent, /^Music Assistant disconnected/);
  // Switching posts only the backend and loads the Sonos profile, fields and sources.
  nodes.get('backend').value = 'sonos';
  nodes.get('backend').listeners.change();
  await flush();
  assert.deepEqual(posts.at(-1), { path: '/api/config', body: { backend: 'sonos' } });
  assert.deepEqual(waits, [3000, 1500]); // Waited for the restart and retried once while it was offline.
  assert.equal(nodes.get('maSettings').hidden, true);
  assert.equal(nodes.get('sonosSettings').hidden, false);
  assert.equal(nodes.get('curated').children.length, 0);
  assert.equal(nodes.get('output').value, '');
  assert.match(nodes.get('backend').children.find(option => option.value === 'music_assistant').text, /1 saved shelf items/);
  assert.deepEqual(nodes.get('mediaType').children.map(option => option.value), ['favorites', 'sonos_playlists']);
  assert.equal(nodes.get('mediaType').value, 'favorites');
  assert.equal(nodes.get('search').disabled, false);
  assert.match(nodes.get('status').textContent, /^Sonos disconnected/);
  assert.match(nodes.get('browseIntro').textContent, /Sonos favourites/);
  assert.equal(nodes.get('search').placeholder, 'Filter favourites by title');
  nodes.get('findSpeakers').listeners.click();
  await flush();
  assert.deepEqual(nodes.get('speakerList').children, [
    { text: 'Choose a speaker', value: '' },
    { text: '192.168.1.20', value: '192.168.1.20' },
    { text: 'Kitchen & Dining (192.168.1.21)', value: '192.168.1.21' }
  ]);
  assert.match(nodes.get('discoverStatus').textContent, /2 speakers found/);
  nodes.get('speakerList').value = '192.168.1.21';
  nodes.get('speakerList').listeners.change();
  assert.equal(nodes.get('sonosHost').value, '192.168.1.21');
  nodes.get('configForm').listeners.submit({ preventDefault() {} });
  await flush();
  assert.equal(posts.at(-1).body.sonos_host, '192.168.1.21');
  assert.equal(config.sonos_host, '192.168.1.21');
  nodes.get('browseForm').listeners.submit({ preventDefault() {} });
  await flush();
  assert.deepEqual(posts.filter(post => post.path === '/api/browse').map(post => post.body.offset), [0, 2, 6]);
  assert.match(nodes.get('browseStatus').textContent, /2 playable Sonos favourites shown/);
  assert.equal(nodes.get('next').hidden, true);
  assert.equal(nodes.get('results').children.length, 2);
  const actions = nodes.get('results').children[0].children.at(-1);
  actions.children.find(child => child.textContent === 'Add to shelf').listeners.click();
  await flush();
  assert.equal(config.tiles[0].title, 'Broilers');
  // Switching back restores the Music Assistant shelf and wording.
  nodes.get('backend').value = 'music_assistant';
  nodes.get('backend').listeners.change();
  await flush();
  assert.equal(nodes.get('curated').children.length, 1);
  assert.equal(nodes.get('output').value, 'ma-out');
  assert.equal(nodes.get('maSettings').hidden, false);
  assert.deepEqual(nodes.get('mediaType').children.map(option => option.value), ['album', 'playlist', 'track']);
  assert.equal(nodes.get('search').disabled, false);
  assert(!posts.some(post => post.path === '/api/config' && 'backend' in post.body &&
    ('tiles' in post.body || 'output_id' in post.body)));
}

(async () => {
  await check(false);
  await check(true);
  await checkBackends();
  console.log('parent web: direct startup, unauthenticated save/browse, backend switching and visible startup errors passed');
})().catch(error => { console.error(error); process.exitCode = 1; });
