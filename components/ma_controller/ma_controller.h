#pragma once
#include "esphome/core/component.h"
#include "esphome/components/smart_display/plugin_api.h"
#include "logic.h"

namespace esphome::ma_controller {

// What a controller tile leaves with the plugin, so its cards and the playlist tiles can read it and a tile object that
// is made again (a board without PSRAM makes one each time its page comes back) finds the player a person chose.
// Controller tiles a screen keeps a shelf for: more controllers on one screen work, without a remembered choice or cards.
constexpr size_t MAX_SHELVES = 4;

struct Shelf {
  int tile = -1;                                  // the layout's tile index, -1 for a free entry
  char selected[logic::ENTITY_LEN] = "";          // the player a person chose on that tile
  logic::Roster roster;                           // its players, as last reported
  int playlists = 0;
  logic::Playlist playlist[logic::MAX_PLAYLISTS];
  uint32_t version = 0;                           // raised on every change, so an open card repaints
  int play_request = -1;                          // a playlist the playlists card chose, played by the tile
};

// The plugin: an ESPHome component and a tessera::Plugin. It registers the tiles and cards in setup() and keeps each
// controller tile's shelf (in PSRAM, through tessera::List).
class MaController : public Component, public tessera::Plugin {
 public:
  void setup() override;
  float get_setup_priority() const override { return setup_priority::DATA; }

  // The shelf of a controller tile, made on first use; nullptr when every entry is taken.
  Shelf *shelf(int tile);
  // The shelf a card reads: its tile's, or, for a card opened without one, that of a controller with this player.
  Shelf *shelf_for(int tile, const char *entity);
  // The player last chosen on any controller of this screen: what a playlist tile without a player of its own plays on.
  const char *last_selected() const { return last_selected_; }
  bool last_selected_reachable() const { return last_reachable_; }
  void set_last_selected(const char *entity, bool reachable) {
    logic::copy(last_selected_, sizeof(last_selected_), entity);
    last_reachable_ = reachable;
  }

 private:
  tessera::List<Shelf> shelves_;
  char last_selected_[logic::ENTITY_LEN] = "";
  bool last_reachable_ = false;
};

}  // namespace esphome::ma_controller
