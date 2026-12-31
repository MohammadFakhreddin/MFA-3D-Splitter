#pragma once

#include "Geometry.hpp"
#include "PartExtraction.hpp"
#include "Volume.hpp"

#include <cstddef>
#include <string>
#include <vector>

namespace mfa::split
{
    // Everything here is off by default: the parts then stay exactly as they were cut.
    struct JointOptions
    {
        // mm between two facing walls once assembled; each side gives half. Pegs get the same gap in their pockets.
        // The outer surface does not move. 0 = off.
        double clearance = 0.0;
        bool pegs = false;            // square pegs on one side of a wall, matching pockets on the other
        double pegSize = 4.0;         // mm, side of the peg's square section
        double pegLength = 4.0;       // mm the peg reaches into the other part
        std::size_t pegsPerWall = 2;  // at most this many between two parts
        double pocketWall = 1.2;      // mm of material kept around and behind every pocket
        bool checkAssembly = false;   // only look for parts that cannot be pushed in (implied by the two above)

        [[nodiscard]] bool IsEnabled() const { return clearance > 0.0 || pegs || checkAssembly; }
    };

    struct Peg
    {
        std::size_t part = 0;      // the part that carries the peg
        std::size_t pocket = 0;    // the part with the pocket
        Vec3 base{0, 0, 0};        // where the axis crosses the wall
        Vec3 direction{0, 0, 1};   // unit vector from the base to the tip
        double size = 0.0;         // mm, may be smaller than asked for where the wall is small
        double length = 0.0;       // mm
    };

    // One part leaving the model. Read backwards, the steps are the order to put the model together in.
    struct AssemblyStep
    {
        std::size_t part = 0;
        Vec3 direction{0, 0, 1};    // the way the part comes out; it goes in the opposite way
        bool blocked = false;       // no straight way out was found
        double blockedShare = 0.0;  // share of the part's wall that catches on the others along `direction`
    };

    struct JointReport
    {
        bool ran = false;
        double removedVolume = 0.0;      // mm^3 taken off the walls for the clearance
        std::vector<Peg> pegs;
        std::vector<AssemblyStep> steps; // the part that is never taken out (the base) is not listed
        std::vector<std::string> warnings;
    };

    // Finds a straight way out for every part, opens the clearance along the walls and adds pegs and pockets.
    // The parts keep their order, and `names` (one per part) is used for the warnings. The pegs between a part and
    // the ones it is pushed into all point along its way in, so they never keep it from going together.
    void AddJoints(std::vector<Part> &parts, const VoxelGrid &grid, int surfaceId,
                   const std::vector<std::string> &names, const JointOptions &options, JointReport &report,
                   const LogFunction &log);

} // namespace mfa::split
