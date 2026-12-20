# Music Assistant controller

> Needs Home Assistant's **Music Assistant** integration, with your players set up there. The screen talks only to
> Home Assistant: no Music Assistant token or address goes into this plugin.

Control your Music Assistant players from a Tessera screen: the cover, the title, the artist and the time of what
plays, large keys for previous, play or pause, next and the volume, a choice of speakers, and playlists that start with
one tap. Whatever changes elsewhere (the Music Assistant app, a voice assistant, another screen) shows here too.

It is the Tessera version of [MMM-MusicAssistant-Controller](https://github.com/bwente/MMM-MusicAssistant-Controller),
a MagicMirror module, and behaves the same way where Tessera allows it.

## Set up

1. In Home Assistant, add the **Music Assistant** integration (Settings, Devices and services) if you have not, and
   check that your players show up as `media_player` entities.
2. In Tessera, go to **Plugins**, **Add with a link**, and paste
   `https://github.com/bwente/tessera-ma-controller`.
   To try a branch before it is merged, choose **Test a branch** in the same dialog and name it.
3. Add the plugin to a screen. The screen builds once.
4. In **Layout**, place the **Music Assistant player** tile from the library's Plugins group, at 3x2 or larger for
   the full set of keys.
5. In the inspector, choose its player. Under **More players**, add up to five more to switch between.
6. Optional: under **Playlist 1** to **Playlist 4**, give each playlist a label, its Music Assistant URI and an icon
   from the list (below).
7. Optional: place **Music Assistant playlist** tiles for the playlists you start most, each with a label, a URI and
   an icon, and a player of its own or none.

## Example configuration

A controller tile with three players and four playlists, in the inspector:

| Option | Value |
| --- | --- |
| Entity | `media_player.living_room` |
| Player 2 | `media_player.kitchen` |
| Player 3 | `media_player.office` |
| Playlist 1 | Label `Focus`, URI `library://playlist/1`, icon Heart |
| Playlist 2 | Label `Relax`, URI `library://playlist/2`, icon Night |
| Playlist 3 | Label `Party`, URI `library://playlist/4`, icon Party |
| Playlist 4 | Label `Radio`, URI `library://radio/5`, icon Radio |
| Volume step | `5` |

The entities and playlist numbers are examples: use your own. To find a URI, open the item in Music Assistant and use
its menu (Copy URI), or read it from the address bar of Music Assistant's web app. The icon is a list to pick from:
Playlist, Album, Artist, Radio, Podcast, Music, Heart, Star, Headphones, Party, Night and Running. For more than four
playlists, place **Music Assistant playlist** tiles.

## How it works

- **Connection.** Tessera's app keeps the authenticated link to Home Assistant; the screen gets the players' states
  from it and sends actions back. Home Assistant's Music Assistant integration keeps its own link to Music Assistant
  and reconnects by itself. So there is no WebSocket, token or proxy to set up in this plugin.
- **Keys.** Shuffle goes as `media_player.shuffle_set`: it is Music Assistant's queue setting, so it applies to
  whatever plays on that player, a playlist started here too, and the key lights while it is on. Play and pause go as
  `media_player.media_play_pause`, the volume as `media_player.volume_set` (a muted
  player is unmuted first), previous and next as `media_player.media_previous_track` and `media_next_track`. Play,
  pause, shuffle and the volume show at once, and Tessera puts the old value back if Home Assistant refuses. Keys a player does
  not support are faded.
- **Playlists.** `music_assistant.play_media` on the chosen player, with the URI as `media_id`, the type read from the
  URI (`library://playlist/1` is a playlist), and `enqueue: replace`.
- **Choosing a player.** One player: no selector. More: a selector above the title lists the available ones (tap it,
  then a player). The choice stays while the screen runs, also when the page changes. A playlist tile without a
  player of its own plays on the player last chosen on a controller of the same screen.
- **What the tile says.** No player chosen yet; reconnecting (every player went unavailable less than 90 seconds ago,
  as when Music Assistant or Home Assistant restarts); no players available (longer than that); the chosen player not
  found (renamed or removed in Home Assistant); the chosen player unavailable while others are not; off; nothing
  playing; and for a few seconds, a key or playlist that could not be sent or a playlist that did not
  start within 15 seconds.
- **A player that goes away** stays chosen: the tile says so and sends nothing, rather than playing on another
  speaker. Choose another one yourself, or wait for it to come back.

## Differences from the MagicMirror module

| MagicMirror module | This plugin | Why |
| --- | --- | --- |
| Connects to Music Assistant's `/ws` with a token | Uses Home Assistant's Music Assistant integration | A Tessera plugin opens no connection of its own; Home Assistant is its backend. |
| With no players configured, lists all of Music Assistant's players | A tile always names its players (up to six) | A plugin gets the entities chosen in the editor, not a list of every player. |
| Player IDs are Music Assistant's | Players are Home Assistant entities (`media_player.kitchen`) | The same players, named the way Home Assistant names them. |
| The choice is kept in the browser | The choice is kept while the screen runs | A restart of the screen goes back to the first available player. |
| Covers for every player | The cover of the tile's own player only; the icon of a speaker for the others | Tessera paints a plugin tile's cover only for the tile's own entity. |
| Playlist artwork | Playlist icons | Music Assistant's images are on your network, and a plugin may only show pictures from Home Assistant or the internet. |
| Keyboard and mouse, visible focus | Touch | Tessera screens are touch screens; the keys are at least 9 to 10 mm across, as Tessera's own. |

## Good to know

- The shuffle key shows where six keys of 9 mm fit side by side (a 3x2 tile on most screens, the whole page on the
  CYD).
- On a 2x1 tile there is room for play only (or previous, play and next on a wide one); the volume keys and the
  playlist row need a taller tile. A tap on the words opens the players or the playlists.
- If Tessera's link to Home Assistant drops, the screen shows that itself; the tile keeps the last state until it is
  back, and then shows the players as they are.
- The time counts on from Home Assistant's last report while a track plays.
- A screen remembers the chosen player for up to four controller tiles; a fifth works, but starts on its first
  available player and has no players or playlists card.
- Uses nothing outside your home: no internet service.

## Development

The selection, status and playlist logic is in `components/ma_controller/logic.h`, with tests that need only `g++`:

```sh
g++ -std=c++17 -Wall -Wextra -Werror -Icomponents test/logic_test.cpp -o logic-test && ./logic-test
```

Tessera's own check and bench come from the plugins repository (`AGENTS.md` says how).

## Privacy

The plugin sends nothing anywhere but your own Home Assistant, through Tessera's app.
