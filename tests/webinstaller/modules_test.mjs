// Tests the browser installer's modules under Node (tools/webinstaller): the release reader, the ZIP64 writer and the
// DKSH pack writer.
//
//     node tests/webinstaller/modules_test.mjs RELEASE.zip WORK_DIR [REFERENCE.pack REFERENCE.dksh] [--big]
//
// RELEASE.zip is a Switch nodata package. The written ZIP is checked by `unzip -t` and Python's zipfile. With a
// GLSL pack and the DKSH pack make_dksh_pack.py made from it, the DKSH writer must rebuild the reference byte for
// byte from its payloads. --big adds a 4.5 GB entry, to exercise sizes and offsets past 4 GB.
import { execFileSync } from 'node:child_process';
import { createWriteStream, readFileSync, rmSync, statSync } from 'node:fs';
import { join } from 'node:path';

const here = new URL('../../tools/webinstaller/', import.meta.url);
const { readRelease, nroTitle, NRO_NAME } = await import(new URL('release.mjs', here).href);
const { ZipWriter } = await import(new URL('zip-writer.mjs', here).href);
const { readGlslPack, writeDkshPack } = await import(new URL('dkshpack.mjs', here).href);

const args = process.argv.slice(2);
const big = args.includes('--big');
const [releasePath, work, glslPath, dkshPath] = args.filter(arg => arg !== '--big');
if (!releasePath || !work) {
  console.error('usage: node modules_test.mjs RELEASE.zip WORK_DIR [REFERENCE.pack REFERENCE.dksh] [--big]');
  process.exit(2);
}
let failures = 0;
const check = (ok, what) => {
  console.log(`${ok ? 'ok  ' : 'FAIL'} ${what}`);
  if (!ok) failures++;
};

// 1. The release reader.
const release = readFileSync(releasePath);
const files = await readRelease(release.buffer.slice(release.byteOffset, release.byteOffset + release.byteLength));
check(files.at(-1).parts.join('/') === NRO_NAME, `${files.length} release files, ${NRO_NAME} last`);
check(nroTitle(files.at(-1).data) === 'BO1 Zombies', 'the NRO is titled BO1 Zombies');
check(files.every(({ parts }) => !/^(zone|shaders\.|localization)/i.test(parts.join('/'))), 'no game data');

// 2. The ZIP writer: the release files, a few generated entries, optionally one past 4 GB.
const zipPath = join(work, 'webinstaller_test.zip');
const file = createWriteStream(zipPath);
const writable = {
  write: bytes => new Promise((resolve, reject) => file.write(bytes, error => (error ? reject(error) : resolve()))),
  close: () => new Promise(resolve => file.end(resolve)),
};
const zip = new ZipWriter(writable);
for (const { parts, data } of files) await zip.add(['switch', 'bo1zm', ...parts].join('/'), new Blob([data]).stream());
await zip.add('switch/bo1zm/empty.txt', new Blob([]).stream());
await zip.add('switch/bo1zm/zone/English/é.ff', new Blob([new Uint8Array(3 << 20).fill(7)]).stream());
if (big) {
  const chunk = new Uint8Array(64 << 20).fill(0x5a);
  let left = 4.5 * 2 ** 30;
  await zip.add('switch/bo1zm/big.bin', new ReadableStream({
    pull(controller) {
      if (left <= 0) return controller.close();
      const n = Math.min(left, chunk.length);
      left -= n;
      controller.enqueue(chunk.subarray(0, n));
    },
  }));
  await zip.add('switch/bo1zm/after_big.txt', new Blob(['past 4 GB']).stream());
}
await zip.close();
console.log(`     ${zipPath}: ${statSync(zipPath).size} bytes`);
let unzip = '';
try {
  unzip = execFileSync('unzip', ['-t', zipPath], { encoding: 'utf8' });
} catch (error) {
  unzip = String(error.stdout || error.message);
}
check(/No errors detected/.test(unzip), 'unzip -t finds no error');
const python = execFileSync('python3', ['-c', `
import sys, zipfile, zlib
z = zipfile.ZipFile(sys.argv[1])
bad = z.testzip()
print(len(z.infolist()), bad or '', z.getinfo('switch/bo1zm/after_big.txt').header_offset if len(sys.argv) > 2 else '', sep='|')
`, zipPath, ...(big ? ['big'] : [])], { encoding: 'utf8' }).trimEnd().split('|');
check(Number(python[0]) === files.length + 2 + (big ? 2 : 0) && python[1] === '', `Python's zipfile reads ${python[0]} entries, CRCs ok`);
if (big) check(Number(python[2]) > 2 ** 32, `an entry starts past 4 GB (${python[2]})`);
rmSync(zipPath);

// 3. The DKSH pack writer against make_dksh_pack.py's pack.
if (glslPath && dkshPath) {
  const reference = new Uint8Array(readFileSync(dkshPath));
  const view = new DataView(reference.buffer, reference.byteOffset, reference.byteLength);
  const count = view.getUint32(12, true);
  const compiled = [];
  for (let i = 0; i < count; i++) {
    const at = 16 + i * 24;
    const offset = view.getUint32(at + 12, true), size = view.getUint32(at + 16, true);
    compiled.push({ hash: view.getBigUint64(at, true), stage: view.getUint32(at + 8, true),
                    dksh: reference.subarray(offset, offset + size) });
  }
  const glsl = readGlslPack(new Uint8Array(readFileSync(glslPath)));
  check(glsl.length === count, `${count} shaders in both packs`);
  const rebuilt = writeDkshPack(compiled.reverse());
  check(Buffer.compare(Buffer.from(rebuilt), Buffer.from(reference)) === 0, 'writeDkshPack rebuilds the reference pack byte for byte');
}

console.log(failures ? `${failures} checks failed` : 'all checks passed');
process.exit(failures ? 1 : 0);
