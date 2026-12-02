// shaders.pack (BO1GLSL1) in, shaders.dksh (BO1DKSH1) out: the pack layout of src/gfx_d3d9emu/shader_pack.h, as
// tools/ffconv/gen/make_dksh_pack.py writes it. The browser installer and tests/webinstaller share this module; a pack
// it writes must equal the script's for the same compiled shaders.

const HEADER_SIZE = 16; // magic[8], version, count
const ENTRY_SIZE = 24;  // hash (u64), stage, offset, size, reserved
export const STAGES = ['vert', 'frag'];

function magicOf(bytes) {
  return String.fromCharCode(...bytes.subarray(0, 8));
}

// [{ hash: BigInt, stage: 0 | 1, glsl: Uint8Array }] in pack order.
export function readGlslPack(bytes) {
  if (bytes.length < HEADER_SIZE) throw new Error('shaders.pack is truncated.');
  const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  if (magicOf(bytes) !== 'BO1GLSL1' || view.getUint32(8, true) !== 1) {
    throw new Error('shaders.pack is not a version 1 BO1GLSL1 pack.');
  }
  const count = view.getUint32(12, true);
  if (HEADER_SIZE + count * ENTRY_SIZE > bytes.length) throw new Error('shaders.pack has a truncated entry table.');
  const shaders = [];
  for (let i = 0; i < count; i++) {
    const at = HEADER_SIZE + i * ENTRY_SIZE;
    const hash = view.getBigUint64(at, true);
    const stage = view.getUint32(at + 8, true);
    const offset = view.getUint32(at + 12, true);
    const size = view.getUint32(at + 16, true);
    if (!(stage in STAGES)) throw new Error(`shaders.pack: entry ${hash.toString(16)} has unknown stage ${stage}.`);
    if (offset + size > bytes.length) throw new Error(`shaders.pack: entry ${hash.toString(16)} is truncated.`);
    shaders.push({ hash, stage, glsl: bytes.subarray(offset, offset + size) });
  }
  return shaders;
}

// compiled: [{ hash, stage, dksh: Uint8Array }]. Sorted by hash (the engine binary-searches it), each payload
// followed by the NUL the pack reader checks for.
export function writeDkshPack(compiled) {
  const sorted = [...compiled].sort((a, b) => (a.hash < b.hash ? -1 : a.hash > b.hash ? 1 : 0));
  const base = HEADER_SIZE + sorted.length * ENTRY_SIZE;
  const total = base + sorted.reduce((sum, { dksh }) => sum + dksh.length + 1, 0);
  if (total > 0xffffffff) throw new Error('shaders.dksh would pass 4 GB.');
  const bytes = new Uint8Array(total);
  const view = new DataView(bytes.buffer);
  bytes.set([...'BO1DKSH1'].map(c => c.charCodeAt(0)), 0);
  view.setUint32(8, 1, true);
  view.setUint32(12, sorted.length, true);
  let offset = base;
  sorted.forEach(({ hash, stage, dksh }, i) => {
    const at = HEADER_SIZE + i * ENTRY_SIZE;
    view.setBigUint64(at, hash, true);
    view.setUint32(at + 8, stage, true);
    view.setUint32(at + 12, offset, true);
    view.setUint32(at + 16, dksh.length, true);
    bytes.set(dksh, offset);
    offset += dksh.length + 1;
  });
  return bytes;
}
