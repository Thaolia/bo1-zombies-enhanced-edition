// Runs ffconv's emscripten build (tools/ffconv, preset ffconv-wasm) on an install under Node, the way the browser
// installer's worker drives it: zone by zone through the ffconv_* exports, one module instance for the whole install,
// then one shaders.pack. Its output must equal `ffconv.exe [--verify] --game INSTALL --out OUT` byte for byte.
//
//     node tests/webinstaller/ffconv_node.mjs BUILD/ffconv-wasm/ffconv.mjs INSTALL OUT [--verify]
import { mkdirSync, readdirSync, statSync } from 'node:fs';
import { join, resolve } from 'node:path';
import { pathToFileURL } from 'node:url';

const [modulePath, install, out, ...flags] = process.argv.slice(2);
if (!modulePath || !install || !out || flags.some(flag => flag !== '--verify')) {
  console.error('usage: node ffconv_node.mjs FFCONV.mjs INSTALL OUT [--verify]');
  process.exit(2);
}
const verify = flags.includes('--verify');
const createFfconv = (await import(pathToFileURL(resolve(modulePath)).href)).default;
const ffconv = await createFfconv();
const isZombieZone = ffconv.cwrap('ffconv_is_zombie_zone', 'number', ['string', 'number']);
const convertZone = ffconv.cwrap('ffconv_convert_zone', 'number', ['string', 'string', 'number']);
const writePack = ffconv.cwrap('ffconv_write_pack', 'number', ['string']);

mkdirSync(out, { recursive: true });
ffconv.FS.mkdir('/game');
ffconv.FS.mount(ffconv.NODEFS, { root: resolve(install) }, '/game');
ffconv.FS.mkdir('/out');
ffconv.FS.mount(ffconv.NODEFS, { root: resolve(out) }, '/out');

// The same zones in the same order as ConvertInstall (ffconv.cpp).
const zones = [];
for (const dir of readdirSync(join(install, 'zone'))) {
  if (!statSync(join(install, 'zone', dir)).isDirectory()) continue;
  const languageDir = dir.toLowerCase() !== 'common';
  for (const name of readdirSync(join(install, 'zone', dir))) {
    if (name.endsWith('.ff') && isZombieZone(name.slice(0, -3), languageDir ? 1 : 0)) zones.push([dir, name]);
  }
}
zones.sort(([a, x], [b, y]) => (a + '/' + x < b + '/' + y ? -1 : a + '/' + x > b + '/' + y ? 1 : 0));

let failed = 0;
const started = Date.now();
for (const [i, [dir, name]] of zones.entries()) {
  mkdirSync(join(out, 'zone', dir), { recursive: true });
  console.log(`[${i + 1}/${zones.length}] zone/${dir}/${name}`);
  const zoneStart = Date.now();
  if (convertZone(`/game/zone/${dir}/${name}`, `/out/zone/${dir}/${name}`, verify ? 1 : 0)) failed++;
  console.log(`  ${((Date.now() - zoneStart) / 1000).toFixed(1)} s, wasm heap ${(ffconv.HEAP8.length / 2 ** 20).toFixed(0)} MiB`);
}
const packFailed = writePack('/out/shaders.pack');
console.log(`${zones.length} zones, ${failed} failed, pack ${packFailed ? 'incomplete' : 'complete'}, ` +
            `${((Date.now() - started) / 1000).toFixed(0)} s`);
process.exit(failed || packFailed ? 1 : 0);
