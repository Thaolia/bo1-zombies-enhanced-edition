// One of the installer's uam workers: compiles the shaders the page sends, one fresh uam instance each
// (uam-compiler.mjs), from a module compiled once per worker.
import createUam from './generated/uam.mjs';
import { uamCompiler } from './uam-compiler.mjs';
import { STAGES } from './dkshpack.mjs';

let compile;

self.onmessage = async ({ data }) => {
  try {
    if (!compile) {
      const response = await fetch(new URL('./generated/uam.wasm', import.meta.url));
      if (!response.ok) throw new Error('generated/uam.wasm is missing from the site.');
      compile = uamCompiler(createUam, await WebAssembly.compileStreaming(response));
    }
    if (data.type === 'init') {
      postMessage({ ok: true });
      return;
    }
    const result = await compile(STAGES[data.stage], data.glsl);
    if (result.dksh) postMessage({ index: data.index, dksh: result.dksh }, [result.dksh.buffer]);
    else postMessage({ index: data.index, error: result.error });
  } catch (error) {
    postMessage({ index: data.index, error: String(error && error.message || error), fatal: true });
  }
};
