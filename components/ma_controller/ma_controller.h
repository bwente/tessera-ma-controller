#pragma once
#include "esphome/core/component.h"
#include "esphome/components/smart_display/plugin_api.h"
#include "logic.h"

namespace esphome::ma_controller {

// What a controller tile leaves with the plugin, so its cards and the playlist tiles can read it and a tile object that
// is made again (a board without PSRAM makes one each time its page comes back) finds the player a person chose.
// Controller tiles a screen keeps a shelf for: more controllers on one screen work, without a remembered choice or cards.
constexpr size_t MAX_SHELVES = 4;

// Made once per controller tile, in PSRAM where the board has it. The tile works on it directly, so its players and
// playlists are in memory once.
struct Shelf : tessera::InPsram {
  int tile = -1;                                  // the layout's tile index
  int own = -1;                                   // slot of the tile's own entity (the group or player it belongs to), -1 none
  logic::Choice choice;                           // the player a person chose on that tile, or the tile took itself
  char selected[logic::ENTITY_LEN] = "";          // the player the tile acts on now
  logic::Roster roster;                           // its players, as last reported
  int playlists = 0;
  logic::Playlist playlist[logic::MAX_PLAYLISTS];
  uint32_t version = 0;                           // raised on every change, so an open card repaints
  int play_request = -1;                          // a playlist the playlists card chose, played by the tile
};

class BrowseCard;

// The plugin: an ESPHome component and a tessera::Plugin. It registers the tiles and cards in setup() and keeps each
// controller tile's shelf.
class MaController : public Component, public tessera::Plugin {
 public:
  void setup() override;
  float get_setup_priority() const override { return setup_priority::DATA; }

  // The shelf of a controller tile, made on first use; nullptr when every entry is taken.
  Shelf *shelf(int tile);
  // The shelf a card reads: its tile's, or, for a card opened without one, that of a controller with this player.
  Shelf *shelf_for(int tile, const char *entity);
  // A person chose a player on a controller. Nothing else may call this: a state update is not a choice.
  void set_last_chosen(const char *entity) { logic::copy(last_chosen_, sizeof(last_chosen_), entity); }
  // What a playlist tile without a player of its own plays on: the player last chosen on any controller of this screen.
  // Before anyone chose, the player of the screen's controller, or "" when the controllers are on different players.
  const char *playlist_target() const;
  // Whether a controller's player is there, as last reported.
  bool player_reachable(const char *entity) const;

  // The album-art idle timer (option art_after): while the tile's own player plays and no touch has come for this
  // many seconds, press the screen's Sleep button so Tessera's screensaver shows the cover in full.
  void set_art_timer(int seconds, const char *button);
  void on_ready() override;
  void on_interval(uint32_t now_ms) override;
  void on_press() override;
  void on_standby(bool dark) override;
  void on_message(JsonObjectConst message) override;

  // The Music Assistant config entry, asked once with config_entries/get; the library calls need it.
  const char *config_entry() const { return config_entry_; }
  void set_config_entry(const char *id) { logic::copy(config_entry_, sizeof(config_entry_), id && *id ? id : ""); }
  BrowseCard *browse_card_ = nullptr;  // the open library card; it clears this when it goes

 private:
  char config_entry_[64] = "";
  Shelf *shelves_[MAX_SHELVES] = {};   // filled from the front, never freed: tiles and cards point to them
  bool crowded_ = false;                // a controller found no shelf free
  char last_chosen_[logic::ENTITY_LEN] = "";
  int art_after_ = 0;                   // seconds without a touch before sleeping; 0 off
  char sleep_button_[logic::ENTITY_LEN] = "";
  uint32_t last_action_ = 0;            // epoch of last touch/wake
  bool dark_ = false;
};

}  // namespace esphome::ma_controller
