// A guest of a temporary share: the code, the request, waiting for the owner, and the end.
// Nothing here asks the host for control until the guest presses the button, so a messenger that
// opens the link for a preview neither uses the code nor bothers the owner.
// guest-view.js draws it. What a guest may do is decided by the host; this only keeps the
// page from offering things that would be refused.

const CODE_LENGTH = 12;
const POLL_MS = 1000;

export function codeFromText(text) {
  const digits = String(text ?? '').normalize('NFKC').replace(/[\s-]/g, '');
  return new RegExp(`^\\d{${CODE_LENGTH}}$`).test(digits) ? digits : '';
}

// null: not a share link. An unreadable code still counts as one, so the guest can type it.
export function codeFromHash(hash) {
  const match = /^#share=(.*)$/.exec(hash || '');
  return match ? codeFromText(match[1].slice(0, 40)) : null;
}

export function groupCode(code) {
  return code.replace(/(\d{4})(?=\d)/g, '$1-');
}

export function minutesLeft(ms) {
  return Math.max(1, Math.ceil(ms / 60000));
}

const END_KEYS = {
  denied: 'guest.denied',
  'no-answer': 'guest.noAnswer',
  'time-up': 'guest.timeUp',
  'owner-ended': 'guest.ownerEnded',
  'guest-left': 'guest.left',
};
export function endKey(end) {
  return END_KEYS[end] || 'guest.ended';
}

const REFUSED_KEYS = { 'share-code': 'guest.badCode', 'share-wait': 'guest.limited', 'share-name': 'guest.needName' };

export function createGuest({ api, view, load, showAuth, stop, now = Date.now, setTimer = setTimeout, clearTimer = clearTimeout }) {
  let mode = 'none'; // none, form, waiting, active, ended
  let endsAt = 0;
  let timer = null;
  // Goes up whenever the screen moves on, so an answer that arrives late changes nothing.
  let step = 0;

  const left = () => Math.max(0, endsAt - now());
  const go = (next) => {
    mode = next;
    clearTimer(timer);
    timer = null;
    return ++step;
  };
  const later = (work, ms) => {
    const at = step;
    timer = setTimer(() => at === step && work(), ms);
  };
  const ask = () => api('/api/share/guest');

  function open(code = '', error = '') {
    go('form');
    stop();
    view.form({ code: code && groupCode(code), error });
  }

  async function submit({ name, code }) {
    if (mode !== 'form') return;
    const digits = codeFromText(code);
    if (!name.trim()) return view.form({ code, error: 'guest.needName' });
    if (!digits) return view.form({ code, error: 'guest.badCode' });
    const at = step;
    view.busy();
    try {
      await api('/api/share/request', 'POST', { code: digits, name: name.trim() });
      if (at === step) wait();
    } catch (error) {
      if (at === step) view.form({ code, error: REFUSED_KEYS[error.code] || '', message: error.message });
    }
  }

  function wait() {
    go('waiting');
    view.waiting();
    later(checkRequest, POLL_MS);
  }

  async function checkRequest() {
    const at = step;
    let reply = null;
    try {
      reply = await ask();
    } catch {
      // A short network gap. The request is still open on the host.
    }
    if (at !== step) return;
    if (reply && reply.state !== 'requested') return settle(reply);
    later(checkRequest, POLL_MS);
  }

  function settle(reply) {
    if (reply.state === 'requested') return wait();
    if (reply.state === 'active') {
      go('none');
      return load();
    }
    finish(reply.end);
  }

  function finish(end) {
    go('ended');
    stop();
    view.inactive();
    view.ended(endKey(end));
    // The ticket is spent. Without it the next visit starts from the usual first screen.
    api('/api/share/leave', 'POST').catch(() => {});
  }

  function tick() {
    view.active({ minutes: minutesLeft(left()) });
    later(tick, 5000);
  }

  return {
    get active() {
      return mode === 'active';
    },
    open,
    submit,

    // True when the address is a share link. The code leaves the address bar at once.
    async start(hash, clearHash) {
      const code = codeFromHash(hash);
      if (code === null) return false;
      clearHash();
      const at = go('form');
      stop();
      let reply = null;
      try {
        reply = await ask();
      } catch {
        // The form reports it when the guest sends the request.
      }
      if (at !== step) return true;
      if (reply?.state === 'active' || reply?.state === 'requested') settle(reply);
      else open(code);
      return true;
    },

    // The host does not know this browser. It may still be a guest who waits or whose share is over.
    async authNeeded(code) {
      const at = go('none');
      view.inactive();
      let reply = null;
      try {
        reply = await ask();
      } catch {
        // Not a door for guests, or an older host.
      }
      if (at !== step) return;
      if (reply?.state === 'requested' || reply?.state === 'ended') return settle(reply);
      showAuth(code);
      if (reply) view.offerForm();
    },

    onStatus(status) {
      if (!status.guest) {
        if (mode === 'active') {
          go('none');
          view.inactive();
        }
        return;
      }
      go('active');
      endsAt = now() + status.guest.remainingMs;
      tick();
    },

    async cancel() {
      if (mode !== 'waiting') return;
      const at = go('form');
      view.busy();
      await api('/api/share/leave', 'POST').catch(() => {});
      if (at === step) open();
    },

    async leave() {
      if (mode === 'active') finish('guest-left');
    },

    async sessionEnded() {
      const at = go('ended');
      stop();
      let reply = null;
      try {
        reply = await ask();
      } catch {
        // The share is over either way.
      }
      if (at === step) finish(reply?.end);
    },
  };
}
