#include "ma_controller.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>

namespace esphome::ma_controller {

using tessera::Font;
using tessera::Tone;
namespace ui = tessera::ui;
using namespace logic;

// Icons of Tessera's set (screen_manager/app/tile_icons.py).
constexpr uint32_t ICON_PLAY = 0xF040A, ICON_PAUSE = 0xF03E4, ICON_NEXT = 0xF04AD, ICON_PREVIOUS = 0xF04AE,
                   ICON_VOLUME_UP = 0xF075D, ICON_VOLUME_DOWN = 0xF075E, ICON_MUTED = 0xF0581, ICON_SPEAKER = 0xF04C3,
                   ICON_ALERT = 0xF05D6, ICON_SHUFFLE = 0xF049F, ICON_DISCONNECTED = 0xF0319, ICON_POWER = 0xF0425, ICON_MUSIC = 0xF075A,
                   ICON_PARTY = 0xF1056;

// The option ids of the players beside the tile's own, in order (the manifest's options player_2 .. player_6).
constexpr const char *EXTRA_OPTIONS[MAX_PLAYERS - 1] = {"player_2", "player_3", "player_4", "player_5", "player_6"};

// ---- reading Home Assistant's report of a player ----

// The fields of one entity as the app sends it ({state, name, attributes}) into a Player whose entity is set.
void read_player(JsonObjectConst e, Player &p) {
  p.state = parse_state(e["state"] | "");
  copy(p.name, sizeof(p.name), e["name"] | "");
  if (!p.name[0]) copy(p.name, sizeof(p.name), p.entity);
  JsonObjectConst a = e["attributes"];
  copy(p.title, sizeof(p.title), a["media_title"] | "");
  copy(p.artist, sizeof(p.artist), a["media_artist"] | "");
  if (!p.artist[0]) copy(p.artist, sizeof(p.artist), a["media_album_name"] | "");
  p.features = a["supported_features"] | 0u;
  p.duration = a["media_duration"].is<float>() ? static_cast<int32_t>(a["media_duration"].as<float>()) : -1;
  p.position = a["media_position"].is<float>() ? static_cast<int32_t>(a["media_position"].as<float>()) : -1;
  p.position_at = a["media_position_updated_at"] | 0u;   // a moment named ..._at comes as seconds since 1970
  p.volume = a["volume_level"].is<float>() ? static_cast<int>(a["volume_level"].as<float>() * 100.0f + 0.5f) : -1;
  p.muted = a["is_volume_muted"] | false;
  p.shuffle = a["shuffle"] | false;
  p.music_assistant = !a["mass_player_type"].isNull();
}

// A key: a rounded block with an icon or a word, and where it stands in the tile's own pixels (LVGL reads 0 until it
// lays out, so the tile keeps its own coordinates).
struct Key {
  lv_obj_t *block = nullptr, *icon = nullptr, *word = nullptr;
  int x = 0, y = 0, w = 0, h = 0;
  bool shown = false;
  bool hit(tessera::Point p, int slack) const {
    return shown && p.x >= x - slack && p.x < x + w + slack && p.y >= y - slack && p.y < y + h + slack;
  }
};

Key make_key(lv_obj_t *parent, theme::Role fill, int x, int y, int w, int h, uint32_t icon, Font icon_font) {
  Key k;
  k.block = ui::block(parent, fill);
  lv_obj_set_size(k.block, w, h);
  lv_obj_set_pos(k.block, x, y);
  ui::takes_taps(k.block);
  k.icon = ui::label(k.block, icon_font, fill == theme::ACCENT ? theme::ON_ACCENT : theme::INK);
  lv_obj_set_width(k.icon, w);
  lv_obj_set_style_text_align(k.icon, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_set_pos(k.icon, 0, (h - ui::line_height(icon_font)) / 2);
  ui::set_text(k.icon, ui::icon(icon));
  k.x = x, k.y = y, k.w = w, k.h = h, k.shown = true;
  return k;
}

void show_key(Key &k, bool on) {
  if (!k.block || k.shown == on) return;
  k.shown = on;
  if (on)
    lv_obj_remove_flag(k.block, LV_OBJ_FLAG_HIDDEN);
  else
    lv_obj_add_flag(k.block, LV_OBJ_FLAG_HIDDEN);
}

void show(lv_obj_t *o, bool on) {
  if (!o) return;
  if (on)
    lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
  else
    lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
}

// ---- the controller tile ----

// Now playing on one of a person's Music Assistant players, through Home Assistant's Music Assistant integration: the
// cover, the title and the artist, the time, previous, play or pause, next and the volume, a selector among the players
// a person chose, and a row of playlists that start with one tap. Every value comes from Home Assistant in on_state, so
// what someone changes elsewhere (the Music Assistant app, a voice assistant, another screen) shows here too.
class ControllerTile : public tessera::Tile {
 public:
  explicit ControllerTile(MaController *plugin) : plugin_(plugin) {}

  void create(const tessera::TileContext &c) override {
    tile_ = c.tile;
    width_ = c.width;
    height_ = c.height;
    step_ = c.options["volume_step"] | 5;
    shelf_ = plugin_->shelf(tile_);
    if (!shelf_) {   // more controllers than shelves: one of its own, which no card or playlist tile reads
      own_shelf_.reset(new Shelf());
      shelf_ = own_shelf_.get();
    }
    Roster &roster = shelf_->roster;
    roster.count = 0;
    // The players: the tile's own entity first, then the options in order; each option remembers its slot.
    roster.add(c.entity ? c.entity : "");
    for (int i = 0; i < MAX_PLAYERS - 1; ++i) option_slot_[i] = roster.add(c.options[EXTRA_OPTIONS[i]] | "");
    own_ = c.entity && *c.entity ? 0 : -1;
    // The playlists: slots 1 to 4, each a label, a URI and an icon; a slot without a URI is left out.
    int &count = shelf_->playlists;
    count = 0;
    for (int i = 1; i <= MAX_PLAYLISTS; ++i) {
      char key[24], line[200];
      std::snprintf(key, sizeof(key), "playlist_%d_", i);
      const std::string k(key);
      std::snprintf(line, sizeof(line), "%s | %s | %s", c.options[k + "label"] | "", c.options[k + "uri"] | "",
                    c.options[k + "icon"] | "playlist");
      if (parse_playlist(line, shelf_->playlist[count])) ++count;
    }
    shelf_->version++;
    layout(c.parent);
  }

  void on_state(JsonObjectConst data) override {
    // Every chosen player starts as missing; what Home Assistant sends fills it in.
    Roster &roster = shelf_->roster;
    for (int i = 0; i < roster.count; ++i) {
      Player fresh;
      copy(fresh.entity, sizeof(fresh.entity), roster.players[i].entity);
      roster.players[i] = fresh;
    }
    if (own_ >= 0 && !data["state"].isNull()) read_player(data, roster.players[own_]);
    JsonObjectConst entities = data["entities"];
    for (int i = 0; i < MAX_PLAYERS - 1; ++i) {
      if (option_slot_[i] < 0 || option_slot_[i] == own_) continue;
      JsonObjectConst e = entities[EXTRA_OPTIONS[i]];
      if (!e.isNull() && !e["state"].isNull()) read_player(e, roster.players[option_slot_[i]]);
    }
    too_large_ = std::string(data["wait"] | "") == "too_large";
    settle();
    paint();
  }

  void on_tick(uint32_t epoch) override {
    now_ = epoch;
    if (shelf_->play_request >= 0) {   // a playlist chosen on the playlists card
      const int i = shelf_->play_request;
      shelf_->play_request = -1;
      if (i < shelf_->playlists) play(i);
    }
    if (strcmp(shelf_->selected, selected_entity()) != 0) settle();   // the players card chose another
    if (pending_.active) {
      // The player it was sent to, which need not be the one the tile acts on by now.
      const int sent_to = shelf_->roster.find(pending_.entity);
      const Player *p = sent_to >= 0 ? &shelf_->roster.players[sent_to] : nullptr;
      const Outcome o = check_pending(pending_, p, now_);
      if (o == Outcome::STARTED) {
        pending_.active = false;
      } else if (o == Outcome::FAILED) {
        pending_.active = false;
        notice(plugin_->text(failure_key(p)));
      }
    }
    if (notice_[0] && now_ >= notice_until_) notice_[0] = 0;
    paint();
  }

  void on_theme() override {
    recolor();
    paint();
  }

  bool tap_repeats() override {
    const tessera::Point p = tessera::tap_point();
    return (keys_[VOL_DOWN].hit(p, slack()) && enabled(VOL_DOWN)) || (keys_[VOL_UP].hit(p, slack()) && enabled(VOL_UP));
  }

  void on_tap() override {
    const tessera::Point p = tessera::tap_point();
    const int s = slack();
    for (int i = 0; i < KEYS; ++i)
      if (keys_[i].hit(p, s)) return press(static_cast<KeyId>(i));
    for (int i = 0; i < shown_playlists_; ++i)
      if (playlist_keys_[i].hit(p, s)) return play(i);
    if (more_.hit(p, s)) return open("playlists", "playlists");
    if (selector_.hit(p, s)) return open("players", "players");
    // Anywhere else: the players when there is a choice, else the playlists the tile has no room to show.
    if (selector_shown(shelf_->roster))
      open("players", "players");
    else if (shelf_->playlists > shown_playlists_)
      open("playlists", "playlists");
  }

  void on_picture(lv_obj_t *place, tessera::PictureState state) override {
    if (place == art_) {
      art_shown_ = state == tessera::PictureState::SHOWN;
      paint();
    }
  }

 private:
  int slack() const { return ui::px(4); }

  // A new track: the cover's place (and its ground) a few pixels smaller than the last track's, so the screen asks for
  // this track's cover (logic.h, track_mark).
  void inset_for(const Player &p) {
    const uint32_t mark = track_mark(p);
    if (mark == track_mark_) return;
    track_mark_ = mark;
    inset_ = next_inset(inset_, mark);
    const int w = std::max(1, art_side_ - inset_w(inset_)), h = std::max(1, art_side_ - inset_h(inset_));
    const int x = art_x_ + inset_w(inset_) / 2, y = art_y_ + inset_h(inset_) / 2;
    for (lv_obj_t *o : {art_ground_, art_}) {
      if (!o) continue;
      lv_obj_set_size(o, w, h);
      lv_obj_set_pos(o, x, y);
    }
    if (art_icon_) lv_obj_set_pos(art_icon_, 0, (h - ui::line_height(Font::ICON)) / 2);
  }
  const char *selected_entity() const { return selected_ >= 0 ? shelf_->roster.players[selected_].entity : ""; }

  void layout(lv_obj_t *parent) {
    const int W = width_, H = height_, gap = ui::px(6);
    const int key = std::min(ui::mm(10), H), title_h = ui::line_height(Font::TITLE), body_h = ui::line_height(Font::BODY);
    const bool selector = selector_shown(shelf_->roster);
    const int playlist_count = shelf_->playlists;
    const int select_h = body_h + ui::px(6);
    const int info_min = title_h + 2 * body_h + gap + (selector ? select_h + ui::px(2) : 0);
    const bool tall = H >= info_min + gap + key;
    int info_h = H, keys_y = 0, row_y = -1;
    if (tall) {
      keys_y = H - key;
      info_h = keys_y - gap;
      if (playlist_count && H >= info_min + 2 * (gap + key)) {
        row_y = keys_y - gap - key;
        info_h = row_y - gap;
      }
    }
    // The cover (or the speaker's icon where there is none, and on a board without pictures).
    const int side = std::max(0, tall ? std::min(info_h, W * 38 / 100) : std::min(H, W * 30 / 100));
    art_x_ = 0, art_y_ = tall ? (info_h - side) / 2 : (H - side) / 2, art_side_ = side;
    track_mark_ = 0;  // a place made anew: the next paint sets its inset again
    art_ground_ = ui::block(parent, theme::TRACK);
    lv_obj_set_size(art_ground_, side, side);
    lv_obj_set_pos(art_ground_, art_x_, art_y_);
    if (ui::pictures()) {
      art_ = ui::picture(parent, tessera::Placeholder::NONE);
      lv_obj_set_size(art_, side, side);
      lv_obj_set_pos(art_, art_x_, art_y_);
    }
    // The icon lies in the ground's block (not over it), and shows where the cover does not.
    art_icon_ = ui::label(art_ground_, Font::ICON, theme::MUTED);
    lv_obj_set_width(art_icon_, side);
    lv_obj_set_style_text_align(art_icon_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(art_icon_, 0, (side - ui::line_height(Font::ICON)) / 2);

    // The words keep a wider gap from the cover than the keys keep from each other.
    const int tx = side + std::max(2 * gap, ui::mm(3));
    // The keys: a row under everything on a tall tile, at the right on a short one.
    int tw = W - tx;
    if (tall) {
      // Shuffle, previous, play, next and the volume where six keys of 9 mm fit; else without shuffle; else three.
      const bool six = (W - 5 * gap) / 6 >= ui::mm(9), five = (W - 4 * gap) / 5 >= ui::mm(9);
      const int n = six ? 6 : (five ? 5 : 3), kw = (W - (n - 1) * gap) / n;
      const KeyId all[6] = {SHUFFLE, PREVIOUS, PLAY, NEXT, VOL_DOWN, VOL_UP};
      const KeyId *order = six ? all : all + 1;
      for (int i = 0; i < n; ++i) keys_[order[i]] = make_key(parent, order[i] == PLAY ? theme::ACCENT : theme::TRACK,
                                                            i * (kw + gap), keys_y, kw, key, icon_of(order[i]), Font::ICON);
    } else {
      const int three = 3 * key + 2 * gap;
      const bool all = tw - three - gap >= ui::mm(18);
      const int n = all ? 3 : 1, row = n * key + (n - 1) * gap;
      int x = W - row;
      const int y = (H - key) / 2;
      const KeyId order[3] = {PREVIOUS, PLAY, NEXT};
      for (int i = 0; i < 3; ++i) {
        if (!all && order[i] != PLAY) continue;
        keys_[order[i]] = make_key(parent, order[i] == PLAY ? theme::ACCENT : theme::TRACK, x, y, key, key,
                                   icon_of(order[i]), Font::ICON);
        x += key + gap;
      }
      tw -= row + gap;
    }
    tw = std::max(tw, ui::mm(8));

    // The words beside the cover, from the top: the selector, the title, the artist (or what the tile has to say) and
    // the time. Lines that do not fit a short tile go, the time first, then the selector (the players card stays one
    // tap away on the cover).
    // The bar of the track's progress lies in the gap between the artist and the time.
    const int bar_h = std::max(2, ui::px(4)), bar_gap = std::max(gap, bar_h + ui::px(6));
    int lines_h = title_h + body_h;
    const bool time_fits = lines_h + bar_gap + body_h <= info_h;
    if (time_fits) lines_h += bar_gap + body_h;
    const bool select_fits = selector && lines_h + select_h + ui::px(2) <= info_h;
    if (select_fits) lines_h += select_h + ui::px(2);
    int y = std::max(0, (info_h - lines_h) / 2);
    if (select_fits) {
      selector_.block = ui::block(parent, theme::TRACK);
      const int sw = tw;
      lv_obj_set_size(selector_.block, sw, select_h);
      lv_obj_set_pos(selector_.block, tx, y);
      ui::takes_taps(selector_.block);
      selector_.icon = ui::label(selector_.block, Font::ICON_SMALL, theme::INK);
      lv_obj_set_pos(selector_.icon, ui::px(4), (select_h - ui::line_height(Font::ICON_SMALL)) / 2);
      ui::set_text(selector_.icon, ui::icon(ICON_SPEAKER));
      selector_.word = ui::label(selector_.block, Font::BODY, theme::INK);
      const int wx = ui::px(8) + ui::line_height(Font::ICON_SMALL);
      lv_obj_set_width(selector_.word, std::max(1, sw - wx - ui::px(4)));
      lv_obj_set_pos(selector_.word, wx, (select_h - body_h) / 2);
      selector_.x = tx, selector_.y = y, selector_.w = sw, selector_.h = select_h, selector_.shown = true;
      y += select_h + ui::px(2);
    }
    title_ = ui::label(parent, Font::TITLE, theme::INK);
    lv_obj_set_width(title_, tw);
    lv_obj_set_pos(title_, tx, y);
    ui::marquee(title_);
    y += title_h;
    line_ = ui::label(parent, Font::BODY, theme::MUTED);
    lv_obj_set_width(line_, tw);
    lv_obj_set_pos(line_, tx, y);
    y += body_h;
    if (time_fits) {
      bar_x_ = tx;
      bar_w_ = tw;
      bar_ = ui::block(parent, theme::TRACK);
      lv_obj_set_size(bar_, bar_w_, bar_h);
      lv_obj_set_pos(bar_, bar_x_, y + (bar_gap - bar_h) / 2);
      y += bar_gap;
      time_ = ui::label(parent, Font::BODY, theme::MUTED);
      lv_obj_set_pos(time_, tx, y);
      fill_ = ui::block(bar_, theme::ACCENT);
      lv_obj_set_size(fill_, 0, bar_h);
      lv_obj_set_pos(fill_, 0, 0);
    }

    // A row of playlists on a tall tile with room: as many as fit at least 16 mm wide; the last a key "More" when
    // there are more than that.
    shown_playlists_ = 0;
    if (row_y >= 0) {
      const int min_w = ui::mm(16);
      int fit = std::max(1, (W + gap) / (min_w + gap));
      const bool more = playlist_count > fit;
      shown_playlists_ = more ? fit - 1 : playlist_count;
      const int n = shown_playlists_ + (more ? 1 : 0), kw = (W - (n - 1) * gap) / n;
      for (int i = 0; i < n; ++i) {
        Key k;
        const bool is_more = more && i == n - 1;
        k.block = ui::block(parent, theme::TRACK);
        lv_obj_set_size(k.block, kw, key);
        lv_obj_set_pos(k.block, i * (kw + gap), row_y);
        ui::takes_taps(k.block);
        const int ih = ui::line_height(Font::ICON_SMALL);
        k.icon = ui::label(k.block, Font::ICON_SMALL, theme::INK);
        lv_obj_set_pos(k.icon, ui::px(6), (key - ih) / 2);
        ui::set_text(k.icon, ui::icon(is_more ? ICON_PLAYLIST : shelf_->playlist[i].icon));
        k.word = ui::label(k.block, Font::BODY, theme::INK);
        const int wx = ui::px(10) + ih;
        lv_obj_set_width(k.word, std::max(1, kw - wx - ui::px(4)));
        lv_obj_set_pos(k.word, wx, (key - body_h) / 2);
        ui::set_text(k.word, is_more ? plugin_->text("more") : std::string(shelf_->playlist[i].label));
        k.x = i * (kw + gap), k.y = row_y, k.w = kw, k.h = key, k.shown = true;
        if (is_more)
          more_ = k;
        else
          playlist_keys_[i] = k;
      }
    }
  }

  // Every colour that paint() does not set, again in the screen's new look (light or dark).
  void recolor() {
    auto fill = [](lv_obj_t *block, theme::Role role) {
      if (block) ui::set_fill(block, Tone::NORMAL, role);
    };
    auto ink = [](lv_obj_t *label, theme::Role role) {
      if (label) ui::set_color(label, role);
    };
    fill(art_ground_, theme::TRACK);
    ink(art_icon_, theme::MUTED);
    fill(bar_, theme::TRACK);
    fill(fill_, theme::ACCENT);
    ink(title_, theme::INK);
    ink(time_, theme::MUTED);
    fill(selector_.block, theme::TRACK);
    ink(selector_.icon, theme::INK);
    for (int i = 0; i < KEYS; ++i) fill(keys_[i].block, i == PLAY ? theme::ACCENT : theme::TRACK);
    for (int i = 0; i < shown_playlists_; ++i) {
      fill(playlist_keys_[i].block, theme::TRACK);
      ink(playlist_keys_[i].icon, theme::INK);
    }
    fill(more_.block, theme::TRACK);
    ink(more_.icon, theme::INK);
    ink(more_.word, theme::INK);
  }

  static uint32_t icon_of(KeyId k) {
    switch (k) {
      case PREVIOUS: return ICON_PREVIOUS;
      case NEXT: return ICON_NEXT;
      case VOL_DOWN: return ICON_VOLUME_DOWN;
      case VOL_UP: return ICON_VOLUME_UP;
      case SHUFFLE: return ICON_SHUFFLE;
      default: return ICON_PLAY;
    }
  }

  // The player acted on, and whether every player is down. It runs on every state update, so it never touches what a
  // person chose: not the tile's choice, and not the screen's last one.
  void settle() {
    const Roster &roster = shelf_->roster;
    selected_ = resolve_selection(roster, shelf_->choice);
    copy(shelf_->selected, sizeof(shelf_->selected), selected_entity());
    shelf_->version++;
    if (roster.count && roster.available() == 0) {
      if (!down_since_) down_since_ = now_ ? now_ : tessera::epoch();
    } else {
      down_since_ = 0;
    }
  }

  void notice(const std::string &words) {
    copy(notice_, sizeof(notice_), words.c_str());
    notice_until_ = (now_ ? now_ : tessera::epoch()) + NOTICE_S;
    paint();
  }

  void open(const char *card, const char *title_key) {
    tessera::open_card(plugin_->plugin_id(), card, own_ >= 0 ? shelf_->roster.players[own_].entity : "", tile_,
                       plugin_->text(title_key));
  }

  Status status() const { return classify(shelf_->roster, selected_, down_since_, now_); }
  bool enabled(KeyId key) const {
    return selected_ >= 0 && key_enabled(key, status(), shelf_->roster.players[selected_]);
  }

  void press(KeyId key) {
    const Status s = status();
    // Never to a missing or unavailable player, nor what the player does not support: a faded key does nothing.
    if (!enabled(key)) return;
    const Player &p = shelf_->roster.players[selected_];
    bool sent = true;
    switch (key) {
      case PLAY:
        sent = tessera::wish(p.entity, tessera::Wish::PLAYING, s == Status::PLAYING ? "0" : "1");
        break;
      case PREVIOUS:
        sent = tessera::action("media_player.media_previous_track", p.entity);
        break;
      case NEXT:
        sent = tessera::action("media_player.media_next_track", p.entity);
        break;
      case SHUFFLE:
        sent = tessera::wish(p.entity, tessera::Wish::SHUFFLE, p.shuffle ? "0" : "1");
        break;
      case VOL_DOWN:
      case VOL_UP:
        if (unmutes(p)) {
          sent = tessera::wish(p.entity, tessera::Wish::MUTED, "0");
        } else {
          const int v = step_volume(p.volume, key == VOL_UP ? 1 : -1, step_);
          sent = tessera::wish(p.entity, tessera::Wish::VOLUME, std::to_string(v));
        }
        break;
      default:
        return;
    }
    // A repeat of the value that shows already sends nothing and is no failure; only a refused send is.
    if (!sent && key != VOL_DOWN && key != VOL_UP) notice(plugin_->text("not_sent"));
  }

  void play(int index) {
    if (index < 0 || index >= shelf_->playlists) return;
    const Status s = status();
    if (!can_command(s) || selected_ < 0) {
      notice(plugin_->text(s == Status::NO_PLAYER ? "no_target" : "not_sent"));
      return;
    }
    PlayRequest r;
    if (!play_request(shelf_->playlist[index], shelf_->roster.players[selected_].entity, r)) return;
    JsonDocument d;
    d["media_id"] = r.media_id;
    if (r.media_type[0]) d["media_type"] = r.media_type;
    d["enqueue"] = r.enqueue;
    if (!tessera::action(r.service, r.entity, d.as<JsonVariantConst>())) {
      notice(plugin_->text("not_sent"));
      return;
    }
    start_pending(pending_, shelf_->roster.players[selected_], now_ ? now_ : tessera::epoch());
    copy(pending_label_, sizeof(pending_label_), shelf_->playlist[index].label);
    paint();
  }

  // Every text and colour from the members: only what differs changes on the glass.
  void paint() {
    const Status s = status();
    const Player *p = selected_ >= 0 ? &shelf_->roster.players[selected_] : nullptr;
    const bool media = (s == Status::PLAYING || s == Status::PAUSED) && p && p->title[0];
    std::string title, line;
    uint32_t icon = ICON_MUSIC;
    Tone tone = Tone::NORMAL;
    switch (s) {
      case Status::NO_PLAYER:
        title = plugin_->text("choose_player");
        line = plugin_->text("choose_player_hint");
        icon = ICON_SPEAKER;
        break;
      case Status::RECONNECTING:
        title = plugin_->text("reconnecting");
        line = plugin_->text("reconnecting_hint");
        icon = ICON_DISCONNECTED;
        tone = Tone::BUSY;
        break;
      case Status::NONE_AVAILABLE:
        title = plugin_->text("none_available");
        line = plugin_->text("none_available_hint");
        icon = ICON_DISCONNECTED;
        tone = Tone::ALERT;
        break;
      case Status::PLAYER_MISSING:
        title = plugin_->text("missing");
        line = p ? p->entity : "";
        icon = ICON_ALERT;
        tone = Tone::ALERT;
        break;
      case Status::PLAYER_UNAVAILABLE:
        title = tessera::fill(plugin_->text("unavailable"), "name", p ? p->name : "");
        line = plugin_->text("unavailable_hint");
        icon = ICON_ALERT;
        tone = Tone::ALERT;
        break;
      case Status::OFF:
        title = p ? p->name : "";
        line = plugin_->text("off");
        icon = ICON_POWER;
        break;
      case Status::IDLE:
        title = p ? p->name : "";
        line = plugin_->text("idle");
        icon = ICON_SPEAKER;
        break;
      default:
        title = media ? p->title : (p ? p->name : "");
        line = media ? p->artist : plugin_->text("idle");
        break;
    }
    if (too_large_) line = plugin_->text("too_large");
    if (pending_.active) {
      line = tessera::fill(plugin_->text("starting"), "name", pending_label_);
      tone = Tone::NORMAL;
    }
    if (notice_[0]) {
      line = notice_;
      tone = Tone::ALERT;
    }
    ui::set_text(title_, title);
    ui::set_text(line_, line);
    ui::set_tone(line_, tone, theme::MUTED);

    // The cover: only of the tile's own player (the app paints a plugin's place only with its own entity's cover).
    const bool cover = art_ && media && selected_ == own_ && own_ >= 0;
    if (cover) inset_for(*p);
    if (art_) ui::set_picture(art_, cover ? std::string("cover:") + p->entity : std::string(""), tessera::Fit::COVER);
    show(art_icon_, !(cover && art_shown_));
    ui::set_text(art_icon_, ui::icon(icon));

    // The time and its bar.
    if (time_) {
      const int32_t at = media ? elapsed(*p, now_) : -1;
      char a[16], b[16], both[40] = "";
      duration_text(at, a, sizeof(a));
      duration_text(media ? p->duration : -1, b, sizeof(b));
      if (a[0] && b[0])
        std::snprintf(both, sizeof(both), "%s / %s", a, b);
      else
        copy(both, sizeof(both), a);
      ui::set_text(time_, both);
      show(time_, both[0] != 0);
      const bool bar = media && at >= 0 && p->duration > 0;
      show(bar_, bar);
      if (bar) {
        // The bar sits under the time; the time's own width is the label's.
        const int w = bar_w_ * std::min<int32_t>(at, p->duration) / p->duration;
        if (w != fill_w_) {
          fill_w_ = w;
          lv_obj_set_width(fill_, w);
        }
      }
    }

    // The keys: faded where the player or the moment does not take them.
    const bool live = can_command(s) && p;
    for (int i = 0; i < KEYS; ++i) {
      Key &k = keys_[i];
      if (!k.block) continue;
      const bool on = enabled(static_cast<KeyId>(i));
      // Play is the accent key; shuffle is one while it is on.
      const bool accent = i == PLAY || (i == SHUFFLE && on && p->shuffle);
      if (i == SHUFFLE) ui::set_fill(k.block, accent ? Tone::ACCENT : Tone::NORMAL, theme::TRACK);
      ui::set_color(k.icon, on ? (accent ? theme::ON_ACCENT : theme::INK) : theme::SUBTLE);
      if (i == PLAY) ui::set_text(k.icon, ui::icon(s == Status::PLAYING ? ICON_PAUSE : ICON_PLAY));
      if (i == VOL_DOWN) ui::set_text(k.icon, ui::icon(p && p->muted ? ICON_MUTED : ICON_VOLUME_DOWN));
    }
    for (int i = 0; i < shown_playlists_; ++i) ui::set_color(playlist_keys_[i].word, live ? theme::INK : theme::SUBTLE);

    // The selector: the player acted on, and a word when it is not there.
    if (selector_.word) {
      std::string name = p ? p->name : "";
      if (p && !reachable(p->state)) name = tessera::fill(plugin_->text("unavailable"), "name", p->name);
      ui::set_text(selector_.word, name);
      ui::set_tone(selector_.word, p && reachable(p->state) ? Tone::NORMAL : Tone::ALERT, theme::INK);
    }
  }

  MaController *plugin_;
  Shelf *shelf_ = nullptr;             // its players and playlists; set in create(), before anything reads it
  std::unique_ptr<Shelf> own_shelf_;   // the shelf of a tile the plugin had none for
  int option_slot_[MAX_PLAYERS - 1] = {-1, -1, -1, -1, -1};
  int own_ = -1, selected_ = -1, tile_ = -1, step_ = 5;
  int width_ = 0, height_ = 0;
  int shown_playlists_ = 0;
  Pending pending_;
  char pending_label_[LABEL_LEN] = "";
  char notice_[NAME_LEN * 2] = "";
  uint32_t notice_until_ = 0, now_ = 0, down_since_ = 0;
  bool art_shown_ = false, too_large_ = false;
  uint32_t track_mark_ = 0;  // the track whose cover the place shows (track_mark), 0 for none yet
  uint8_t inset_ = 0;
  int art_x_ = 0, art_y_ = 0, art_side_ = 0, bar_x_ = 0, bar_w_ = 0, fill_w_ = -1;
  lv_obj_t *art_ground_ = nullptr, *art_ = nullptr, *art_icon_ = nullptr, *title_ = nullptr, *line_ = nullptr,
           *time_ = nullptr, *bar_ = nullptr, *fill_ = nullptr;
  Key keys_[KEYS], selector_, more_, playlist_keys_[MAX_PLAYLISTS];
};

// ---- the cards: a list of rows, one tap each ----

// A card of rows a finger taps: the players of a controller tile (a tap chooses one), or its playlists (a tap plays one
// on the player chosen). It reads the tile's shelf, and paints again when the shelf changes.
class ListCard : public tessera::Card {
 public:
  enum Kind : uint8_t { PLAYERS, PLAYLISTS };
  ListCard(MaController *plugin, Kind kind) : plugin_(plugin), kind_(kind) {}

  void open(const tessera::CardContext &c) override {
    shelf_ = plugin_->shelf_for(c.tile, c.entity);
    if (!shelf_) return;
    const int n = kind_ == PLAYERS ? shelf_->roster.count : shelf_->playlists;
    rows_ = std::min(n, static_cast<int>(MAX_ROWS));
    const int gap = ui::px(6);
    // Rows of 7 to 12 mm, as many as the card holds: a small screen shows the first ones.
    row_h_ = rows_ ? std::max(ui::mm(7), std::min(ui::mm(12), (c.height - (rows_ - 1) * gap) / rows_)) : 0;
    while (rows_ > 1 && rows_ * row_h_ + (rows_ - 1) * gap > c.height) --rows_;
    gap_ = gap;
    const int body_h = ui::line_height(Font::BODY_LARGE), small_h = ui::line_height(Font::BODY);
    for (int i = 0; i < rows_; ++i) {
      Row &r = row_[i];
      r.block = ui::block(c.parent, theme::TRACK);
      lv_obj_set_size(r.block, c.width, row_h_);
      lv_obj_set_pos(r.block, 0, i * (row_h_ + gap));
      ui::takes_taps(r.block);
      r.icon = ui::label(r.block, Font::ICON_SMALL, theme::INK);
      lv_obj_set_pos(r.icon, ui::px(10), (row_h_ - ui::line_height(Font::ICON_SMALL)) / 2);
      const int wx = ui::px(18) + ui::line_height(Font::ICON_SMALL);
      const int state_w = kind_ == PLAYERS ? c.width / 3 : 0;
      r.name = ui::label(r.block, Font::BODY_LARGE, theme::INK);
      lv_obj_set_width(r.name, std::max(1, c.width - wx - state_w - ui::px(10)));
      lv_obj_set_pos(r.name, wx, (row_h_ - body_h) / 2);
      if (kind_ == PLAYERS) {
        r.state = ui::label(r.block, Font::BODY, theme::MUTED);
        lv_obj_set_width(r.state, state_w);
        lv_obj_set_style_text_align(r.state, LV_TEXT_ALIGN_RIGHT, 0);
        lv_obj_set_pos(r.state, c.width - state_w - ui::px(10), (row_h_ - small_h) / 2);
      }
    }
    seen_ = 0;
    paint();
  }

  void on_tick(uint32_t) override { paint(); }
  void on_state(JsonObjectConst) override { paint(); }
  void on_theme() override {
    seen_ = 0;
    paint();
  }

  void on_tap() override {
    if (!shelf_ || !row_h_) return;
    const tessera::Point p = tessera::tap_point();
    if (p.y < 0) return;
    const int i = p.y / (row_h_ + gap_);
    if (i < 0 || i >= rows_ || p.y - i * (row_h_ + gap_) > row_h_) return;
    if (kind_ == PLAYERS) {
      const Player &pl = shelf_->roster.players[i];
      if (!reachable(pl.state)) return;   // a player that is not there is not a choice
      copy(shelf_->choice.chosen, sizeof(shelf_->choice.chosen), pl.entity);
      copy(shelf_->selected, sizeof(shelf_->selected), pl.entity);
      plugin_->set_last_chosen(pl.entity);
    } else {
      shelf_->play_request = i;           // the tile plays it in its next tick, and watches it start
    }
    shelf_->version++;
    tessera::refresh();
    tessera::close_card();
  }

 private:
  static constexpr int MAX_ROWS = MAX_PLAYLISTS > MAX_PLAYERS ? MAX_PLAYLISTS : MAX_PLAYERS;
  struct Row {
    lv_obj_t *block = nullptr, *icon = nullptr, *name = nullptr, *state = nullptr;
  };

  void paint() {
    if (!shelf_ || shelf_->version == seen_) return;
    seen_ = shelf_->version;
    for (int i = 0; i < rows_; ++i) {
      Row &r = row_[i];
      if (kind_ == PLAYLISTS) {
        ui::set_text(r.icon, ui::icon(shelf_->playlist[i].icon));
        ui::set_text(r.name, shelf_->playlist[i].label);
        continue;
      }
      const Player &pl = shelf_->roster.players[i];
      const bool chosen = strcmp(pl.entity, shelf_->selected) == 0, there = reachable(pl.state);
      ui::set_fill(r.block, chosen ? Tone::ACCENT : Tone::NORMAL, theme::TRACK);
      ui::set_text(r.icon, ui::icon(ICON_SPEAKER));
      ui::set_color(r.icon, chosen ? theme::ON_ACCENT : (there ? theme::INK : theme::SUBTLE));
      ui::set_text(r.name, pl.name[0] ? pl.name : pl.entity);
      ui::set_color(r.name, chosen ? theme::ON_ACCENT : (there ? theme::INK : theme::SUBTLE));
      ui::set_text(r.state, plugin_->text(state_key(pl.state)));
      ui::set_color(r.state, chosen ? theme::ON_ACCENT : theme::MUTED);
    }
  }

  static const char *state_key(State s) {
    switch (s) {
      case State::PLAYING:
      case State::BUFFERING: return "state_playing";
      case State::PAUSED: return "state_paused";
      case State::OFF: return "state_off";
      case State::UNAVAILABLE: return "state_unavailable";
      case State::MISSING: return "state_missing";
      default: return "state_idle";
    }
  }

  MaController *plugin_;
  Kind kind_;
  Shelf *shelf_ = nullptr;
  Row row_[MAX_ROWS];
  int rows_ = 0, row_h_ = 0, gap_ = 0;
  uint32_t seen_ = 0;
};

// ---- the playlist tile: one tap plays one playlist ----

// A tile of one playlist (or album, artist, radio station: any Music Assistant URI). A tap plays it with
// music_assistant.play_media on the player chosen in its settings, or, without one, on the player last chosen on a
// controller tile of this screen.
class PlaylistTile : public tessera::Tile {
 public:
  explicit PlaylistTile(MaController *plugin) : plugin_(plugin) {}

  void create(const tessera::TileContext &c) override {
    char line[200];
    std::snprintf(line, sizeof(line), "%s | %s | %s", c.options["label"] | "", c.options["uri"] | "",
                  c.options["icon"] | "playlist");
    valid_ = parse_playlist(line, playlist_);
    copy(player_.entity, sizeof(player_.entity), c.options["player"] | "");
    const int H = c.height, W = c.width, gap = ui::px(6);
    const int ih = ui::line_height(Font::ICON), th = ui::line_height(Font::TITLE), bh = ui::line_height(Font::BODY);
    const bool stacked = H >= ih + th + bh + 2 * gap;
    icon_ = ui::label(c.parent, Font::ICON, theme::ACCENT);
    name_ = ui::label(c.parent, Font::TITLE, theme::INK);
    sub_ = ui::label(c.parent, Font::BODY, theme::MUTED);
    if (stacked) {
      const int y = (H - (ih + th + bh + gap)) / 2;
      lv_obj_set_pos(icon_, 0, y);
      lv_obj_set_width(name_, W);
      lv_obj_set_pos(name_, 0, y + ih + gap);
      lv_obj_set_width(sub_, W);
      lv_obj_set_pos(sub_, 0, y + ih + gap + th);
    } else {
      const int x = ih + gap, y = (H - (th + bh)) / 2;
      lv_obj_set_pos(icon_, 0, (H - ih) / 2);
      lv_obj_set_width(name_, std::max(1, W - x));
      lv_obj_set_pos(name_, x, y);
      lv_obj_set_width(sub_, std::max(1, W - x));
      lv_obj_set_pos(sub_, x, y + th);
    }
    ui::marquee(name_);
    ui::set_text(icon_, ui::icon(playlist_.icon));
    paint();
  }

  void on_state(JsonObjectConst data) override {
    if (!player_.entity[0]) return paint();
    JsonObjectConst e = data["entities"]["player"];
    Player fresh;
    copy(fresh.entity, sizeof(fresh.entity), player_.entity);
    player_ = fresh;
    if (!e.isNull() && !e["state"].isNull()) read_player(e, player_);
    paint();
  }

  void on_tick(uint32_t epoch) override {
    now_ = epoch;
    if (pending_.active) {
      const Outcome o = check_pending(pending_, player_.entity[0] ? &player_ : nullptr, now_);
      if (o == Outcome::FAILED && player_.entity[0]) {
        pending_.active = false;
        notice(plugin_->text(failure_key(&player_)));
      } else if (o == Outcome::STARTED || (!player_.entity[0] && now_ >= pending_.since + 4)) {
        pending_.active = false;   // following another tile's player, the start shows on that tile
      }
    }
    if (notice_[0] && now_ >= notice_until_) notice_[0] = 0;
    paint();
  }

  void on_theme() override {
    ui::set_color(icon_, theme::ACCENT);
    ui::set_color(name_, theme::INK);
    paint();
  }

  void on_tap() override {
    if (!valid_) return;
    const char *target = player_.entity[0] ? player_.entity : plugin_->playlist_target();
    const bool there = player_.entity[0] ? reachable(player_.state) : plugin_->player_reachable(target);
    if (!target[0]) return notice(plugin_->text("no_target"));
    if (!there) return notice(plugin_->text("target_unavailable"));
    PlayRequest r;
    if (!play_request(playlist_, target, r)) return;
    JsonDocument d;
    d["media_id"] = r.media_id;
    if (r.media_type[0]) d["media_type"] = r.media_type;
    d["enqueue"] = r.enqueue;
    if (!tessera::action(r.service, r.entity, d.as<JsonVariantConst>())) return notice(plugin_->text("not_sent"));
    Player who = player_;
    if (!player_.entity[0]) copy(who.entity, sizeof(who.entity), target);
    start_pending(pending_, who, now_ ? now_ : tessera::epoch());
    paint();
  }

 private:
  void notice(const std::string &words) {
    copy(notice_, sizeof(notice_), words.c_str());
    notice_until_ = (now_ ? now_ : tessera::epoch()) + NOTICE_S;
    paint();
  }

  void paint() {
    ui::set_text(name_, valid_ ? std::string(playlist_.label) : plugin_->text("playlist_missing"));
    std::string sub;
    Tone tone = Tone::NORMAL;
    if (!valid_) {
      sub = plugin_->text("playlist_missing_hint");
    } else if (notice_[0]) {
      sub = notice_;
      tone = Tone::ALERT;
    } else if (pending_.active) {
      sub = tessera::fill(plugin_->text("starting"), "name", playlist_.label);
    } else if (player_.entity[0]) {
      if (!reachable(player_.state)) {
        sub = tessera::fill(plugin_->text("unavailable"), "name", player_.name[0] ? player_.name : player_.entity);
        tone = Tone::ALERT;
      } else {
        sub = tessera::fill(plugin_->text("on_player"), "name", player_.name);
      }
    } else {
      sub = plugin_->text(plugin_->playlist_target()[0] ? "on_selected" : "no_target");
    }
    ui::set_text(sub_, sub);
    ui::set_tone(sub_, tone, theme::MUTED);
  }

  MaController *plugin_;
  Playlist playlist_;
  bool valid_ = false;
  Player player_;
  Pending pending_;
  char notice_[NAME_LEN * 2] = "";
  uint32_t notice_until_ = 0, now_ = 0;
  lv_obj_t *icon_ = nullptr, *name_ = nullptr, *sub_ = nullptr;
};

// ---- the party's QR code ----

// The state of a party tile's entity in what the app sends the tile (and the card opened from it).
Party read_party(JsonObjectConst data, char (&link)[LINK_LEN]) {
  JsonObjectConst e = data["entities"]["link"];
  return parse_party(e["state"] | static_cast<const char *>(nullptr), link);
}

// The words for each state: a title and a line under it.
struct PartyWords {
  const char *title, *line;
};
PartyWords party_words(Party p) {
  switch (p) {
    case Party::NOT_SET: return {"party_not_set", "party_not_set_hint"};
    case Party::UNAVAILABLE: return {"party_unavailable", "party_unavailable_hint"};
    case Party::INVALID: return {"party_invalid", "party_invalid_hint"};
    case Party::OFF: return {"party_off", "party_off_hint"};
    default: return {"party_on", "party_scan"};
  }
}

// A QR code on a white square, whose edge is the quiet zone a phone's camera needs. LVGL's QR code is in the firmware
// only where Tessera builds it in (every board with the Wi-Fi fallback hotspot); elsewhere nothing is made or shown.
class QrCode {
 public:
  void create(lv_obj_t *parent, int x, int y, int side) {
#if LV_USE_QRCODE
    const int zone = side / 10;
    code_side_ = side - 2 * zone;
    if (code_side_ < 21) return;
    ground_ = ui::block(parent, theme::QR_LIGHT);
    lv_obj_set_size(ground_, side, side);
    lv_obj_set_pos(ground_, x, y);
    code_ = lv_qrcode_create(ground_);
    lv_obj_remove_flag(code_, LV_OBJ_FLAG_CLICKABLE);
    lv_qrcode_set_dark_color(code_, theme::color(theme::QR_DARK));
    lv_qrcode_set_light_color(code_, theme::color(theme::QR_LIGHT));
    lv_qrcode_set_size(code_, code_side_);
    lv_obj_set_pos(code_, zone, zone);
    show(ground_, false);
#endif
  }

  // Shows the code of `link`, or nothing for "". False when no code a camera can read is on the glass.
  bool set(const char *link) {
    if (!code_) return false;
    if (strcmp(link, link_) != 0) {
      copy(link_, sizeof(link_), link);
      drawn_ = false;
#if LV_USE_QRCODE
      const size_t n = strlen(link);
      if (n && qr_module_px(n, code_side_) >= QR_MIN_MODULE_PX)
        drawn_ = lv_qrcode_update(code_, link, n) == LV_RESULT_OK;
#endif
      show(ground_, drawn_);
    }
    return drawn_;
  }

  void recolor() {
    if (ground_) ui::set_fill(ground_, Tone::NORMAL, theme::QR_LIGHT);
  }

  static constexpr bool built_in() {
#if LV_USE_QRCODE
    return true;
#else
    return false;
#endif
  }

 private:
  lv_obj_t *ground_ = nullptr, *code_ = nullptr;
  int code_side_ = 0;
  bool drawn_ = false;
  char link_[LINK_LEN] = "";
};

// The party tile: the QR code guests scan while Music Assistant's party mode lets them in, and a word when it does not.
// A tile too small for a code says that the party is on; a tap opens the code on a card.
class PartyTile : public tessera::Tile {
 public:
  explicit PartyTile(MaController *plugin) : plugin_(plugin) {}

  void create(const tessera::TileContext &c) override {
    tile_ = c.tile;
    chosen_ = (c.options["link"] | "")[0] != 0;
    party_ = chosen_ ? Party::UNAVAILABLE : Party::NOT_SET;
    const int W = c.width, H = c.height, gap = ui::px(6);
    const int ih = ui::line_height(Font::ICON), th = ui::line_height(Font::TITLE), bh = ui::line_height(Font::BODY);
    // The code: beside its words on a wide tile, over one line of them on another, at most 45 mm (a code's pixels take
    // memory, and a phone reads that from across a table).
    const int beside = std::min(H, ui::mm(45)), over = std::min({W, H - bh - gap, ui::mm(45)});
    const bool wide = W - beside >= ui::mm(25);
    const int side = wide ? beside : over;
    if (side >= ui::mm(18)) {
      const int top = wide ? (H - side) / 2 : (H - side - gap - bh) / 2;
      qr_.create(c.parent, wide ? 0 : (W - side) / 2, top, side);
      const int x = wide ? side + 2 * gap : 0, w = W - x;
      if (wide) {
        join_ = ui::label(c.parent, Font::TITLE, theme::INK);
        lv_obj_set_width(join_, w);
        lv_obj_set_pos(join_, x, (H - th - bh) / 2);
        ui::marquee(join_);
      }
      scan_ = ui::label(c.parent, Font::BODY, theme::MUTED);
      lv_obj_set_width(scan_, w);
      lv_obj_set_pos(scan_, x, wide ? (H - th - bh) / 2 + th : top + side + gap);
      if (!wide) lv_obj_set_style_text_align(scan_, LV_TEXT_ALIGN_CENTER, 0);
    }
    // The words where there is no code.
    icon_ = ui::label(c.parent, Font::ICON, theme::MUTED);
    title_ = ui::label(c.parent, Font::TITLE, theme::INK);
    line_ = ui::label(c.parent, Font::BODY, theme::MUTED);
    const bool stacked = H >= ih + th + bh + 2 * gap;
    const int x = stacked ? 0 : ih + gap, y = stacked ? (H - (ih + th + bh + gap)) / 2 + ih + gap : (H - (th + bh)) / 2;
    lv_obj_set_pos(icon_, 0, stacked ? y - ih - gap : (H - ih) / 2);
    lv_obj_set_width(title_, std::max(1, W - x));
    lv_obj_set_pos(title_, x, y);
    lv_obj_set_width(line_, std::max(1, W - x));
    lv_obj_set_pos(line_, x, y + th);
    ui::marquee(title_);
    ui::set_text(icon_, ui::icon(ICON_PARTY));
    paint();
  }

  void on_state(JsonObjectConst data) override {
    if (chosen_) party_ = read_party(data, link_);
    paint();
  }

  void on_theme() override {
    qr_.recolor();
    if (join_) ui::set_color(join_, theme::INK);
    if (scan_) ui::set_color(scan_, theme::MUTED);
    ui::set_color(title_, theme::INK);
    ui::set_color(line_, theme::MUTED);
    paint();
  }

  void on_tap() override {
    if (party_ == Party::ON && QrCode::built_in())
      tessera::open_card(plugin_->plugin_id(), "party", "", tile_, plugin_->text("party_on"));
  }

 private:
  void paint() {
    const bool code = qr_.set(link_);
    show(join_, code);
    show(scan_, code);
    show(icon_, !code);
    show(title_, !code);
    show(line_, !code);
    const PartyWords words = party_words(party_);
    if (join_) ui::set_text(join_, plugin_->text("party_on"));
    if (scan_) ui::set_text(scan_, plugin_->text("party_scan"));
    ui::set_text(title_, plugin_->text(party_ == Party::ON && !QrCode::built_in() ? "party_is_on" : words.title));
    ui::set_text(line_, plugin_->text(party_ != Party::ON ? words.line
                                      : QrCode::built_in() ? "party_tap" : "party_no_qr"));
    ui::set_color(icon_, party_ == Party::ON ? theme::ACCENT : theme::MUTED);
  }

  MaController *plugin_;
  int tile_ = -1;
  bool chosen_ = false;
  Party party_ = Party::NOT_SET;
  char link_[LINK_LEN] = "";
  QrCode qr_;
  lv_obj_t *join_ = nullptr, *scan_ = nullptr, *icon_ = nullptr, *title_ = nullptr, *line_ = nullptr;
};

// The same code as large as the glass allows, opened by a tap on the tile. It follows the tile: when the party ends
// while it is open, the code goes.
class PartyCard : public tessera::Card {
 public:
  explicit PartyCard(MaController *plugin) : plugin_(plugin) {}

  void open(const tessera::CardContext &c) override {
    const int gap = ui::px(8), bh = ui::line_height(Font::BODY_LARGE);
    const int side = std::min({c.width, c.height - gap - bh, ui::mm(60)}), top = (c.height - side - gap - bh) / 2;
    qr_.create(c.parent, (c.width - side) / 2, top, side);
    words_ = ui::label(c.parent, Font::BODY_LARGE, theme::MUTED);
    lv_obj_set_width(words_, c.width);
    lv_obj_set_style_text_align(words_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(words_, 0, top + side + gap);
  }

  void on_state(JsonObjectConst data) override {
    char link[LINK_LEN];
    const Party party = read_party(data, link);
    const bool code = qr_.set(link);
    ui::set_text(words_, plugin_->text(code ? "party_scan" : party == Party::ON ? "party_no_qr" : party_words(party).title));
  }

  void on_theme() override {
    qr_.recolor();
    ui::set_color(words_, theme::MUTED);
  }

 private:
  MaController *plugin_;
  QrCode qr_;
  lv_obj_t *words_ = nullptr;
};

// ---- the plugin ----

Shelf *MaController::shelf(int tile) {
  if (tile < 0) return nullptr;
  // One shelf at a time, each when its controller first shows: a screen pays for the controllers it has.
  for (Shelf *&s : shelves_) {
    if (!s) {
      s = new Shelf();
      s->tile = tile;
    }
    if (s->tile == tile) return s;
  }
  crowded_ = true;
  return nullptr;
}

Shelf *MaController::shelf_for(int tile, const char *entity) {
  // By its tile, or, for a card opened without one (a tap action, a settings row), a controller whose player it is.
  for (Shelf *s : shelves_)
    if (s && (tile >= 0 ? s->tile == tile : s->roster.find(entity) >= 0)) return s;
  return nullptr;
}

const char *MaController::playlist_target() const {
  if (crowded_) return last_chosen_;   // a controller without a shelf may be on another player: no guess
  const char *acting[MAX_SHELVES];
  int n = 0;
  for (const Shelf *s : shelves_)
    if (s) acting[n++] = s->selected;
  return shared_target(last_chosen_, acting, n);
}

bool MaController::player_reachable(const char *entity) const {
  for (const Shelf *s : shelves_) {
    const int i = s ? s->roster.find(entity) : -1;
    if (i >= 0 && reachable(s->roster.players[i].state)) return true;
  }
  return false;
}

void MaController::setup() {
  add_tile("controller", [this]() { return new ControllerTile(this); });
  add_tile("playlist", [this]() { return new PlaylistTile(this); });
  add_tile("party", [this]() { return new PartyTile(this); });
  add_card("players", [this]() { return new ListCard(this, ListCard::PLAYERS); });
  add_card("playlists", [this]() { return new ListCard(this, ListCard::PLAYLISTS); });
  add_card("party", [this]() { return new PartyCard(this); });
}

}  // namespace esphome::ma_controller
