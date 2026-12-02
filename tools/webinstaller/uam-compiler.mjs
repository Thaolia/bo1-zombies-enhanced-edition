// Runs uam's emscripten build (tools/uam/build.sh wasm) on one shader at a time. uam keeps global state and its output
// depends on where its heap lands, so every shader gets a fresh instance of the same compiled module: the same GLSL
// then always gives the same DKSH, which the native tool only does under `setarch -R`.

// createUam: the default export of uam.mjs; module: a WebAssembly.Module compiled once from uam.wasm.
export function uamCompiler(createUam, module) {
  return async function compile(stage, glsl) {
    const messages = [];
    const uam = await createUam({
      noInitialRun: true,
      print: line => messages.push(line),
      printErr: line => messages.push(line),
      instantiateWasm(imports, done) {
        WebAssembly.instantiate(module, imports).then(instance => done(instance, module));
        return {};
      },
    });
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
