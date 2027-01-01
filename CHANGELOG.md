# Changelog

## 0.2.0
- Full-bleed takeover layout when the controller is the whole page: the cover fills the glass behind the top bar and
  page dots, with dark scrims, a player selector, favourite heart, title/artist, draggable seek bar, mute key and
  draggable volume slider, playlist row and shuffle / previous / play / next / repeat keys. The compact card layout
  stays when takeover is off or the tile is not the whole page.
- Repeat cycles off, all and one (`Wish::REPEAT`); the Players card adds a queue key per row that transfers the
  queue to that player (`music_assistant.transfer_queue`) and a +/− key to add or remove the player to/from the tile's
  own group player (`media_player.join` / `media_player.unjoin`).
- Idle album art: `art_after` seconds without a touch while the tile's own player is playing presses the screen's
  Sleep button (`sleep_button`) so Tessera's screensaver shows the full-screen cover. Off by default (0).
- Library browser: the **Browse** key on the takeover layout opens a card with Music Assistant's library (lists,
  albums, artists, tracks and radio), a favourites heart to filter the list, previous/next pages, and a tap on a row
  plays it on the selected player. It asks Home Assistant `music_assistant.get_library` through the app and finds the
  Music Assistant config entry once with `config_entries/get`.

## 0.1.1
- A playlist tile without a player of its own no longer changes rooms by itself: it plays on the player a person last
  chose on a controller. Before anyone chose, it plays on the controller's player, and asks you to choose when the
  screen has controllers on different players.
- A controller that started on another speaker because its own was not there goes back to its own once that is
  available. A player you chose stays chosen.
- A faded key does nothing when tapped. Volume + and - on a player that is off no longer set a very low volume.
- Playing the album or playlist that is on already no longer says that it did not start.
- A playlist sent to a player that is not Music Assistant's now says "Not Music Assistant".
- Less memory for each controller, which matters most on the CYD, and the memory the editor counts is now the real use.

## 0.1.0
- First version: a Music Assistant player tile (cover, title, artist, time, shuffle, previous, play or pause, next,
  volume, a choice of up to six players, up to four playlists with an icon from a list) and a one-tap playlist tile, through Home Assistant's Music
  Assistant integration.
- The cover follows a new track at once: each track gets its own picture key, since Tessera keeps a plugin's picture by
  its address and `cover:<entity>` stays the same from one track to the next.
