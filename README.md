# pdwmbar

A GTK4 bar for [pdwm](https://github.com/r0-zero/pdwm), in three parts like pdwm's own bar:

- **left:** phyOS logo, tags, layout, workspace profiles, settings
- **center:** icon and title of the monitor's focused window
- **right:** tray icons and the status blocks

It runs the same status blocks as dwmblocks, from the same files, so `pOS-make-bar` and the
physettings bar page keep working. Every block runs on its own, so a slow one (weather, crypto)
never holds the others back, and there is no 50 character limit any more.

## Build

Arch packages: `gtk4 json-glib libx11 libxext` (and `base-devel`); `libpulse` (for `pactl`) lets
the volume block follow volume changes.

```sh
make
sudo make install          # /usr/bin/pdwmbar
make test                  # block config parser, no X needed
make check-x               # runs the bar on Xvfb against a fake pdwm (xorg-server-xvfb, xdotool, xorg-xprop, xorg-xwininfo, imagemagick)
```

pdwmbar needs a pdwm with external bar support (pdwm's `phyos/pdwmbar` branch or later): pdwm
then hides its own bar, reserves the space and starts `pdwmbar` instead of `dwmblocks`. With an
older pdwm both bars would show.

## How it talks to pdwm

pdwmbar is an X11 dock window (`_NET_WM_WINDOW_TYPE_DOCK` with `_NET_WM_STRUT_PARTIAL`), one per
monitor. Everything it shows comes from pdwm's IPC socket (`$XDG_RUNTIME_DIR/pdwm.sock`): it
subscribes to the `monitor`, `focus`, `title`, `manage` and `unmanage` events and sends `view`,
`toggleview`, `shiftview`, `setlayout` and `cyclelayout`. When pdwm restarts, pdwmbar connects again.

## Mouse

| Where | Left | Middle | Right | Wheel |
| --- | --- | --- | --- | --- |
| tag | view it | move the focused window there | add/remove it from the view | next/previous tag |
| layout | next layout | | pick from a list | next/previous |
| profiles | list: click to restore; a row's icons save over, rename or delete it; or name a new one | | | |
| block | `BLOCK_BUTTON=1` | `2` | `3` | `4` / `5` |
| tray icon | activate | secondary | menu | scroll |

## Status blocks

The list is `~/.config/phyos/dwmblocks/dwmblocks.cfg` (`@include "statusbar/<name>.cfg"` lines)
and is read again when it changes. A block file that is not in that `statusbar` folder is read from
the ones phyOS ships in `/usr/share/phyos/dwmblocks/statusbar`; a file of your own with the same
name wins. A block runs every `interval` seconds and when
`pkill -RTMIN+<signal> pdwmbar` arrives. pdwm sets `STATUSBAR=pdwmbar` for the programs it starts,
so scripts that run `pkill -RTMIN+N "${STATUSBAR:-dwmblocks}"` work unchanged.

The volume block follows the sound server by itself: pdwmbar listens to PulseAudio events
(`pactl subscribe`, which pipewire-pulse answers too) and runs every block with `audio = true;` again
when the default output's volume or mute changes, or another output becomes the default. So
pavucontrol, headphones, a program's own volume keys and old `keys` files that still signal
dwmblocks all show at once. A change of sink that is only "idle" or "running" does not run it.
`pOS-volume` gets `audio = true;` when it sets nothing; `audio = false;` turns it off for one block,
`audio-watch=false` in pdwmbar.conf for all of them. This needs `pactl` (the `libpulse` package).

A block may set `critical = N;`: an output like `15%` at or below N turns red. `pOS-battery` gets
20 when it sets nothing.

## Workspace profiles

The profile button lists `pdwm-layout` profiles (the login one is marked), restores one with a
click and saves the open windows into a new or an existing profile. Each row's pencil renames
the profile in place (Enter saves, Escape cancels) and its trash icon deletes it after asking. It
shows the profile you used last.

## Tray

Both kinds of tray icons show in the right island:

- **StatusNotifierItem** (Telegram, Discord, Steam, KeePassXC...): pdwmbar is the
  `org.kde.StatusNotifierWatcher`; right click opens their menu.
- **The old X tray** (XEmbed: nm-applet, pasystray, blueman, anything with GtkStatusIcon):
  GTK4 cannot embed X windows, so pdwmbar owns `_NET_SYSTEM_TRAY_S0` itself and holds the icons in
  a small X window over its tray. Only the first monitor's bar has them. pdwm hands its tray over
  while pdwmbar runs and takes the icons back when pdwmbar goes away.

## Settings

`~/.config/phyos/pdwmbar/pdwmbar.conf`, see `/usr/share/pdwmbar/pdwmbar.conf`:

```ini
[bar]
height=36
margin-x=12
margin-top=8
title=true
tray=true
profiles=true
empty-tags=false
settings-command=physettings-gtk
audio-watch=true
```

The look is CSS. Put your own rules in `~/.config/phyos/pdwmbar/style.css`; they are read again
when the file changes. The built-in style is in `data/style.css`. Islands are `.island.left`,
`.island.center` and `.island.right`; blocks are `.block` and `.block-<name>`
(e.g. `.block-pOS-battery`); tags are `.tag` with `.selected`, `.occupied` and `.urgent`.

With picom running, the space around the islands is see-through. Without a compositor the
window is cut to the shape of the three islands (X Shape), so the gaps still show what is
behind, the way pdwm's own bar uses three windows. The cut uses a 12px corner radius, the one
in the built-in style. pdwmbar looks for the compositor every two seconds, so picom may start
or stop at any time.

`PDWMBAR_DEBUG=1 pdwmbar` prints the window depth, whether a compositor is seen, the renderer,
who holds the old X tray and how many tray icons there are.
