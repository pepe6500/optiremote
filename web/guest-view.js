import { onLanguageChange, t } from './i18n.js';

const $ = (id) => document.getElementById(id);

function make(tag, props = {}, ...children) {
  const node = Object.assign(document.createElement(tag), props);
  node.append(...children);
  return node;
}

// The guest's screens inside the connection card, the time left in the toolbar, and the note
// while the owner handles a lock screen or a permission prompt.
export function createGuestView({ showConnection, handlers }) {
  const card = $('connection');
  const name = make('input', { id: 'guestName', type: 'text', maxLength: 40, autocomplete: 'name', required: true });
  const code = make('input', { id: 'guestCode', type: 'text', maxLength: 20, inputMode: 'numeric', autocomplete: 'off', required: true });
  const send = make('button', { id: 'guestSend', type: 'submit' });
  const error = make('p', { id: 'guestError', className: 'authError', hidden: true });
  error.setAttribute('role', 'alert');
  const form = make('form', { id: 'guestForm', className: 'authForm', hidden: true }, name, code, send, error);
  const cancel = make('button', { id: 'guestCancel', type: 'button', hidden: true });
  const again = make('button', { id: 'guestAgain', type: 'button', hidden: true });
  const enter = make('button', { id: 'guestEnter', type: 'button', hidden: true });
  $('authForm').after(form, cancel, again, enter);

  const timeLeft = make('span', { id: 'guestLeft' });
  const leave = make('button', { id: 'guestLeave', type: 'button' });
  const bar = make('span', { id: 'guestBar', hidden: true }, timeLeft, leave);
  $('toolbar').append(bar);

  const pausedTitle = make('strong');
  const pausedText = make('span');
  const paused = make('div', { id: 'guestPaused', hidden: true }, make('div', {}, pausedTitle, pausedText));
  paused.setAttribute('role', 'status');
  card.after(paused);

  form.onsubmit = (event) => {
    event.preventDefault();
    if (!send.disabled) handlers.submit({ name: name.value, code: code.value });
  };
  cancel.onclick = () => handlers.cancel();
  again.onclick = enter.onclick = () => handlers.open();
  leave.onclick = () => handlers.leave();

  let redraw = null;
  // showConnection() resets the card, then only the parts named here are shown.
  const show = (title, sub, { failed = false, parts = [] } = {}) => {
    showConnection(title, failed);
    $('reconnect').hidden = true;
    $('connectionSub').textContent = sub;
    $('connectionSub').hidden = !sub;
    card.classList.add('guest');
    for (const part of [form, cancel, again]) part.hidden = !parts.includes(part);
  };
  const labels = () => {
    for (const [input, key] of [[name, 'guest.name'], [code, 'guest.code']]) {
      input.placeholder = t(key);
      input.setAttribute('aria-label', t(key));
    }
    send.textContent = t('guest.request');
    cancel.textContent = t('conn.cancel');
    again.textContent = t('guest.enterNew');
    enter.textContent = t('guest.haveCode');
    leave.textContent = t('guest.leave');
    pausedTitle.textContent = t('guest.paused');
    pausedText.textContent = t('guest.pausedSub');
  };
  const draw = (work) => {
    redraw = work;
    work();
  };
  labels();
  onLanguageChange(() => {
    labels();
    if (!card.hidden && card.classList.contains('guest')) redraw?.();
    else if (!bar.hidden) redraw?.();
  });

  return {
    form({ code: value, error: key, message = '' }) {
      code.value = value;
      draw(() => {
        show(t('guest.title'), t('guest.intro'), { parts: [form] });
        send.disabled = false;
        error.textContent = key ? t(key) : message;
        error.hidden = !error.textContent;
      });
      setTimeout(() => (name.value.trim() ? code : name).focus(), 0);
    },
    busy() {
      send.disabled = true;
      error.hidden = true;
    },
    waiting() {
      draw(() => show(t('guest.waiting'), t('guest.waitingSub'), { parts: [cancel] }));
    },
    ended(key) {
      draw(() => show(t(key), t('guest.endedSub'), { failed: true, parts: [again] }));
    },
    // Shown under the usual first screen, which only has room for this PC's own code or password.
    offerForm() {
      enter.hidden = false;
    },
    active({ minutes }) {
      document.body.classList.add('guest-mode');
      bar.hidden = false;
      draw(() => (timeLeft.textContent = t('guest.minutesLeft', { n: minutes })));
    },
    inactive() {
      document.body.classList.remove('guest-mode');
      bar.hidden = true;
      paused.hidden = true;
    },
    paused(on) {
      paused.hidden = !on;
    },
  };
}
