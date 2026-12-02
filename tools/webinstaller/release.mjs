// Reads the Switch package of a GitHub release (BO1Zombies_<tag>_switch.zip, made by .github/workflows/release.yml)
// and keeps what goes on the SD card: everything under <package>/switch/bo1zm/. The package is the "nodata" one, so
// it must not hold anything made from the game; a release that does is refused rather than redistributed.

export const SD_FOLDER = ['switch', 'bo1zm'];
export const NRO_NAME = 'BO1Zombies.nro';
const NRO_TITLE = 'BO1 Zombies'; // the NACP name (CMakeLists.txt, nacptool --create)
const MAX_ENTRY = 512 * 1024 * 1024;
// Paths below switch/bo1zm/ that only the user's own install may produce (tools/make_dist.sh, game_data).
const GAME_DATA = [
  /^zone\//i, /^shaders\.(pack|dksh)$/i, /^localization\.txt$/i, /\.(iwd|ff|iwi)$/i,
  /^mods\/unlimitedpap\/maps\/_zombiemode_perks\.gsc$/i,
];

const textDecoder = new TextDecoder();

function findEndOfDirectory(view) {
  // The end record is 22 bytes plus a comment of up to 65535.
  for (let at = view.byteLength - 22; at >= Math.max(0, view.byteLength - 22 - 0xffff); at--) {
    if (view.getUint32(at, true) === 0x06054b50 && at + 22 + view.getUint16(at + 20, true) === view.byteLength) {
      return at;
    }
  }
  throw new Error('The release package is not a ZIP archive.');
}

// The central directory: [{ path, method, flags, crc, compressedSize, size, dataStart }].
export function listZip(bytes) {
  const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  const end = findEndOfDirectory(view);
  const count = view.getUint16(end + 10, true);
  let at = view.getUint32(end + 16, true);
  if (count === 0xffff || at === 0xffffffff) throw new Error('The release package is a ZIP64 archive, which it never needs to be.');
  const entries = [];
  for (let i = 0; i < count; i++) {
    if (at + 46 > end || view.getUint32(at, true) !== 0x02014b50) throw new Error('The release package\'s directory is damaged.');
    const flags = view.getUint16(at + 8, true);
    const nameLength = view.getUint16(at + 28, true);
    const next = at + 46 + nameLength + view.getUint16(at + 30, true) + view.getUint16(at + 32, true);
    const local = view.getUint32(at + 42, true);
    if (next > end || local + 30 > bytes.length || view.getUint32(local, true) !== 0x04034b50) {
      throw new Error('The release package has a damaged entry.');
    }
    const entry = {
      path: textDecoder.decode(bytes.subarray(at + 46, at + 46 + nameLength)),
      method: view.getUint16(at + 10, true),
      flags,
      crc: view.getUint32(at + 16, true),
      compressedSize: view.getUint32(at + 20, true),
      size: view.getUint32(at + 24, true),
      dataStart: local + 30 + view.getUint16(local + 26, true) + view.getUint16(local + 28, true),
    };
    if (entry.dataStart + entry.compressedSize > bytes.length) throw new Error(`${entry.path} is truncated in the release package.`);
    entries.push(entry);
    at = next;
  }
  return entries;
}

const CRC_TABLE = new Uint32Array(256).map((_, n) => {
  let c = n;
  for (let k = 0; k < 8; k++) c = c & 1 ? 0xedb88320 ^ (c >>> 1) : c >>> 1;
  return c >>> 0;
});

export function crc32(bytes, crc = 0) {
  let c = ~crc >>> 0;
  for (let i = 0; i < bytes.length; i++) c = CRC_TABLE[(c ^ bytes[i]) & 0xff] ^ (c >>> 8);
  return ~c >>> 0;
}

export async function extract(bytes, entry) {
  if (entry.flags & 1) throw new Error(`${entry.path} is encrypted in the release package.`);
  if (entry.size > MAX_ENTRY) throw new Error(`${entry.path} is too large for a release file.`);
  const payload = bytes.subarray(entry.dataStart, entry.dataStart + entry.compressedSize);
  let data;
  if (entry.method === 0) {
    data = payload;
  } else if (entry.method === 8) {
    data = new Uint8Array(entry.size);
    let filled = 0;
    const stream = new Blob([payload]).stream().pipeThrough(new DecompressionStream('deflate-raw'));
    for await (const chunk of stream) {
      if (filled + chunk.length > entry.size) throw new Error(`${entry.path} is larger than the release package says.`);
      data.set(chunk, filled);
      filled += chunk.length;
    }
    if (filled !== entry.size) throw new Error(`${entry.path} is truncated in the release package.`);
  } else {
    throw new Error(`${entry.path} uses ZIP method ${entry.method}, which the installer does not read.`);
  }
  if (crc32(data) !== entry.crc) throw new Error(`${entry.path} fails its checksum in the release package.`);
  return data;
}

// The NACP title of a Switch homebrew executable, or an error if it is not one.
export function nroTitle(nro) {
  const view = new DataView(nro.buffer, nro.byteOffset, nro.byteLength);
  if (nro.length < 0x80 || view.getUint32(0x10, false) !== 0x4e524f30) throw new Error(`${NRO_NAME} is not a Switch executable.`);
  const assets = view.getUint32(0x18, true);
  if (assets + 0x38 > nro.length || view.getUint32(assets, false) !== 0x41534554) {
    throw new Error(`${NRO_NAME} has no asset section.`);
  }
  const nacp = assets + Number(view.getBigUint64(assets + 0x18, true));
  if (!Number.isSafeInteger(nacp) || nacp + 0x200 > nro.length) throw new Error(`${NRO_NAME} has a damaged NACP.`);
  const name = nro.subarray(nacp, nacp + 0x200);
  const zero = name.indexOf(0);
  return textDecoder.decode(zero < 0 ? name : name.subarray(0, zero));
}

// [{ parts: path below switch/bo1zm/, data: Uint8Array }], the NRO included and checked.
export async function readRelease(buffer) {
  const bytes = new Uint8Array(buffer);
  const files = [];
  for (const entry of listZip(bytes)) {
    const parts = entry.path.split('/');
    const at = parts.findIndex((part, i) => part === SD_FOLDER[0] && parts[i + 1] === SD_FOLDER[1]);
    if (at < 0 || entry.path.endsWith('/')) continue;
    const inner = parts.slice(at + 2);
    if (!inner.length || inner.some(part => !part || part === '.' || part === '..')) {
      throw new Error(`The release package has an unsafe path: ${entry.path}`);
    }
    const relative = inner.join('/');
    if (GAME_DATA.some(pattern => pattern.test(relative))) {
      throw new Error(`The release package holds game data (${relative}); the installer will not copy it.`);
    }
    files.push({ parts: inner, data: await extract(bytes, entry) });
  }
  const nro = files.find(({ parts }) => parts.length === 1 && parts[0] === NRO_NAME);
  if (!nro) throw new Error(`The release package has no switch/bo1zm/${NRO_NAME}.`);
  const title = nroTitle(nro.data);
  if (title !== NRO_TITLE) throw new Error(`${NRO_NAME} is titled "${title}", not "${NRO_TITLE}".`);
  // The executable goes last: an install stopped half-way then has nothing to launch.
  files.sort((a, b) => (a === nro) - (b === nro));
  return files;
}
