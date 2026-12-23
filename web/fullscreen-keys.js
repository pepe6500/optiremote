// Browsers hand Alt+Tab, Win and Esc to a page only while the page itself asked for full screen.
export const canLockKeys = () => typeof navigator.keyboard?.lock === 'function';

export function hidesFullscreenButton({ enabled, active, lockable, macStandalone, osFullscreen }) {
  if (!enabled) return true;
  if (lockable) return false;
  return macStandalone || (!active && osFullscreen);
}
