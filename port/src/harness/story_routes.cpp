#include "harness/story_routes.h"

#include <algorithm>
#include <sstream>
#include <stdexcept>

namespace orphen::harness
{
  namespace
  {
    StoryArrival at(float x, float y, float z) { return {orphen::ported::psm2::Vec3{x, y, z}, 0}; }
    StoryArrival floor(std::uint32_t mask) { return {std::nullopt, mask}; }
    StoryArrival usual() { return {}; }
    // A fight's way back: opcode 0x8C to the point its script names, or 0x8D to
    // where the lead was standing.
    StoryReturn reloads(float x, float y, float z) { return {StoryReturn::Kind::Reloads, at(x, y, z)}; }
    StoryReturn resumes(StoryArrival spot, std::int16_t lead = 1)
    {
      return {StoryReturn::Kind::Resumes, spot, lead};
    }

    // Where the player was before `scene`, the last time the route went there.
    std::string enteredFrom(const std::vector<StoryMoment> &moments, std::size_t before, const std::string &scene)
    {
      while (before-- > 0)
      {
        if (moments[before].scene == scene)
        {
          return moments[before].from;
        }
      }
      return {};
    }

    // Every fight that goes back to its field scene gets a moment for being
    // back there, so that nobody has to win it again to see what follows.
    std::vector<StoryRoute> withReturns(std::vector<StoryRoute> routes)
    {
      for (auto &route : routes)
      {
        std::vector<StoryMoment> moments;
        for (const auto &moment : route.moments)
        {
          moments.push_back(moment);
          if (moment.back.kind == StoryReturn::Kind::None)
          {
            continue;
          }
          StoryMoment after;
          after.id = moment.id + "-won";
          after.title = "After";
          after.label = "just after " + moment.title + ": " + moment.label;
          after.scene = moment.from;
          // FUN_0022B2C0 records the scene being left, and in a battle that is
          // still the field scene. FUN_00261068 records nothing.
          after.from = moment.back.kind == StoryReturn::Kind::Reloads
                           ? moment.from
                           : enteredFrom(moments, moments.size(), moment.from);
          after.arrival = moment.back.arrival;
          after.visit = moment.visit;
          after.lead = moment.back.lead;
          after.afterFight = true;
          moments.push_back(std::move(after));
        }
        route.moments = std::move(moments);
      }
      return routes;
    }
  } // namespace

  const std::vector<StoryRoute> &storyRoutes()
  {
    // Who Orphen takes off the sinking ship (s01_e013) decides the route: it
    // raises 0x561, 0x562 or 0x563, and s14_e002 sends him to s03_e001,
    // s05_e051 or s07_e011 by it. Gaia's tomb has one copy per route, s09_e012,
    // s09_e022 and s09_e032. In it 0x784, 0x785 and 0x786 say who is with him:
    // Sephy and Magnus, Cleo and Zeus, or Cleo and Mar.
    //
    // A route's end raises 0x759, 0x763 or 0x76D and offers another game with
    // the flags kept. With all three up the ship leads to the finale instead.
    //
    // A field scene starts a fight with opcode 0x8E, scene_change(N), and the
    // fight's own script raises 0x7CF + N when it is won, then goes back. Two
    // raise another's: s14_e037 has s14_e011's and s14_e051 has s14_e050's. The
    // bosses that lead to the spell scene (s14_e031) raise none.
    //
    // Left out because no route leads to them: the second lines to s14_e019
    // (s04_e012), s14_e024..e026 (s09_e020, a rematch) and s14_e025 (s10_e012,
    // s10_e021, behind 0x50E), and s01_e024's s14_e045.
    static const std::vector<StoryRoute> routes = withReturns({
        {"start", "The voyage", "", {},
         {
             {"title", "Title Screen", "the title screen",
              "s12_e010", "", usual(), {}, {}},
             {"storm", "The Storm", "aboard the ship, before the attack",
              "s01_e012", "s12_e010", usual(), {}, {}},
             {"crab", "Giant Crab", "the crab boss",
              "s14_e001", "s01_e012", usual(), {}, {}},
             {"hold", "Flooded Hold", "the ship is sinking: left or right?",
              "s01_e014", "s01_e012", at(9.0f, 0.5f, 0.0f), {}, {}},
             {"deck", "On Deck", "who comes along? Sephy, Zeus, or a last look at the cabins",
              "s01_e013", "s01_e014", at(7.75f, -2.5f, 2.75f), {0x52F, 0x530}, {}},
         }},
        {"sephy", "Sephy's route", "start", {},
         {
             {"mast", "Burning Mast", "the mast boss, having taken Sephy and Magnus along",
              "s14_e002", "s01_e013", usual(), {0x524, 0x527, 0x561}, {}},
             {"forest", "Stormy Woods", "ashore with Magnus and Sephy, looking for shelter",
              "s03_e001", "s01_e013", at(0.0f, -22.0f, 2.0f), {0x7CC}, {}},
             {"gate-guards", "Gate Guards", "Sephy and the statues at the gate",
              "s14_e003", "s03_e001", usual(), {0x564, 0x565, 0x566, 0x567}, {}, {0x7D2}, {}, 1,
              reloads(0.5f, -16.0f, 4.0f)},
             {"ruins", "Old Tower", "inside the tower, out of the rain",
              "s05_e011", "s03_e001", at(0.0f, -6.6f, 1.0f), {}, {}},
             {"lifts", "Tower Lifts", "the second floor",
              "s05_e013", "s05_e011", at(5.0f, 0.5f, 0.5f), {}, {}},
             {"blocks", "Block Puzzle", "the turning blocks",
              "s05_e018", "s05_e013", at(-6.5f, 0.0f, -2.5f), {}, {}},
             {"upper-floor", "Upper Floor", "the floor below the gears",
              "s05_e019", "s05_e018", at(6.5f, 0.0f, -3.0f), {}, {}},
             {"gears", "Gear Room", "the gear room fight",
              "s14_e004", "s05_e019", usual(), {}, {}, {0x7D3}},
             {"tower-top", "Tower Top", "the top floor and the first Crystal Egg",
              "s05_e012", "s05_e019", at(5.0f, 0.0f, 0.0f), {}, {}},
             {"drawbridge", "Drawbridge", "the storm is gone, and so is the water",
              "s03_e005", "s05_e012", at(-0.052f, -16.132f, 4.049f), {0x572}, {}},
             {"blossoms", "Blossoms", "the path towards the Thousand Year Tree",
              "s03_e002", "s03_e005", at(-0.75f, 7.75f, 0.5f), {}, {}},
             {"flock", "The Flock", "a flock over the water",
              "s14_e005", "s03_e002", usual(), {0x570}, {}, {0x7D4}, {0x100}, 1,
              resumes(floor(0x40))},
             {"ice", "Frozen Path", "a jump into winter",
              "s03_e006", "s03_e002", at(-23.937f, 4.499f, 2.674f), {}, {}},
             {"frozen-floor", "Frozen Floor", "the fight on the ice",
              "s14_e032", "s03_e006", usual(), {0x578, 0x88F}, {}, {0x7EF}, {0x28}, 1,
              resumes(at(-8.5f, -2.75f, 0.5f))},
             {"maze", "Night Maze", "a jump into the middle of the night",
              "s03_e003", "s03_e006", at(-9.249f, 4.25f, 2.5f), {}, {}},
             {"rufus", "Rufus' Story", "Sephy tells Magnus about Rufus",
              "s08_e015", "s03_e003", floor(0x1), {}, {}},
             {"pit", "Volcan's Pit", "Volcan, Dortin and the keyhole",
              "s08_e011", "s08_e015", at(14.5f, 25.5f, 15.0f), {}, {}},
             {"swarm", "Bug Swarm", "the bugs in the pit",
              "s14_e006", "s08_e011", usual(), {}, {}, {0x7D5}, {0x101}, 1,
              resumes(floor(0x8))},
             {"traps", "Trap Room", "the swinging traps",
              "s08_e012", "s08_e011", at(-2.535f, 6.612f, 15.0f), {0x585}, {}},
             {"corridor-boss", "Horned Beast", "the boss at the end of the corridor",
              "s14_e024", "s08_e011", usual(), {}, {}},
             {"tomb", "Gaia's Tomb", "Gaia's tomb, after the s14_e024 boss",
              "s09_e012", "s08_e011", at(0.0f, 0.0f, 0.0f), {0x7BF, 0x7E7, 0x884}, {}},
             {"bridge", "The Bridge", "the bridge to the lodge",
              "s09_e011", "s09_e012", at(0.0f, 29.0f, 6.0f), {0x690, 0x784}, {}},
             {"lodge", "The Lodge", "the lodge, first visit",
              "s09_e014", "s09_e011", at(0.0f, 3.5f, 0.0f), {}, {}},
             {"tomb-sephy", "Sephy's Plea", "back in the tomb after talking to everyone; Sephy asks for help",
              "s09_e012", "s09_e011", at(0.749f, -13.75f, 4.0f), {0x697, 0x698, 0x699, 0x69B, 0x69C, 0x69E, 0x8DB}, {0x784}},
             {"corridor", "First Door", "through the first door with Sephy and Magnus",
              "s08_e017", "s09_e012", at(0.0f, 17.0f, 0.0f), {0x691, 0x695, 0x780, 0x784}, {}},
             {"after-corridor", "The Cell", "locked up, and accused by Jado",
              "s09_e015", "s08_e017", at(1.0f, 0.0f, 18.0f), {0x696}, {0x784}},
             {"passage", "Secret Way", "the two flickering torches",
              "s09_e016", "s09_e015", at(-1.0f, 9.0f, 4.0f), {0x58C}, {}},
             {"cleo", "Cleo & Jado", "Cleo is back, with Jado in tow",
              "s09_e017", "s09_e016", at(20.343f, -3.045f, 17.747f), {}, {}},
             {"old-hall", "Old Hall", "the first ambush in the secret way",
              "s14_e011", "s09_e017", usual(), {0x58D}, {}, {0x7DA}, {0x64, 0x100}, 1,
              resumes(floor(0x40))},
             {"old-hall-2", "Old Hall 2", "the second ambush there",
              "s14_e037", "s09_e017", usual(), {}, {}, {0x7DA}, {0x64, 0x65, 0x100, 0x101}, 1,
              resumes(floor(0x80))},
             {"trap-halls", "Trap Halls", "the party goes one at a time",
              "s10_e012", "s09_e017", at(4.0f, 18.0f, 9.0f), {}, {}},
             {"plants", "Plant Ambush", "Orphen alone against the plants",
              "s14_e012", "s10_e012", usual(), {0x598}, {}, {0x7DB}, {0x100}, 1,
              resumes(floor(0x8))},
             {"cages", "Linked Cages", "the cages on the big chains",
              "s10_e013", "s10_e012", at(28.0f, 10.0f, 8.0f), {}, {}},
             {"rani", "Finding Rani", "Rani, Jado and what Quaris did",
              "s10_e014", "s10_e013", at(1.0f, 21.0f, 1.8f), {}, {}},
             {"sephy-alone", "Sephy Alone", "Sephy against the fire thrower",
              "s14_e038", "s10_e014", usual(), {0x596}, {}, {0x7F5}, {}, 1,
              resumes(at(16.423f, 7.104f, 0.0f))},
             {"staircase", "Treasure Gate", "outside again, looking for the treasure chamber",
              "s11_e011", "s10_e014", at(-18.0f, 0.0f, 21.0f), {}, {}},
             {"lift-room", "Lift Room", "Sephy alone in the two-lift room inside the pyramid",
              "s11_e014", "s11_e011", floor(32), {0x5A2, 0x5A3, 0x5A4}, {}, {}, {}, 5},
             {"treasure", "Treasury", "the treasure chamber, and Quaris",
              "s14_e013", "s11_e011", usual(), {0x5A7}, {}},
             {"bridge-2", "Bridge Again", "the bridge again, after the s14_e013 boss",
              "s09_e011", "s11_e011", at(-0.745f, 16.117f, 6.0f), {0x7C2}, {}},
             {"lodge-2", "Lodge Again", "the lodge, second visit",
              "s09_e014", "s09_e011", at(0.0f, 3.5f, 0.0f), {0x6F5}, {}},
             {"tomb-2", "Tomb Again", "back in the tomb after the second round of talks",
              "s09_e012", "s09_e011", at(0.749f, -13.75f, 4.0f), {0x6FA, 0x6FB, 0x6FC, 0x6FD, 0x6FF}, {}},
             {"corridor-2", "Second Door", "through the second door with Sephy and Magnus",
              "s08_e018", "s09_e012", at(0.0f, 7.0f, 0.0f), {0x6F9, 0x782, 0x784}, {}},
             {"tower", "Gear Tower", "the gear tower again",
              "s05_e012", "s08_e018", at(-0.711f, -5.406f, 0.0f), {}, {}},
             {"desert", "Desert", "the egg is whole and there is sand everywhere",
              "s05_e021", "s05_e012", at(5.112f, -3.923f, 0.0f), {0x5AA}, {}},
             {"desert-interlude", "Interlude", "a scene away from the party",
              "s12_e002", "s05_e021", at(0.0f, 0.0f, 0.0f), {}, {}},
             {"magnus", "Magnus' Turn", "Magnus is sent to work the switches",
              "s05_e021", "s12_e002", at(0.0f, 0.0f, 0.0f), {}, {}},
             {"climb", "The Climb", "Magnus goes up through the sand floors",
              "s05_e022", "s05_e021", at(6.5f, 0.0f, 2.5f), {0x5AB}, {}, {}, {}, 4},
             {"switches", "Sand Switches", "which one is it?",
              "s05_e027", "s05_e026", at(-6.5f, 0.0f, 20.0f), {}, {}, {}, {}, 4},
             {"search", "Lost Magnus", "Magnus has not come back",
              "s05_e021", "s05_e027", at(3.319f, -4.326f, 0.0f), {0x5AD, 0x5B0}, {}},
             {"golems", "Stone Golems", "two fire throwers and their guards, on the way back up",
              "s14_e055", "s05_e022", usual(), {0x5AF}, {}, {0x806}, {0x1}, 1,
              reloads(5.0f, 0.0f, 0.0f)},
             {"sand-fight", "Pillar Hall", "Orphen reaches the switches; the fight among the pillars",
              "s14_e056", "s05_e027", usual(), {0x5AC}, {}, {0x807}, {0x4}, 1,
              reloads(0.094f, 0.629f, -1.0f)},
             {"rescue", "Under the Sand", "Orphen and Sephy go down after Magnus",
              "s14_e046", "s05_e027", usual(), {0x5AE}, {}, {0x7FD}},
             {"buried", "Dug Out", "s04_e031, after the s14_e046 battle",
              "s04_e031", "s05_e027", at(-17.994f, 0.039f, 1.0f), {0x7FD}, {}},
             {"worms", "Sand Worms", "worms in the dark",
              "s14_e050", "s04_e031", usual(), {0x5B4, 0x5B6}, {}, {0x801}, {}, 1,
              resumes(at(-11.842f, -0.125f, -9.0f))},
             {"final", "Quaris", "the last boss of this route",
              "s14_e027", "s04_e031", usual(), {0x5B6}, {}},
             {"epilogue", "Epilogue", "back at the lodge with the egg",
              "s09_e052", "s04_e031", at(0.0f, 0.0f, 1.0f), {0x7EA}, {}},
             {"home", "Voyage Home", "on the ship again; the route counts as finished",
              "s01_e015", "s09_e052", at(0.0f, 0.0f, 0.0f), {0x776}, {}},
         }},
        {"zeus", "Zeus' route", "start", {},
         {
             {"mast", "Burning Mast", "the mast boss, having taken Zeus and Cleo along",
              "s14_e002", "s01_e013", usual(), {0x525, 0x527, 0x562}, {}},
             {"shore", "Washed Ashore", "Cleo wakes Orphen up; Zeus is looking for his daughter",
              "s05_e051", "s01_e013", at(4.655f, 3.539f, 0.0f), {0x7CC}, {}},
             {"library", "Tower Library", "the Tower of Wisdom and the book about the egg",
              "s05_e058", "s05_e051", at(7.0f, 0.0f, 1.0f), {0x5C8, 0x5CC}, {}},
             {"library-fight", "Tower Guards", "the fight in the library",
              "s14_e053", "s05_e058", usual(), {0x5C9, 0x5CA}, {}, {0x804}},
             {"statues", "Stone Eyes", "the statues that must not see you",
              "s05_e052", "s05_e058", at(-7.0f, 0.0f, 1.0f), {0x5CA}, {}},
             {"statue-room", "Living Statues", "the fight among the statues",
              "s14_e054", "s05_e052", usual(), {}, {}, {0x805}},
             {"wheel", "Roulette Wheel", "lining up the gates",
              "s05_e053", "s05_e052", at(-7.0f, 0.0f, 0.0f), {}, {}},
             {"flooded", "Flooded Floor", "the library is under water",
              "s05_e054", "s05_e053", at(6.929f, 0.0f, 1.0f), {}, {}},
             {"map-interlude", "Interlude", "where does your daughter live?",
              "s12_e002", "s05_e054", at(0.0f, 0.0f, 0.0f), {0x5CB}, {}},
             {"way-out", "Way Out", "Cleo finds a way to leave",
              "s05_e054", "s12_e002", at(4.776f, 0.029f, 0.0f), {}, {}},
             {"graveyard", "Ship Graves", "the ship graveyard",
              "s01_e021", "s05_e054", at(-6.0f, 13.5f, 2.5f), {0x5CF}, {}},
             {"deck-flock", "Deck Fight", "a flock on the wrecks",
              "s14_e007", "s01_e021", usual(), {0x5D2}, {}, {0x7D6}},
             {"loot", "Haunted Ship", "look at all this loot",
              "s01_e022", "s01_e021", at(-7.692f, 2.796f, -13.13f), {0x5D2}, {}},
             {"hold-fight", "Haunted Hold", "the fight below deck",
              "s14_e034", "s01_e022", usual(), {0x5D4}, {}, {0x7F1}},
             {"same-ship", "The Same Ship", "the ship Orphen came on, aged",
              "s01_e023", "s01_e022", at(11.499f, 6.099f, 0.449f), {0x5D4}, {}},
             {"azel", "Azel's Grave", "was that a ghost?",
              "s08_e016", "s01_e023", at(-4.25f, -14.5f, -0.25f), {0x5D5, 0x5D6}, {}},
             {"right-time", "Back in Time", "the grave is gone again",
              "s08_e013", "s08_e016", at(0.0f, 0.0f, 0.0f), {0x5DC, 0x5E1}, {}},
             {"grave-interlude", "Interlude", "a scene away from the party",
              "s12_e002", "s08_e013", at(0.0f, 0.0f, 0.0f), {0x5DF}, {}},
             {"webs", "Spider Webs", "the way to the spider",
              "s08_e013", "s12_e002", at(0.0f, 0.0f, 0.0f), {}, {}},
             {"ruins-fight", "Overgrown Ruin", "the fight on the way to the spider",
              "s14_e033", "s08_e013", usual(), {}, {}, {0x7F0}, {0x3}, 1,
              reloads(-0.006f, -12.486f, 13.0f)},
             {"spider", "The Spider", "the boss in the web",
              "s14_e025", "s08_e013", usual(), {0x5E0, 0x7F0}, {}},
             {"jado", "Jado", "under the tomb: an old woman and a witch",
              "s09_e013", "s08_e013", at(-2.4f, -11.6f, 2.75f), {0x7C0, 0x7E8, 0x886}, {}},
             {"tomb", "Gaia's Tomb", "Jado explains; Magnus turns up",
              "s09_e022", "s09_e013", at(0.0f, 0.0f, 0.561f), {}, {}},
             {"lodge", "The Lodge", "the lodge, first visit",
              "s09_e024", "s09_e011", at(0.0f, 3.5f, 0.0f), {0x69F, 0x6A1}, {}},
             {"tomb-magnus", "Magnus Joins", "back in the tomb; Magnus has found a guide",
              "s09_e022", "s09_e011", at(0.749f, -15.25f, 4.0f), {0x6A2, 0x6A3, 0x6A4, 0x6A5, 0x6A6}, {}},
             {"boat", "The Boat", "Rani's boat, under the bridge",
              "s09_e011", "s09_e022", at(-5.185f, -4.37f, -5.75f), {0x6AC, 0x781, 0x785}, {}},
             {"cemetery", "Cemetery", "where Rani looks after the graves",
              "s03_e004", "s09_e011", at(-3.0f, -7.0f, 1.0f), {0x6AD}, {}},
             {"zeus-alone", "I See You!", "Zeus and a flock",
              "s14_e014", "s03_e004", usual(), {0x5E6, 0x5E7}, {}, {0x7DD}, {0x5, 0x6, 0xD}, 1,
              reloads(-23.283f, 15.053f, 0.995f)},
             {"jetty", "The Jetty", "the fight on the boards by the water",
              "s14_e039", "s03_e004", usual(), {}, {}, {0x7F6}, {0x5, 0x6, 0x8, 0x9, 0xC, 0xD, 0xE, 0xCA}, 1,
              reloads(-5.0f, 29.0f, 1.0f)},
             {"wall", "Along the Wall", "Rani goes no further",
              "s05_e015", "s03_e004", at(-0.663f, 5.504f, 0.0f), {0x5E6, 0x5E7, 0x5E8}, {}},
             {"three-doors", "Three Doors", "the doors that need all three of them",
              "s04_e011", "s05_e015", floor(0x1), {0x5EA}, {}},
             {"walkway", "The Walkway", "the fight over the water",
              "s14_e019", "s04_e011", usual(), {}, {}, {0x7E2}, {0x2}, 1,
              reloads(-1.067f, 0.945f, 4.5f)},
             {"lab", "The Lab", "Quaris' laboratory",
              "s05_e055", "s04_e011", floor(0x1), {}, {}},
             {"iron-balls", "Iron Balls", "one at a time past the iron balls",
              "s10_e021", "s05_e055", floor(0x1), {0x5F0, 0x5F1}, {}},
             {"switch", "Zeus' Switch", "Zeus goes to stop the iron balls",
              "s10_e022", "s10_e021", at(-5.0f, -11.0f, 0.0f), {0x5FB}, {}},
             {"witch", "Witch's Trail", "they have her now",
              "s10_e023", "s10_e022", floor(0x1), {0x5FC}, {}},
             {"two-zeuses", "Two Zeuses", "which one is the real one?",
              "s14_e045", "s10_e023", usual(), {0x5FA, 0x5FD}, {}},
             {"tomb-collapse", "Zeus Falls", "back in the tomb without Azel",
              "s09_e022", "s10_e023", at(0.0f, 0.0f, 0.0f), {0x7FC}, {0x785}},
             {"tomb-night", "Afterwards", "the tomb after the film",
              "s09_e022", "s09_e022", at(0.0f, 0.0f, 1.0f), {0x701, 0x7C3}, {}},
             {"lodge-2", "Lodge Again", "the lodge, second visit",
              "s09_e024", "s09_e011", at(0.0f, 3.5f, 0.0f), {0x702}, {}},
             {"tomb-3", "Tomb Again", "setting out again, with Cleo and Rani",
              "s09_e022", "s09_e011", at(0.749f, -15.25f, 4.0f), {0x703, 0x704, 0x705, 0x706, 0x707}, {}},
             {"hunt-interlude", "Interlude", "a scene away from the party",
              "s12_e002", "s09_e022", at(0.0f, 0.0f, 0.0f), {0x70D, 0x785}, {}},
             {"chase", "The Chase", "there she is!",
              "s05_e061", "s12_e002", at(-0.135f, -6.033f, 0.75f), {}, {}},
             {"sand-worms", "Sand Worms", "worms under the hanging lamps",
              "s14_e043", "s05_e061", usual(), {0x606}, {}, {0x7FA}},
             {"quicksand", "Moving Sand", "the sand is moving",
              "s05_e065", "s05_e061", at(6.417f, -0.057f, 2.862f), {0x606}, {}},
             {"sand-floor", "Sand Floor", "the floor above it",
              "s05_e064", "s05_e065", at(-6.5f, 0.0f, 5.0f), {}, {}},
             {"dunes", "Orphen Alone", "Orphen alone in the sand",
              "s14_e020", "s05_e064", usual(), {}, {}, {0x7E3}},
             {"sand-puzzle", "Sand Puzzle", "one more device in the way",
              "s05_e066", "s05_e064", at(6.5f, 0.0f, 5.0f), {0x5AC}, {}},
             {"truth", "The Truth", "who Azel is, and who Jado is",
              "s05_e062", "s05_e066", at(-6.5f, 0.0f, 5.0f), {}, {}},
             {"jado-interlude", "Interlude", "a scene away from the party",
              "s12_e002", "s05_e062", at(0.0f, 0.0f, 0.0f), {0x605}, {}},
             {"after-jado", "After Jado", "across the water",
              "s06_e031", "s12_e002", at(0.0f, 0.0f, 0.0f), {}, {0x780, 0x781, 0x782, 0x784, 0x785}},
             {"lava", "Lava Shore", "the fight beside the lava",
              "s14_e017", "s06_e031", usual(), {0x60E}, {}, {0x7E0}, {}, 1,
              reloads(36.957f, -10.895f, 2.0f)},
             {"jado-den", "Jado's Den", "nowhere left to run",
              "s06_e041", "s06_e031", floor(0x1), {0x60E, 0x60F, 0x610}, {}},
             {"lava-golem", "Lava Golem", "a fire thrower beside the lava",
              "s14_e041", "s06_e041", usual(), {0x61B}, {}, {0x7F8}, {}, 1,
              reloads(23.519f, 2.677f, 29.0f)},
             {"final", "Hell Beast", "the last boss of this route",
              "s14_e028", "s06_e041", usual(), {0x618, 0x619}, {}},
             {"epilogue", "Epilogue", "back at the lodge",
              "s09_e052", "s06_e041", at(0.0f, 0.0f, 1.0f), {0x7EB}, {}},
             {"home", "Voyage Home", "on the ship again; the route counts as finished",
              "s01_e015", "s09_e052", at(0.0f, 0.0f, 0.0f), {0x777}, {}},
         }},
        {"mar", "Mar's route", "start", {},
         {
             {"mast", "Burning Mast", "the mast boss, having gone back to the cabins",
              "s14_e002", "s01_e013", usual(), {0x527, 0x563}, {}},
             {"cliffs", "The Cliffs", "ashore with Cleo; a boy with a flute",
              "s07_e011", "s01_e013", at(-4.0f, 13.6f, -2.0f), {0x7CC}, {}},
             {"music-machine", "Music Machine", "the thing that was making the music",
              "s06_e011", "s07_e011", at(0.0f, -51.0f, 0.05f), {}, {}},
             {"waterfall", "The Waterfall", "the fight by the waterfall",
              "s14_e008", "s06_e011", usual(), {0x636, 0x639}, {}, {0x7D7}, {}, 1,
              resumes(at(-1.793f, -9.619f, 0.0f))},
             {"waterfall-2", "Waterfall 2", "the second fight there",
              "s14_e035", "s06_e011", usual(), {0x637, 0x847}, {}, {0x7F2}, {0x32}, 1,
              resumes(at(-1.793f, -9.619f, 0.0f))},
             {"riverbed", "Boulder River", "crossing the river, and somebody in the dark",
              "s07_e021", "s06_e011", at(11.0f, -5.5f, 29.8f), {}, {}},
             {"river-fight", "River Ambush", "the first fight on the river path",
              "s14_e009", "s07_e021", usual(), {0x849}, {}, {0x7D8}, {0x32}, 1,
              resumes(floor(0x100))},
             {"river-fight-2", "River Ambush 2", "the second fight on the river path",
              "s14_e036", "s07_e021", usual(), {0x84A}, {}, {0x7F3}, {0x32, 0x33}, 1,
              resumes(floor(0x200))},
             {"song", "The Song", "the song from far away",
              "s04_e021", "s07_e021", at(-14.885f, 1.031f, 15.0f), {0x640, 0x641, 0x642}, {}},
             {"calling", "It Calls Me", "Mar has to go",
              "s07_e021", "s04_e021", at(8.025f, 5.78f, 6.0f), {}, {}},
             {"tomb", "Gaia's Tomb", "Magnus, Volcan and Dortin; how to make it winter",
              "s09_e032", "s07_e021", at(0.0f, 0.0f, 10.0f), {0x643, 0x786}, {}},
             {"stairs", "Endless Stairs", "looking for a piece of the egg",
              "s06_e021", "s09_e032", at(39.125f, 9.0f, 12.062f), {0x6AE}, {}},
             {"quake", "Earthquake", "the island is acting up",
              "s06_e051", "s06_e021", floor(0x8), {0x64C}, {}},
             {"egg", "Egg Guardian", "the boss guarding the Crystal Egg",
              "s14_e026", "s06_e051", usual(), {0x64A, 0x64B}, {}},
             {"tomb-egg", "Got the Egg", "back in the tomb, looking for the halflings",
              "s09_e032", "s06_e051", at(0.0f, 0.0f, 1.0f), {0x7C1, 0x7E9, 0x885}, {}},
             {"lodge", "The Lodge", "the lodge, first visit",
              "s09_e034", "s09_e011", at(0.0f, 3.5f, 0.0f), {0x6AF}, {0x786}},
             {"tomb-2", "Tomb Again", "back in the tomb after talking to everyone",
              "s09_e032", "s09_e011", at(0.749f, -13.75f, 4.0f), {0x6B3, 0x6B4, 0x6B5, 0x6B6, 0x6B7}, {}},
             {"corridor", "First Door", "through the first door with Cleo and Mar",
              "s08_e021", "s09_e032", at(0.0f, 7.0f, 0.0f), {0x782, 0x786}, {}},
             {"frozen-lake", "Frozen Lake", "winter at last",
              "s02_e001", "s08_e021", at(-0.009f, -57.107f, 9.5f), {}, {}},
             {"snow", "Snow Fight", "the fight on the lake shore",
              "s14_e016", "s02_e001", usual(), {0x657, 0x84D}, {0x786}, {0x7DF}, {0x100}, 1,
              resumes(floor(0x20))},
             {"thin-ice", "Thin Ice", "only Mar is light enough",
              "s02_e003", "s02_e001", at(-24.75f, -9.75f, 1.399f), {0x657}, {0x786}},
             {"mar-alone", "Mar Alone", "Mar alone on the ice",
              "s14_e040", "s02_e003", usual(), {0x158, 0x84E}, {}, {0x7F7}, {0x100}, 1,
              resumes(floor(0x20), 7)},
             {"frozen-gate", "Frozen Gate", "the drawbridge is frozen solid",
              "s02_e002", "s02_e003", at(21.75f, -11.25f, 1.0f), {0x658}, {0x158}},
             {"jump-back", "Jump Back", "out of winter again",
              "s02_e004", "s02_e002", at(-0.061f, -15.791f, 4.0f), {}, {}},
             {"music-tower", "Music Tower", "playing the phrases in order",
              "s05_e041", "s02_e004", at(0.0f, 7.964f, 2.0f), {0x655}, {}},
             {"tower-2", "Second Floor", "up the music tower",
              "s05_e045", "s05_e041", floor(0x2), {0x65E, 0x660}, {}},
             {"tower-fight", "Tower Plants", "plants in the music tower",
              "s14_e047", "s05_e045", usual(), {0x84F}, {}, {0x7FE}, {0x100}, 1,
              resumes(floor(0x10))},
             {"slow-maze", "Slow Maze", "the music runs away; walk slowly",
              "s05_e042", "s05_e045", floor(0x1), {}, {}},
             {"follow-me", "Follow Me", "the thing that shows the order",
              "s05_e043", "s05_e042", floor(0x1), {0x662}, {}},
             {"tower-5", "Fifth Floor", "further up the music tower",
              "s05_e046", "s05_e043", floor(0x2), {0x663, 0x664}, {}},
             {"tower-fight-2", "Tower Golem", "a fire thrower in the music tower",
              "s14_e051", "s05_e046", usual(), {0x850}, {}, {0x801}, {0x100}, 1,
              resumes(floor(0x10))},
             {"jado-song", "Jado's Song", "Jado, and what the song keeps asleep",
              "s05_e044", "s05_e046", floor(0x1), {}, {}},
             {"crossing", "The Crossing", "back where the song was heard",
              "s04_e021", "s05_e044", floor(0x1), {0x65F}, {}},
             {"bridge-boss", "Bridge Boss", "the boss on the crossing",
              "s14_e042", "s04_e021", usual(), {0x851}, {}, {0x7F9}, {0xC8}, 1,
              resumes(floor(0x10))},
             {"mother", "Mother's Song", "Quaris, and the evil spirit",
              "s05_e016", "s04_e021", floor(0x1), {}, {}},
             {"tomb-tremors", "Tremors", "the tomb; the music machine has to be mended",
              "s09_e032", "s05_e016", at(-10.61f, -6.125f, 0.25f), {0x673, 0x674, 0x7C4}, {}},
             {"lodge-2", "Lodge Again", "the lodge, second visit",
              "s09_e034", "s09_e011", at(0.0f, 3.5f, 0.0f), {0x70F}, {}},
             {"tomb-4", "Last Visit", "back in the tomb after the second round of talks",
              "s09_e032", "s09_e011", at(0.749f, -13.75f, 4.0f), {0x716, 0x717, 0x718}, {}},
             {"corridor-2", "Second Door", "through the second door with Cleo and Mar",
              "s08_e022", "s09_e032", at(0.0f, 7.0f, 0.0f), {0x780, 0x786}, {}},
             {"tunnel", "Monster Tunnel", "Mar plays; Jado's family curse",
              "s06_e061", "s08_e022", at(-32.436f, -29.993f, 4.0f), {}, {}},
             {"tunnel-alone", "Mar in Tunnel", "Mar alone in the tunnel",
              "s14_e044", "s06_e061", usual(), {0x675, 0x853}, {}, {0x7FB}, {0x28, 0x2A, 0x3C}, 1,
              resumes(floor(0x40))},
             {"tunnel-fight", "Tunnel Fight", "the whole party in the tunnel",
              "s14_e048", "s06_e061", usual(), {0x676, 0x854}, {}, {0x7FF}, {0x28, 0x29, 0x2A, 0x3C}, 1,
              resumes(floor(0x100))},
             {"darkness", "In the Dark", "nobody can see a thing",
              "s10_e011", "s06_e061", at(1.0f, 2.0f, 11.0f), {0x675, 0x676, 0x677}, {0x780, 0x782, 0x784, 0x785, 0x786}},
             {"dark-hall", "The Dark Hall", "the first fight in the dark",
              "s14_e049", "s10_e011", usual(), {0x855, 0x89B}, {}, {0x800}, {0x50}, 1,
              resumes(floor(0x40))},
             {"lava-pools", "Lava Pools", "a fire thrower between the pools",
              "s14_e052", "s10_e011", usual(), {0x856}, {}, {0x803}, {0x50, 0x51}, 1,
              resumes(at(9.0f, 17.0f, 0.0f))},
             {"torch", "The Torch", "there is a big torch over here",
              "s10_e031", "s10_e011", at(-9.0f, -12.0f, 0.0f), {0x67E}, {}},
             {"final", "The Demon", "the last boss of this route",
              "s14_e029", "s10_e031", usual(), {0x682}, {}},
             {"epilogue", "Epilogue", "back at the lodge",
              "s09_e052", "s10_e031", at(0.0f, 0.0f, 1.0f), {0x7EC}, {}},
             {"home", "Voyage Home", "on the ship again; the route counts as finished",
              "s01_e015", "s09_e052", at(0.0f, 0.0f, 0.0f), {0x778}, {}},
         }},
        {"finale", "The finale, once all three routes are finished", "start", {"sephy", "zeus", "mar"},
         {
             {"souls", "Three Souls", "Rani asks for one last thing",
              "s12_e020", "s01_e015", at(0.0f, 0.0f, 0.0f), {0x55B, 0x759, 0x763, 0x76D, 0x7E7, 0x7E8, 0x7E9}, {}},
             {"awake", "Trapped", "everyone in one place, and nobody knows why",
              "s09_e042", "s12_e020", at(0.0f, -14.0f, -6.75f), {}, {}},
             {"below", "Below the Tomb", "where the map was pointing",
              "s09_e020", "s09_e042", at(1.213f, -38.5f, 2.5f), {0x7C5}, {}},
             {"dragon-eye", "Dragon Eye", "the ship once more",
              "s01_e013", "s09_e020", at(-12.099f, 0.0f, 3.419f), {}, {}},
             {"machine", "The Machine", "what the Dragon Eyes were for",
              "s09_e020", "s01_e013", at(9.666f, -1.342f, -6.761f), {0x794}, {}},
             {"gaia", "Gaia", "the true last boss",
              "s14_e030", "s09_e020", usual(), {0x88D}, {}},
             {"freed", "Set Free", "after Gaia",
              "s09_e020", "s09_e020", at(0.0f, 0.0f, 0.0f), {0x7ED}, {}},
             {"last-interlude", "Interlude", "a scene away from the party",
              "s12_e002", "s09_e020", at(0.0f, 0.0f, 0.0f), {}, {}},
             {"farewell", "Farewell", "the voyage home, for good",
              "s01_e015", "s12_e002", at(0.0f, 0.0f, 0.0f), {}, {}},
             {"credits", "The End", "the credits",
              "s12_e023", "s01_e015", at(0.0f, 0.0f, 0.0f), {}, {}},
         }},
    });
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
        for (std::size_t width = moment.id.size(); width < 18; ++width)
        {
          out << ' ';
        }
        out << moment.scene;
        out << "  " << moment.title << ": " << moment.label;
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

    return storyStartAt({static_cast<std::size_t>(route - routes.begin()),
                         static_cast<std::size_t>(moment - route->moments.begin())});
  }

  StoryStart storyStartAt(StoryPosition position)
  {
    const auto &routes = storyRoutes();
    StoryStart start;
    start.at = position;
    start.route = &routes.at(position.route);
    start.moment = &start.route->moments.at(position.moment);

    const auto apply = [&start](const StoryRoute &route, std::size_t count)
    {
      for (std::size_t index = 0; index < count; ++index)
      {
        for (const std::uint32_t flag : route.moments[index].cleared)
        {
          std::erase(start.flags, flag);
        }
        const auto raise = [&start](const std::vector<std::uint32_t> &flags)
        {
          for (const std::uint32_t flag : flags)
          {
            if (std::find(start.flags.begin(), start.flags.end(), flag) == start.flags.end())
            {
              start.flags.push_back(flag);
            }
          }
        };
        raise(route.moments[index].raised);
        // Not for the moment itself: that fight is still to be won.
        if (&route.moments[index] != start.moment)
        {
          raise(route.moments[index].won);
        }
      }
    };
    // Oldest route first, then this one up to the moment itself.
    std::vector<const StoryRoute *> before;
    for (const StoryRoute *route = start.route; !route->follows.empty();)
    {
      route = &*std::find_if(routes.begin(), routes.end(),
                             [&](const StoryRoute &other) { return other.id == route->follows; });
      before.push_back(route);
    }
    for (auto route = before.rbegin(); route != before.rend(); ++route)
    {
      apply(**route, (*route)->moments.size());
    }
    apply(*start.route, position.moment + 1);

    // A fight that comes back through opcode 0x8D needs the field script it left
    // in memory, so it, and the moment after it, start from the field scene.
    const auto &moments = start.route->moments;
    const StoryMoment &fight = start.moment->afterFight ? moments[position.moment - 1] : *start.moment;
    if (fight.back.kind == StoryReturn::Kind::Resumes)
    {
      StoryFieldVisit visit;
      visit.scene = fight.from;
      visit.from = enteredFrom(moments, position.moment, fight.from);
      visit.spot = fight.back.arrival;
      visit.lead = fight.lead;
      visit.raisedThere = fight.visit;
      start.field = std::move(visit);
    }
    else
    {
      start.flags.insert(start.flags.end(), start.moment->visit.begin(), start.moment->visit.end());
    }
    return start;
  }

} // namespace orphen::harness
