// One instance of ffconv's emscripten build (generated/ffconv.mjs) for a whole install: the shaders of every zone
// collect in it, as `ffconv --game` collects them, and the last message writes the one shaders.pack. Each zone is
// read straight from its File through WORKERFS and written to MEMFS, then handed back and removed.
import createFfconv from './generated/ffconv.mjs';

let ffconv, isZombieZone, convertZone, writePack;
let log = [];

async function ready() {
  if (ffconv) return;
  ffconv = await createFfconv({
    print: line => log.push(line),
    printErr: line => log.push(line),
  });
  isZombieZone = ffconv.cwrap('ffconv_is_zombie_zone', 'number', ['string', 'number']);
  convertZone = ffconv.cwrap('ffconv_convert_zone', 'number', ['string', 'string', 'number']);
  writePack = ffconv.cwrap('ffconv_write_pack', 'number', ['string']);
  ffconv.FS.mkdir('/in');
}

// The lines that say why a step failed, not the per-zone statistics.
function reason() {
  const lines = log.filter(line => /ffconv:|error|fail|cannot|mismatch|not /i.test(line));
  return (lines.length ? lines : log).slice(-6).join('\n') || 'no message';
}

function take(path) {
  const bytes = ffconv.FS.readFile(path);
  ffconv.FS.unlink(path);
  return bytes;
}

self.onmessage = async ({ data }) => {
  try {
    await ready();
    log = [];
    if (data.type === 'init') {
      postMessage({ ok: true });
    } else if (data.type === 'filter') {
      // [{ stem, languageDir }] -> [bool]: the zones the zombies maps load (ffconv.cpp, IsZombieZone).
      postMessage({ ok: true, keep: data.zones.map(({ stem, languageDir }) => !!isZombieZone(stem, languageDir ? 1 : 0)) });
    } else if (data.type === 'zone') {
      ffconv.FS.mount(ffconv.WORKERFS, { files: [data.file] }, '/in');
      let failed;
      try {
        failed = convertZone(`/in/${data.file.name}`, '/out.ff', data.verify ? 1 : 0);
      } finally {
        ffconv.FS.unmount('/in');
      }
      if (failed) {
        try { ffconv.FS.unlink('/out.ff'); } catch { /* not written */ }
        postMessage({ ok: false, error: reason() });
      } else {
        const output = take('/out.ff');
        postMessage({ ok: true, output }, [output.buffer]);
      }
    } else if (data.type === 'pack') {
      const failed = writePack('/shaders.pack');
      if (failed) {
        try { ffconv.FS.unlink('/shaders.pack'); } catch { /* not written */ }
        postMessage({ ok: false, error: reason() });
      } else {
        const output = take('/shaders.pack');
        postMessage({ ok: true, output, summary: log.join('\n') }, [output.buffer]);
      }
    } else {
      postMessage({ ok: false, error: `unknown request ${data.type}` });
    }
  } catch (error) {
    // An abort (out of memory past 4 GB, a crash in the walk) leaves the module unusable: say so and stop.
    postMessage({ ok: false, fatal: true, error: `${error && error.message || error}\n${reason()}` });
  }
};
