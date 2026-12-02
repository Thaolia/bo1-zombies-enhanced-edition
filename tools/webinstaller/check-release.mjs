// Checks a Switch release package before the site serves it, with the page's own reader (release.mjs): a valid NRO
// titled "BO1 Zombies" under switch/bo1zm/, and nothing made from the game.
//
//     node tools/webinstaller/check-release.mjs BO1Zombies_<tag>_switch.zip
import { readFile } from 'node:fs/promises';
import { readRelease } from './release.mjs';

if (process.argv.length !== 3) {
  console.error('usage: node check-release.mjs BO1Zombies_<tag>_switch.zip');
  process.exit(2);
}
const bytes = await readFile(process.argv[2]);
try {
  const files = await readRelease(bytes.buffer.slice(bytes.byteOffset, bytes.byteOffset + bytes.byteLength));
  const total = files.reduce((sum, { data }) => sum + data.length, 0);
  console.log(`${process.argv[2]}: ${files.length} files for switch/bo1zm/ (${total} bytes), ${files.at(-1).parts.join('/')} last`);
} catch (error) {
  console.error(`${process.argv[2]}: ${error.message}`);
  process.exit(1);
}
