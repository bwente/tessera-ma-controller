#pragma once
// The controller's decisions, apart from drawing: which players a tile offers, which one it acts on, what it says
// about them, the time of a track, the playlists a person typed and the action that plays one. Nothing here touches
// LVGL, ArduinoJson or the plugin API, so test/logic_test.cpp builds it on a computer.
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>

namespace esphome::ma_controller::logic {

constexpr int MAX_PLAYERS = 6;        // the tile's own player and five more (options player_2 .. player_6)
constexpr int MAX_PLAYLISTS = 4;      // the controller's playlist slots (options playlist_1_* .. playlist_4_*)
constexpr int ENTITY_LEN = 96, NAME_LEN = 48, TEXT_LEN = 96, URI_LEN = 96, LABEL_LEN = 40;
// All chosen players unavailable for less than this: Music Assistant (or Home Assistant's link to it) is coming back.
constexpr uint32_t RECONNECT_GRACE_S = 90;
// A playlist that has not started on its player after this long did not start.
constexpr uint32_t START_TIMEOUT_S = 15;
// How long a word about a command (it failed, it did not start) stays.
constexpr uint32_t NOTICE_S = 6;

// Home Assistant's MediaPlayerEntityFeature bits the keys need.
constexpr uint32_t F_PAUSE = 1, F_VOLUME_SET = 4, F_VOLUME_MUTE = 8, F_PREVIOUS = 16, F_NEXT = 32,
                   F_PLAY = 16384, F_SHUFFLE = 32768;

enum class State : uint8_t { MISSING, UNAVAILABLE, UNKNOWN, OFF, IDLE, PAUSED, PLAYING, BUFFERING };

inline State parse_state(const char *s) {
  if (!s || !*s) return State::MISSING;
  if (!strcmp(s, "playing")) return State::PLAYING;
  if (!strcmp(s, "paused")) return State::PAUSED;
  if (!strcmp(s, "buffering")) return State::BUFFERING;
  if (!strcmp(s, "idle") || !strcmp(s, "on") || !strcmp(s, "standby")) return State::IDLE;
  if (!strcmp(s, "off")) return State::OFF;
  if (!strcmp(s, "unavailable")) return State::UNAVAILABLE;
  return State::UNKNOWN;
}

inline bool reachable(State s) { return s != State::MISSING && s != State::UNAVAILABLE; }

inline void copy(char *dst, size_t size, const char *src) {
  if (!size) return;
  std::snprintf(dst, size, "%s", src ? src : "");
}

// One player as Home Assistant reports it. `configured` says a person chose it; `present` says Home Assistant sent it.
struct Player {
  char entity[ENTITY_LEN] = "";
  char name[NAME_LEN] = "";
  char title[TEXT_LEN] = "";
  char artist[TEXT_LEN] = "";
  State state = State::MISSING;
  uint32_t features = 0;
  int32_t duration = -1;       // seconds, -1 unknown
  int32_t position = -1;       // seconds at position_at, -1 unknown
  uint32_t position_at = 0;    // epoch of `position`
  int volume = -1;             // percent, -1 unknown
  bool muted = false;
  bool shuffle = false;        // Music Assistant's queue plays in shuffled order
  bool music_assistant = false;  // the entity has Music Assistant's attribute mass_player_type
};

// The players a tile was given, in the order of its options, each entity once.
struct Roster {
  Player players[MAX_PLAYERS];
  int count = 0;

  // Add a chosen entity (an empty one is skipped; a second of the same entity too). Returns its slot or -1.
  int add(const char *entity) {
    if (!entity || !*entity) return -1;
    for (int i = 0; i < count; ++i)
      if (!strcmp(players[i].entity, entity)) return i;
    if (count >= MAX_PLAYERS) return -1;
    Player &p = players[count];
    p = Player();
    copy(p.entity, sizeof(p.entity), entity);
    return count++;
  }
  int find(const char *entity) const {
    if (!entity || !*entity) return -1;
    for (int i = 0; i < count; ++i)
      if (!strcmp(players[i].entity, entity)) return i;
    return -1;
  }
  int available() const {
    int n = 0;
    for (int i = 0; i < count; ++i) n += reachable(players[i].state) ? 1 : 0;
    return n;
  }
};

// The selector: a tile always names its players (Home Assistant
// gives a plugin no list of every player), so "none configured" is a tile that has no player yet. One player: no
// selector. Several: the selector lists the configured players that are available.
inline bool selector_shown(const Roster &r) { return r.count > 1; }

// The entries a selector lists, as slots: the configured players that are available, plus the one acted on even when it
// is not (so a person sees it is gone and can move away from it).
inline int selector_slots(const Roster &r, int selected, int *out) {
  int n = 0;
  for (int i = 0; i < r.count; ++i)
    if (reachable(r.players[i].state) || i == selected) out[n++] = i;
  return n;
}

// Which player a tile acts on, and why: the one a person chose, or, while nobody chose, the one the tile took itself.
// The two are kept apart, so a player the tile fell back on never counts as a choice.
struct Choice {
  char chosen[ENTITY_LEN] = "";     // the player a person chose on this tile, "" for none
  char automatic[ENTITY_LEN] = "";  // the player the tile took by itself, "" until one was available
};

// The slot of the player a tile acts on, -1 for a tile with no player. A person's choice that is still configured stays,
// even while it is unavailable: the tile says so and sends nothing, rather than playing on another speaker. Without a
// choice it is the tile's first player; while that one has not been available yet, the first available one, until the
// first player is there. A player the tile took stays while it is away, as a choice does.
inline int resolve_selection(const Roster &r, Choice &c) {
  const int kept = r.find(c.chosen);
  if (kept >= 0) return kept;
  if (!r.count) return -1;
  int slot = r.find(c.automatic);
  if (reachable(r.players[0].state)) slot = 0;
  for (int i = 0; slot < 0 && i < r.count; ++i)
    if (reachable(r.players[i].state)) slot = i;
  if (slot < 0) return 0;   // none was available yet: nothing to keep
  copy(c.automatic, sizeof(c.automatic), r.players[slot].entity);
  return slot;
}

// The player a playlist tile without one of its own plays on: the last one a person chose on any controller. Before
// anyone chose, the one player the controllers act on; "" when they act on different ones, since a guess may be the
// wrong room. `acting` is each controller's player now ("" for none).
inline const char *shared_target(const char *last_chosen, const char *const *acting, int count) {
  if (last_chosen && *last_chosen) return last_chosen;
  const char *only = "";
  for (int i = 0; i < count; ++i) {
    if (!acting[i] || !*acting[i]) continue;
    if (*only && strcmp(only, acting[i]) != 0) return "";
    only = acting[i];
  }
  return only;
}

// What the tile says, from the most to the least serious.
enum class Status : uint8_t {
  NO_PLAYER,           // no player chosen in the editor
  RECONNECTING,        // every chosen player unavailable, for less than RECONNECT_GRACE_S
  NONE_AVAILABLE,      // every chosen player unavailable or gone for longer: Music Assistant is down, or none is on
  PLAYER_MISSING,      // the chosen player is not in Home Assistant (renamed or removed)
  PLAYER_UNAVAILABLE,  // the chosen player is unavailable; others are not
  OFF,
  IDLE,                // on, nothing playing
  PAUSED,
  PLAYING,
};

// `down_since`: when every chosen player became unreachable (0 while one is reachable); `now`: the screen's clock.
inline Status classify(const Roster &r, int selected, uint32_t down_since, uint32_t now) {
  if (r.count == 0 || selected < 0) return Status::NO_PLAYER;
  if (r.available() == 0) {
    if (down_since && now >= down_since && now - down_since < RECONNECT_GRACE_S) return Status::RECONNECTING;
    if (!down_since || !now) return Status::RECONNECTING;   // the clock is not set yet: give it the benefit of doubt
    return Status::NONE_AVAILABLE;
  }
  const Player &p = r.players[selected];
  switch (p.state) {
    case State::MISSING: return Status::PLAYER_MISSING;
    case State::UNAVAILABLE: return Status::PLAYER_UNAVAILABLE;
    case State::OFF: return Status::OFF;
    case State::PLAYING:
    case State::BUFFERING: return Status::PLAYING;
    case State::PAUSED: return Status::PAUSED;
    default: return p.title[0] ? Status::PAUSED : Status::IDLE;
  }
}

// Commands go only to a player that is there: never to a missing or unavailable one, never while reconnecting.
inline bool can_command(Status s) {
  return s == Status::OFF || s == Status::IDLE || s == Status::PAUSED || s == Status::PLAYING;
}

enum KeyId : uint8_t { PREVIOUS, PLAY, NEXT, VOL_DOWN, VOL_UP, SHUFFLE, KEYS };

// Whether the volume keys take the sound back first: a muted player that can be unmuted.
inline bool unmutes(const Player &p) { return p.muted && (p.features & F_VOLUME_MUTE); }

// Whether a key does something now: the player takes commands and supports what the key sends. What shows as faded and
// what a tap does both come from here. A volume needs a known one to step from (a player that is off reports none).
inline bool key_enabled(KeyId key, Status s, const Player &p) {
  if (!can_command(s)) return false;
  switch (key) {
    case PREVIOUS: return p.features & F_PREVIOUS;
    case PLAY: return p.features & (F_PLAY | F_PAUSE);
    case NEXT: return p.features & F_NEXT;
    case VOL_DOWN:
    case VOL_UP: return unmutes(p) || ((p.features & F_VOLUME_SET) && p.volume >= 0);
    case SHUFFLE: return p.features & F_SHUFFLE;
    default: return false;
  }
}

// Seconds played, counted on from Home Assistant's last report while it plays; -1 when unknown.
inline int32_t elapsed(const Player &p, uint32_t now) {
  if (p.position < 0) return -1;
  int64_t at = p.position;
  if (p.state == State::PLAYING && p.position_at && now > p.position_at) at += now - p.position_at;
  if (p.duration > 0 && at > p.duration) at = p.duration;
  return static_cast<int32_t>(at);
}

// "3:07", "1:02:09"; "" for an unknown time.
inline void duration_text(int32_t seconds, char *out, size_t size) {
  if (seconds < 0) {
    copy(out, size, "");
    return;
  }
  const int h = seconds / 3600, m = (seconds / 60) % 60, s = seconds % 60;
  if (h)
    std::snprintf(out, size, "%d:%02d:%02d", h, m, s);
  else
    std::snprintf(out, size, "%d:%02d", m, s);
}

// The next volume of a step: percent, kept from 0 to 100.
inline int step_volume(int volume, int direction, int step) {
  int v = (volume < 0 ? 0 : volume) + direction * step;
  return v < 0 ? 0 : (v > 100 ? 100 : v);
}

// ---- the cover of a new track ----

// Tessera knows a plugin tile's picture by its places and their addresses. `cover:<entity>` is the same address from one
// track to the next, so the screen would go on showing the cover it has. Each new track therefore gets the place a few
// pixels smaller than the last (an inset of 0 to 3 px in width and in height): another key, so the screen asks for the
// cover of now.
inline uint32_t track_mark(const Player &p) {
  uint32_t h = 2166136261u;
  auto mix = [&h](const char *s) {
    for (; *s; ++s) h = (h ^ static_cast<uint8_t>(*s)) * 16777619u;
    h = (h ^ 0x1f) * 16777619u;
  };
  mix(p.entity);
  mix(p.title);
  mix(p.artist);
  const uint32_t d = static_cast<uint32_t>(p.duration);
  for (int i = 0; i < 4; ++i) h = (h ^ ((d >> (8 * i)) & 0xff)) * 16777619u;
  return h ? h : 1;  // 0 is "no track yet"
}
constexpr uint8_t INSETS = 16;
// The inset of a new track: never the last one's, so two tracks in a row never share a key.
inline uint8_t next_inset(uint8_t last, uint32_t mark) {
  return static_cast<uint8_t>((last + 1 + mark % (INSETS - 1)) % INSETS);
}
inline int inset_w(uint8_t inset) { return inset & 3; }
inline int inset_h(uint8_t inset) { return inset >> 2; }

// ---- playlists ----

// Icons a playlist may take, by name (Tessera's set: screen_manager/app/tile_icons.py). An unknown name is the
// playlist icon.
struct NamedIcon {
  const char *name;
  uint32_t code;
};
constexpr NamedIcon ICONS[] = {
    {"playlist", 0xF0CB8}, {"playlist-music", 0xF0CB8}, {"playlist-play", 0xF0411}, {"music", 0xF075A},
    {"music-note", 0xF0387}, {"album", 0xF0025},          {"artist", 0xF0803},       {"account-music", 0xF0803},
    {"radio", 0xF0439},     {"podcast", 0xF0994},        {"heart", 0xF02D1},        {"star", 0xF04CE},
    {"headphones", 0xF02CB}, {"party", 0xF1056},         {"party-popper", 0xF1056}, {"night", 0xF0594},
    {"weather-night", 0xF0594}, {"run", 0xF070E},        {"speaker", 0xF04C3},
};
constexpr uint32_t ICON_PLAYLIST = 0xF0CB8;

inline uint32_t icon_named(const char *name) {
  if (!name || !*name) return ICON_PLAYLIST;
  for (const auto &i : ICONS)
    if (!strcmp(i.name, name)) return i.code;
  return ICON_PLAYLIST;
}

struct Playlist {
  char label[LABEL_LEN] = "";
  char uri[URI_LEN] = "";
  uint32_t icon = ICON_PLAYLIST;
};

// Trim spaces at both ends of [b, e) and copy it.
inline void trimmed(const char *b, const char *e, char *out, size_t size) {
  while (b < e && (*b == ' ' || *b == '\t')) ++b;
  while (e > b && (e[-1] == ' ' || e[-1] == '\t')) --e;
  const size_t n = static_cast<size_t>(e - b) < size - 1 ? static_cast<size_t>(e - b) : size - 1;
  memcpy(out, b, n);
  out[n] = 0;
}

// A line of the option `playlists`: "Label | uri | icon", or "Label | uri", or a bare uri. False for a line without a
// Music Assistant URI (scheme://...). A missing label is the uri's last part.
inline bool parse_playlist(const char *line, Playlist &out) {
  out = Playlist();
  if (!line) return false;
  const char *parts[3] = {line, nullptr, nullptr};
  int n = 1;
  for (const char *c = line; *c && n < 3; ++c)
    if (*c == '|') parts[n++] = c + 1;
  const char *end = line + strlen(line);
  char fields[3][URI_LEN] = {"", "", ""};
  for (int i = 0; i < n; ++i) {
    const char *stop = i + 1 < n ? parts[i + 1] - 1 : end;
    trimmed(parts[i], stop, fields[i], sizeof(fields[i]));
  }
  const char *uri = n == 1 ? fields[0] : fields[1];
  if (!strstr(uri, "://") || strstr(uri, "://") == uri) return false;
  copy(out.uri, sizeof(out.uri), uri);
  if (n >= 2 && fields[0][0]) {
    copy(out.label, sizeof(out.label), fields[0]);
  } else {
    const char *slash = strrchr(uri, '/');
    copy(out.label, sizeof(out.label), slash && slash[1] ? slash + 1 : uri);
  }
  out.icon = icon_named(n == 3 ? fields[2] : "");
  return true;
}

// Music Assistant's media type of a URI (library://playlist/1 -> playlist), "" when the URI does not say; then
// music_assistant.play_media works it out itself.
inline const char *media_type_of(const char *uri) {
  static const char *const KINDS[] = {"playlist", "album", "artist", "track", "radio", "podcast", "audiobook", "folder"};
  const char *rest = uri ? strstr(uri, "://") : nullptr;
  if (!rest) return "";
  rest += 3;
  for (const char *k : KINDS) {
    const size_t n = strlen(k);
    if (!strncmp(rest, k, n) && rest[n] == '/') return k;
  }
  return "";
}

// The action that plays a playlist: music_assistant.play_media on `entity`, with these fields.
struct PlayRequest {
  const char *service = "music_assistant.play_media";
  char entity[ENTITY_LEN] = "";
  char media_id[URI_LEN] = "";
  const char *media_type = "";
  const char *enqueue = "replace";
};

// False when there is no player to play on: the action is not sent.
inline bool play_request(const Playlist &p, const char *entity, PlayRequest &out) {
  out = PlayRequest();
  if (!entity || !*entity || !p.uri[0]) return false;
  copy(out.entity, sizeof(out.entity), entity);
  copy(out.media_id, sizeof(out.media_id), p.uri);
  out.media_type = media_type_of(p.uri);
  return true;
}

// ---- the party's join link ----

// Music Assistant's party plugin makes a link guests open to add songs. Home Assistant has it in an entity the person
// sets up (README.md, "Party mode"): the link while guests may join, "off" while they may not.
constexpr int LINK_LEN = 160;   // the app cuts an entity's state at 160 bytes

enum class Party : uint8_t {
  NOT_SET,      // no entity chosen in the editor
  UNAVAILABLE,  // Home Assistant has no value for it: Music Assistant is away
  INVALID,      // a value that is no link, or one cut short
  OFF,
  ON,
};

// What the entity's state says; `link` gets the address, "" unless the party is on. `state` nullptr: not sent.
inline Party parse_party(const char *state, char (&link)[LINK_LEN]) {
  link[0] = 0;
  if (!state || !strcmp(state, "unavailable")) return Party::UNAVAILABLE;
  for (const char *off : {"", "off", "unknown", "None", "none", "null"})
    if (!strcmp(state, off)) return Party::OFF;
  if (strncmp(state, "http://", 7) != 0 && strncmp(state, "https://", 8) != 0) return Party::INVALID;
  const size_t n = strlen(state);
  if (n >= sizeof(link)) return Party::INVALID;
  // A cut text ends in an ellipsis, which is not ASCII: half a link would only send guests nowhere.
  for (size_t i = 0; i < n; ++i)
    if (state[i] <= ' ' || state[i] > '~') return Party::INVALID;
  copy(link, sizeof(link), state);
  return Party::ON;
}

// Pixels of one module of the QR code of `length` bytes in a square of `side` pixels, as LVGL draws it (error
// correction M, the smallest version that holds the text); 0 when it does not fit.
inline int qr_module_px(size_t length, int side) {
  constexpr int BYTES[] = {14, 26, 42, 62, 84, 106, 122, 152, 180};   // versions 1 to 9
  for (int v = 0; v < 9; ++v)
    if (length <= static_cast<size_t>(BYTES[v])) return side > 0 ? side / (21 + 4 * v) : 0;
  return 0;
}
// A module of one pixel is too fine for a phone's camera.
constexpr int QR_MIN_MODULE_PX = 2;

// ---- a command on its way ----

// A playlist sent to a player waits until that player plays it; after START_TIMEOUT_S it did not start.
struct Pending {
  bool active = false;
  char entity[ENTITY_LEN] = "";
  char before[TEXT_LEN] = "";   // the title before the request
  bool was_playing = false;     // it played already before the request
  uint32_t since = 0;
};

enum class Outcome : uint8_t { WAITING, STARTED, FAILED };

inline void start_pending(Pending &w, const Player &p, uint32_t now) {
  w.active = true;
  copy(w.entity, sizeof(w.entity), p.entity);
  copy(w.before, sizeof(w.before), p.title);
  w.was_playing = p.state == State::PLAYING || p.state == State::BUFFERING;
  w.since = now;
}

// Whether a player that plays now plays what was asked: another title, a player that was silent before, or the same
// title from its beginning (an album played again starts with the track that was on).
inline bool started(const Pending &w, const Player &p, uint32_t now) {
  if (p.state != State::PLAYING && p.state != State::BUFFERING) return false;
  if (!w.was_playing || strcmp(p.title, w.before) != 0) return true;
  const int32_t at = elapsed(p, now);
  return at >= 0 && now >= w.since && static_cast<uint32_t>(at) <= now - w.since;
}

inline Outcome check_pending(const Pending &w, const Player *p, uint32_t now) {
  if (!w.active) return Outcome::STARTED;
  if (p && strcmp(p->entity, w.entity) == 0 && started(w, *p, now)) return Outcome::STARTED;
  if (w.since && now >= w.since + START_TIMEOUT_S) return Outcome::FAILED;
  if (p && strcmp(p->entity, w.entity) == 0 && !reachable(p->state)) return Outcome::FAILED;
  return Outcome::WAITING;
}

// The words for a playlist that did not start, as a key of the translations. A speaker often has an entity of its own
// integration beside Music Assistant's, by the same name: that one never plays a playlist, so say which mistake it is.
inline const char *failure_key(const Player *p) {
  return p && reachable(p->state) && !p->music_assistant ? "not_music_assistant" : "not_started";
}

}  // namespace esphome::ma_controller::logic
