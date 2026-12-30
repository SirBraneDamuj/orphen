#include "harness/story_routes.h"

#include <algorithm>
#include <sstream>
#include <stdexcept>

namespace orphen::harness
{
  const std::vector<StoryRoute> &storyRoutes()
  {
    // Gaia's tomb has one copy per route: s09_e012 and s09_e014 are Sephy's.
    // 0x784, 0x785 and 0x786 say who is with Orphen there: Sephy and Magnus,
    // Cleo and Zeus, or Cleo and Mar.
    static const std::vector<StoryRoute> routes{
        {"sephy",
         "Sephy's route, from Gaia's tomb on",
         {
             {"tomb", "Gaia's tomb, after the s14_e024 boss", "s09_e012", "s08_e011",
              {0.0f, 0.0f, 0.0f}, {0x572, 0x7BF, 0x7E7}, {}},
             {"bridge", "the bridge to the lodge", "s09_e011", "s09_e012",
              {0.0f, 29.0f, 6.0f}, {0x690, 0x784}, {}},
             {"lodge", "the lodge, first visit", "s09_e014", "s09_e011",
              {0.0f, 3.5f, 0.0f}, {}, {}},
             {"tomb-sephy", "back in the tomb after talking to everyone; Sephy asks for help",
              "s09_e012", "s09_e011", {0.749f, -13.75f, 4.0f},
              {0x697, 0x698, 0x699, 0x69B, 0x69C, 0x69E, 0x8DB}, {0x784}},
             {"corridor", "through the first door with Sephy and Magnus", "s08_e017", "s09_e012",
              {0.0f, 17.0f, 0.0f}, {0x691, 0x695, 0x780, 0x784}, {}},
             {"after-corridor", "where the corridor drops them", "s09_e015", "s08_e017",
              {1.0f, 0.0f, 18.0f}, {0x696}, {0x784}},
             {"s09_e016", "s09_e016", "s09_e016", "s09_e015", {-1.0f, 9.0f, 4.0f}, {0x58C}, {}},
             {"s09_e017", "s09_e017", "s09_e017", "s09_e016", {20.343f, -3.045f, 17.747f}, {}, {}},
             {"s10_e012", "s10_e012", "s10_e012", "s09_e017", {4.0f, 18.0f, 9.0f}, {}, {}},
             {"s10_e013", "s10_e013", "s10_e013", "s10_e012", {28.0f, 10.0f, 8.0f}, {}, {}},
             {"s10_e014", "s10_e014", "s10_e014", "s10_e013", {1.0f, 21.0f, 1.8f}, {}, {}},
             {"s11_e011", "s11_e011", "s11_e011", "s10_e014", {-18.0f, 0.0f, 21.0f}, {}, {}},
             {"bridge-2", "the bridge again, after the s14_e013 boss", "s09_e011", "s11_e011",
              {-0.745f, 16.117f, 6.0f}, {0x7C2}, {}},
             {"lodge-2", "the lodge, second visit", "s09_e014", "s09_e011",
              {0.0f, 3.5f, 0.0f}, {0x6F5}, {}},
             {"tomb-2", "back in the tomb after the second round of talks", "s09_e012",
              "s09_e011", {0.749f, -13.75f, 4.0f}, {0x6FA, 0x6FB, 0x6FC, 0x6FD, 0x6FF}, {}},
             {"corridor-2", "through the second door with Sephy and Magnus", "s08_e018",
              "s09_e012", {0.0f, 7.0f, 0.0f}, {0x6F9, 0x782, 0x784}, {}},
             {"tower", "the gear tower again", "s05_e012", "s08_e018",
              {-0.711f, -5.406f, 0.0f}, {}, {}},
             {"s05_e021", "s05_e021", "s05_e021", "s05_e012", {5.112f, -3.923f, 0.0f}, {0x5AA}, {}},
             {"s04_e031", "s04_e031, after the s14_e046 battle", "s04_e031", "s05_e027",
              {-17.994f, 0.039f, 1.0f}, {0x5AB, 0x5AD, 0x7FD}, {}},
         }},
    };
    return routes;
  }

  std::string describeStoryRoutes()
  {
    std::ostringstream out;
    for (const auto &route : storyRoutes())
    {
      out << route.id << " -- " << route.label << '\n';
      for (const auto &moment : route.moments)
      {
        out << "  " << route.id << ':' << moment.id;
        for (std::size_t width = moment.id.size(); width < 16; ++width)
        {
          out << ' ';
        }
        out << moment.scene;
        if (moment.label != moment.scene)
        {
          out << "  " << moment.label;
        }
        out << '\n';
      }
    }
    return out.str();
  }

  StoryStart resolveStoryStart(std::string_view spec, std::optional<McbSceneSelection> scene)
  {
    const std::size_t colon = spec.find(':');
    const std::string_view routeId = spec.substr(0, colon);
    const auto fail = [&spec](const std::string &why)
    {
      throw std::runtime_error("--route " + std::string{spec} + ": " + why + "\n" +
                               describeStoryRoutes());
    };

    const auto &routes = storyRoutes();
    const auto route = std::find_if(routes.begin(), routes.end(),
                                    [&](const StoryRoute &r) { return r.id == routeId; });
    if (route == routes.end())
    {
      fail("no such route");
    }

    const auto inScene = [&scene](const StoryMoment &moment)
    {
      const auto at = parseSceneName(moment.scene);
      return at.section == scene->section && at.entry == scene->entry;
    };

    auto moment = route->moments.end();
    if (colon != std::string_view::npos)
    {
      moment = std::find_if(route->moments.begin(), route->moments.end(),
                            [&](const StoryMoment &m) { return m.id == spec.substr(colon + 1); });
      if (moment == route->moments.end())
      {
        fail("no such moment");
      }
      if (scene.has_value() && !inScene(*moment))
      {
        fail("that moment is in " + moment->scene + ", not the --scene given");
      }
    }
    else
    {
      if (!scene.has_value())
      {
        fail("name a moment, or a --scene on the route");
      }
      moment = std::find_if(route->moments.begin(), route->moments.end(), inScene);
      if (moment == route->moments.end())
      {
        fail(sceneName(*scene) + " is not in the table for this route");
      }
    }

    StoryStart start;
    start.route = &*route;
    start.moment = &*moment;
    for (auto step = route->moments.begin(); step <= moment; ++step)
    {
      for (const std::uint32_t flag : step->cleared)
      {
        std::erase(start.flags, flag);
      }
      start.flags.insert(start.flags.end(), step->raised.begin(), step->raised.end());
    }
    return start;
  }

} // namespace orphen::harness
