#pragma once

// The story map: every moment in story_routes.h as a node, joined up the way
// the story runs, over the paused game. Clicking one starts the game there.
// PC-only; nothing in the original corresponds to it.
//
// The prologue is a row across the top, each route has a column that winds
// down it, and the finale is a row across the bottom. main() owns the map and
// does the starting; this only lays it out, draws it and says what was clicked.

#include "harness/harness_panel.h"
#include "harness/story_routes.h"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace orphen::harness
{
  class StoryMap
  {
  public:
    bool isOpen() const { return open_; }
    // Opening scrolls to where the game is.
    void setOpen(bool open);

    // Where the game is, for the node that is lit. `startAt` is a moment the
    // game was just started from. `followScene` is told the loaded scene every
    // frame and moves along the route with it; a scene that is not on the map
    // (a fight between two field scenes) leaves the place alone.
    void startAt(StoryPosition position, std::string scene);
    void followScene(const std::string &scene);

    void setPointer(bool inWindow, int pixelX, int pixelY);
    void scroll(int wheelSteps);
    std::optional<StoryPosition> momentAt(int pixelX, int pixelY) const;

    // Lays the map out for this size and draws it. `loading` is the moment
    // about to be started, for the frame that is up while it loads.
    void draw(const DebugFont &font, int framebufferWidth, int framebufferHeight,
              std::optional<StoryPosition> loading = std::nullopt);

  private:
    struct Node
    {
      StoryPosition at;
      panel::Rect box; // layout units, before scrolling
    };

    void layOut(int framebufferWidth, int framebufferHeight);
    // Winds a route through `area` from its top, left to right and back again.
    // Returns the y below its last row.
    float layOutRoute(std::size_t route, float left, float top, float width);
    const Node &node(StoryPosition at) const;
    const Node &lastNode(std::size_t route) const;
    bool isCurrent(StoryPosition at) const;

    bool open_ = false;
    bool scrollToCurrent_ = false;
    std::string scene_;
    std::optional<StoryPosition> current_;

    std::vector<Node> nodes_;
    std::vector<std::size_t> firstNode_; // per route, into nodes_
    std::vector<panel::Rect> headings_;  // per route; empty width for none
    float scale_ = 1.0f;
    float viewHeight_ = 0.0f;    // units between the two bars
    float contentHeight_ = 0.0f; // units
    float scroll_ = 0.0f;

    bool pointerInWindow_ = false;
    int pointerX_ = 0;
    int pointerY_ = 0;
  };

} // namespace orphen::harness
