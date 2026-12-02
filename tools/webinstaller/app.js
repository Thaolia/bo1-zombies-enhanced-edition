// The installer page: reads the player's Black Ops folder, converts it with the WebAssembly builds of ffconv and uam,
// and writes switch/bo1zm/ (to a folder, or into a ZIP), in the order tools/switch_setup/setup_switch.ps1 follows:
// localization.txt and main/*.iwd, the converted zones, shaders.pack, shaders.dksh, then the release's own files
// with the executable last, so an install stopped half-way leaves nothing to launch.
import { readRelease, SD_FOLDER } from './release.mjs';
import { ZipWriter } from './zip-writer.mjs';
import { readGlslPack, writeDkshPack, STAGES } from './dkshpack.mjs';

const RELEASE_ZIP = './release/BO1Zombies_switch.zip';
const RELEASE_INFO = './release/info.json';
const ZIP_NAME = 'BO1Zombies_switch_SD.zip';
const FAT32_MAX = 2 ** 32 - 1; // the SD card's file system: no file of 4 GB or more
// Share of the progress bar each phase takes, roughly by its time on a desktop PC.
const WEIGHT = { copy: 0.2, zones: 0.55, dksh: 0.22, release: 0.03 };

const $ = id => document.getElementById(id);
const sourceButton = $('source'), sourceInput = $('source-files'), destinationButton = $('destination');
const installButton = $('install'), zipButton = $('zip'), verifyBox = $('verify');
const controls = [sourceButton, destinationButton, installButton, zipButton, verifyBox];
const canPickFolders = typeof window.showDirectoryPicker === 'function';
const canSaveFile = typeof window.showSaveFilePicker === 'function';
const canStreamDownload = 'serviceWorker' in navigator && window.isSecureContext;

// The chosen install: { label, localization, iwds: [entry], zones: [{ dir, name, size, getFile }] }, where an entry
// is { name, size, getFile }. sourceHandle is set when it came from showDirectoryPicker.
let source = null, sourceHandle = null, destination = null, busy = false;

if (canStreamDownload) navigator.serviceWorker.register('./sw.js').catch(() => {});

function show(message, detail = '') {
  $('result').hidden = false;
  $('status').textContent = message;
  $('detail').textContent = detail;
}

function report(text) {
  $('report').hidden = !text;
  $('report-text').textContent = text;
  if (text) $('report').open = true;
}

function refreshButtons() {
  for (const control of controls) control.disabled = busy;
  if (busy) return;
  if (!canPickFolders) destinationButton.disabled = true;
  installButton.disabled = !(source && destination);
  zipButton.disabled = !source || !(canSaveFile || canStreamDownload);
  installButton.title = installButton.disabled ? 'Choose the Black Ops folder and where to put the result first.' : '';
}

function sizeText(bytes) {
  return bytes >= 2 ** 30 ? `${(bytes / 2 ** 30).toFixed(1)} GB` : `${Math.max(1, Math.round(bytes / 2 ** 20))} MB`;
}

// --- reading the Black Ops folder -----------------------------------------------------------------------------

function checkSource(found, label) {
  if (!found.localization || !found.iwds.length || !found.zones.length) {
    throw new Error('This is not a Black Ops folder: it needs zone, main with its .iwd files, and localization.txt. ' +
                    'Choose the folder that holds BlackOps.exe.');
  }
  return { label, ...found };
}

async function scanFolder(root) {
  const found = { localization: null, iwds: [], zones: [] };
  for await (const [name, handle] of root.entries()) {
    const lower = name.toLowerCase();
    if (handle.kind === 'file' && lower === 'localization.txt') {
      const file = await handle.getFile();
      found.localization = { name, size: file.size, getFile: () => handle.getFile() };
    } else if (handle.kind === 'directory' && lower === 'main') {
      for await (const [fileName, fileHandle] of handle.entries()) {
        if (fileHandle.kind !== 'file' || !/\.iwd$/i.test(fileName)) continue;
        const file = await fileHandle.getFile();
        found.iwds.push({ name: fileName, size: file.size, getFile: () => fileHandle.getFile() });
      }
    } else if (handle.kind === 'directory' && lower === 'zone') {
      for await (const [dir, dirHandle] of handle.entries()) {
        if (dirHandle.kind !== 'directory') continue;
        for await (const [fileName, fileHandle] of dirHandle.entries()) {
          if (fileHandle.kind !== 'file' || !/\.ff$/i.test(fileName)) continue;
          const file = await fileHandle.getFile();
          found.zones.push({ dir, name: fileName, size: file.size, getFile: () => fileHandle.getFile() });
        }
      }
    }
  }
  return found;
}

function scanFileList(files) {
  const found = { localization: null, iwds: [], zones: [] };
  for (const file of files) {
    // webkitRelativePath is "<chosen folder>/main/x.iwd"
    const parts = file.webkitRelativePath.split('/').slice(1);
    const entry = { name: parts.at(-1), size: file.size, getFile: async () => file };
    const top = (parts[0] || '').toLowerCase();
    if (parts.length === 1 && top === 'localization.txt') found.localization = entry;
    else if (parts.length === 2 && top === 'main' && /\.iwd$/i.test(entry.name)) found.iwds.push(entry);
    else if (parts.length === 3 && top === 'zone' && /\.ff$/i.test(entry.name)) found.zones.push({ dir: parts[1], ...entry });
  }
  return found;
}

function sourceChosen() {
  const bytes = source.iwds.reduce((sum, { size }) => sum + size, 0);
  $('source-label').textContent = `${source.label}: ${source.zones.length} zones, ${source.iwds.length} .iwd files ` +
                                  `(${sizeText(bytes)})`;
  show(destination || !canPickFolders ? 'Ready.' : 'Game folder found. Now choose where to put the result, or save a ZIP.');
}

async function pickSource() {
  if (!canPickFolders) {
    sourceInput.click();
    return;
  }
  try {
    const folder = await window.showDirectoryPicker({ id: 'bo1zm-game', mode: 'read' });
    show('Reading the game folder…');
    source = checkSource(await scanFolder(folder), folder.name);
    sourceHandle = folder;
    sourceChosen();
  } catch (error) {
    if (error.name !== 'AbortError') show(error.message);
  }
  refreshButtons();
}

sourceInput.addEventListener('change', () => {
  const files = [...sourceInput.files];
  if (!files.length) return;
  try {
    source = checkSource(scanFileList(files), files[0].webkitRelativePath.split('/')[0]);
    sourceHandle = null;
    sourceChosen();
  } catch (error) {
    source = null;
    show(error.message);
  }
  refreshButtons();
});

async function pickDestination() {
  try {
    destination = await window.showDirectoryPicker({ id: 'bo1zm-sd', mode: 'readwrite' });
    $('destination-label').textContent = `${destination.name}/${SD_FOLDER.join('/')}/`;
    show(source ? 'Ready.' : 'Now choose the Black Ops folder.');
  } catch (error) {
    if (error.name !== 'AbortError') show(error.message);
  }
  refreshButtons();
}

// --- where the files go ----------------------------------------------------------------------------------------

function tooLarge(parts, size) {
  if (size > FAT32_MAX) throw new Error(`${parts.join('/')} is ${sizeText(size)}: the SD card cannot hold a file of 4 GB or more.`);
}

function folderSink(root) {
  return {
    async save(parts, stream, size) {
      tooLarge(parts, size);
      let folder = root;
      for (const part of [...SD_FOLDER, ...parts.slice(0, -1)]) folder = await folder.getDirectoryHandle(part, { create: true });
      const file = await folder.getFileHandle(parts.at(-1), { create: true });
      await stream.pipeTo(await file.createWritable());
    },
    close: async () => {},
    abort: async () => {},
  };
}

function zipSink(writable) {
  const zip = new ZipWriter(writable);
  return {
    save(parts, stream, size) {
      tooLarge(parts, size);
      return zip.add([...SD_FOLDER, ...parts].join('/'), stream);
    },
    close: () => zip.close(),
    abort: async reason => { try { await writable.abort?.(reason); } catch { /* already closed */ } },
  };
}

// A writable whose bytes sw.js serves as a download, for browsers without showSaveFilePicker.
async function downloadWritable(name) {
  const registration = await navigator.serviceWorker.register('./sw.js');
  await navigator.serviceWorker.ready;
  const worker = registration.active;
  if (!worker) throw new Error('The download helper is not running yet. Reload the page and try again.');
  const { port1, port2 } = new MessageChannel();
  let credits = 0, cancelled = false, wake = null;
  const registered = new Promise(resolve => {
    port1.onmessage = ({ data }) => {
      if (data.type === 'registered') resolve();
      else if (data.type === 'more') credits++;
      else if (data.type === 'cancelled') cancelled = true;
      const resume = wake;
      wake = null;
      resume?.();
    };
  });
  const id = crypto.randomUUID();
  worker.postMessage({ type: 'download', id, name }, [port2]);
  await registered;
  const alive = setInterval(() => worker.postMessage({ type: 'alive' }), 10000);
  // A navigation always reaches the service worker; a plain <a download> may not.
  const frame = document.createElement('iframe');
  frame.hidden = true;
  frame.src = `./download/${id}/${encodeURIComponent(name)}`;
  document.body.append(frame);

  const CHUNK = 1 << 20;
  let buffer = new Uint8Array(CHUNK), used = 0;
  const send = async () => {
    if (!used) return;
    while (!credits && !cancelled) await new Promise(resolve => { wake = resolve; });
    if (cancelled) throw new DOMException('The download was cancelled.', 'AbortError');
    credits--;
    const bytes = buffer.slice(0, used).buffer;
    port1.postMessage({ type: 'data', bytes }, [bytes]);
    used = 0;
  };
  const finish = () => {
    clearInterval(alive);
    setTimeout(() => frame.remove(), 60000);
  };
  return {
    async write(bytes) {
      for (let at = 0; at < bytes.length;) {
        const n = Math.min(CHUNK - used, bytes.length - at);
        buffer.set(bytes.subarray(at, at + n), used);
        used += n;
        at += n;
        if (used === CHUNK) await send();
      }
    },
    async close() {
      await send();
      port1.postMessage({ type: 'end' });
      finish();
    },
    async abort(reason) {
      port1.postMessage({ type: 'fail', message: String(reason && reason.message || reason) });
      finish();
    },
  };
}

// --- the converters --------------------------------------------------------------------------------------------

// One request at a time to a worker that answers { ok, ... }.
function client(worker) {
  return (message, transfer = []) => new Promise((resolve, reject) => {
    worker.onmessage = ({ data }) => (data.ok ? resolve(data)
      : reject(Object.assign(new Error(data.error), { fatal: !!data.fatal })));
    worker.onerror = event => reject(Object.assign(new Error(event.message || 'The converter stopped.'), { fatal: true }));
    worker.postMessage(message, transfer);
  });
}

async function compileShaders(pack, onProgress) {
  const shaders = readGlslPack(pack);
  const count = Math.min(8, Math.max(1, (navigator.hardwareConcurrency || 2) - 1), shaders.length);
  const workers = Array.from({ length: count }, () => new Worker('./uam-worker.mjs', { type: 'module' }));
  const compiled = [], failures = [];
  let next = 0, done = 0;
  try {
    await new Promise((resolve, reject) => {
      const feed = worker => {
        if (next >= shaders.length) return;
        const index = next++;
        // slice(): a view would clone the whole pack with every message.
        worker.postMessage({ index, stage: shaders[index].stage, glsl: shaders[index].glsl.slice() });
      };
      for (const worker of workers) {
        worker.onerror = event => reject(new Error(event.message || 'A shader compiler stopped.'));
        worker.onmessage = ({ data }) => {
          // The compiler itself failed (no memory for an instance, uam.wasm missing), not uam on one shader.
          if (data.fatal) {
            reject(new Error(`A shader compiler stopped: ${data.error}`));
            return;
          }
          const { hash, stage } = shaders[data.index];
          if (data.dksh) compiled.push({ hash, stage, dksh: data.dksh });
          else failures.push(`${hash.toString(16).padStart(16, '0')}.${STAGES[stage]}: ${data.error}`);
          onProgress(++done, shaders.length);
          if (done === shaders.length) resolve();
          else feed(worker);
        };
        feed(worker);
      }
    });
  } finally {
    for (const worker of workers) worker.terminate();
  }
  return { dksh: failures.length ? null : writeDkshPack(compiled), count: shaders.length, failures };
}

async function loadRelease() {
  const response = await fetch(RELEASE_ZIP, { cache: 'no-cache' });
  if (!response.ok) throw new Error('This site has no Switch release to install. Try again later.');
  return readRelease(await response.arrayBuffer());
}

function counted(stream, onBytes) {
  return stream.pipeThrough(new TransformStream({
    transform(chunk, controller) {
      onBytes(chunk.byteLength);
      controller.enqueue(chunk);
    },
  }));
}

// --- the install -----------------------------------------------------------------------------------------------

async function install(toZip) {
  const verify = verifyBox.checked;
  let sink = null, ffconvWorker = null;
  let saveHandle = null;
  busy = true;
  refreshButtons();
  report('');
  const progress = $('progress');
  progress.value = 0;
  try {
    // The save dialog must open while the click still counts as a user gesture: before any other await.
    if (toZip && canSaveFile) {
      saveHandle = await window.showSaveFilePicker({
        id: 'bo1zm-zip', suggestedName: ZIP_NAME,
        types: [{ description: 'ZIP archive', accept: { 'application/zip': ['.zip'] } }],
      });
    }
    if (!toZip && sourceHandle && (await sourceHandle.resolve(destination)) !== null) {
      throw new Error('Choose a folder outside the Black Ops installation.');
    }

    show('Downloading the Switch release…');
    const releaseFiles = await loadRelease();

    show('Starting the zone converter…');
    ffconvWorker = new Worker('./ffconv-worker.mjs', { type: 'module' });
    const ffconv = client(ffconvWorker);
    await ffconv({ type: 'init' });
    const { keep } = await ffconv({
      type: 'filter',
      zones: source.zones.map(({ dir, name }) => ({ stem: name.slice(0, -3), languageDir: dir.toLowerCase() !== 'common' })),
    });
    const zones = source.zones.filter((_, i) => keep[i])
      .sort((a, b) => (`${a.dir}/${a.name}` < `${b.dir}/${b.name}` ? -1 : 1));
    if (!zones.length) throw new Error('None of the zones in this folder is one the zombies maps load.');

    sink = toZip
      ? zipSink(saveHandle ? await saveHandle.createWritable() : await downloadWritable(ZIP_NAME))
      : folderSink(destination);

    // 1. The game's own files, as they are.
    const copies = [{ parts: [source.localization.name], ...source.localization },
                    ...source.iwds.map(entry => ({ parts: ['main', entry.name], ...entry }))];
    const copyTotal = copies.reduce((sum, { size }) => sum + size, 0);
    let copied = 0;
    for (const { parts, size, getFile } of copies) {
      show('Copying the game files…', parts.join('/'));
      await sink.save(parts, counted((await getFile()).stream(), n => {
        copied += n;
        progress.value = WEIGHT.copy * copied / copyTotal;
      }), size);
    }

    // 2. The zones, converted one by one in the same converter, which keeps their shaders for the pack.
    const zoneTotal = zones.reduce((sum, { size }) => sum + size, 0);
    let converted = 0;
    const failed = [];
    for (const [i, zone] of zones.entries()) {
      show(`Converting the zones (${i + 1} of ${zones.length})…`, `zone/${zone.dir}/${zone.name}`);
      try {
        const { output } = await ffconv({ type: 'zone', file: await zone.getFile(), verify });
        await sink.save(['zone', zone.dir, zone.name], new Blob([output]).stream(), output.length);
      } catch (error) {
        if (error.fatal) throw new Error(`The zone converter stopped on zone/${zone.dir}/${zone.name}:\n${error.message}`);
        failed.push(`zone/${zone.dir}/${zone.name}\n${error.message}`);
      }
      converted += zone.size;
      progress.value = WEIGHT.copy + WEIGHT.zones * converted / zoneTotal;
    }
    if (failed.length) {
      report(failed.join('\n\n'));
      throw new Error(`${failed.length} of ${zones.length} zones failed to convert (see the report). The install is ` +
                      'incomplete and has no executable: check the game files, then try again.');
    }

    // 3. shaders.pack: the GLSL of every shader the zones use.
    show('Writing shaders.pack…');
    const { output: pack } = await ffconv({ type: 'pack' });
    ffconvWorker.terminate();
    ffconvWorker = null;
    await sink.save(['shaders.pack'], new Blob([pack]).stream(), pack.length);

    // 4. shaders.dksh: the same shaders compiled for the Switch's GPU.
    show('Compiling the shaders for the Switch…');
    const shaders = await compileShaders(pack, (done, count) => {
      $('detail').textContent = `${done} of ${count}`;
      progress.value = WEIGHT.copy + WEIGHT.zones + WEIGHT.dksh * done / count;
    });
    if (shaders.failures.length) {
      report(shaders.failures.join('\n'));
      // A missing shader makes the console skip every draw that needs it: missing walls.
      throw new Error(`${shaders.failures.length} of ${shaders.count} shaders failed to compile (see the report). ` +
                      'The install is incomplete and has no executable.');
    }
    await sink.save(['shaders.dksh'], new Blob([shaders.dksh]).stream(), shaders.dksh.length);

    // 5. The release's files, the executable last.
    for (const [i, { parts, data }] of releaseFiles.entries()) {
      show('Adding BO1 Zombies…', parts.join('/'));
      await sink.save(parts, new Blob([data]).stream(), data.length);
      progress.value = 1 - WEIGHT.release + WEIGHT.release * (i + 1) / releaseFiles.length;
    }
    if (toZip) show('Finishing the ZIP…');
    await sink.close();
    sink = null;
    progress.value = 1;
    show(`Done: ${zones.length} zones and ${shaders.count} shaders.`,
         toZip ? `Extract the ZIP at the root of the SD card: it holds ${SD_FOLDER.join('/')}/.`
               : `Copy ${destination.name}/switch/ to the root of the SD card if it is not the SD card already.`);
  } catch (error) {
    if (sink) await sink.abort(error);
    show(error.name === 'AbortError' ? 'Cancelled.' : error.message || String(error));
  } finally {
    ffconvWorker?.terminate();
    busy = false;
    refreshButtons();
  }
}

// The release's packages, as links to GitHub's downloads (release/info.json; none when serve.py was given a zip).
function listDownloads(assets) {
  const links = $('download-links');
  const platforms = { windows: 'Windows', linux: 'Linux', switch: 'Switch', openbsd: 'OpenBSD' };
  for (const { name, size, url } of Array.isArray(assets) ? assets : []) {
    const platform = /_([a-z]+)\.(?:zip|tar\.gz)$/.exec(name)?.[1];
    if (!platforms[platform] || !/^https:\/\/github\.com\//.test(url)) continue;
    if (links.childElementCount) links.append(' · ');
    const link = document.createElement('a');
    link.href = url;
    link.textContent = `${platforms[platform]} (${Math.round(size / 2 ** 20)} MB)`;
    link.title = name;
    links.append(link);
  }
  $('downloads').hidden = !links.childElementCount;
}

async function describeRelease() {
  const label = $('release-label');
  try {
    const info = await fetch(RELEASE_INFO, { cache: 'no-cache' });
    const head = await fetch(RELEASE_ZIP, { method: 'HEAD', cache: 'no-cache' });
    if (!head.ok) throw new Error();
    const { tag, assets } = info.ok ? await info.json() : {};
    label.textContent = tag ? `This page installs release ${tag}.` : 'This page installs the latest release.';
    listDownloads(assets);
  } catch {
    label.textContent = 'No release is available on this site yet.';
  }
}

sourceButton.addEventListener('click', pickSource);
installButton.addEventListener('click', () => install(false));
zipButton.addEventListener('click', () => install(true));
if (canPickFolders) {
  destinationButton.addEventListener('click', pickDestination);
} else {
  $('destination-label').textContent = 'Writing to a folder needs desktop Chrome or Edge. Use Save as ZIP here.';
}
describeRelease();
refreshButtons();
