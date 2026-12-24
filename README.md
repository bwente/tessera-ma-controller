# Music Assistant controller

> Needs Home Assistant's **Music Assistant** integration, with your players set up there. The screen talks only to
> Home Assistant: no Music Assistant token or address goes into this plugin.

Control your Music Assistant players from a Tessera screen: the cover, the title, the artist and the time of what
plays, large keys for previous, play or pause, next and the volume, a choice of speakers, and playlists that start with
one tap. Whatever changes elsewhere (the Music Assistant app, a voice assistant, another screen) shows here too.

## Set up

1. In Home Assistant, add the **Music Assistant** integration (Settings, Devices and services) if you have not, and
   check that your players show up as `media_player` entities.
2. In Tessera, go to **Plugins**, **Add with a link**, and paste
   `https://github.com/bwente/tessera-ma-controller`.
   To try a branch before it is merged, choose **Test a branch** in the same dialog and name it.
3. Add the plugin to a screen. The screen builds once.
4. In **Layout**, place the **Music Assistant player** tile from the library's Plugins group, at 3x2 or larger for
   the full set of keys.
5. In the inspector, choose its player. When a speaker is in the list twice, one is its own integration's and the other
   is Music Assistant's: choose Music Assistant's, since only that one starts playlists. If you chose the other, a
   playlist does not start and the tile says "Not Music Assistant". Under **More players**, add up to five more to switch between.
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
  not support, and the volume of a player that reports none, are faded and do nothing.
- **Playlists.** `music_assistant.play_media` on the chosen player, with the URI as `media_id`, the type read from the
  URI (`library://playlist/1` is a playlist), and `enqueue: replace`.
- **Choosing a player.** One player: no selector. More: a selector above the title lists the available ones (tap it,
  then a player). The choice stays while the screen runs, also when the page changes. Until you choose, the tile is on
  its first player, or on the first available one while that has not been there yet since the screen started.
- **Where a playlist tile plays.** On its own player when it has one, else on the player last chosen on a controller of
  the same screen. Until you choose one after a start, it plays on the controller's player; with controllers on
  different players it asks you to choose one. With several rooms on one screen, give each playlist tile its player.
- **What the tile says.** No player chosen yet; reconnecting (every player went unavailable less than 90 seconds ago,
  as when Music Assistant or Home Assistant restarts); no players available (longer than that); the chosen player not
  found (renamed or removed in Home Assistant); the chosen player unavailable while others are not; off; nothing
  playing; and for a few seconds, a key or playlist that could not be sent or a playlist that did not
  start within 15 seconds.
- **A player that goes away** stays chosen: the tile says so and sends nothing, rather than playing on another
  speaker. Choose another one yourself, or wait for it to come back.

## Limits

- A tile names its players: the one it belongs to and up to five more. Home Assistant gives a plugin the entities
  chosen in the editor, not a list of every player.
- Only the tile's own player shows its cover; the others show the icon of a speaker. Tessera paints a plugin tile's
  cover only for its own entity.
- Playlists show an icon, not their artwork: Music Assistant's images are on your network, and a plugin may show
  pictures only from Home Assistant or the internet.
- The chosen player is kept while the screen runs; after a restart the tile starts on its first player again.
- Touch only: Tessera screens have no keyboard or mouse. The keys are at least 9 to 10 mm across, as Tessera's own.

## Good to know

- The shuffle key shows where six keys of 9 mm fit side by side (a 3x2 tile on most screens, the whole page on the
  CYD).
- On a 2x1 tile there is room for play only (or previous, play and next on a wide one); the volume keys and the
  playlist row need a taller tile. A tap on the words opens the players or the playlists.
- If Tessera's link to Home Assistant drops, the screen shows that itself; the tile keeps the last state until it is
  back, and then shows the players as they are.
- The time counts on from Home Assistant's last report while a track plays.
- A screen remembers the chosen player for up to four controller tiles; a fifth works, but starts on its first
  player and has no players or playlists card.
- Uses nothing outside your home: no internet service.

## Boards tried

- On Tessera's screen bench (`tools/preview.py --strict`, no warnings): the CYD (320x240, no pictures), the Guition
  4-inch (480x480), the Waveshare 4.3-inch in portrait and the 10-inch JC8012P4A1. The tile lays itself out from its
  size, so it fills its place on each of them, small or large.
- On a real screen: the Guition 4-inch panel, with Home Assistant and Music Assistant (playback, keys, covers and
  playlists).

## Development

The selection, status and playlist logic is in `components/ma_controller/logic.h`, with tests that need only `g++`:

```sh
g++ -std=c++17 -Wall -Wextra -Werror -Icomponents test/logic_test.cpp -o logic-test && ./logic-test
```

Tessera's own check and bench come from the plugins repository (`AGENTS.md` says how).

## Privacy

The plugin sends nothing anywhere but your own Home Assistant, through Tessera's app.
