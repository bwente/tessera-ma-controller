# Changelog

## 0.1.0
- First version: a Music Assistant player tile (cover, title, artist, time, shuffle, previous, play or pause, next,
  volume, a choice of up to six players, up to four playlists with an icon from a list) and a one-tap playlist tile, through Home Assistant's Music
  Assistant integration.
- The cover follows a new track at once: each track gets its own picture key, since Tessera keeps a plugin's picture by
  its address and `cover:<entity>` stays the same from one track to the next.
