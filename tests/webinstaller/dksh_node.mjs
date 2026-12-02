// Compiles a shaders.pack to shaders.dksh with uam's emscripten build under Node, through the browser installer's own
// modules (tools/webinstaller/dkshpack.mjs, uam-compiler.mjs), in a pool of worker threads. Two runs must give the
// same bytes; tools/ffconv/gen/make_dksh_pack.py (native uam under setarch -R) is the reference to compare with.
//
//     node tests/webinstaller/dksh_node.mjs UAM_DIR shaders.pack shaders.dksh [--jobs N] [--limit N]
//
// UAM_DIR holds uam.mjs and uam.wasm (tools/uam/build.sh wasm). --limit compiles only the first N shaders.
import { readFileSync, writeFileSync } from 'node:fs';
import { availableParallelism } from 'node:os';
import { join, resolve } from 'node:path';
import { pathToFileURL } from 'node:url';
import { Worker, isMainThread, parentPort, workerData } from 'node:worker_threads';

const here = new URL('.', import.meta.url);
const webinstaller = new URL('../../tools/webinstaller/', here);

if (!isMainThread) {
  const { uamCompiler } = await import(new URL('uam-compiler.mjs', webinstaller).href);
  const { STAGES } = await import(new URL('dkshpack.mjs', webinstaller).href);
  const createUam = (await import(pathToFileURL(join(workerData.uamDir, 'uam.mjs')).href)).default;
  const compile = uamCompiler(createUam, await WebAssembly.compile(readFileSync(join(workerData.uamDir, 'uam.wasm'))));
  parentPort.on('message', async ({ index, stage, glsl }) => {
    parentPort.postMessage({ index, ...(await compile(STAGES[stage], glsl)) });
  });
} else {
  const args = process.argv.slice(2);
  const option = name => {
    const at = args.indexOf(name);
    if (at < 0) return undefined;
    const value = Number(args.splice(at, 2)[1]);
    if (!Number.isInteger(value) || value < 1) throw new Error(`${name} needs a positive integer`);
    return value;
  };
  const jobs = option('--jobs') ?? Math.max(1, availableParallelism() - 1);
  const limit = option('--limit');
  if (args.length !== 3) {
    console.error('usage: node dksh_node.mjs UAM_DIR shaders.pack shaders.dksh [--jobs N] [--limit N]');
    process.exit(2);
  }
  const [uamDir, glslPath, dkshPath] = args;
  const { readGlslPack, writeDkshPack, STAGES } = await import(new URL('dkshpack.mjs', webinstaller).href);
  let shaders = readGlslPack(new Uint8Array(readFileSync(glslPath)));
  if (limit) shaders = shaders.slice(0, limit);
  console.log(`${glslPath}: ${shaders.length} GLSL shaders, ${jobs} workers`);

  const started = Date.now();
  const compiled = [], failures = [];
  let next = 0, done = 0;
  await new Promise((finish, fail) => {
    const workers = Array.from({ length: Math.min(jobs, shaders.length) }, () =>
      new Worker(new URL(import.meta.url), { workerData: { uamDir: resolve(uamDir) } }));
    const feed = worker => {
      if (next >= shaders.length) return;
      const index = next++;
      // slice(): a view would clone the whole pack's buffer with every message.
      worker.postMessage({ index, stage: shaders[index].stage, glsl: shaders[index].glsl.slice() });
    };
    for (const worker of workers) {
      worker.on('error', fail);
      worker.on('message', ({ index, dksh, error }) => {
        const { hash, stage } = shaders[index];
        if (dksh) compiled.push({ hash, stage, dksh });
        else failures.push(`${hash.toString(16).padStart(16, '0')}.${STAGES[stage]}: ${error}`);
        if (++done % 1000 === 0) console.log(`  ${done}/${shaders.length}, ${((Date.now() - started) / 1000).toFixed(0)} s`);
        if (done === shaders.length) {
          for (const w of workers) w.terminate();
          finish();
        } else feed(worker);
      });
      feed(worker);
    }
  });
  const pack = writeDkshPack(compiled);
  writeFileSync(dkshPath, pack);
  console.log(`${dkshPath}: ${compiled.length} DKSH shaders, ${(pack.length / 2 ** 20).toFixed(1)} MB, ` +
              `${failures.length} rejected by uam, ${((Date.now() - started) / 1000).toFixed(0)} s`);
  for (const failure of failures.slice(0, 20)) console.log(`  ${failure}`);
  process.exit(failures.length ? 1 : 0);
}
