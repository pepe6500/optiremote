# Notice

OptiRemote is a modified version of **TailRemote** (<https://github.com/LewisOrton/tailremote>),
created by Lewis Orton and released under the GNU Affero General Public License, version 3.
It was taken from upstream commit `f35f252` (TailRemote v2.4.0) and modified starting on
**23 December 2026**.

    TailRemote   Copyright (C) Lewis Orton and TailRemote Contributors
    OptiRemote   Copyright (C) 2026 OptiRemote Contributors (modifications)

OptiRemote is not the official TailRemote and is not affiliated with or endorsed by its author.
"TailRemote" is used only to say where this work comes from, and in the names of files, commands,
folders, services and registry keys that have not been renamed.
OptiRemote was first named KeyTail.

## Modifications

- Windows and Linux hosts ask for a remote password in Tailscale mode, and refuse every
  remote connection until one is set (`shared/PasswordAuth.*`, `windows/host/`, `linux/src/`).
- The viewer has a sign-in form for that password (`web/overlay.js`).
- The viewer's full screen button stays visible when the browser or macOS already fills the screen,
  because only that button lets the page send keys such as Alt+Tab (`web/fullscreen-keys.js`).
- The viewer asks a 75 Hz host for 75 frames a second instead of 60, so the host no longer holds frames
  back, and it still finds the screen's refresh rate when the page is slow to load (`web/stream-fps.js`).
- The viewer sizes its video buffer from the jitter it measures instead of from distance alone (`web/codec.js`).
- An experimental viewer program for Windows was added (`viewer/`, `OptiRemoteViewer.exe`). It signs in through the
  same checks as the page, decodes and shows the video with Direct3D 11, and sends keys such as Alt+Tab to the other
  computer in full screen. It is a separate download, not part of the installer. In full screen it draws its own
  notices into the video and lays the picture down for a monitor that stands on its side, so that Windows need not
  compose the desktop. It plays the other computer's sound, decoded by Windows itself, and shares text on the clipboard
  while its window is in use.
- The Windows host can mute its own loudspeakers while it sends sound to the viewer, and gives them back afterwards
  (`windows/host/rtc/Speaker.*`).
- An app for Android was added (`android/`). It keeps a list of the computers it has connected to, signs in with the
  QR code or the access code of LAN mode, and shows the host's own page in a full screen WebView.
- The owner of a Windows PC can hand it to someone else for a short time (temporary sharing): a one-time code, a
  question on the PC before control starts, a bar that stays on top, and a fixed list of what the guest may do
  (`windows/host/share/`, `windows/panel/ShareWindow.cpp`, `windows/panel/PanelShare.*`, `web/guest*.js`).
- What is typed on an Android phone keyboard reaches the other computer letter by letter, and Korean syllable by
  syllable, instead of after a space. Later corrections by the keyboard follow, and Enter no longer arrives before the
  syllable that was being typed (`web/input-soft-keyboard.js`).
- The mouse buttons at the bottom of the page on phones were removed, and the button that switched them, which also
  chooses how touches work, is now called Touchpad.
- tailrtc can also be the receiving side of a connection, in a separate library that the hosts do not
  link (`tailrtc/src/viewer*`, `tailrtc/include/tailrtc_viewer.h`).
- On NVIDIA GPUs the Windows host calls the NVENC encoder directly instead of through Media Foundation, and uses its
  fastest preset whenever that does not cost picture quality. Media Foundation is still used on other GPUs and when
  direct NVENC is not available or fails (`windows/host/media/Nvenc*`).
- While the viewer is sending input, and for ten seconds after, the Windows host asks an NVIDIA GPU that it encodes on
  for full clocks. This uses more power during that time and is not done on battery (`windows/host/media/GpuBoost.*`).
- The Windows host can be reached at an ordinary https address through the home router, without Tailscale. It gets its
  certificate from Let's Encrypt and keeps the DNS record at DuckDNS or Cloudflare up to date. The remote password opens
  it, or a code of temporary sharing together with the owner's approval on the PC. It is off until someone turns it on
  (`windows/host/internet/`, `windows/panel/*Internet*`).
- LAN mode (Direct Network), which does not ask for that password, is never turned on by itself.
- On Windows, a LAN mode code lets in one device, once, and is then replaced. Each device gets a key of its own, and
  the PC has a list of devices to remove them from (`windows/host/Pairing.*`, `windows/panel/DeviceWindow.*`,
  `web/code-link.js`). The viewer keeps that key instead of the code.
- The hosts no longer ask upstream's server for updates. The Windows host and the viewer look for new versions in the
  releases of this repository instead, and only install what is signed with this fork's own key
  (`windows/host/updater/SignedUpdate.*`, `viewer/windows/Update.*`, `scripts/sign-update.ps1`). The macOS and Linux
  hosts do not look for updates.
- The Windows installer unpacks into a folder that only administrators can write to when it runs as one, and starts
  the tray program without administrator rights after a silent installation.
- Translations are served by the host instead of upstream's CDN.
- The name shown by the Windows host, its installer, its command line and the web page is now OptiRemote, with a new
  icon, its own version numbers and a note that this is not the official TailRemote. File, command, service and
  registry names, and the macOS and Linux apps, still say TailRemote.
- Upstream's issue templates, translated READMEs and the workflow that closes pull requests were
  removed, so that reports about this fork do not reach upstream and nobody is sent to the official
  download by mistake.
- The macOS host was not changed. It has no password step, so its install and release
  scripts stop with a message.

The exact changes are the commits after `f35f252`.

The idea of a password fork, and the name of the sign-in endpoint, came from **CokacRemote**
(<https://github.com/kstost/cokactail>), a macOS fork of the same project. Its code was not copied.

## License

This program is free software under the terms in [LICENSE](LICENSE) and comes with no
warranty. Notices for third-party code are in [THIRD_PARTY_LICENSES.md](THIRD_PARTY_LICENSES.md).
