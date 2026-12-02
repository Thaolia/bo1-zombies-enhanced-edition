// A ZIP64 archive written as it is made: entries are stored (zones and iwd files are compressed already), each CRC is
// computed while its bytes stream through, and sizes go in a data descriptor after the data. Nothing is held in
// memory but the central directory, so an install of more than 8 GB works, and every entry carries ZIP64 fields so
// unzip and Windows read sizes past 4 GB.
import { crc32 } from './release.mjs';

const VERSION = 45; // ZIP64
const FLAGS = 0x0808; // data descriptor, UTF-8 names

function dosTime(date) {
  return {
    time: (date.getHours() << 11) | (date.getMinutes() << 5) | (date.getSeconds() >> 1),
    date: ((date.getFullYear() - 1980) << 9) | ((date.getMonth() + 1) << 5) | date.getDate(),
  };
}

class Writer {
  constructor(size) {
    this.bytes = new Uint8Array(size);
    this.view = new DataView(this.bytes.buffer);
    this.at = 0;
  }
  u16(v) { this.view.setUint16(this.at, v, true); this.at += 2; return this; }
  u32(v) { this.view.setUint32(this.at, v >>> 0, true); this.at += 4; return this; }
  u64(v) { this.view.setBigUint64(this.at, BigInt(v), true); this.at += 8; return this; }
  put(b) { this.bytes.set(b, this.at); this.at += b.length; return this; }
}

export class ZipWriter {
  // writable: { write(Uint8Array) -> Promise, close() -> Promise } (a FileSystemWritableFileStream fits).
  constructor(writable) {
    this.out = writable;
    this.offset = 0;
    this.entries = [];
    this.stamp = dosTime(new Date());
  }

  async emit(bytes) {
    await this.out.write(bytes);
    this.offset += bytes.length;
  }

  // Adds `path` (forward slashes) with the bytes of a ReadableStream.
  async add(path, stream) {
    const name = new TextEncoder().encode(path);
    const start = this.offset;
    const header = new Writer(30 + name.length + 20);
    header.u32(0x04034b50).u16(VERSION).u16(FLAGS).u16(0).u16(this.stamp.time).u16(this.stamp.date)
      .u32(0).u32(0xffffffff).u32(0xffffffff).u16(name.length).u16(20).put(name)
      .u16(1).u16(16).u64(0).u64(0);
    await this.emit(header.bytes);
    let crc = 0, size = 0;
    const reader = stream.getReader();
    for (;;) {
      const { done, value } = await reader.read();
      if (done) break;
      const chunk = value instanceof Uint8Array ? value : new Uint8Array(value);
      crc = crc32(chunk, crc);
      size += chunk.length;
      await this.emit(chunk);
    }
    const descriptor = new Writer(24);
    descriptor.u32(0x08074b50).u32(crc).u64(size).u64(size);
    await this.emit(descriptor.bytes);
    this.entries.push({ name, crc, size, start });
  }

  async close() {
    const directoryStart = this.offset;
    for (const { name, crc, size, start } of this.entries) {
      const record = new Writer(46 + name.length + 28);
      record.u32(0x02014b50).u16(VERSION).u16(VERSION).u16(FLAGS).u16(0).u16(this.stamp.time).u16(this.stamp.date)
        .u32(crc).u32(0xffffffff).u32(0xffffffff).u16(name.length).u16(28).u16(0).u16(0).u16(0).u32(0)
        .u32(0xffffffff).put(name)
        .u16(1).u16(24).u64(size).u64(size).u64(start);
      await this.emit(record.bytes);
    }
    const directorySize = this.offset - directoryStart;
    const zip64End = this.offset;
    const tail = new Writer(56 + 20 + 22);
    tail.u32(0x06064b50).u64(44).u16(VERSION).u16(VERSION).u32(0).u32(0)
      .u64(this.entries.length).u64(this.entries.length).u64(directorySize).u64(directoryStart);
    tail.u32(0x07064b50).u32(0).u64(zip64End).u32(1);
    tail.u32(0x06054b50).u16(0).u16(0).u16(0xffff).u16(0xffff).u32(0xffffffff).u32(0xffffffff).u16(0);
    await this.emit(tail.bytes);
    await this.out.close();
  }
}
