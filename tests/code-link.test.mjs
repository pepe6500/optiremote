import test from 'node:test';
import assert from 'node:assert/strict';
import { codeFromLink, whenSeen } from '../web/code-link.js';

test('only a code link carries a code', () => {
  assert.equal(codeFromLink('#code=A3K9M7'), 'A3K9M7');
  assert.equal(codeFromLink('#code=0123456789abcdef0123456789abcdef'), '0123456789abcdef0123456789abcdef');
  for (const other of ['', undefined, '#', '#code=', '#share=123456789012', '#code=A3K9M7&x=1', '#code=%3Cb%3E', 'code=A3K9M7', '#code=' + 'A'.repeat(65)]) {
    assert.equal(codeFromLink(other), '', String(other));
  }
});

test('a page nobody looks at keeps the code', async () => {
  const doc = new EventTarget();
  doc.prerendering = true;
  doc.visibilityState = 'hidden';
  let seen = false;
  const done = whenSeen(doc).then(() => (seen = true));
  const settle = () => new Promise((resolve) => setImmediate(resolve));
  await settle();
  assert.equal(seen, false);
  doc.prerendering = false;
  doc.dispatchEvent(new Event('prerenderingchange'));
  await settle();
  assert.equal(seen, false); // opened in a background tab
  doc.visibilityState = 'visible';
  doc.dispatchEvent(new Event('visibilitychange'));
  await done;
  assert.equal(seen, true);
});

test('a page in front goes on at once', async () => {
  const doc = new EventTarget();
  doc.visibilityState = 'visible';
  await whenSeen(doc);
});
