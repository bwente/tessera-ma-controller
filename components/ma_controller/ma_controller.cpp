#include "ma_controller.h"
#include "esphome/core/hal.h"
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
                   ICON_ALERT = 0xF05D6, ICON_SHUFFLE = 0xF049F, ICON_DISCONNECTED = 0xF0319, ICON_POWER = 0xF0425,
                   ICON_MUSIC = 0xF075A, ICON_REPEAT = 0xF0456, ICON_REPEAT_ONCE = 0xF0458, ICON_HEART = 0xF02D1,
                   ICON_PLUS = 0xF0415, ICON_MINUS = 0xF0374, ICON_BROWSE = 0xF0025,
                   ICON_CHEVRON_LEFT = 0xF0141, ICON_CHEVRON_RIGHT = 0xF0142;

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
  copy(p.repeat, sizeof(p.repeat), a["repeat"] | "off");
  if (!p.repeat[0]) copy(p.repeat, sizeof(p.repeat), "off");
  const char *kind = a["mass_player_type"] | "";
  p.music_assistant = kind[0] != 0;
  p.is_group = strcmp(kind, "group") == 0;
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
    shelf_->own = own_;
    plugin_->set_art_timer(c.options["art_after"] | 0, c.options["sleep_button"] | "");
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
    if (c.backdrop)
      layout_takeover(c);
    else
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
    // Which configured players are members of the tile's own group player (all_players when the tile is fixed on it).
    for (int i = 0; i < roster.count; ++i) roster.players[i].in_group = false;
    if (own_ >= 0 && roster.players[own_].is_group) {
      JsonArrayConst members = data["attributes"]["group_members"];
      if (!members.isNull()) {
        for (JsonVariantConst m : members) {
          const char *member = m.as<const char *>();
          if (!member) continue;
          for (int i = 0; i < roster.count; ++i)
            if (!strcmp(roster.players[i].entity, member)) roster.players[i].in_group = true;
        }
      }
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
    if (takeover_) return false;
    const tessera::Point p = tessera::tap_point();
    return (keys_[VOL_DOWN].hit(p, slack()) && enabled(VOL_DOWN)) || (keys_[VOL_UP].hit(p, slack()) && enabled(VOL_UP));
  }

  void on_tap() override {
    const tessera::Point p = tessera::tap_point();
    const int s = slack();
    if (takeover_) {
      if (p.y >= seek_y_ && p.y < seek_y_ + row_h_) return;
      if (p.y >= vol_y_ && p.y < vol_y_ + row_h_ && p.x >= vol_x_ && p.x < vol_x_ + vol_w_) return;
    }
    if (mute_key_.hit(p, s)) {
      const Status st = status();
      const Player *pl = selected_ >= 0 ? &shelf_->roster.players[selected_] : nullptr;
      if (pl && can_command(st) && (pl->features & F_VOLUME_MUTE)) {
        if (!tessera::wish(pl->entity, tessera::Wish::MUTED, pl->muted ? "0" : "1"))
          notice(plugin_->text("not_sent"));
      }
      return;
    }
    for (int i = 0; i < KEYS; ++i)
      if (keys_[i].hit(p, s)) return press(static_cast<KeyId>(i));
    if (browse_key_.hit(p, s)) return open("browse", "browse_title");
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
    } else if (place == bg_) {
      bg_shown_ = state == tessera::PictureState::SHOWN;
      paint();
    }
  }

  void on_drag(const tessera::Drag &drag) override {
    if (!takeover_) return;
    Roster &roster = shelf_->roster;
    const Status s = status();
    const Player *p = selected_ >= 0 ? &roster.players[selected_] : nullptr;
    if (drag.part == seek_hit_) {
      if (!(p && can_command(s) && (p->features & F_SEEK) && p->duration > 0 && seek_w_ > 0)) {
        seek_drag_ = false;
        seek_preview_ = -1;
        paint();
        return;
      }
      auto value_at = [&](int x) -> int32_t {
        x = std::max(0, std::min(x, seek_w_));
        return static_cast<int32_t>((static_cast<int64_t>(p->duration) * x + seek_w_ / 2) / seek_w_);
      };
      if (drag.phase == tessera::Drag::DOWN) {
        seek_drag_ = true;
        seek_preview_ = value_at(drag.at.x);
        paint();
      } else if (drag.phase == tessera::Drag::MOVE) {
        if (!seek_drag_) return;
        seek_preview_ = value_at(drag.at.x);
        ui::detent(drag, seek_preview_, 0, p->duration);
        paint();
      } else if (drag.phase == tessera::Drag::UP) {
        const int32_t target = value_at(drag.at.x);
        seek_drag_ = false;
        seek_preview_ = -1;
        JsonDocument d;
        d["seek_position"] = target;
        if (!tessera::action("media_player.media_seek", p->entity, d.as<JsonVariantConst>())) {
          notice(plugin_->text("not_sent"));
        } else {
          Player &pl = roster.players[selected_];
          pl.position = target;
          pl.position_at = now_ ? now_ : tessera::epoch();
        }
        paint();
      } else if (drag.phase == tessera::Drag::LOST) {
        seek_drag_ = false;
        seek_preview_ = -1;
        paint();
      }
      return;
    }
    if (drag.part == vol_hit_) {
      if (!(p && can_command(s) && (p->features & F_VOLUME_SET) && p->volume >= 0 && vol_w_ > 0)) {
        vol_drag_ = false;
        vol_preview_ = -1;
        paint();
        return;
      }
      auto pct_at = [&](int x) -> int {
        x = std::max(0, std::min(x, vol_w_));
        return (x * 100 + vol_w_ / 2) / vol_w_;
      };
      if (drag.phase == tessera::Drag::DOWN) {
        vol_drag_ = true;
        vol_preview_ = pct_at(drag.at.x);
        paint();
      } else if (drag.phase == tessera::Drag::MOVE) {
        if (!vol_drag_) return;
        vol_preview_ = pct_at(drag.at.x);
        ui::detent(drag, vol_preview_, 0, 100);
        paint();
      } else if (drag.phase == tessera::Drag::UP) {
        const int pct = pct_at(drag.at.x);
        vol_drag_ = false;
        vol_preview_ = -1;
        bool sent = true;
        if (p->muted) sent = tessera::wish(p->entity, tessera::Wish::MUTED, "0");
        sent = tessera::wish(p->entity, tessera::Wish::VOLUME, std::to_string(pct)) && sent;
        if (!sent) {
          notice(plugin_->text("not_sent"));
        } else {
          Player &pl = roster.players[selected_];
          pl.volume = pct;
          pl.muted = false;
        }
        paint();
      } else if (drag.phase == tessera::Drag::LOST) {
        vol_drag_ = false;
        vol_preview_ = -1;
        paint();
      }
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

  // The full-bleed cover gets the same new-track inset as the compact one, so the screen asks for each new cover.
  void inset_for_bg(const Player &p) {
    const uint32_t mark = track_mark(p);
    if (mark == track_mark_) return;
    track_mark_ = mark;
    inset_ = next_inset(inset_, mark);
    const int w = std::max(1, bg_w_ - inset_w(inset_)), h = std::max(1, bg_h_ - inset_h(inset_));
    lv_obj_set_size(bg_, w, h);
    lv_obj_set_pos(bg_, inset_w(inset_) / 2, inset_h(inset_) / 2);
  }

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

  // Full-bleed layout when the tile takes the page over (plugin API 0.38): the cover fills the glass behind
  // the bars, dark scrims keep the overlay readable, and everything the finger touches lives in c.parent.
  void layout_takeover(const tessera::TileContext &c) {
    takeover_ = true;
    const int W = width_, H = height_, gap = ui::px(6);
    const Roster &roster = shelf_->roster;
    const int body_h = ui::line_height(Font::BODY), large_h = ui::line_height(Font::BODY_LARGE);
    const int key_h = std::min(ui::mm(10), std::max(ui::mm(8), H / 6));
    const int row_h = std::min(ui::mm(9), std::max(ui::mm(8), H / 7));
    const int top_h = std::min(ui::mm(8), std::max(ui::mm(7), H / 8));
    const int track_h = ui::mm(2);
    knob_ = ui::mm(3);

    // Backdrop: cover art on the whole glass, then two dark scrims (all of it, and a deeper band at the foot).
    if (c.backdrop) {
      bg_w_ = c.backdrop.width;
      bg_h_ = c.backdrop.height;
      bg_ = ui::picture(c.backdrop.room, tessera::Placeholder::NONE);
      lv_obj_set_pos(bg_, 0, 0);
      lv_obj_set_size(bg_, bg_w_, bg_h_);
      scrim_ = ui::block(c.backdrop.room, theme::TRACK);
      lv_obj_set_pos(scrim_, 0, 0);
      lv_obj_set_size(scrim_, bg_w_, bg_h_);
      lv_obj_set_style_radius(scrim_, 0, 0);
      lv_obj_set_style_bg_color(scrim_, ui::color(theme::SCRIM), 0);
      lv_obj_set_style_bg_opa(scrim_, 84, 0);
      const int foot = bg_h_ / 2;
      scrim_bottom_ = ui::block(c.backdrop.room, theme::TRACK);
      lv_obj_set_pos(scrim_bottom_, 0, bg_h_ - foot);
      lv_obj_set_size(scrim_bottom_, bg_w_, foot);
      lv_obj_set_style_radius(scrim_bottom_, 0, 0);
      lv_obj_set_style_bg_color(scrim_bottom_, ui::color(theme::SCRIM), 0);
      lv_obj_set_style_bg_opa(scrim_bottom_, 110, 0);
    }

    // Top row: player selector on the left, browse library and favourite heart on the right.
    const int fav_size = top_h;
    const int browse_x = W - 2 * fav_size - gap;
    const int sel_w = std::min(std::max(1, W - 2 * (fav_size + gap)), ui::mm(roster.count > 1 ? 52 : 40));
    if (sel_w > 0) {
      selector_.block = ui::block(c.parent, theme::TRACK);
      lv_obj_set_size(selector_.block, sel_w, top_h);
      lv_obj_set_pos(selector_.block, 0, 0);
      ui::takes_taps(selector_.block);
      selector_.icon = ui::label(selector_.block, Font::ICON_SMALL, theme::INK);
      const int ih = ui::line_height(Font::ICON_SMALL);
      lv_obj_set_pos(selector_.icon, ui::px(12), (top_h - ih) / 2);
      ui::set_text(selector_.icon, ui::icon(ICON_SPEAKER));
      selector_.word = ui::label(selector_.block, Font::BODY, theme::INK);
      const int wx = ui::px(12) + ih + ui::px(8);
      lv_obj_set_width(selector_.word, std::max(1, sel_w - wx - ui::px(12)));
      lv_obj_set_pos(selector_.word, wx, (top_h - body_h) / 2);
      selector_.x = 0, selector_.y = 0, selector_.w = sel_w, selector_.h = top_h, selector_.shown = true;
    }
    keys_[FAVOURITE] = make_key(c.parent, theme::TRACK, W - fav_size, 0, fav_size, top_h, ICON_HEART, Font::ICON);
    if (browse_x > 0)
      browse_key_ = make_key(c.parent, theme::TRACK, browse_x, 0, fav_size, top_h, ICON_BROWSE, Font::ICON);

    // Bottom stack, anchored at the safe area's foot.
    int bottom = H;
    const int keys_y = bottom - key_h;
    bottom = keys_y - gap;
    const int playlist_count = shelf_->playlists;
    int row_y = -1;
    if (playlist_count > 0 && bottom - row_h >= H * 45 / 100) {
      row_y = bottom - row_h;
      bottom = row_y - gap;
    }
    const int vol_y = bottom - row_h;
    bottom = vol_y - gap;
    const int seek_y = bottom - row_h;
    bottom = seek_y - gap;
    row_h_ = row_h;
    seek_y_ = seek_y;
    vol_y_ = vol_y;
    vol_x_ = 0;  // set with the volume hit area below

    // Title and artist sit just above the seek row, over the cover.
    const int title_h = ui::line_height(Font::HEADLINE);
    const int info_y = top_h + gap;
    const int info_h = std::max(0, seek_y - gap - info_y);
    title_ = ui::label(c.parent, Font::HEADLINE, theme::INK);
    lv_obj_set_width(title_, W);
    lv_obj_set_pos(title_, 0, info_y + std::max(0, info_h - title_h - large_h));
    ui::marquee(title_);
    line_ = ui::label(c.parent, Font::BODY_LARGE, theme::MUTED);
    lv_obj_set_width(line_, W);
    lv_obj_set_pos(line_, 0, info_y + std::max(0, info_h - large_h));

    // Seek bar: a transparent touch area as tall as a finger, with the visible track, fill, knob and times inside.
    seek_hit_ = ui::block(c.parent, theme::TRACK);
    lv_obj_set_style_bg_opa(seek_hit_, LV_OPA_TRANSP, 0);
    lv_obj_set_size(seek_hit_, W, row_h);
    lv_obj_set_pos(seek_hit_, 0, seek_y);
    ui::takes_drag(seek_hit_, tessera::Drags::ACROSS);
    seek_trk_y_ = ui::mm(1);
    seek_track_ = ui::block(seek_hit_, theme::TRACK);
    lv_obj_set_size(seek_track_, W, track_h);
    lv_obj_set_pos(seek_track_, 0, seek_trk_y_);
    lv_obj_set_style_radius(seek_track_, LV_RADIUS_CIRCLE, 0);
    seek_fill_ = ui::block(seek_hit_, theme::ACCENT);
    lv_obj_set_size(seek_fill_, 0, track_h);
    lv_obj_set_pos(seek_fill_, 0, seek_trk_y_);
    lv_obj_set_style_radius(seek_fill_, LV_RADIUS_CIRCLE, 0);
    seek_knob_ = ui::block(seek_hit_, theme::INK);
    lv_obj_set_size(seek_knob_, knob_, knob_);
    lv_obj_set_style_radius(seek_knob_, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_pos(seek_knob_, 0, seek_trk_y_ + (track_h - knob_) / 2);
    seek_w_ = W;
    const int time_y = seek_trk_y_ + track_h + ui::px(6);
    seek_elapsed_ = ui::label(seek_hit_, Font::BODY, theme::MUTED);
    lv_obj_set_pos(seek_elapsed_, 0, time_y);
    seek_total_ = ui::label(seek_hit_, Font::BODY, theme::MUTED);
    lv_obj_set_width(seek_total_, std::max(1, W / 3));
    lv_obj_set_style_text_align(seek_total_, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_pos(seek_total_, W - W / 3, time_y);

    // Volume row: mute key, slider, percent.
    const int msize = std::min(row_h, ui::mm(9));
    mute_key_ = make_key(c.parent, theme::TRACK, 0, vol_y + (row_h - msize) / 2, msize, msize, ICON_VOLUME_UP, Font::ICON);
    const int pct_w = std::max(ui::mm(10), ui::text_width("100%", Font::BODY) + ui::px(8));
    const int vol_x = msize + gap;
    vol_x_ = vol_x;
    const int vw = std::max(1, W - vol_x - gap - pct_w);
    vol_hit_ = ui::block(c.parent, theme::TRACK);
    lv_obj_set_style_bg_opa(vol_hit_, LV_OPA_TRANSP, 0);
    lv_obj_set_size(vol_hit_, vw, row_h);
    lv_obj_set_pos(vol_hit_, vol_x, vol_y);
    ui::takes_drag(vol_hit_, tessera::Drags::ACROSS);
    vol_trk_y_ = (row_h - track_h) / 2;
    vol_track_ = ui::block(vol_hit_, theme::TRACK);
    lv_obj_set_size(vol_track_, vw, track_h);
    lv_obj_set_pos(vol_track_, 0, vol_trk_y_);
    lv_obj_set_style_radius(vol_track_, LV_RADIUS_CIRCLE, 0);
    vol_fill_ = ui::block(vol_hit_, theme::ACCENT);
    lv_obj_set_size(vol_fill_, 0, track_h);
    lv_obj_set_pos(vol_fill_, 0, vol_trk_y_);
    lv_obj_set_style_radius(vol_fill_, LV_RADIUS_CIRCLE, 0);
    vol_knob_ = ui::block(vol_hit_, theme::INK);
    lv_obj_set_size(vol_knob_, knob_, knob_);
    lv_obj_set_style_radius(vol_knob_, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_pos(vol_knob_, 0, vol_trk_y_ + (track_h - knob_) / 2);
    vol_w_ = vw;
    vol_pct_ = ui::label(c.parent, Font::BODY, theme::INK);
    lv_obj_set_width(vol_pct_, pct_w);
    lv_obj_set_style_text_align(vol_pct_, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_pos(vol_pct_, W - pct_w, vol_y + (row_h - body_h) / 2);

    // Playlist row above the keys.
    shown_playlists_ = 0;
    if (row_y >= 0) {
      const int min_w = ui::mm(16);
      const int fit = std::max(1, (W + gap) / (min_w + gap));
      const bool more = playlist_count > fit;
      shown_playlists_ = more ? std::max(0, fit - 1) : playlist_count;
      const int n = shown_playlists_ + (more ? 1 : 0);
      if (n > 0) {
        const int kw = (W - (n - 1) * gap) / n;
        const int ih = ui::line_height(Font::ICON_SMALL);
        for (int i = 0; i < n; ++i) {
          Key k;
          const bool is_more = more && i == n - 1;
          k.block = ui::block(c.parent, theme::TRACK);
          lv_obj_set_size(k.block, kw, row_h);
          lv_obj_set_pos(k.block, i * (kw + gap), row_y);
          ui::takes_taps(k.block);
          k.icon = ui::label(k.block, Font::ICON_SMALL, theme::INK);
          lv_obj_set_pos(k.icon, ui::px(6), (row_h - ih) / 2);
          ui::set_text(k.icon, ui::icon(is_more ? ICON_PLAYLIST : shelf_->playlist[i].icon));
          k.word = ui::label(k.block, Font::BODY, theme::INK);
          const int wx = ui::px(10) + ih;
          lv_obj_set_width(k.word, std::max(1, kw - wx - ui::px(4)));
          lv_obj_set_pos(k.word, wx, (row_h - body_h) / 2);
          ui::set_text(k.word, is_more ? plugin_->text("more") : std::string(shelf_->playlist[i].label));
          k.x = i * (kw + gap), k.y = row_y, k.w = kw, k.h = row_h, k.shown = true;
          if (is_more)
            more_ = k;
          else
            playlist_keys_[i] = k;
        }
      }
    }

    // Transport row: shuffle, previous, play, next, repeat.
    const KeyId order[5] = {SHUFFLE, PREVIOUS, PLAY, NEXT, REPEAT};
    const int kw = (W - 4 * gap) / 5;
    for (int i = 0; i < 5; ++i) {
      const KeyId id = order[i];
      keys_[id] = make_key(c.parent, id == PLAY ? theme::ACCENT : theme::TRACK, i * (kw + gap), keys_y, kw, key_h,
                           icon_of(id), Font::ICON);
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
    fill(browse_key_.block, theme::TRACK);
    ink(browse_key_.icon, theme::INK);
    if (mute_key_.block) ink(mute_key_.icon, theme::INK);
    fill(seek_track_, theme::TRACK);
    fill(seek_fill_, theme::ACCENT);
    fill(seek_knob_, theme::INK);
    ink(seek_elapsed_, theme::MUTED);
    ink(seek_total_, theme::MUTED);
    fill(vol_track_, theme::TRACK);
    fill(vol_fill_, theme::ACCENT);
    fill(vol_knob_, theme::INK);
    ink(vol_pct_, theme::INK);
  }

  static uint32_t icon_of(KeyId k) {
    switch (k) {
      case PREVIOUS: return ICON_PREVIOUS;
      case NEXT: return ICON_NEXT;
      case VOL_DOWN: return ICON_VOLUME_DOWN;
      case VOL_UP: return ICON_VOLUME_UP;
      case SHUFFLE: return ICON_SHUFFLE;
      case REPEAT: return ICON_REPEAT;
      case FAVOURITE: return ICON_HEART;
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
      case REPEAT: {
        const char *next = !strcmp(p.repeat, "off") ? "all" : (!strcmp(p.repeat, "all") ? "one" : "off");
        sent = tessera::wish(p.entity, tessera::Wish::REPEAT, next);
        break;
      }
      case FAVOURITE: {
        char fav[ENTITY_LEN + 40] = "";
        if (!strncmp(p.entity, "media_player.", 13) && p.entity[13])
          std::snprintf(fav, sizeof(fav), "button.%s_favorite_current_song", p.entity + 13);
        sent = fav[0] && tessera::action("button.press", fav);
        if (sent) favorite_flash_until_ = (now_ ? now_ : tessera::epoch()) + 2;
        break;
      }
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
    if (takeover_) {
      const bool cover = media && selected_ == own_ && own_ >= 0;
      if (bg_) {
        if (cover) inset_for_bg(*p);
        ui::set_picture(bg_, cover ? std::string("cover:") + p->entity : std::string(""), tessera::Fit::COVER);
      }
    } else {
      const bool cover = art_ && media && selected_ == own_ && own_ >= 0;
      if (cover) inset_for(*p);
      if (art_) ui::set_picture(art_, cover ? std::string("cover:") + p->entity : std::string(""), tessera::Fit::COVER);
      show(art_icon_, !(cover && art_shown_));
      ui::set_text(art_icon_, ui::icon(icon));
    }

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

    // Takeover controls: the seek bar, the volume slider and the times.
    if (takeover_) {
      const int32_t at = media ? elapsed(*p, now_) : -1;
      const int32_t dur = media ? p->duration : -1;
      const bool seekable = media && at >= 0 && dur > 0;
      int32_t shown = seekable ? at : 0;
      if (seek_drag_ && seek_preview_ >= 0) shown = seek_preview_;
      if (seek_elapsed_) {
        char a[16], b[16];
        duration_text(seekable ? shown : -1, a, sizeof(a));
        duration_text(seekable ? dur : -1, b, sizeof(b));
        ui::set_text(seek_elapsed_, a);
        ui::set_text(seek_total_, b);
        show(seek_elapsed_, seekable);
        show(seek_total_, seekable);
      }
      show(seek_track_, seekable);
      show(seek_fill_, seekable);
      show(seek_knob_, seekable);
      if (seekable) {
        const int fw = static_cast<int>(static_cast<int64_t>(seek_w_) * std::min<int32_t>(shown, dur) / dur);
        lv_obj_set_width(seek_fill_, std::max(0, fw));
        int kx = fw - knob_ / 2;
        if (kx < 0) kx = 0;
        if (kx > seek_w_ - knob_) kx = std::max(0, seek_w_ - knob_);
        lv_obj_set_pos(seek_knob_, kx, seek_trk_y_ + (ui::mm(2) - knob_) / 2);
      }
      const int volume = p && p->volume >= 0 ? (vol_drag_ && vol_preview_ >= 0 ? vol_preview_ : p->volume) : -1;
      if (vol_pct_) {
        char v[8] = "--";
        if (volume >= 0) std::snprintf(v, sizeof(v), "%d%%", volume);
        ui::set_text(vol_pct_, v);
        const bool vol_ok = p && volume >= 0;
        show(vol_track_, vol_ok);
        show(vol_fill_, vol_ok);
        show(vol_knob_, vol_ok);
        show(vol_pct_, vol_ok);
        if (vol_ok) {
          const int fw = (vol_w_ * volume + 50) / 100;
          lv_obj_set_width(vol_fill_, std::max(0, fw));
          int kx = fw - knob_ / 2;
          if (kx < 0) kx = 0;
          if (kx > vol_w_ - knob_) kx = std::max(0, vol_w_ - knob_);
          lv_obj_set_pos(vol_knob_, kx, vol_trk_y_ + (ui::mm(2) - knob_) / 2);
        }
      }
    }

    // The keys: faded where the player or the moment does not take them.
    const bool live = can_command(s) && p;
    for (int i = 0; i < KEYS; ++i) {
      Key &k = keys_[i];
      if (!k.block) continue;
      const bool on = enabled(static_cast<KeyId>(i));
      // Play is the accent key; shuffle, repeat and a favourite just sent glow while on.
      const bool repeat_on = p && p->repeat[0] && strcmp(p->repeat, "off") != 0;
      const bool fav_flash = i == FAVOURITE && favorite_flash_until_ > (now_ ? now_ : tessera::epoch());
      const bool accent = i == PLAY || (p && ((i == SHUFFLE && on && p->shuffle) || (i == REPEAT && on && repeat_on) ||
                                              (i == FAVOURITE && fav_flash)));
      if (i == SHUFFLE || i == REPEAT || i == FAVOURITE)
        ui::set_fill(k.block, accent ? Tone::ACCENT : Tone::NORMAL, theme::TRACK);
      ui::set_color(k.icon, on ? (accent ? theme::ON_ACCENT : theme::INK) : theme::SUBTLE);
      if (i == PLAY) ui::set_text(k.icon, ui::icon(s == Status::PLAYING ? ICON_PAUSE : ICON_PLAY));
      if (i == VOL_DOWN) ui::set_text(k.icon, ui::icon(p && p->muted ? ICON_MUTED : ICON_VOLUME_DOWN));
      if (i == REPEAT) ui::set_text(k.icon, ui::icon(p && !strcmp(p->repeat, "one") ? ICON_REPEAT_ONCE : ICON_REPEAT));
      if (i == FAVOURITE) ui::set_text(k.icon, ui::icon(ICON_HEART));
    }
    if (mute_key_.block) {
      const bool can_mute = p && can_command(s) && (p->features & F_VOLUME_MUTE);
      ui::set_color(mute_key_.icon, can_mute ? theme::INK : theme::SUBTLE);
      ui::set_text(mute_key_.icon, ui::icon(p && p->muted ? ICON_MUTED : ICON_VOLUME_UP));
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
  bool art_shown_ = false, bg_shown_ = false, too_large_ = false, takeover_ = false;
  bool seek_drag_ = false, vol_drag_ = false;
  int seek_preview_ = -1, vol_preview_ = -1;
  uint32_t favorite_flash_until_ = 0;
  uint32_t track_mark_ = 0;  // the track whose cover the place shows (track_mark), 0 for none yet
  uint8_t inset_ = 0;
  int art_x_ = 0, art_y_ = 0, art_side_ = 0, bar_x_ = 0, bar_w_ = 0, fill_w_ = -1;
  int bg_w_ = 0, bg_h_ = 0, seek_w_ = 0, vol_w_ = 0, knob_ = 0, seek_trk_y_ = 0, vol_trk_y_ = 0;
  int row_h_ = 0, seek_y_ = 0, vol_y_ = 0, vol_x_ = 0;
  lv_obj_t *art_ground_ = nullptr, *art_ = nullptr, *art_icon_ = nullptr, *title_ = nullptr, *line_ = nullptr,
           *time_ = nullptr, *bar_ = nullptr, *fill_ = nullptr;
  lv_obj_t *bg_ = nullptr, *scrim_ = nullptr, *scrim_bottom_ = nullptr;
  lv_obj_t *seek_hit_ = nullptr, *seek_track_ = nullptr, *seek_fill_ = nullptr, *seek_knob_ = nullptr,
           *seek_elapsed_ = nullptr, *seek_total_ = nullptr;
  lv_obj_t *vol_hit_ = nullptr, *vol_track_ = nullptr, *vol_fill_ = nullptr, *vol_knob_ = nullptr, *vol_pct_ = nullptr;
  Key keys_[KEYS], selector_, more_, playlist_keys_[MAX_PLAYLISTS], mute_key_, browse_key_;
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
    copy(own_, sizeof(own_), c.entity ? c.entity : "");
    const int n = kind_ == PLAYERS ? shelf_->roster.count : shelf_->playlists;
    rows_ = std::min(n, static_cast<int>(MAX_ROWS));
    const int gap = ui::px(6);
    // Rows of 7 to 12 mm, as many as the card holds: a small screen shows the first ones.
    row_h_ = rows_ ? std::max(ui::mm(7), std::min(ui::mm(12), (c.height - (rows_ - 1) * gap) / rows_)) : 0;
    while (rows_ > 1 && rows_ * row_h_ + (rows_ - 1) * gap > c.height) --rows_;
    gap_ = gap;
    // The players card can also manage the tile's group (when its own entity is a group) and move the queue.
    const int own_slot = kind_ == PLAYERS ? shelf_->roster.find(own_) : -1;
    group_col_ = kind_ == PLAYERS && own_slot >= 0 && shelf_->roster.players[own_slot].is_group;
    btn_gap_ = ui::px(8);
    btn_ = kind_ == PLAYERS && rows_ ? std::min(row_h_ - ui::px(8), ui::mm(9)) : 0;
    const int actions_w = btn_ > 0 ? btn_ + (group_col_ ? btn_ + btn_gap_ : 0) : 0;
    const int right = c.width - ui::px(8);
    group_x_ = group_col_ && btn_ > 0 ? right - btn_ : -1;
    transfer_x_ = btn_ > 0 ? (group_col_ ? right - btn_ - btn_gap_ - btn_ : right - btn_) : -1;
    btn_y_ = btn_ > 0 ? (row_h_ - btn_) / 2 : 0;
    const int body_h = ui::line_height(Font::BODY_LARGE), small_h = ui::line_height(Font::BODY);
    const int small_icon_h = ui::line_height(Font::ICON_SMALL);
    for (int i = 0; i < rows_; ++i) {
      Row &r = row_[i];
      r.block = ui::block(c.parent, theme::TRACK);
      lv_obj_set_size(r.block, c.width, row_h_);
      lv_obj_set_pos(r.block, 0, i * (row_h_ + gap));
      ui::takes_taps(r.block);
      r.icon = ui::label(r.block, Font::ICON_SMALL, theme::INK);
      lv_obj_set_pos(r.icon, ui::px(10), (row_h_ - small_icon_h) / 2);
      const int wx = ui::px(18) + small_icon_h;
      const int state_w = kind_ == PLAYERS ? c.width / 4 : 0;
      const int reserved = kind_ == PLAYERS ? actions_w + state_w + ui::px(18) : ui::px(10);
      r.name = ui::label(r.block, Font::BODY_LARGE, theme::INK);
      lv_obj_set_width(r.name, std::max(1, c.width - wx - reserved));
      lv_obj_set_pos(r.name, wx, (row_h_ - body_h) / 2);
      if (kind_ == PLAYERS) {
        r.state = ui::label(r.block, Font::BODY, theme::MUTED);
        lv_obj_set_width(r.state, state_w);
        lv_obj_set_style_text_align(r.state, LV_TEXT_ALIGN_RIGHT, 0);
        lv_obj_set_pos(r.state, c.width - actions_w - state_w - ui::px(10), (row_h_ - small_h) / 2);
        if (btn_ > 0) {
          r.transfer_icon = ui::label(r.block, Font::ICON_SMALL, theme::INK);
          lv_obj_set_width(r.transfer_icon, btn_);
          lv_obj_set_style_text_align(r.transfer_icon, LV_TEXT_ALIGN_CENTER, 0);
          lv_obj_set_pos(r.transfer_icon, transfer_x_, (row_h_ - small_icon_h) / 2);
          ui::set_text(r.transfer_icon, ui::icon(ICON_PLAYLIST));
          if (group_col_) {
            r.group_icon = ui::label(r.block, Font::ICON_SMALL, theme::INK);
            lv_obj_set_width(r.group_icon, btn_);
            lv_obj_set_style_text_align(r.group_icon, LV_TEXT_ALIGN_CENTER, 0);
            lv_obj_set_pos(r.group_icon, group_x_, (row_h_ - small_icon_h) / 2);
          }
        }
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

  bool in_button(int x, int row_top, tessera::Point p) const {
    return btn_ > 0 && x >= 0 && p.x >= x && p.x < x + btn_ && p.y >= row_top + btn_y_ &&
           p.y < row_top + btn_y_ + btn_;
  }

  void on_tap() override {
    if (!shelf_ || !row_h_) return;
    const tessera::Point p = tessera::tap_point();
    if (p.y < 0) return;
    const int i = p.y / (row_h_ + gap_);
    if (i < 0 || i >= rows_ || p.y - i * (row_h_ + gap_) > row_h_) return;
    if (kind_ == PLAYERS) {
      Player &pl = shelf_->roster.players[i];
      const int row_top = i * (row_h_ + gap_);
      // Group membership toggle: add this player to the tile's own group player, or remove it.
      if (group_col_ && strcmp(pl.entity, own_) != 0 && in_button(group_x_, row_top, p)) {
        if (!reachable(pl.state)) return;
        const bool joining = !pl.in_group;
        bool sent;
        if (joining) {
          JsonDocument d;
          JsonArray members = d["group_members"].to<JsonArray>();
          members.add(pl.entity);
          sent = tessera::action("media_player.join", own_, d.as<JsonVariantConst>());
        } else {
          sent = tessera::action("media_player.unjoin", pl.entity);
        }
        if (sent) {
          pl.in_group = joining;
          shelf_->version++;
          paint();
        }
        return;
      }
      // Transfer the selected player's queue to this player, then make it the player the tile acts on.
      if (in_button(transfer_x_, row_top, p) && strcmp(pl.entity, shelf_->selected) != 0) {
        if (!reachable(pl.state)) return;
        JsonDocument d;
        if (shelf_->selected[0]) d["source_player"] = shelf_->selected;
        d["auto_play"] = true;
        if (!tessera::action("music_assistant.transfer_queue", pl.entity, d.as<JsonVariantConst>())) return;
        copy(shelf_->choice.chosen, sizeof(shelf_->choice.chosen), pl.entity);
        copy(shelf_->selected, sizeof(shelf_->selected), pl.entity);
        plugin_->set_last_chosen(pl.entity);
        shelf_->version++;
        tessera::refresh();
        tessera::close_card();
        return;
      }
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
    lv_obj_t *block = nullptr, *icon = nullptr, *name = nullptr, *state = nullptr, *transfer_icon = nullptr,
             *group_icon = nullptr;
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
      if (r.transfer_icon) {
        show(r.transfer_icon, !chosen);
        ui::set_color(r.transfer_icon, there ? theme::INK : theme::SUBTLE);
      }
      if (r.group_icon) {
        const bool self = strcmp(pl.entity, own_) == 0;
        show(r.group_icon, !self);
        if (!self) {
          ui::set_text(r.group_icon, ui::icon(pl.in_group ? ICON_MINUS : ICON_PLUS));
          ui::set_color(r.group_icon, chosen ? theme::ON_ACCENT : (pl.in_group ? theme::ACCENT : (there ? theme::INK : theme::SUBTLE)));
        }
      }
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
  char own_[ENTITY_LEN] = "";
  bool group_col_ = false;
  int btn_ = 0, btn_gap_ = 0, btn_y_ = 0, group_x_ = -1, transfer_x_ = -1;
  Row row_[MAX_ROWS];
  int rows_ = 0, row_h_ = 0, gap_ = 0;
  uint32_t seen_ = 0;
};

// ---- the library browser: browse Music Assistant's library and its favourites, a page at a time ----

struct BrowseKind {
  const char *type;
  const char *word;
};
static const BrowseKind BROWSE_KINDS[] = {
    {"playlist", "browse_playlists"}, {"album", "browse_albums"}, {"artist", "browse_artists"},
    {"track", "browse_tracks"},     {"radio", "browse_radio"},
};

// A card over the page: kind keys and a favourites heart at the top, a paged list of Music Assistant's library, and
// previous/next keys at the foot. The library is asked of Home Assistant through the app
// (music_assistant.get_library), the config entry found once with config_entries/get. A tap on a row plays it on the
// player selected on the controller and closes the card.
class BrowseCard : public tessera::Card {
 public:
  explicit BrowseCard(MaController *plugin) : plugin_(plugin) {}
  ~BrowseCard() override {
    if (plugin_->browse_card_ == this) plugin_->browse_card_ = nullptr;
  }

  void open(const tessera::CardContext &c) override {
    plugin_->browse_card_ = this;
    shelf_ = plugin_->shelf_for(c.tile, c.entity);
    width_ = c.width;
    gap_ = ui::px(6);
    const int top_h = std::min(ui::mm(9), std::max(ui::mm(7), c.height / 8));
    top_h_ = top_h;
    chip_kw_ = (width_ - 5 * gap_) / 6;
    for (int i = 0; i < 5; ++i) {
      kind_key_[i] = chip(c.parent, i * (chip_kw_ + gap_), 0, chip_kw_, top_h);
      kind_text_[i] = ui::label(kind_key_[i], Font::BODY, theme::INK);
      lv_obj_set_width(kind_text_[i], chip_kw_);
      lv_obj_set_style_text_align(kind_text_[i], LV_TEXT_ALIGN_CENTER, 0);
      lv_obj_set_pos(kind_text_[i], 0, (top_h - ui::line_height(Font::BODY)) / 2);
      ui::set_text(kind_text_[i], plugin_->text(BROWSE_KINDS[i].word));
    }
    fav_key_ = chip(c.parent, 5 * (chip_kw_ + gap_), 0, chip_kw_, top_h);
    fav_icon_ = ui::label(fav_key_, Font::ICON, theme::INK);
    lv_obj_set_width(fav_icon_, chip_kw_);
    lv_obj_set_style_text_align(fav_icon_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(fav_icon_, 0, (top_h - ui::line_height(Font::ICON)) / 2);
    ui::set_text(fav_icon_, ui::icon(ICON_HEART));

    keys_y_ = c.height - top_h;
    rows_top_ = top_h + gap_;
    const int rows_bottom = keys_y_ - gap_;
    const int room = std::max(1, rows_bottom - rows_top_);
    const int min_row = std::max(ui::mm(7), ui::line_height(Font::BODY_LARGE) + ui::px(16));
    rows_ = std::max(1, std::min(MAX_ROWS, (room + gap_) / (min_row + gap_)));
    row_h_ = (room - (rows_ - 1) * gap_) / rows_;
    for (int i = 0; i < rows_; ++i) {
      row_block_[i] = ui::block(c.parent, theme::TRACK);
      lv_obj_set_size(row_block_[i], width_, row_h_);
      lv_obj_set_pos(row_block_[i], 0, rows_top_ + i * (row_h_ + gap_));
      row_name_[i] = ui::label(row_block_[i], Font::BODY_LARGE, theme::INK);
      row_artist_[i] = ui::label(row_block_[i], Font::BODY, theme::MUTED);
    }
    const int nav = top_h;
    prev_key_ = chip(c.parent, 0, keys_y_, nav, nav);
    prev_icon_ = ui::label(prev_key_, Font::ICON, theme::INK);
    lv_obj_set_width(prev_icon_, nav);
    lv_obj_set_style_text_align(prev_icon_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(prev_icon_, 0, (nav - ui::line_height(Font::ICON)) / 2);
    ui::set_text(prev_icon_, ui::icon(ICON_CHEVRON_LEFT));
    next_key_ = chip(c.parent, width_ - nav, keys_y_, nav, nav);
    next_icon_ = ui::label(next_key_, Font::ICON, theme::INK);
    lv_obj_set_width(next_icon_, nav);
    lv_obj_set_style_text_align(next_icon_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(next_icon_, 0, (nav - ui::line_height(Font::ICON)) / 2);
    ui::set_text(next_icon_, ui::icon(ICON_CHEVRON_RIGHT));
    page_label_ = ui::label(c.parent, Font::BODY, theme::MUTED);
    lv_obj_set_width(page_label_, std::max(1, width_ - 2 * nav - 2 * gap_));
    lv_obj_set_style_text_align(page_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(page_label_, nav + gap_, keys_y_ + (nav - ui::line_height(Font::BODY)) / 2);
    note_ = ui::text(c.parent, Font::BODY, theme::MUTED);
    lv_obj_set_size(note_, width_, std::max(1, 2 * ui::line_height(Font::BODY)));
    lv_obj_set_style_text_align(note_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(note_, 0, rows_top_ + std::max(0, (room - 2 * ui::line_height(Font::BODY)) / 2));

    kind_ = 0;
    favorites_ = true;
    offset_ = 0;
    count_ = 0;
    fetched_ = 0;
    more_ = false;
    state_ = AskState::UNSENT;
    entry_asked_ = 0;
    asked_ = 0;
    paint();
    ask();
    paint();
  }

  void answer(JsonObjectConst m) {
    const uint32_t re = m["re"] | 0u;
    if (!re) return;
    if (entry_asked_ && re == entry_asked_) {
      entry_asked_ = 0;
      if (m["ok"] | false) {
        for (JsonObjectConst entry : m["result"].as<JsonArrayConst>()) {
          const char *domain = entry["domain"] | "";
          const char *state = entry["state"] | "";
          if (!strcmp(domain, "music_assistant") && !strcmp(state, "loaded")) {
            plugin_->set_config_entry(entry["entry_id"] | "");
            break;
          }
        }
      }
      if (plugin_->config_entry()[0]) {
        ask();
      } else {
        state_ = AskState::FAILED;
      }
      paint();
      return;
    }
    if (!asked_ || re != asked_) return;
    asked_ = 0;
    if (!(m["ok"] | false)) {
      give_up();
      return paint();
    }
    int got = 0;
    for (JsonObjectConst item : m["result"]["items"].as<JsonArrayConst>()) {
      if (count_ >= rows_) break;
      ++got;
      ++fetched_;
      const char *uri = item["uri"] | "";
      if (!uri[0]) continue;
      copy(items_[count_].name, sizeof(items_[count_].name), item["name"] | uri);
      copy(items_[count_].uri, sizeof(items_[count_].uri), uri);
      join_artists(item["artists"].as<JsonArrayConst>(), items_[count_].artist, sizeof(items_[count_].artist));
      ++count_;
    }
    if (count_ >= rows_) {
      more_ = true;
      state_ = AskState::SHOWN;
    } else if (got > 0) {
      request();
    } else if (count_ == 0 && offset_ > 0) {
      offset_ = 0;
      ask();
    } else {
      state_ = AskState::SHOWN;
    }
    paint();
  }

  void on_tick(uint32_t) override {
    const uint32_t now = esphome::millis();
    if (state_ == AskState::ASKING && now - asked_at_ >= ANSWER_MS) {
      give_up();
      paint();
    } else if (state_ == AskState::UNSENT && now - asked_at_ >= 5000) {
      ask();
      paint();
    }
  }

  void on_theme() override { paint(); }

  void on_tap() override {
    const tessera::Point p = tessera::tap_point();
    if (p.x < 0) return;
    // The kind keys and the favourites heart.
    if (p.y < top_h_) {
      const int i = p.x / (chip_kw_ + gap_);
      if (i == 5) {
        favorites_ = !favorites_;
      } else if (i >= 0 && i < 5) {
        if (i == kind_) return;
        kind_ = i;
      } else {
        return;
      }
      offset_ = 0;
      ask();
      paint();
      return;
    }
    // The previous and next page keys.
    if (p.y >= keys_y_ - gap_ / 2) {
      if (p.x < top_h_ + gap_ && offset_ > 0) {
        offset_ = std::max(0, offset_ - rows_);
        ask();
      } else if (p.x >= width_ - top_h_ - gap_ && more_) {
        offset_ += std::max(1, fetched_);
        ask();
      }
      return paint();
    }
    // No rows: a tap retries after a failure.
    if (count_ == 0) {
      if (state_ == AskState::FAILED || state_ == AskState::UNSENT) {
        ask();
        paint();
      }
      return;
    }
    const int row = (p.y - rows_top_) / (row_h_ + gap_);
    if (row < 0 || row >= count_) return;
    const int row_top = rows_top_ + row * (row_h_ + gap_);
    if (p.y < row_top || p.y >= row_top + row_h_) return;
    const char *player = player_entity();
    if (!player[0]) return;
    JsonDocument d;
    d["media_id"] = items_[row].uri;
    d["media_type"] = BROWSE_KINDS[kind_].type;
    d["enqueue"] = "replace";
    if (!tessera::action("music_assistant.play_media", player, d.as<JsonVariantConst>())) return;
    tessera::refresh();
    tessera::close_card();
  }

 private:
  enum class AskState : uint8_t { UNSENT, ASKING, SHOWN, FAILED };
  static constexpr int MAX_ROWS = 8;
  static constexpr uint32_t ANSWER_MS = 15000;
  struct Item {
    char name[52] = {};
    char uri[52] = {};
    char artist[52] = {};
  };

  static lv_obj_t *chip(lv_obj_t *parent, int x, int y, int w, int h) {
    lv_obj_t *o = ui::block(parent, theme::TRACK);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(o, w, h);
    lv_obj_set_pos(o, x, y);
    return o;
  }

  static void join_artists(JsonArrayConst artists, char *out, size_t size) {
    out[0] = 0;
    size_t used = 0;
    for (JsonObjectConst artist : artists) {
      const char *name = artist["name"] | "";
      if (!name[0]) continue;
      const size_t need = strlen(name) + (used ? 2 : 0);
      if (used + need >= size) break;
      used += snprintf(out + used, size - used, "%s%s", used ? ", " : "", name);
    }
  }

  const char *player_entity() const {
    if (!shelf_) return "";
    if (shelf_->selected[0]) return shelf_->selected;
    return shelf_->roster.count ? shelf_->roster.players[0].entity : "";
  }

  void ask() {
    count_ = 0;
    fetched_ = 0;
    more_ = false;
    if (!plugin_->config_entry()[0]) {
      ask_entry();
      return;
    }
    request();
  }

  void ask_entry() {
    asked_at_ = esphome::millis();
    JsonDocument req;
    req["ask"] = "config_entries/get";
    req["data"]["domain"] = "music_assistant";
    entry_asked_ = tessera::send(plugin_, req.as<JsonObjectConst>());
    state_ = entry_asked_ ? AskState::ASKING : AskState::UNSENT;
  }

  void request() {
    asked_at_ = esphome::millis();
    JsonDocument req;
    req["ask"] = "call_service:music_assistant.get_library";
    req["data"]["config_entry_id"] = plugin_->config_entry();
    req["data"]["media_type"] = BROWSE_KINDS[kind_].type;
    req["data"]["limit"] = rows_ - count_;
    req["data"]["offset"] = offset_ + fetched_;
    req["data"]["order_by"] = "name";
    if (favorites_) req["data"]["favorite"] = true;
    asked_ = tessera::send(plugin_, req.as<JsonObjectConst>());
    state_ = asked_ ? AskState::ASKING : AskState::UNSENT;
  }

  void give_up() {
    if (count_ > 0) {
      more_ = true;
      state_ = AskState::SHOWN;
    } else {
      state_ = AskState::FAILED;
    }
  }

  void paint() {
    for (int i = 0; i < 5; ++i) {
      const bool active = i == kind_;
      ui::set_fill(kind_key_[i], active ? Tone::ACCENT : Tone::NORMAL, theme::TRACK);
      ui::set_color(kind_text_[i], active ? theme::ON_ACCENT : theme::INK);
    }
    ui::set_fill(fav_key_, favorites_ ? Tone::ACCENT : Tone::NORMAL, theme::TRACK);
    ui::set_color(fav_icon_, favorites_ ? theme::ON_ACCENT : theme::INK);
    const bool has_rows = count_ > 0;
    const int pad = ui::px(12), inner = std::max(1, width_ - 2 * pad);
    for (int i = 0; i < rows_; ++i) {
      if (!has_rows || i >= count_) {
        show(row_block_[i], false);
        continue;
      }
      show(row_block_[i], true);
      ui::set_fill(row_block_[i], Tone::NORMAL, theme::TRACK);
      const Item &it = items_[i];
      ui::set_text(row_name_[i], it.name);
      ui::set_color(row_name_[i], theme::INK);
      const int name_w = ui::text_width(it.name, Font::BODY_LARGE);
      if (it.artist[0]) {
        const int artist_w = ui::text_width(it.artist, Font::BODY);
        const int w = std::min(name_w, std::max(inner / 2, inner - ui::px(10) - artist_w));
        lv_obj_set_width(row_name_[i], std::max(1, w));
        lv_obj_set_x(row_name_[i], pad);
        lv_obj_set_y(row_name_[i], (row_h_ - ui::line_height(Font::BODY_LARGE)) / 2);
        lv_obj_set_pos(row_artist_[i], pad + w + ui::px(10), (row_h_ - ui::line_height(Font::BODY)) / 2);
        lv_obj_set_width(row_artist_[i], std::max(1, inner - w - ui::px(10)));
        ui::set_text(row_artist_[i], it.artist);
        ui::set_color(row_artist_[i], theme::MUTED);
        show(row_artist_[i], true);
      } else {
        lv_obj_set_width(row_name_[i], inner);
        lv_obj_set_pos(row_name_[i], pad, (row_h_ - ui::line_height(Font::BODY_LARGE)) / 2);
        show(row_artist_[i], false);
      }
    }
    const char *note = "";
    if (state_ == AskState::FAILED)
      note = "browse_failed";
    else if (!has_rows)
      note = state_ == AskState::SHOWN ? (favorites_ ? "browse_no_favorites" : "browse_none") : "browse_waiting";
    ui::set_text(note_, note[0] ? plugin_->text(note) : "");
    show(note_, note[0] != 0);
    const bool prev_ok = has_rows && offset_ > 0;
    const bool next_ok = has_rows && more_;
    show(prev_key_, prev_ok);
    show(next_key_, next_ok);
    if (has_rows) {
      const long page = offset_ / std::max(1, rows_) + 1;
      ui::set_text(page_label_, tessera::format(plugin_->text("browse_page"), page));
    } else {
      ui::set_text(page_label_, "");
    }
    show(page_label_, has_rows);
    ui::set_color(page_label_, theme::MUTED);
    ui::set_color(note_, theme::MUTED);
    ui::set_color(prev_icon_, theme::INK);
    ui::set_color(next_icon_, theme::INK);
  }

  MaController *plugin_;
  Shelf *shelf_ = nullptr;
  int kind_ = 0, offset_ = 0, count_ = 0, fetched_ = 0, rows_ = 1;
  bool favorites_ = true, more_ = false;
  AskState state_ = AskState::UNSENT;
  uint32_t entry_asked_ = 0, asked_ = 0, asked_at_ = 0;
  int width_ = 0, gap_ = 0, top_h_ = 0, chip_kw_ = 0, keys_y_ = 0, rows_top_ = 0, row_h_ = 0;
  Item items_[MAX_ROWS];
  lv_obj_t *kind_key_[5] = {}, *kind_text_[5] = {}, *fav_key_ = nullptr, *fav_icon_ = nullptr;
  lv_obj_t *row_block_[MAX_ROWS] = {}, *row_name_[MAX_ROWS] = {}, *row_artist_[MAX_ROWS] = {};
  lv_obj_t *prev_key_ = nullptr, *prev_icon_ = nullptr, *next_key_ = nullptr, *next_icon_ = nullptr;
  lv_obj_t *page_label_ = nullptr, *note_ = nullptr;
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

void MaController::set_art_timer(int seconds, const char *button) {
  art_after_ = seconds > 0 ? seconds : 0;
  copy(sleep_button_, sizeof(sleep_button_), button ? button : "");
}

void MaController::on_ready() {
  if (!last_action_) last_action_ = tessera::epoch();
}

void MaController::on_press() {
  last_action_ = tessera::epoch();
}

void MaController::on_standby(bool dark) {
  dark_ = dark;
  if (!dark) last_action_ = tessera::epoch();
}

void MaController::on_interval(uint32_t) {
  if (dark_ || art_after_ <= 0 || !sleep_button_[0]) return;
  bool playing = false;
  for (const Shelf *s : shelves_) {
    if (!s) continue;
    const int i = s->own >= 0 ? s->own : (s->selected[0] ? s->roster.find(s->selected) : -1);
    if (i >= 0) {
      const State st = s->roster.players[i].state;
      if (st == State::PLAYING || st == State::BUFFERING) {
        playing = true;
        break;
      }
    }
  }
  if (!playing) return;
  const uint32_t now = tessera::epoch();
  if (!now) return;
  if (!last_action_ || now < last_action_) {
    last_action_ = now;
    return;
  }
  if (now - last_action_ < static_cast<uint32_t>(art_after_)) return;
  tessera::action("button.press", sleep_button_);
  last_action_ = now;
}

void MaController::on_message(JsonObjectConst message) {
  if (browse_card_ != nullptr) browse_card_->answer(message);
}

void MaController::setup() {
  add_tile("controller", [this]() { return new ControllerTile(this); });
  add_tile("playlist", [this]() { return new PlaylistTile(this); });
  add_card("players", [this]() { return new ListCard(this, ListCard::PLAYERS); });
  add_card("playlists", [this]() { return new ListCard(this, ListCard::PLAYLISTS); });
  add_card("browse", [this]() { return new BrowseCard(this); });
}

}  // namespace esphome::ma_controller
