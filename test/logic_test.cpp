// Tests of the controller's decisions (components/ma_controller/logic.h), on a computer, with mocked Home Assistant
// reports. Build and run from the repository's root:
//   g++ -std=c++17 -Wall -Wextra -Werror -Icomponents test/logic_test.cpp -o logic-test && ./logic-test
#include "ma_controller/logic.h"
#include <cstdio>
#include <cstring>

using namespace esphome::ma_controller::logic;

static int failures = 0, checks = 0;
#define CHECK(cond)                                                         \
  do {                                                                      \
    ++checks;                                                               \
    if (!(cond)) {                                                          \
      ++failures;                                                           \
      std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);           \
    }                                                                       \
  } while (0)

// A player as the app would report it: the entity's state and the attributes the tile reads.
static void report(Roster &r, const char *entity, const char *state, const char *title = "", int volume = 30) {
  const int i = r.find(entity);
  if (i < 0) return;
  Player &p = r.players[i];
  p.state = parse_state(state);
  copy(p.name, sizeof(p.name), entity + 13);
  copy(p.title, sizeof(p.title), title);
  p.volume = volume;
  p.features = F_PAUSE | F_PLAY | F_NEXT | F_PREVIOUS | F_VOLUME_SET;
  p.music_assistant = true;
}

static void test_player_filtering() {
  // No player chosen: the tile asks for one, no selector, nothing to act on.
  Roster none;
  none.add("");
  CHECK(none.count == 0);
  CHECK(!selector_shown(none));
  CHECK(resolve_selection(none, "") == -1);
  CHECK(classify(none, -1, 0, 1000) == Status::NO_PLAYER);

  // One player: no selector, that player.
  Roster one;
  one.add("media_player.kitchen");
  report(one, "media_player.kitchen", "idle");
  CHECK(!selector_shown(one));
  CHECK(resolve_selection(one, "") == 0);

  // Several: the selector lists the available ones only; duplicates and empty options are left out.
  Roster many;
  many.add("media_player.kitchen");
  many.add("media_player.office");
  many.add("");
  many.add("media_player.kitchen");
  many.add("media_player.porch");
  CHECK(many.count == 3);
  report(many, "media_player.kitchen", "playing", "Song A");
  report(many, "media_player.office", "unavailable");
  report(many, "media_player.porch", "idle");
  CHECK(selector_shown(many));
  int slots[MAX_PLAYERS];
  int n = selector_slots(many, 0, slots);
  CHECK(n == 2 && slots[0] == 0 && slots[1] == 2);
  // The one acted on stays listed while it is unavailable, so a person sees it.
  n = selector_slots(many, 1, slots);
  CHECK(n == 3);

  // No remembered choice: the first available. A remembered one is kept, even when it is unavailable.
  CHECK(resolve_selection(many, "") == 0);
  CHECK(resolve_selection(many, "media_player.porch") == 2);
  CHECK(resolve_selection(many, "media_player.office") == 1);
  CHECK(classify(many, 1, 0, 1000) == Status::PLAYER_UNAVAILABLE);
  CHECK(!can_command(classify(many, 1, 0, 1000)));
  // A remembered player no longer configured falls back to the first available, never a removed entity.
  CHECK(resolve_selection(many, "media_player.garage") == 0);

  // First player unavailable: the first available one is chosen at the start.
  Roster first_down;
  first_down.add("media_player.kitchen");
  first_down.add("media_player.porch");
  report(first_down, "media_player.kitchen", "unavailable");
  report(first_down, "media_player.porch", "paused", "Song B");
  CHECK(resolve_selection(first_down, "") == 1);
}

static void test_missing_player_gets_no_commands() {
  Roster r;
  r.add("media_player.kitchen");
  r.add("media_player.renamed");
  report(r, "media_player.kitchen", "playing", "Song A");
  // media_player.renamed was never reported: it is missing.
  const int sel = resolve_selection(r, "media_player.renamed");
  CHECK(sel == 1);
  CHECK(classify(r, sel, 0, 1000) == Status::PLAYER_MISSING);
  CHECK(!can_command(classify(r, sel, 0, 1000)));
}

static void test_playlist_targeting() {
  Playlist p;
  CHECK(parse_playlist("Focus | library://playlist/1 | heart", p));
  CHECK(!strcmp(p.label, "Focus"));
  CHECK(!strcmp(p.uri, "library://playlist/1"));
  CHECK(p.icon == 0xF02D1);
  CHECK(!strcmp(media_type_of(p.uri), "playlist"));

  CHECK(parse_playlist("  Radio 1 |spotify://playlist/37i9dQ  ", p));
  CHECK(!strcmp(p.label, "Radio 1") && !strcmp(p.uri, "spotify://playlist/37i9dQ") && p.icon == ICON_PLAYLIST);

  CHECK(parse_playlist("library://album/42", p));
  CHECK(!strcmp(p.label, "42") && !strcmp(media_type_of(p.uri), "album"));

  CHECK(parse_playlist("Jazz | tunein://radio/s1234 | unknown-icon", p));
  CHECK(!strcmp(media_type_of(p.uri), "radio") && p.icon == ICON_PLAYLIST);

  CHECK(!parse_playlist("Focus", p));                  // no URI
  CHECK(!parse_playlist("Focus | ://nothing", p));     // no scheme
  CHECK(!parse_playlist("", p));

  CHECK(parse_playlist("Mix | library://unknownkind/3", p));
  CHECK(!strcmp(media_type_of(p.uri), ""));            // left to Music Assistant

  // The request goes to the chosen player only, with the URI as media_id and enqueue replace.
  Roster r;
  r.add("media_player.kitchen");
  r.add("media_player.porch");
  report(r, "media_player.kitchen", "playing", "Song A");
  report(r, "media_player.porch", "idle");
  const int sel = resolve_selection(r, "media_player.porch");
  parse_playlist("Focus | library://playlist/1", p);
  PlayRequest req;
  CHECK(play_request(p, r.players[sel].entity, req));
  CHECK(!strcmp(req.service, "music_assistant.play_media"));
  CHECK(!strcmp(req.entity, "media_player.porch"));
  CHECK(!strcmp(req.media_id, "library://playlist/1"));
  CHECK(!strcmp(req.media_type, "playlist"));
  CHECK(!strcmp(req.enqueue, "replace"));
  CHECK(!play_request(p, "", req));                    // no player: nothing is sent
}

static void test_external_changes_and_time() {
  Roster r;
  r.add("media_player.kitchen");
  report(r, "media_player.kitchen", "playing", "Song A");
  Player &k = r.players[0];
  k.duration = 245;
  k.position = 60;
  k.position_at = 1000;
  CHECK(classify(r, 0, 0, 1000) == Status::PLAYING);
  CHECK(elapsed(k, 1010) == 70);
  char t[16];
  duration_text(elapsed(k, 1010), t, sizeof(t));
  CHECK(!strcmp(t, "1:10"));
  duration_text(3729, t, sizeof(t));
  CHECK(!strcmp(t, "1:02:09"));
  duration_text(-1, t, sizeof(t));
  CHECK(!strcmp(t, ""));
  CHECK(elapsed(k, 2000) == 245);                      // never past the end

  // Paused in the Music Assistant app: the clock stops where Home Assistant says.
  report(r, "media_player.kitchen", "paused", "Song A");
  k.position = 75;
  k.position_at = 1015;
  CHECK(classify(r, 0, 0, 1100) == Status::PAUSED);
  CHECK(elapsed(k, 1100) == 75);

  // Another track started elsewhere: the title follows the report.
  report(r, "media_player.kitchen", "playing", "Song B");
  CHECK(!strcmp(r.players[0].title, "Song B"));

  // Stopped elsewhere: idle, and off.
  report(r, "media_player.kitchen", "idle", "");
  CHECK(classify(r, 0, 0, 1200) == Status::IDLE);
  report(r, "media_player.kitchen", "off", "");
  CHECK(classify(r, 0, 0, 1200) == Status::OFF);
  CHECK(can_command(Status::OFF));

  // Volume steps stay within 0 to 100.
  CHECK(step_volume(30, 1, 5) == 35);
  CHECK(step_volume(98, 1, 5) == 100);
  CHECK(step_volume(2, -1, 5) == 0);
  CHECK(step_volume(-1, 1, 5) == 5);
}

static void test_restart_recovery() {
  // Music Assistant (or Home Assistant's link to it) restarts: every player goes unavailable together.
  Roster r;
  r.add("media_player.kitchen");
  r.add("media_player.porch");
  report(r, "media_player.kitchen", "playing", "Song A");
  report(r, "media_player.porch", "idle");
  const uint32_t down = 5000;
  report(r, "media_player.kitchen", "unavailable");
  report(r, "media_player.porch", "unavailable");
  int sel = resolve_selection(r, "media_player.kitchen");
  CHECK(sel == 0);
  CHECK(classify(r, sel, down, down + 10) == Status::RECONNECTING);
  CHECK(!can_command(classify(r, sel, down, down + 10)));
  CHECK(classify(r, sel, down, down + RECONNECT_GRACE_S + 1) == Status::NONE_AVAILABLE);
  // The clock not set yet (0): still reconnecting, not "none available".
  CHECK(classify(r, sel, down, 0) == Status::RECONNECTING);

  // Home Assistant restarts: the app sends nothing for a moment, then every entity again. A tile that got the players
  // back keeps the person's choice and plays again.
  report(r, "media_player.kitchen", "paused", "Song A");
  report(r, "media_player.porch", "idle");
  sel = resolve_selection(r, "media_player.kitchen");
  CHECK(sel == 0);
  CHECK(classify(r, sel, 0, down + 200) == Status::PAUSED);
  CHECK(can_command(classify(r, sel, 0, down + 200)));

  // Only the chosen player comes back late: the tile says so instead of switching to another speaker.
  report(r, "media_player.kitchen", "unavailable");
  sel = resolve_selection(r, "media_player.kitchen");
  CHECK(sel == 0);
  CHECK(classify(r, sel, 0, down + 300) == Status::PLAYER_UNAVAILABLE);
}

static void test_pending_start() {
  Player p;
  copy(p.entity, sizeof(p.entity), "media_player.kitchen");
  copy(p.title, sizeof(p.title), "Old song");
  p.state = State::PAUSED;
  Pending w;
  start_pending(w, p, 100);
  CHECK(check_pending(w, &p, 101) == Outcome::WAITING);
  p.state = State::PLAYING;
  copy(p.title, sizeof(p.title), "First of the playlist");
  CHECK(check_pending(w, &p, 103) == Outcome::STARTED);
  // Nothing changes: after START_TIMEOUT_S the start failed.
  Player q;
  copy(q.entity, sizeof(q.entity), "media_player.kitchen");
  q.state = State::IDLE;
  start_pending(w, q, 100);
  CHECK(check_pending(w, &q, 100 + START_TIMEOUT_S - 1) == Outcome::WAITING);
  CHECK(check_pending(w, &q, 100 + START_TIMEOUT_S) == Outcome::FAILED);
  // The player went away meanwhile: failed at once.
  q.state = State::UNAVAILABLE;
  CHECK(check_pending(w, &q, 101) == Outcome::FAILED);
}

// A new track gets another cover key; the same track (time moving on, a pause) keeps its own.
static void test_new_track_cover() {
  Player p;
  copy(p.entity, sizeof(p.entity), "media_player.living_room");
  copy(p.title, sizeof(p.title), "Song A");
  copy(p.artist, sizeof(p.artist), "Artist");
  p.duration = 200;
  const uint32_t a = track_mark(p);
  CHECK(a != 0);
  p.position = 50;
  p.position_at = 1234;
  p.state = State::PAUSED;
  CHECK(track_mark(p) == a);
  copy(p.title, sizeof(p.title), "Song B");
  const uint32_t b = track_mark(p);
  CHECK(b != a);
  bool always_other = true, in_range = true;
  for (uint8_t last = 0; last < INSETS; ++last)
    for (uint32_t m = 0; m < 1000; ++m) {
      const uint8_t n = next_inset(last, m * 2654435761u);
      always_other = always_other && n != last;
      in_range = in_range && n < INSETS && inset_w(n) <= 3 && inset_h(n) <= 3;
    }
  CHECK(always_other);
  CHECK(in_range);
}

int main() {
  test_player_filtering();
  test_missing_player_gets_no_commands();
  test_playlist_targeting();
  test_external_changes_and_time();
  test_restart_recovery();
  test_pending_start();
  test_new_track_cover();
  std::printf("%d checks, %d failed\n", checks, failures);
  return failures ? 1 : 0;
}
