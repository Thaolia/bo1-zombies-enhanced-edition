// Runs uam's emscripten build (tools/uam/build.sh wasm) on one shader at a time. uam keeps global state and its output
// depends on where its heap lands, so every shader gets a fresh instance of the same compiled module: the same GLSL
// then always gives the same DKSH, which the native tool only does under `setarch -R`.
//
// All those instances share one memory (uam is linked with IMPORTED_MEMORY). Browsers reserve gigabytes of address
// space for each wasm memory and give it back only when the memory is garbage-collected, which a worker that makes
// one per shader outruns: Edge failed with "Out of memory: Cannot allocate Wasm memory for new instance". The memory
// is zeroed before each instance, which then writes its data segments and starts its heap at the same address, so
// the shared memory gives the same bytes as a fresh one.

// createUam: the default export of uam.mjs; module: a WebAssembly.Module compiled once from uam.wasm.
export function uamCompiler(createUam, module) {
  let memory = null;
  return async function compile(stage, glsl) {
    const messages = [];
    if (memory) new Uint8Array(memory.buffer).fill(0);
    // emscripten waits for instantiateWasm's callback and never hears of a failure: reject on our side, or the
    // compile would wait forever.
    let instantiateFailed;
    const failure = new Promise((_, reject) => { instantiateFailed = reject; });
    const uam = await Promise.race([failure, createUam({
      noInitialRun: true,
      wasmMemory: memory ?? undefined,
      print: line => messages.push(line),
      printErr: line => messages.push(line),
      instantiateWasm(imports, done) {
        // The first instance creates the memory with the limits uam.wasm declares; the next ones get it back.
        memory = imports.env.memory;
        WebAssembly.instantiate(module, imports).then(instance => done(instance, module), instantiateFailed);
        return {};
      },
    })]);
    uam.FS.writeFile('/shader.glsl', glsl);
    let code;
    try {
      code = uam.callMain(['-s', stage, '/shader.glsl', '-o', '/shader.dksh']);
    } catch (error) {
      // EXIT_RUNTIME: exit() unwinds as an ExitStatus; anything else is a crash inside uam.
      code = error && typeof error.status === 'number' ? error.status : -1;
      if (code === -1) messages.push(String(error && error.message || error));
    }
    let dksh = null;
    if (code === 0) {
      try { dksh = uam.FS.readFile('/shader.dksh'); } catch { /* no output: reported below */ }
    }
    if (!dksh) return { error: messages.join(' ').trim() || `uam exited with status ${code}` };
    return { dksh };
  };
}
