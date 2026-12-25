export const modifierBits = {
  ShiftLeft: 1,
  ShiftRight: 1,
  ControlLeft: 2,
  ControlRight: 2,
  AltLeft: 4,
  AltRight: 4,
  MetaLeft: 8,
  MetaRight: 8,
};
export const swapCodes = {
  ControlLeft: 'MetaLeft',
  ControlRight: 'MetaRight',
  MetaLeft: 'ControlLeft',
  MetaRight: 'ControlRight',
};
export const isMetaCode = (code) => code === 'MetaLeft' || code === 'MetaRight';
export const swapModBits = (flags) => (flags & ~10) | ((flags & 2) << 2) | ((flags & 8) >> 2);

export function canSwapCtrlCmd(hostPlatform, touchViewer = false) {
  if (touchViewer || !hostPlatform) return false;
  const ua = typeof navigator !== 'undefined' ? (navigator.userAgent || '') : '';
  const plat = typeof navigator !== 'undefined' ? (navigator.platform || ua) : '';
  if (/iPhone|iPad|iPod|Android/i.test(ua)) return false;
  return /Mac/i.test(plat) ? (hostPlatform === 'windows' || hostPlatform === 'linux') : hostPlatform === 'macos';
}

export function isClipboardShortcut(code, mods) {
  if (!((((mods & 8) && !(mods & 1)) || (mods & 2)) && !(mods & 4))) return null;
  if (code === 'KeyV') return 'paste';
  if (code === 'KeyC' || code === 'KeyX') return 'copy';
  return null;
}

// How long the syllable being typed waits for its next letter before it is sent as it is.
const HANGUL_HOLD_MS = 300;
// An Android keyboard breaks up the next syllable when the page changes the field behind its back. So the field keeps
// what was typed, up to this length, and starts with invisible characters for Backspace to remove.
const FIELD_LIMIT = 500;
const FIELD_SPACERS = 50;
// The dots of the Cheonjiin layout stand after a syllable until they turn into its vowel.
const lastHangul = /\p{Script=Hangul}[\u318d\u119e\u11a2]*$/u;
// Japanese and Chinese type letters that are converted later.
const convertedScript = /[\p{Script=Han}\p{Script_Extensions=Hiragana}\p{Script_Extensions=Katakana}\p{Script_Extensions=Bopomofo}\uff01-\uff5e]/u;
const wholeCharacter = /\p{Extended_Pictographic}|\p{Regional_Indicator}|\u20e3/u;
const segmenter = typeof Intl !== 'undefined' && Intl.Segmenter ? new Intl.Segmenter() : null;

// Splits text into what one Backspace removes: an emoji goes as a whole, other marks one by one.
function backspaceUnits(text) {
  const characters = segmenter ? Array.from(segmenter.segment(text), (part) => part.segment) : Array.from(text);
  return characters.flatMap((character) => (wholeCharacter.test(character) ? [character] : Array.from(character)));
}

export function installSoftKeyboard({
  stage,
  softKeyboard,
  latched,
  modifiers,
  send,
  transmit,
  emitKey,
  enqueue,
  paste,
  keyTap,
  clearLatched,
  consumeLatched,
  releaseLatchedCodes,
  onBeforePaste,
  onRemoteClipboardAction,
}) {
  const spacer = '\u200b';
  let compositionTimer = 0;
  let compositionCancelled = false;
  const client = typeof navigator !== 'undefined' ? navigator : {};
  // Android keyboards compose a whole word, so waiting for the end of the composition shows it only after a space.
  const live = /Android/i.test(client.userAgent || '');
  // Pinyin and romaji look like any other word until they are converted.
  let lettersConvert = /^(?:ja|zh)\b/i.test(client.language || '');
  let composing = false;
  let spacers = 0;
  // What the other computer has of the text in the field.
  let sent = '';
  let holdTimer = 0;
  let busy = false;

  function resetField(count = live ? FIELD_SPACERS : 1) {
    spacers = count;
    softKeyboard.value = spacer.repeat(spacers);
    if (typeof softKeyboard.setSelectionRange === 'function') {
      softKeyboard.setSelectionRange(spacers, spacers);
    }
  }

  function cancelSoftKeyboard() {
    compositionCancelled = true;
    if (compositionTimer) {
      clearTimeout(compositionTimer);
      compositionTimer = 0;
    }
    if (live) emptyField();
    else if (softKeyboard) resetField();
  }

  function sendShortcut(character) {
    const code = /[a-z]/i.test(character) ? 'Key' + character.toUpperCase() : 'Digit' + character;
    const mods = modifiers();
    const clipAction = isClipboardShortcut(code, mods);
    if (clipAction === 'paste' && onBeforePaste) {
      const consumed = consumeLatched ? consumeLatched() : [];
      const emit = emitKey || ((action, kcode, flags) => transmit({ type: 'key', action, code: kcode, modifiers: flags, repeat: false }));
      paste(
        () => {
          emit('down', code, mods);
          emit('up', code, mods);
          if (consumed.length) releaseLatchedCodes?.(consumed, emit);
        },
        undefined,
        () => {
          if (consumed.length) releaseLatchedCodes?.(consumed, emit);
        },
      );
    } else {
      if (clipAction === 'copy' && onRemoteClipboardAction) {
        enqueue(() => onRemoteClipboardAction());
      }
      keyTap(code);
    }
  }

  function sendText(text) {
    let chunk = '';
    for (const character of text) {
      if (chunk.length + character.length > 1024) {
        send({ type: 'text', text: chunk });
        chunk = '';
      }
      chunk += character;
    }
    if (chunk) send({ type: 'text', text: chunk });
    if (latched.size) clearLatched?.();
  }

  const isShortcut = (text) => latched.size > 0 && /^[a-z\d]$/i.test(text);

  function flushText() {
    const value = softKeyboard.value.replace(/^\u200b/, '');
    if (value) {
      if (isShortcut(value)) sendShortcut(value);
      else sendText(value);
    }
    resetField();
  }

  const fieldText = () => softKeyboard.value.replaceAll(spacer, '');

  // Takes the typed text out of the field. The keyboard only hears of it when the caret ends up somewhere else, and
  // has to start over when it was composing.
  function emptyField() {
    clearTimeout(holdTimer);
    holdTimer = 0;
    sent = '';
    if (composing) softKeyboard.inputMode = softKeyboard.inputMode ? '' : 'text';
    composing = false;
    resetField(softKeyboard.value.length === FIELD_SPACERS ? FIELD_SPACERS + 1 : FIELD_SPACERS);
  }

  function isUnconverted(text) {
    let same = 0;
    while (same < sent.length && sent[same] === text[same]) same += 1;
    const typed = text.slice(same);
    if (convertedScript.test(typed)) {
      if (/[a-z]/i.test(sent.slice(same))) lettersConvert = true;
      return true;
    }
    return lettersConvert && /\p{Script=Latin}/u.test(typed);
  }

  // Makes the text on the other computer match, with as few Backspaces as possible.
  function replaceSent(text) {
    const before = backspaceUnits(sent);
    const after = backspaceUnits(text);
    let same = 0;
    while (same < before.length && before[same] === after[same]) same += 1;
    sent = text;
    for (let i = same; i < before.length; i += 1) keyTap('Backspace');
    if (same < after.length) sendText(after.slice(same).join(''));
  }

  function sendChanges(settled) {
    if (busy) return;
    clearTimeout(holdTimer);
    holdTimer = 0;
    const text = fieldText();
    if (text === sent) return;
    busy = true;
    try {
      const added = text.startsWith(sent) ? text.slice(sent.length) : '';
      if (isShortcut(added)) {
        sendShortcut(added);
        emptyField();
        return;
      }
      if (settled || sent.startsWith(text)) {
        replaceSent(text);
        return;
      }
      if (isUnconverted(text)) return;
      // The next letter can still change the last syllable. Sending it now would mean taking it back each time, and
      // a Backspace in an address bar or a spreadsheet cell may only remove the suggestion behind the caret.
      const held = lastHangul.exec(text);
      if (!held) {
        replaceSent(text);
        return;
      }
      holdTimer = setTimeout(() => sendChanges(true), HANGUL_HOLD_MS);
      const finished = text.slice(0, held.index);
      const isOlderForm = sent.startsWith(finished) && backspaceUnits(sent.slice(finished.length)).length === 1;
      if (!isOlderForm) replaceSent(finished);
    } finally {
      busy = false;
    }
  }

  // The keyboard has put a line break into the field.
  function sendEnter() {
    clearTimeout(holdTimer);
    holdTimer = 0;
    const text = fieldText();
    busy = true;
    try {
      replaceSent(text.replace(/\n([^\n]*)$/, '$1'));
      keyTap('Enter');
      sent = text;
    } finally {
      busy = false;
    }
  }

  // Sends what is waiting before a key, a click or the end of typing. The caret may move after it, so the text that
  // was sent can no longer be corrected.
  function commitText() {
    if (!live) {
      flushComposition();
      return;
    }
    if (busy || (!composing && !fieldText())) return;
    if ((composing || compositionTimer) && isUnconverted(fieldText())) return;
    sendChanges(true);
    emptyField();
  }

  // Android keyboards end the composition and press Enter in the same breath. The text has to leave first.
  function flushComposition() {
    if (!compositionTimer) return;
    clearTimeout(compositionTimer);
    compositionTimer = 0;
    if (compositionCancelled) resetField();
    else if (live) sendChanges(true);
    else flushText();
  }

  softKeyboard.addEventListener('beforeinput', (event) => {
    if (event.isComposing && !live) return;
    const special = {
      deleteContentBackward: 'Backspace',
      deleteContentForward: 'Delete',
      insertLineBreak: 'Enter',
      insertParagraph: 'Enter',
    }[event.inputType];
    if (special && event.cancelable) {
      // The input event sends these two after the keyboard has changed the field.
      if (live && special !== 'Delete') return;
      event.preventDefault();
      commitText();
      keyTap(special);
    }
  });
  softKeyboard.addEventListener('focus', () => {
    compositionCancelled = false;
  });
  softKeyboard.addEventListener('compositionstart', () => {
    compositionCancelled = false;
    if (live) flushComposition();
    composing = true;
  });
  softKeyboard.addEventListener('input', (event) => {
    if (live && (event.inputType === 'insertLineBreak' || event.inputType === 'insertParagraph')) {
      sendEnter();
      if (sent.length > FIELD_LIMIT) emptyField();
      return;
    }
    if (event.isComposing) {
      if (live && !compositionCancelled) sendChanges(false);
      return;
    }
    if (compositionCancelled) {
      if (event.inputType === 'insertFromComposition' || event.inputType === 'insertCompositionText') {
        resetField();
        return;
      }
      compositionCancelled = false;
    }
    if (!live) {
      flushText();
      return;
    }
    const text = fieldText();
    const spacersLeft = softKeyboard.value.length - text.length;
    if (spacersLeft < spacers && !text && !sent) keyTap('Backspace');
    spacers = spacersLeft;
    sendChanges(true);
    if (spacers < FIELD_SPACERS / 5 || text.length > FIELD_LIMIT) emptyField();
  });
  softKeyboard.addEventListener('compositionend', () => {
    composing = false;
    if (compositionCancelled) {
      resetField();
      return;
    }
    // A keyboard may end the composition after every letter, so a syllable keeps waiting.
    if (holdTimer) return;
    if (compositionTimer) clearTimeout(compositionTimer);
    compositionTimer = setTimeout(flushComposition, 0);
  });
  softKeyboard.addEventListener('blur', () => {
    if (live) commitText();
    cancelSoftKeyboard();
  });

  return {
    commitText,
    cancelSoftKeyboard,
    openSoftKeyboard() {
      compositionCancelled = false;
      resetField();
      softKeyboard.focus({ preventScroll: true });
    },
    closeSoftKeyboard() {
      if (document.activeElement === softKeyboard) {
        softKeyboard.blur?.();
        stage.focus({ preventScroll: true });
      }
    },
    isSoftKeyboardOpen: () => document.activeElement === softKeyboard,
  };
}
