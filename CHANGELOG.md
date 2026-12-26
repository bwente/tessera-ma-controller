# Changelog

## 0.2.0
- A new tile, Music Assistant party: while Music Assistant's party mode lets guests in, it shows the QR code they scan
  to add songs. A tap shows the code larger. When guest access is off, the tile says so.
- It needs a sensor in Home Assistant that holds the party's link, since Home Assistant's Music Assistant integration
  has none: "Party mode" in the README has the lines to paste.
- The CYD and other boards with 4 MB of flash have no QR code in their firmware; there the tile only says whether the
  party is on.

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
