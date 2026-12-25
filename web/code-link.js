// A link or QR code for LAN mode ends in '#code=ABC123'. The code lets in one device, once, so it
// is only sent when a person really looks at the page: browsers may load and even run a page
// before anyone opens it.

export function codeFromLink(hash) {
  return /^#code=([A-Za-z0-9-]{1,64})$/.exec(hash || '')?.[1] ?? '';
}

export function whenSeen(doc = document) {
  return new Promise((resolve) => {
    const events = ['prerenderingchange', 'visibilitychange'];
    const check = () => {
      if (doc.prerendering || doc.visibilityState === 'hidden') return;
      for (const name of events) doc.removeEventListener(name, check);
      resolve();
    };
    for (const name of events) doc.addEventListener(name, check);
    check();
  });
}
