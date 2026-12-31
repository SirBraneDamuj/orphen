#include "harness/story_map.h"

#include <SDL_opengl.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace orphen::harness
{
  namespace
  {
    using namespace panel;
    using Glyphs = std::vector<orphen::ported::debug::DebugGlyph>;

    struct Colour
    {
      float red, green, blue;
    };

    // Fourteen characters and a little room: two of these and their margins
    // fit a third of the default 960-pixel window.
    constexpr float kNodeWidth = static_cast<float>(14 * kAdvance + 6);
    constexpr float kNodeHeight = static_cast<float>(kRowPitch + 2);
    constexpr float kNodeGap = 10.0f;
    constexpr float kRowStep = kNodeHeight + 9.0f;
    constexpr float kSideMargin = 8.0f;
    constexpr int kNodesPerRowMost = 4;
    // Between the prologue, the columns and the finale, where the joining
    // lines run.
    constexpr float kBandGap = 34.0f;
    constexpr float kHeadingHeight = static_cast<float>(kRowPitch + 6);
    constexpr float kTopBar = static_cast<float>(kRowPitch + 8);
    constexpr float kBottomBar = static_cast<float>(2 * kRowPitch + 10);
    constexpr float kScrollStep = 3.0f * kRowStep;

    // By place in storyRoutes(): the prologue, the three routes, the finale.
    constexpr std::array<Colour, 5> kRouteColours{{{0.72f, 0.75f, 0.80f},
                                                   {0.45f, 0.70f, 1.00f},
                                                   {1.00f, 0.72f, 0.35f},
                                                   {0.50f, 0.88f, 0.55f},
                                                   {0.86f, 0.62f, 1.00f}}};
    constexpr Colour kBattle{1.00f, 0.42f, 0.38f};

    const Colour &routeColour(std::size_t route) { return kRouteColours[route % kRouteColours.size()]; }

    // The rows across the full width, as against the columns.
    bool isColumn(const StoryRoute &route) { return !route.follows.empty() && route.joins.empty(); }

    std::size_t routeIndex(const std::string &id)
    {
      const auto &routes = storyRoutes();
      return static_cast<std::size_t>(std::find_if(routes.begin(), routes.end(), [&](const StoryRoute &route)
                                                   { return route.id == id; }) -
                                      routes.begin());
    }

    float middleX(const Rect &box) { return box.left + box.width * 0.5f; }
    float middleY(const Rect &box) { return box.top + box.height * 0.5f; }

    void appendCentred(Glyphs &glyphs, const std::string &text, const Rect &box)
    {
      const float left = middleX(box) - static_cast<float>(text.size()) * kAdvance * 0.5f;
      appendText(glyphs, text, static_cast<int>(std::lround(left)),
                 static_cast<int>(std::lround(middleY(box) - kRowPitch * 0.5f)), static_cast<int>(text.size()));
    }
  } // namespace

  void StoryMap::setOpen(bool open)
  {
    open_ = open;
    scrollToCurrent_ = open;
  }

  void StoryMap::startAt(StoryPosition position)
  {
    current_ = position;
    scene_ = storyRoutes()[position.route].moments[position.moment].scene;
    scrollToCurrent_ = true;
  }

  void StoryMap::followScene(const std::string &scene)
  {
    if (scene == scene_)
    {
      return;
    }
    scene_ = scene;
    const auto &routes = storyRoutes();
    if (current_.has_value())
    {
      const auto &moments = routes[current_->route].moments;
      // A fight goes back to the scene it was started from. Unless the story
      // says that is the next moment, it is the one before the fight.
      const auto &left = moments[current_->moment];
      const bool ahead = current_->moment + 1 < moments.size() && moments[current_->moment + 1].scene == scene;
      if (left.battle() && left.from == scene && !ahead)
      {
        for (std::size_t back = current_->moment; back-- > 0;)
        {
          if (moments[back].scene == scene)
          {
            current_->moment = back;
            return;
          }
        }
      }
      for (std::size_t next = current_->moment + 1; next < moments.size(); ++next)
      {
        if (moments[next].scene == scene)
        {
          current_->moment = next;
          return;
        }
      }
    }
    std::vector<StoryPosition> matches;
    for (std::size_t route = 0; route < routes.size(); ++route)
    {
      for (std::size_t moment = 0; moment < routes[route].moments.size(); ++moment)
      {
        if (routes[route].moments[moment].scene == scene)
        {
          matches.push_back({route, moment});
        }
      }
    }
    if (matches.size() == 1)
    {
      current_ = matches.front();
    }
    else if (!matches.empty())
    {
      // More than one moment is set here and nothing says which: light them all.
      current_.reset();
    }
  }

  bool StoryMap::isCurrent(StoryPosition at) const
  {
    return current_.has_value() ? *current_ == at : storyRoutes()[at.route].moments[at.moment].scene == scene_;
  }

  void StoryMap::setPointer(bool inWindow, int pixelX, int pixelY)
  {
    pointerInWindow_ = inWindow;
    pointerX_ = pixelX;
    pointerY_ = pixelY;
  }

  void StoryMap::scroll(int wheelSteps)
  {
    scroll_ = std::clamp(scroll_ - static_cast<float>(wheelSteps) * kScrollStep, 0.0f,
                         std::max(0.0f, contentHeight_ - viewHeight_));
  }

  const StoryMap::Node &StoryMap::node(StoryPosition at) const { return nodes_[firstNode_[at.route] + at.moment]; }

  const StoryMap::Node &StoryMap::lastNode(std::size_t route) const
  {
    return node({route, storyRoutes()[route].moments.size() - 1});
  }

  std::optional<StoryPosition> StoryMap::momentAt(int pixelX, int pixelY) const
  {
    const float x = static_cast<float>(pixelX) / scale_;
    const float y = static_cast<float>(pixelY) / scale_ - kTopBar;
    if (y < 0.0f || y >= viewHeight_)
    {
      return std::nullopt;
    }
    for (const auto &node : nodes_)
    {
      if (node.box.contains(x, y + scroll_))
      {
        return node.at;
      }
    }
    return std::nullopt;
  }

  float StoryMap::layOutRoute(std::size_t route, float left, float top, float width)
  {
    const std::size_t count = storyRoutes()[route].moments.size();
    const bool column = isColumn(storyRoutes()[route]);
    const int fits = static_cast<int>((width - 2.0f * kSideMargin + kNodeGap) / (kNodeWidth + kNodeGap));
    int perRow = std::max(1, column ? std::min(fits, kNodesPerRowMost) : fits);
    perRow = std::min(perRow, static_cast<int>(count));
    // A column spreads to its width. A row keeps together in the middle.
    float step = kNodeWidth + 2.0f * kNodeGap;
    if (perRow > 1)
    {
      const float spread = (width - 2.0f * kSideMargin - kNodeWidth) / static_cast<float>(perRow - 1);
      step = column ? std::min(spread, kNodeWidth * 1.4f) : std::min(spread, step);
    }
    const float used = kNodeWidth + step * static_cast<float>(perRow - 1);
    const float first = left + (width - used) * 0.5f;
    for (std::size_t moment = 0; moment < count; ++moment)
    {
      const int row = static_cast<int>(moment) / perRow;
      const int along = static_cast<int>(moment) % perRow;
      const int place = row % 2 == 0 ? along : perRow - 1 - along;
      nodes_.push_back(Node{{route, moment},
                            Rect{first + step * static_cast<float>(place),
                                 top + kRowStep * static_cast<float>(row), kNodeWidth, kNodeHeight}});
    }
    const int rows = (static_cast<int>(count) + perRow - 1) / perRow;
    return top + kRowStep * static_cast<float>(rows - 1) + kNodeHeight;
  }

  void StoryMap::layOut(int framebufferWidth, int framebufferHeight)
  {
    const auto &routes = storyRoutes();
    scale_ = scaleFor(framebufferHeight);
    const float width = static_cast<float>(framebufferWidth) / scale_;
    viewHeight_ = std::max(kNodeHeight, static_cast<float>(framebufferHeight) / scale_ - kTopBar - kBottomBar);

    nodes_.clear();
    firstNode_.assign(routes.size(), 0);
    headings_.assign(routes.size(), Rect{});
    const float columns = static_cast<float>(std::count_if(routes.begin(), routes.end(), isColumn));

    float top = kSideMargin;
    float lowest = top;
    int column = 0;
    for (std::size_t route = 0; route < routes.size(); ++route)
    {
      firstNode_[route] = nodes_.size();
      if (isColumn(routes[route]))
      {
        const float columnWidth = width / columns;
        const float left = columnWidth * static_cast<float>(column++);
        headings_[route] = Rect{left, top + kBandGap, columnWidth, kHeadingHeight};
        lowest = std::max(lowest, layOutRoute(route, left, top + kBandGap + kHeadingHeight, columnWidth));
        continue;
      }
      if (column > 0)
      {
        top = lowest + kBandGap;
      }
      lowest = top = layOutRoute(route, 0.0f, top, width);
    }
    contentHeight_ = lowest + kSideMargin;

    if (scrollToCurrent_)
    {
      scrollToCurrent_ = false;
      const auto lit = std::find_if(nodes_.begin(), nodes_.end(), [&](const Node &at) { return isCurrent(at.at); });
      if (lit != nodes_.end())
      {
        scroll_ = middleY(lit->box) - viewHeight_ * 0.5f;
      }
    }
    scroll(0);
  }

  void StoryMap::draw(const DebugFont &font, int framebufferWidth, int framebufferHeight,
                      std::optional<StoryPosition> loading)
  {
    layOut(framebufferWidth, framebufferHeight);
    const auto &routes = storyRoutes();
    const float width = static_cast<float>(framebufferWidth) / scale_;
    const float height = static_cast<float>(framebufferHeight) / scale_;
    const float offset = kTopBar - scroll_;
    const auto hovered = loading.has_value() || !pointerInWindow_ ? loading : momentAt(pointerX_, pointerY_);

    const auto vertex = [this](float x, float y) { glVertex2f(x * scale_, y * scale_); };
    // An elbow when the ends are not in line: down, across half way, down.
    const auto join = [&](const Rect &from, const Rect &to, const Colour &colour, bool arrow)
    {
      glColor4f(colour.red, colour.green, colour.blue, 0.75f);
      const bool level = std::abs(from.top - to.top) < 1.0f;
      const bool rightwards = to.left > from.left;
      const float x0 = level ? (rightwards ? from.left + from.width : from.left) : middleX(from);
      const float y0 = (level ? middleY(from) : from.top + from.height) + offset;
      const float x1 = level ? (rightwards ? to.left : to.left + to.width) : middleX(to);
      const float y1 = (level ? middleY(to) : to.top) + offset;
      glLineWidth(2.0f * scale_);
      glBegin(GL_LINE_STRIP);
      vertex(x0, y0);
      if (!level && std::abs(x0 - x1) > 1.0f)
      {
        // Near the lower end, clear of anything that hangs below the upper one.
        const float bend = y1 - kNodeGap;
        vertex(x0, bend);
        vertex(x1, bend);
      }
      vertex(x1, y1);
      glEnd();
      if (!arrow)
      {
        return;
      }
      constexpr float kArrow = 4.0f;
      glBegin(GL_TRIANGLES);
      vertex(x1, y1);
      if (level)
      {
        const float back = rightwards ? -kArrow * 1.5f : kArrow * 1.5f;
        vertex(x1 + back, y1 - kArrow);
        vertex(x1 + back, y1 + kArrow);
      }
      else
      {
        vertex(x1 - kArrow, y1 - kArrow * 1.5f);
        vertex(x1 + kArrow, y1 - kArrow * 1.5f);
      }
      glEnd();
    };

    {
      OverlayState state(framebufferWidth, framebufferHeight);
      fillRect(scale_, 0.0f, 0.0f, width, height, 0.03f, 0.04f, 0.06f, 0.94f);

      for (std::size_t route = 0; route < routes.size(); ++route)
      {
        const Rect &first = node({route, 0}).box;
        // Into the heading, for a column: the heading sits between the line
        // and the first node.
        const Rect &into = headings_[route].width > 0.0f ? headings_[route] : first;
        if (!routes[route].joins.empty())
        {
          for (const auto &from : routes[route].joins)
          {
            const std::size_t other = routeIndex(from);
            join(lastNode(other).box, into, routeColour(other), true);
          }
        }
        else if (!routes[route].follows.empty())
        {
          join(lastNode(routeIndex(routes[route].follows)).box, into, routeColour(route), true);
        }
        for (std::size_t moment = 1; moment < routes[route].moments.size(); ++moment)
        {
          join(node({route, moment - 1}).box, node({route, moment}).box, routeColour(route), true);
        }
      }

      for (const auto &at : nodes_)
      {
        const bool battle = routes[at.at.route].moments[at.at.moment].battle();
        const bool here = isCurrent(at.at);
        const bool over = hovered == at.at;
        const Colour &colour = battle ? kBattle : routeColour(at.at.route);
        const float top = at.box.top + offset;
        // Solid first, so no line shows through a node.
        fillRect(scale_, at.box.left, top, at.box.width, at.box.height, 0.05f, 0.06f, 0.09f, 1.0f);
        fillRect(scale_, at.box.left, top, at.box.width, at.box.height, colour.red, colour.green, colour.blue,
                 here ? 0.55f : over ? 0.38f : 0.14f);
        strokeRect(scale_, at.box.left, top, at.box.width, at.box.height, colour.red, colour.green, colour.blue,
                   0.9f);
        if (here || over)
        {
          strokeRect(scale_, at.box.left - 1.0f, top - 1.0f, at.box.width + 2.0f, at.box.height + 2.0f, 1.0f, 1.0f,
                     1.0f, here ? 0.95f : 0.5f);
        }
      }
    }

    Glyphs titles;
    for (const auto &at : nodes_)
    {
      Rect box = at.box;
      box.top += offset;
      if (box.top + box.height > 0.0f && box.top < height)
      {
        appendCentred(titles, routes[at.at.route].moments[at.at.moment].title, box);
      }
    }
    const DebugTextRenderer text;
    drawGlyphs(text, font, framebufferWidth, framebufferHeight, scale_, titles, 1.0f, 1.0f, 1.0f);
    for (std::size_t route = 0; route < routes.size(); ++route)
    {
      if (headings_[route].width > 0.0f)
      {
        Rect box = headings_[route];
        box.top += offset;
        Glyphs heading;
        appendCentred(heading, routes[route].label, box);
        const Colour &colour = routeColour(route);
        drawGlyphs(text, font, framebufferWidth, framebufferHeight, scale_, heading, colour.red, colour.green,
                   colour.blue);
      }
    }

    // The bars go over whatever has scrolled under them.
    const float barTop = height - kBottomBar;
    {
      OverlayState state(framebufferWidth, framebufferHeight);
      fillRect(scale_, 0.0f, 0.0f, width, kTopBar, 0.08f, 0.09f, 0.12f, 1.0f);
      fillRect(scale_, 0.0f, barTop, width, kBottomBar, 0.08f, 0.09f, 0.12f, 1.0f);
      if (contentHeight_ > viewHeight_)
      {
        const float thumb = viewHeight_ * viewHeight_ / contentHeight_;
        const float at = kTopBar + (viewHeight_ - thumb) * scroll_ / (contentHeight_ - viewHeight_);
        fillRect(scale_, width - 4.0f, at, 4.0f, thumb, 1.0f, 1.0f, 1.0f, 0.35f);
      }
    }

    const int columns = static_cast<int>((width - 2.0f * kSideMargin) / kAdvance);
    const int left = static_cast<int>(kSideMargin);
    Glyphs bar;
    Glyphs dim;
    Glyphs title;
    appendText(title, "STORY MAP", left, 4, columns);
    const std::string help = "click to start there   wheel to scroll   Esc to close";
    const int helpLeft = static_cast<int>(width - kSideMargin) - static_cast<int>(help.size()) * kAdvance;
    if (helpLeft > left + 10 * kAdvance)
    {
      appendText(dim, help, helpLeft, 4, columns);
    }

    // The line under the pointer's node, or under the lit one.
    std::optional<StoryPosition> described = hovered;
    if (!described.has_value())
    {
      const auto lit = std::find_if(nodes_.begin(), nodes_.end(), [&](const Node &at) { return isCurrent(at.at); });
      if (lit != nodes_.end())
      {
        described = lit->at;
      }
    }
    if (described.has_value())
    {
      const auto &route = routes[described->route];
      const auto &moment = route.moments[described->moment];
      const std::string prefix = loading.has_value() ? "Loading: " : hovered.has_value() ? "" : "You are here: ";
      appendText(bar, prefix + moment.title + " - " + moment.label, left, static_cast<int>(barTop) + 4, columns);
      appendText(dim, moment.scene + "   --route " + route.id + ":" + moment.id, left,
                 static_cast<int>(barTop) + 4 + kRowPitch, columns);
    }
    drawGlyphs(text, font, framebufferWidth, framebufferHeight, scale_, title, kHeadingRed, kHeadingGreen,
               kHeadingBlue);
    drawGlyphs(text, font, framebufferWidth, framebufferHeight, scale_, bar, 1.0f, 1.0f, 1.0f);
    drawGlyphs(text, font, framebufferWidth, framebufferHeight, scale_, dim, 0.60f, 0.65f, 0.70f);
  }

} // namespace orphen::harness
