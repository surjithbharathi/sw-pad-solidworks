// SW Pad service worker: makes the pad installable and open instantly.
// - The page itself: network first, cached copy if the PC is unreachable
//   (the page then shows its own "Reconnecting" screen).
// - Icons: cache first (they only change when the exe is rebuilt).
// - /api/*: never cached; button presses always go to the PC.
const CACHE = "swpad-v1";

self.addEventListener("install", e => {
  e.waitUntil(caches.open(CACHE).then(c => c.addAll(["/", "/app-192.png"])).then(() => self.skipWaiting()));
});

self.addEventListener("activate", e => {
  e.waitUntil(
    caches.keys()
      .then(keys => Promise.all(keys.filter(k => k !== CACHE).map(k => caches.delete(k))))
      .then(() => self.clients.claim())
  );
});

self.addEventListener("fetch", e => {
  const url = new URL(e.request.url);
  if (e.request.method !== "GET" || url.origin !== location.origin || url.pathname.startsWith("/api/")) return;

  if (url.pathname.startsWith("/icon/") || url.pathname.startsWith("/app-")) {
    e.respondWith(
      caches.match(e.request).then(hit => hit || fetch(e.request).then(r => {
        if (r.ok) { const copy = r.clone(); caches.open(CACHE).then(c => c.put(e.request, copy)); }
        return r;
      }))
    );
    return;
  }

  if (e.request.mode === "navigate" || url.pathname === "/") {
    // Cache under "/" without the query, so the token never sits in the cache key.
    e.respondWith(
      fetch(e.request).then(r => {
        if (r.ok) { const copy = r.clone(); caches.open(CACHE).then(c => c.put("/", copy)); }
        return r;
      }).catch(() => caches.match("/"))
    );
  }
});
