'use strict';
(() => {
  const $ = id => document.getElementById(id);
  let config = null, players = [], offset = 0, hasMore = false;
  let poll = null, busy = false;
  const pageSize = 12;
  let wifiNetworks = [], statusRefreshing = false;
  const maSources = [
    { id: 'album', label: 'Albums', searchable: true },
    { id: 'playlist', label: 'Playlists', searchable: true },
    { id: 'track', label: 'Tracks', searchable: true }
  ];
  // Older firmware reports no backend list: it only supports Music Assistant.
  const activeBackend = () => (config && config.backend) || 'music_assistant';
  const isMusicAssistant = () => activeBackend() === 'music_assistant';
  const backendInfo = () => (config && config.backends || []).find(item => item.id === activeBackend()) ||
    { id: 'music_assistant', name: 'Music Assistant', sources: maSources, discovery: false };
  const serviceName = () => backendInfo().name;
  const browseSources = () => {
    const sources = backendInfo().sources;
    return activeBackend() === 'sonos'
      ? sources.filter(source => source.id === 'favorites' || source.id === 'sonos_playlists')
      : sources;
  };
  const selectedSource = () => browseSources().find(source => source.id === $('mediaType').value);

  function notice(text, error = false) {
    $('notice').textContent = text;
    $('notice').className = error ? 'error' : 'success';
  }
  async function api(path, body) {
    const headers = { 'X-Sonokids-Request': '1' };
    const options = { credentials: 'omit', cache: 'no-store', headers };
    if (body !== undefined) {
      options.method = 'POST';
      headers['Content-Type'] = 'application/json';
      options.body = JSON.stringify(body);
    }
    const response = await fetch(path, options);
    let data;
    try { data = await response.json(); } catch (_) { throw new Error('Invalid device response'); }
    if (!response.ok) {
      throw new Error(data.error || `Request failed (${response.status})`);
    }
    return data;
  }
  const pause = milliseconds => new Promise(resolve => setTimeout(resolve, milliseconds));
  // The display restarts 1.5 s after a backend switch; wait until it answers again.
  async function waitForRestart() {
    $('browseStatus').textContent = 'The display is restarting to apply the music backend…';
    await pause(3000);
    for (let attempt = 0; attempt < 20; ++attempt) {
      try { return await api('/api/status'); } catch (_) { await pause(1500); }
    }
    throw new Error('The display did not come back after restarting; reload this page');
  }
  async function run(operation, success) {
    if (busy) return;
    busy = true;
    document.body.classList.add('busy');
    try {
      await operation();
      if (success) notice(success);
    } catch (error) { notice(error.message || 'The operation failed.', true); }
    finally { busy = false; document.body.classList.remove('busy'); }
  }
  function button(text, action, secondary = true) {
    const node = document.createElement('button');
    node.type = 'button';
    node.textContent = text;
    if (secondary) node.className = 'secondary';
    node.addEventListener('click', () => run(action));
    return node;
  }
  function displayTile(tile, parent, artwork) {
    const card = document.createElement(parent.tagName === 'OL' ? 'li' : 'article');
    card.className = 'tile';
    const cover = document.createElement('div');
    cover.className = 'cover';
    cover.textContent = '♫';
    cover.setAttribute('aria-hidden', 'true');
    if (artwork) {
      const image = document.createElement('img');
      image.alt = '';
      image.loading = 'lazy';
      image.src = '/api/artwork?tile=' + encodeURIComponent(tile.id);
      image.addEventListener('error', () => image.remove(), { once: true });
      cover.append(image);
    }
    const title = document.createElement('h3');
    title.textContent = tile.custom_title || tile.title;
    const type = document.createElement('p');
    type.className = 'hint';
    type.textContent = tile.media_type;
    const actions = document.createElement('div');
    actions.className = 'tile-actions';
    card.append(cover, title, type, actions);
    parent.append(card);
    return actions;
  }
  async function saveTiles(candidate) {
    await api('/api/config', { tiles: candidate });
    await loadConfig();
    notice('Music shelf saved.');
  }
  function renderCurated() {
    $('curated').replaceChildren();
    $('tileCount').textContent = `${config.tiles.length}/48`;
    config.tiles.forEach((tile, index) => {
      const actions = displayTile(tile, $('curated'), true);
      actions.append(button('Play', async () => {
        notice(isMusicAssistant() ? 'Starting playback… Music Assistant may take up to a minute to prepare a playlist or group.' :
          `Starting playback on ${serviceName()}…`);
        await api('/api/action', { action: 'play', id: tile.id });
        await refreshStatus();
        notice('Playback command acknowledged.');
      }));
      const edit = button('Edit title', async () => {
        edit.disabled = true;
        const form = document.createElement('form');
        form.className = 'title-editor';
        const label = document.createElement('label');
        label.textContent = 'Custom title (leave empty for the original)';
        const input = document.createElement('input');
        input.value = tile.custom_title || '';
        input.maxLength = 128;
        input.setAttribute('aria-label', 'Custom title');
        label.append(input);
        const save = document.createElement('button');
        save.type = 'submit';
        save.textContent = 'Save title';
        form.addEventListener('submit', event => {
          event.preventDefault();
          run(() => saveTiles(config.tiles.map(item => item.id === tile.id ?
            { ...item, custom_title: input.value.trim() } : item)));
        });
        const cancel = button('Cancel', async () => { form.remove(); edit.disabled = false; });
        const controls = document.createElement('div');
        controls.className = 'controls';
        controls.append(save, cancel);
        form.append(label, controls);
        actions.append(form);
      });
      actions.append(edit);
      const up = button('↑', async () => {
        const next = [...config.tiles];
        [next[index - 1], next[index]] = [next[index], next[index - 1]];
        await saveTiles(next);
      });
      up.disabled = index === 0;
      up.setAttribute('aria-label', 'Move up: ' + tile.title);
      const down = button('↓', async () => {
        const next = [...config.tiles];
        [next[index], next[index + 1]] = [next[index + 1], next[index]];
        await saveTiles(next);
      });
      down.disabled = index === config.tiles.length - 1;
      down.setAttribute('aria-label', 'Move down: ' + tile.title);
      const order = document.createElement('div');
      order.className = 'tile-order-controls';
      order.append(up, down, button('Remove', () => saveTiles(config.tiles.filter((_, n) => n !== index))));
      actions.append(order);
    });
  }
  function renderPlayers() {
    const selected = $('output').value || config.output_id;
    $('output').replaceChildren(new Option('Choose one output', ''));
    for (const player of players) {
      const label = player.name + (player.members.length ? ' · group' : '') + (player.available ? '' : ' · unavailable');
      const option = new Option(label, player.id);
      option.disabled = !player.available;
      $('output').append(option);
    }
    if (selected && !players.some(player => player.id === selected)) {
      $('output').append(new Option(selected + ' · saved, not currently listed', selected));
    }
    $('output').value = selected;
    renderMembers();
  }
  function renderMembers() {
    const player = players.find(item => item.id === $('output').value);
    const members = player ? player.members.map(id => {
      const member = players.find(item => item.id === id);
      return member ? `${member.name} (${id})` : id;
    }) : [];
    $('members').textContent = player ? (members.length ? 'Members: ' + members.join(', ') : 'Single speaker') :
      $('output').value ? 'Saved output · refresh speakers & groups to see its members.' : 'No output selected';
  }
  function renderBackend() {
    const list = config.backends && config.backends.length ? config.backends :
      [{ id: 'music_assistant', name: 'Music Assistant' }];
    $('backend').replaceChildren(...list.map(item => new Option(item.name + (item.id === activeBackend() ? '' :
      (item.tiles ? ` · ${item.tiles} saved shelf items` : '')), item.id)));
    $('backend').value = activeBackend();
    $('backend').disabled = list.length < 2;
    $('maSettings').hidden = !isMusicAssistant();
    $('sonosSettings').hidden = activeBackend() !== 'sonos';
    $('sonosHost').value = config.sonos_host || '';
    const previous = $('mediaType').value;
    const sources = browseSources();
    $('mediaType').replaceChildren(...sources.map(source => new Option(source.label, source.id)));
    $('mediaType').value = sources.some(source => source.id === previous) ? previous : (sources[0]?.id ?? '');
    $('browseIntro').textContent = isMusicAssistant() ?
      'Enter a name to search Music Assistant and its connected provider catalogues, including Spotify when configured there. Leave search empty to browse your saved library.' :
      'Choose Sonos favourites and select Browse to see all playable favourites, or choose Sonos playlists to browse saved playlists. To add streaming music, save a track, album or playlist in the Sonos app first. Radio stations and shortcuts cannot be added.';
    renderSource();
  }
  function renderSource() {
    const source = selectedSource();
    const searchable = !!source?.searchable;
    $('search').disabled = !searchable;
    if (!searchable) $('search').value = '';
    $('search').placeholder = !searchable ? 'Browse only' :
      source.id === 'favorites' ? 'Filter favourites by title' :
      source.id === 'sonos_playlists' ? 'Filter this page by title' : 'Name or artist';
  }
  async function loadConfig() {
    config = await api('/api/config');
    renderBackend();
    $('wifiSsid').value = config.wifi_ssid;
    $('maUrl').value = config.ma_url;
    $('autoUpdate').checked = config.auto_update;
    $('releaseRepo').value = config.release_repo;
    $('displayRotation').value = String(config.display_rotation || 0);
    $('maxVolume').value = config.max_volume;
    $('maxVolumeValue').textContent = config.max_volume + '%';
    $('displayBrightness').value = config.display_brightness;
    $('displayBrightnessValue').textContent = config.display_brightness + '%';
    for (const [toggle, field] of [['replaceWifi', 'wifiPassword'], ['replaceToken', 'maToken'], ['replaceCa', 'maCa']]) {
      $(toggle).checked = false;
      $(field).value = '';
      $(field).disabled = true;
    }
    $('wifiSecret').textContent = config.has_wifi_password ? 'A Wi-Fi password is saved.' : 'No Wi-Fi password saved.';
    $('tokenSecret').textContent = config.has_ma_token ? 'An access token is saved.' : 'No access token saved.';
    $('caSecret').textContent = config.has_ma_ca ? 'A custom CA is saved.' : 'Public trusted roots are used.';
    renderPlayers();
    $('output').value = config.output_id;
    renderMembers();
    renderCurated();
  }
  async function loadPlayers() {
    const data = await api('/api/players');
    players = data.players;
    renderPlayers();
  }
  async function refreshStatus() {
    if (statusRefreshing) return;
    statusRefreshing = true;
    try {
      const status = await api('/api/status');
      $('status').textContent = (status.connected ? (status.playing ? 'Playing' : status.paused ? 'Paused' : status.known_idle ? 'Ready · idle' : 'Connected · waiting for state') : (status.service || 'Music Assistant') + ' disconnected') +
        (status.mutation_pending ? ' · busy' : '') + (status.error ? ' · ' + status.error : '');
      $('updateStatus').textContent = [status.version, status.update].filter(Boolean).join(' · ');
      $('pause').disabled = !status.connected;
      $('resume').disabled = !status.connected;
      $('statusUpdated').textContent = 'Auto-refresh every 5 seconds · Last updated ' + new Date().toLocaleTimeString();
      await refreshLogs();
    } finally { statusRefreshing = false; }
  }
  function logTime(milliseconds) {
    const seconds = Math.floor(milliseconds / 1000);
    return [Math.floor(seconds / 3600), Math.floor(seconds / 60) % 60, seconds % 60]
      .map(value => String(value).padStart(2, '0')).join(':');
  }
  async function refreshLogs() {
    try {
      const data = await api('/api/logs');
      const items = data.entries.slice().reverse().map(entry => {
        const item = document.createElement('li');
        item.className = entry.level === 'error' ? 'log-error' : 'log-info';
        item.textContent = `${logTime(entry.time_ms)} · ${entry.level} · ${entry.source}: ${entry.message}` +
          (entry.count > 1 ? ` · ${entry.count} occurrences, last ${logTime(entry.last_ms)}` : '');
        return item;
      });
      $('eventLog').replaceChildren(...items);
      $('logStatus').textContent = items.length ? `${items.length} recent events · device uptime ${logTime(data.uptime_ms)}` :
        'No events recorded since restart.';
    } catch (error) {
      $('logStatus').textContent = 'Event history refresh failed: ' + error.message;
      throw error;
    }
  }
  function signal(rssi) {
    return (rssi >= -55 ? 'Excellent' : rssi >= -67 ? 'Good' : rssi >= -75 ? 'Fair' : 'Weak') +
      ` · ${rssi} dBm`;
  }
  async function scanWifi() {
    $('wifiScanStatus').textContent = 'Scanning nearby 2.4 GHz networks…';
    try {
      const data = await api('/api/wifi/scan', {});
      wifiNetworks = data.networks;
      $('wifiNetworks').replaceChildren(new Option('Choose a network (or enter its name below)', ''));
      for (const network of wifiNetworks) {
        $('wifiNetworks').append(new Option(network.ssid + ' · ' + signal(network.rssi) +
          (network.secured ? ' · secured' : ' · open'), network.ssid));
      }
      $('wifiNetworks').value = wifiNetworks.some(network => network.ssid === $('wifiSsid').value) ?
        $('wifiSsid').value : '';
      $('wifiScanStatus').textContent = wifiNetworks.length ?
        `${wifiNetworks.length} networks found. Signal is an estimate, not a connection guarantee.` :
        'No visible networks found. Try again or enter a hidden network manually.';
    } catch (error) {
      $('wifiScanStatus').textContent = 'Scan failed: ' + error.message;
      throw error;
    }
  }
  async function enter() {
    await loadConfig();
    await refreshStatus();
    if (poll) clearInterval(poll);
    poll = setInterval(() => {
      if (!document.hidden && !busy) refreshStatus().catch(error => notice(error.message, true));
    }, 5000);
    // Player inventories and full library metadata are deliberately on-demand.
  }
  async function browse() {
    const search = $('search').value.trim();
    const source = selectedSource();
    if (!source) throw new Error('No browse source is selected');
    const allFavorites = !isMusicAssistant() && source.id === 'favorites';
    $('browseStatus').textContent = isMusicAssistant() ?
      (search ? 'Searching Music Assistant and connected catalogues…' : 'Loading saved Music Assistant library…') :
      `Loading ${source.label}…`;
    let data;
    try {
      data = await api('/api/browse', {
        type: source.id, search, offset: allFavorites ? 0 : offset, limit: pageSize
      });
      if (allFavorites) {
        const items = new Map(data.items.map(tile => [tile.id, tile]));
        let current = 0;
        while (data.has_more) {
          const start = data.next_offset ?? current + pageSize;
          if (!Number.isInteger(start) || start <= current || start > 100000)
            throw new Error('Sonos returned an invalid favourites page offset');
          data = await api('/api/browse', { type: source.id, search, offset: start, limit: pageSize });
          current = start;
          for (const tile of data.items) items.set(tile.id, tile);
        }
        data.items = [...items.values()];
      }
    } catch (error) {
      $('browseStatus').textContent = 'Could not load results: ' + error.message;
      throw error;
    }
    $('results').replaceChildren();
    $('results').className = allFavorites ? 'tiles favourites-list' : 'tiles';
    for (const tile of data.items) {
      // Firmware only retains artwork references for the last requested page.
      const actions = displayTile(tile, $('results'), !allFavorites && tile.has_artwork);
      const add = button('Add to shelf', async () => {
        if (config.tiles.length >= 48) throw new Error('The shelf is full (48 items).');
        if (config.tiles.some(item => item.id === tile.id)) throw new Error('Already on the shelf.');
        // Never send artwork URLs, tokens or arbitrary remote image paths.
        await saveTiles([...config.tiles, { id: tile.id, title: tile.title, uri: tile.uri, media_type: tile.media_type }]);
        add.disabled = true;
        add.textContent = 'Added';
      }, false);
      add.disabled = config.tiles.some(item => item.id === tile.id);
      actions.append(add);
    }
    hasMore = data.has_more;
    $('previous').disabled = allFavorites || offset === 0;
    $('next').disabled = !hasMore;
    $('previous').hidden = $('next').hidden = allFavorites;
    $('page').textContent = allFavorites ? '' : isMusicAssistant() ?
      (data.items.length ? (search ? 'Top matches' : `Page ${offset / pageSize + 1}`) : 'No results') :
      `Page ${offset / pageSize + 1}`;
    if (!isMusicAssistant()) {
      if (allFavorites) {
        $('browseStatus').textContent = data.items.length ? `${data.items.length} playable Sonos favourites shown.` :
          (search ? 'No matching Sonos favourites. Try another title or clear the search.' :
            'No playable Sonos favourites. Try Sonos playlists or save music in the Sonos app.');
        return;
      }
      $('browseStatus').textContent = data.items.length ? `Showing ${source.label}.` :
        (search ? `No matches on this page.${hasMore ? ' Select Next to check more items.' : ' Try another name or clear the search.'}` :
          `Nothing here that can be added.${hasMore ? ' Select Next to check more items.' : ' Try Sonos playlists or save music in the Sonos app.'}`);
      return;
    }
    $('browseStatus').textContent = search ?
      (data.items.length ? `${data.items.length} catalogue matches. Up to 12 are shown; refine the search for more.` :
        'No matches from Music Assistant’s connected catalogues. Try another name or check the provider in Music Assistant.') :
      (data.items.length ? 'Showing saved Music Assistant library items.' : 'No saved library items. Enter a search to find music in connected catalogues.');
  }
  $('configForm').addEventListener('submit', event => {
    event.preventDefault();
    run(async () => {
      const candidate = {
        wifi_ssid: $('wifiSsid').value, ma_url: $('maUrl').value.trim().replace(/\/$/, ''),
        output_id: $('output').value, auto_update: $('autoUpdate').checked,
        display_rotation: Number($('displayRotation').value),
        max_volume: Number($('maxVolume').value),
        display_brightness: Number($('displayBrightness').value),
        release_repo: $('releaseRepo').value.trim()
      };
      if ($('replaceWifi').checked) candidate.wifi_password = $('wifiPassword').value;
      if ($('replaceToken').checked) candidate.ma_token = $('maToken').value;
      if ($('replaceCa').checked) candidate.ma_ca = $('maCa').value;
      if (activeBackend() === 'sonos') candidate.sonos_host = $('sonosHost').value.trim();
      await api('/api/config', candidate);
      await loadConfig();
    }, 'Settings saved.');
  });
  for (const [toggle, field] of [['replaceWifi', 'wifiPassword'], ['replaceToken', 'maToken'], ['replaceCa', 'maCa']]) {
    $(toggle).addEventListener('change', () => { $(field).disabled = !$(toggle).checked; if (!$(toggle).checked) $(field).value = ''; });
  }
  $('output').addEventListener('change', renderMembers);
  $('backend').addEventListener('change', () => {
    const target = $('backend').value;
    if (target === activeBackend()) return;
    run(async () => {
      try {
        // Sent on its own: the server keeps each backend's output and shelf separately.
        await api('/api/config', { backend: target });
        await waitForRestart();
      } finally {
        players = [];
        $('results').replaceChildren();
        $('page').textContent = '';
        $('browseStatus').textContent = '';
        await loadConfig();
      }
      await refreshStatus();
    }, 'Music backend switched. The display restarted; its saved output and shelf are active on the child screen.');
  });
  $('mediaType').addEventListener('change', renderSource);
  $('findSpeakers').addEventListener('click', () => run(async () => {
    $('discoverStatus').textContent = 'Searching the local network for speakers…';
    try {
      const data = await api('/api/discover', { backend: activeBackend() });
      $('speakerList').replaceChildren(new Option(data.hosts.length ? 'Choose a speaker' : 'No speakers found', ''),
        ...data.hosts.map(host => {
          const name = data.names?.[host];
          return new Option(name ? `${name} (${host})` : host, host);
        }));
      $('discoverStatus').textContent = data.hosts.length ?
        `${data.hosts.length} speakers found. Choose one, then save settings.` :
        'No speakers answered. Check that Sonokids and your speakers share a network, or enter an address.';
    } catch (error) {
      $('discoverStatus').textContent = 'Search failed: ' + error.message;
      throw error;
    }
  }));
  $('speakerList').addEventListener('change', () => {
    if ($('speakerList').value) $('sonosHost').value = $('speakerList').value;
  });
  $('scanWifi').addEventListener('click', () => run(scanWifi));
  $('wifiNetworks').addEventListener('change', () => {
    const network = wifiNetworks.find(item => item.ssid === $('wifiNetworks').value);
    if (!network) return;
    $('wifiSsid').value = network.ssid;
    $('wifiScanStatus').textContent = signal(network.rssi) +
      (network.secured ? ' · secured network. Enter its password if needed.' : ' · open network.');
  });
  $('loadPlayers').addEventListener('click', () => run(loadPlayers, 'Speaker list refreshed.'));
  $('refreshStatus').addEventListener('click', () => run(refreshStatus));
  $('testConnection').addEventListener('click', () => run(async () => {
    await api('/api/action', { action: 'test_connection' });
    await loadPlayers();
    await refreshStatus();
  }, `Saved ${serviceName()} connection succeeded.`));
  for (const action of ['pause', 'resume']) $(action).addEventListener('click', () => run(async () => {
    await api('/api/action', { action });
    await refreshStatus();
  }));
  $('maxVolume').addEventListener('input', () => { $('maxVolumeValue').textContent = $('maxVolume').value + '%'; });
  $('displayBrightness').addEventListener('input', () => {
    $('displayBrightnessValue').textContent = $('displayBrightness').value + '%';
  });
  $('browseForm').addEventListener('submit', event => { event.preventDefault(); offset = 0; run(browse); });
  $('previous').addEventListener('click', () => { if (!offset) return; offset -= pageSize; run(browse); });
  $('next').addEventListener('click', () => { if (!hasMore) return; offset += pageSize; run(browse); });
  run(enter);
})();
