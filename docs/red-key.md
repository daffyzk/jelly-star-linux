# Red key

The red key on the left side is `KEY_PROG1` on the keypad. The
`jelly-redkey` user service (rootfs/usr/lib/jelly/jelly-redkey) gives it
three gestures:

| Gesture | Default |
| :--- | :--- |
| `single`: one tap (fires 0.4 s after release) | nothing |
| `double`: two taps within 0.4 s | flashlight on/off |
| `hold`: held for 0.8 s (fires while still held) | nothing |

## Configuration

Write `~/.config/jelly/redkey.json`. The daemon rereads it on the next press,
so there's nothing to restart. Leave a gesture out to keep its default.

```json
{
  "single": "none",
  "double": "torch",
  "hold": "exec:omarchy-cmd-screenshot"
}
```

Actions:

- `none`: do nothing.
- `torch`: toggle the flashlight (`white:torch`, the same LED as
  Omamobile's torch tile, so the tile stays in sync).
- `exec:<command>`: run a shell command in your session, so it can open
  apps (`exec:chromium`), take screenshots, start dictation and so on.

A file that doesn't parse is ignored and the defaults apply. See the service
log: `journalctl --user -u jelly-redkey`.

## How it fits

- The daemon reads the keypad without grabbing it, so the volume keys keep
  working everywhere.
- It runs as the user (`systemd --user`, started with the graphical
  session), so `exec:` commands see the Wayland session.
- `rootfs/etc/udev/rules.d/71-jelly-torch.rules` gives the `video` group
  write access to the torch LED.

## Later

The settings could get a page in the shell: an Omarchy shell plugin (like
Voxtype's settings panel) with a picker for each gesture that writes this
same file. The daemon wouldn't need to change.

The `hold` gesture could open Omamobile's voice bar
(`exec:omamobile-voice start`): dictation into the app in front, a prompt for
the agent, or copy/search. A true push-to-talk (finish on release) would need a
release event in the daemon and a voice command that ends the recording; not
built.
