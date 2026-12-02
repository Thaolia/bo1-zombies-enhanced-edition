// Turns "Save as ZIP" into an ordinary download where the browser has no save dialog for pages (Firefox, Safari).
// The page opens a MessageChannel to this worker, then navigates a hidden frame to ./download/<id>/<name>; the
// worker answers that request with a stream it fills from the channel. The stream asks for each chunk ("more"), so
// the page never makes the archive faster than the browser saves it.
const pending = new Map();

self.addEventListener('install', () => self.skipWaiting());
self.addEventListener('activate', event => event.waitUntil(self.clients.claim()));

self.addEventListener('message', event => {
  const { type, id, name } = event.data || {};
  if (type !== 'download') return; // 'alive' messages only keep this worker running
  const port = event.ports[0];
  let sink;
  const body = new ReadableStream({
    start(controller) { sink = controller; },
    pull() { port.postMessage({ type: 'more' }); },
    cancel() { port.postMessage({ type: 'cancelled' }); },
  }, { highWaterMark: 2 });
  port.onmessage = ({ data }) => {
    if (data.type === 'data') sink.enqueue(new Uint8Array(data.bytes));
    else if (data.type === 'end') sink.close();
    else if (data.type === 'fail') sink.error(new Error(data.message));
  };
  pending.set(id, { body, name });
  port.postMessage({ type: 'registered' });
});

self.addEventListener('fetch', event => {
  const match = /\/download\/([^/]+)\/[^/]+$/.exec(new URL(event.request.url).pathname);
  const download = match && pending.get(match[1]);
  if (!download) return;
  pending.delete(match[1]);
  event.respondWith(new Response(download.body, {
    headers: {
      'Content-Type': 'application/zip',
      'Content-Disposition': `attachment; filename="${download.name}"`,
      'X-Content-Type-Options': 'nosniff',
    },
  }));
});
