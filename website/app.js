const $ = (id) => document.getElementById(id),
  service = "e6b10001-7a21-4d55-9b30-123456789abc",
  rxId = "e6b10002-7a21-4d55-9b30-123456789abc",
  txId = "e6b10003-7a21-4d55-9b30-123456789abc";
let device,
  rx,
  tx,
  busy = false,
  seq = 0,
  bitmap = null,
  img = null;
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
function status(s) {
  $("status").textContent = s;
}
function controls() {
  const on = !!device?.gatt?.connected && !!rx && !!tx;
  $("connect").disabled = busy || on;
  $("disconnect").disabled = !on || busy;
  document
    .querySelectorAll("[data-send]")
    .forEach((b) => (b.disabled = !on || busy));
}
controls();
async function command(op, fields = {}) {
  const id = ++seq;
  const bytes = new TextEncoder().encode(
    JSON.stringify({ id, op, ...fields }) + "\n",
  );
  if (bytes.length > 255) throw Error("Command too long");
  for (let i = 0; i < bytes.length; i += 20)
    await rx.writeValueWithResponse(bytes.slice(i, i + 20));
  for (let i = 0; i < 100; i++) {
    const v = await tx.readValue();
    const text = new TextDecoder().decode(v);
    if (text.startsWith(id + ":")) {
      if (text !== id + ":ok" && !text.startsWith(id + ":ok:"))
        throw Error(text.split(":")[1]);
      return text.split(":").slice(2).join(":");
    }
    await sleep(40);
  }
  throw Error("Buddy did not acknowledge the command");
}
async function run(fn) {
  if (busy) return;
  busy = true;
  controls();
  try {
    await fn();
  } catch (e) {
    status(e.message);
  } finally {
    busy = false;
    controls();
  }
}
$("connect").onclick = () =>
  run(async () => {
    if (!navigator.bluetooth)
      throw Error(
        "This browser does not support Web Bluetooth. On iPhone use a compatible BLE browser or future native Buddy app; ordinary Chrome/Safari cannot connect.",
      );
    device = await navigator.bluetooth.requestDevice({
      filters: [{ services: [service] }],
    });
    device.addEventListener("gattserverdisconnected", () => {
      rx = tx = null;
      status("Disconnected. Open Connect Mobile on Buddy to reconnect.");
      controls();
    });
    try {
      const g = await device.gatt.connect(),
        s = await g.getPrimaryService(service);
      rx = await s.getCharacteristic(rxId);
      tx = await s.getCharacteristic(txId);
      await command("hello");
      status("Connected to " + device.name);
    } catch (e) {
      device.gatt.disconnect();
      rx = tx = null;
      throw e;
    }
  });
$("disconnect").onclick = () => device.gatt.disconnect();
function send(op, fields) {
  return run(async () => {
    await command(op, fields);
    status("Displayed on Buddy");
  });
}
$("eyes").onclick = () =>
  send("eyes", { eye: +$("eye").value, anim: +$("anim").value });
function ascii(id) {
  const t = $(id).value.trim();
  if (!t || !/^[ -~]+$/.test(t))
    throw Error("Enter nonempty English/ASCII text");
  return t;
}
$("sendName").onclick = () => {
  try {
    send("name", {
      text: ascii("name"),
      effect: +$("effect").value,
      size: +$("nameSize").value,
    });
  } catch (e) {
    status(e.message);
  }
};
$("sendText").onclick = () => {
  try {
    send("text", { text: ascii("message"), size: +$("messageSize").value });
  } catch (e) {
    status(e.message);
  }
};
$("clock").onclick = () =>
  send("clock", {
    epoch: Math.floor(Date.now() / 1000),
    tz: -new Date().getTimezoneOffset() * 60,
  });
const np = $("namePreview").getContext("2d");
function preview(t) {
  let n = $("name").value || "Buddy",
    e = +$("effect").value;
  np.fillStyle = "black";
  np.fillRect(0, 0, 128, 64);
  let sz = +$("nameSize").value;
  if (e === 0 || e === 3) while (sz > 1 && n.length * 6 * sz > 128) sz--;
  np.font = `${8 * sz}px monospace`;
  let w = n.length * 6 * sz,
    x = (128 - w) / 2;
  if (e === 1) x = 128 - ((t / 35) % (128 + w));
  if (e === 2) x = -w + ((t / 35) % (128 + w));
  np.fillStyle = "white";
  np.textBaseline = "middle";
  if (e !== 3 || Math.floor(t / 500) % 2 === 0) np.fillText(n, x, 32);
  requestAnimationFrame(preview);
}
requestAnimationFrame(preview);
$("file").onchange = async () => {
  try {
    const f = $("file").files[0];
    if (!f) return;
    img = await createImageBitmap(f);
    convert();
  } catch (e) {
    status("Cannot read image: " + e.message);
  }
};
["fit", "bright", "invert"].forEach((id) => ($(id).oninput = convert));
function convert() {
  if (!img) return;
  const c = $("photo").getContext("2d", { willReadFrequently: true });
  c.fillStyle = "black";
  c.fillRect(0, 0, 128, 64);
  let w = 128,
    h = 64;
  if ($("fit").value !== "stretch") {
    let scale = Math[$("fit").value === "cover" ? "max" : "min"](
      128 / img.width,
      64 / img.height,
    );
    w = img.width * scale;
    h = img.height * scale;
  }
  c.drawImage(img, (128 - w) / 2, (64 - h) / 2, w, h);
  const data = c.getImageData(0, 0, 128, 64),
    a = data.data,
    g = new Float32Array(8192);
  bitmap = new Uint8Array(1024);
  for (let i = 0; i < 8192; i++)
    g[i] = Math.max(
      0,
      Math.min(
        255,
        a[i * 4] * 0.299 +
          a[i * 4 + 1] * 0.587 +
          a[i * 4 + 2] * 0.114 +
          Number($("bright").value),
      ),
    );
  for (let y = 0; y < 64; y++)
    for (let x = 0; x < 128; x++) {
      let i = y * 128 + x,
        v = g[i] >= 128 ? 255 : 0,
        err = g[i] - v;
      if (x < 127) g[i + 1] += (err * 7) / 16;
      if (y < 63) {
        if (x > 0) g[i + 127] += (err * 3) / 16;
        g[i + 128] += (err * 5) / 16;
        if (x < 127) g[i + 129] += err / 16;
      }
      if ($("invert").checked) v = 255 - v;
      if (v) bitmap[i >> 3] |= 128 >> (i % 8);
      a[i * 4] = a[i * 4 + 1] = a[i * 4 + 2] = v;
      a[i * 4 + 3] = 255;
    }
  c.putImageData(data, 0, 0);
}
$("sendPhoto").onclick = () =>
  run(async () => {
    if (!bitmap) throw Error("Select a photo first");
    const copy = bitmap.slice();
    await command("photoStart");
    for (let offset = 0; offset < 1024; offset += 64) {
      const hex = Array.from(copy.slice(offset, offset + 64), (b) =>
        b.toString(16).padStart(2, "0"),
      ).join("");
      await command("photoChunk", { offset, hex });
      status(
        "Sending photo " +
          Math.round((Math.min(offset + 64, 1024) / 1024) * 100) +
          "%",
      );
    }
    await command("photoEnd");
    status("Photo displayed and saved on Buddy");
  });

const defaults = [1, 2, 3, 4, 5, 6, 7, 0, 0, 0],
  actions = [
    "No action",
    "Photo",
    "Eyes",
    "Name effect",
    "Message",
    "Games menu",
    "Clock",
    "Settings",
  ];
let draft = defaults.slice();
try {
  const saved = JSON.parse(localStorage.getItem("buddyTouchMap"));
  if (
    Array.isArray(saved) &&
    saved.length === 10 &&
    saved.every((v) => Number.isInteger(v) && v >= 0 && v <= 7)
  )
    draft = saved;
} catch (e) {}
for (let i = 0; i < 10; i++) {
  const label = document.createElement("label");
  label.textContent = i + 1 + " tap" + (i ? "s" : "");
  const select = document.createElement("select");
  select.id = "tap" + i;
  actions.forEach((a, v) => select.add(new Option(a, v)));
  select.value = draft[i];
  label.append(select);
  $("touchRows").append(label);
}
$("resetMap").onclick = () =>
  defaults.forEach((v, i) => ($("tap" + i).value = v));
$("saveMap").onclick = () =>
  run(async () => {
    const map = defaults.map((_, i) => +$("tap" + i).value);
    await command("touchMap", { map });
    try {
      localStorage.setItem("buddyTouchMap", JSON.stringify(map));
    } catch (e) {}
    status("Touch controls saved on Buddy");
  });
const mp = $("messagePreview").getContext("2d");
function messagePreview(t) {
  const text = $("message").value || "Hello!",
    sz = +$("messageSize").value,
    cols = Math.floor(128 / (6 * sz)),
    rows = Math.floor(64 / (8 * sz)),
    lines = [];
  for (let i = 0; i < text.length; i += cols)
    lines.push(text.slice(i, i + cols));
  const pages = Math.ceil(lines.length / rows),
    page = Math.floor(t / 2500) % pages,
    visible = lines.slice(page * rows, (page + 1) * rows);
  mp.fillStyle = "black";
  mp.fillRect(0, 0, 128, 64);
  mp.fillStyle = "white";
  mp.font = `${8 * sz}px monospace`;
  mp.textAlign = "center";
  mp.textBaseline = "middle";
  visible.forEach((line, i) =>
    mp.fillText(
      line,
      64,
      (64 - visible.length * 8 * sz) / 2 + (i + 0.5) * 8 * sz,
    ),
  );
  requestAnimationFrame(messagePreview);
}
requestAnimationFrame(messagePreview);

let release = null,
  currentVersion = null;
async function checkRelease() {
  release = null;
  const r = await fetch("firmware/version.json", { cache: "no-store" });
  if (!r.ok) throw Error("Release manifest unavailable");
  release = await r.json();
  $("release").textContent = release.notes.join(" · ");
  $("version").textContent =
    "Current: " +
    (currentVersion || "not connected") +
    " | Latest: " +
    release.version;
}
$("checkUpdate").onclick = () =>
  run(async () => {
    if (rx) currentVersion = await command("version");
    await checkRelease();
    status(
      release.file ? "Release checked" : "No firmware binary published yet",
    );
  });
$("installUpdate").onclick = () =>
  run(async () => {
    if (!rx) throw Error("Connect Buddy first");
    currentVersion = await command("version");
    await checkRelease();
    if (!release.file || !release.md5 || !release.sha256)
      throw Error("No complete release published");
    if (currentVersion === release.version) throw Error("Already installed");
    const u = new URL(release.file, location.href);
    if (u.origin !== location.origin) throw Error("Invalid release URL");
    const r = await fetch(u);
    if (!r.ok) throw Error("Download failed");
    const b = new Uint8Array(await r.arrayBuffer());
    const hex = (a) =>
      Array.from(a, (x) => x.toString(16).padStart(2, "0")).join("");
    if (
      b.length !== release.size ||
      hex(new Uint8Array(await crypto.subtle.digest("SHA-256", b))) !==
        release.sha256
    )
      throw Error("Firmware checksum mismatch");
    await command("otaStart", { size: b.length, md5: release.md5 });
    for (let offset = 0; offset < b.length; offset += 96) {
      await command("otaChunk", {
        offset,
        hex: hex(b.slice(offset, offset + 96)),
      });
      $("updateProgress").value = Math.min(
        99,
        Math.floor(((offset + 96) * 100) / b.length),
      );
    }
    await command("otaEnd");
    $("updateProgress").value = 100;
    status("Update accepted. Buddy restarting; reconnect to verify version.");
  });
$("sendNotice").onclick = () => send("notify", { text: ascii("notice") });
