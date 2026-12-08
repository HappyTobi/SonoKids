"use strict";
(() => {
  const installer = document.getElementById("installer");
  const acknowledge = document.getElementById("acknowledge");
  const buildStatus = document.getElementById("buildStatus");
  const browserStatus = document.getElementById("browserStatus");
  const supported = window.isSecureContext && "serial" in navigator;
  let ready = false;
  const update = () => { installer.hidden = !(ready && acknowledge.checked && supported); };
  acknowledge.addEventListener("change", update);
  browserStatus.textContent = supported
    ? "Web Serial is available. Confirm the backup warning to enable installation."
    : "Browser installation requires HTTPS and Web Serial, normally desktop Chrome or Edge. Downloads remain available.";
  fetch("firmware/build.json", {cache: "no-store"})
    .then(response => {
      if (!response.ok) throw new Error("Firmware metadata could not be loaded.");
      return response.json();
    })
    .then(async build => {
      if (!/^\d+\.\d+\.\d+$/.test(build.version) || !/^[0-9a-f]{40,64}$/.test(build.commit)) {
        throw new Error("Firmware metadata is invalid.");
      }
      buildStatus.textContent = `Main build ${build.version} · ${build.commit.slice(0, 7)}`;
      document.getElementById("downloads").hidden = false;
      if (!supported) return;
      let timeout;
      try {
        await Promise.race([
          customElements.whenDefined("esp-web-install-button"),
          new Promise((_, reject) => {
            timeout = setTimeout(() => reject(new Error("Installer library did not load. Check your connection and reload.")), 15000);
          })
        ]);
        ready = true;
        update();
      } finally {
        clearTimeout(timeout);
      }
    })
    .catch(error => {
      ready = false;
      update();
      buildStatus.textContent = error.message;
    });
})();
