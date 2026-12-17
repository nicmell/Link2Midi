#pragma once

#include <ableton/Link.hpp>

namespace link2midi {

/// Enables the link and its Start/Stop sync, and prints its peers, tempo and
/// transport as they change.
void joinSession(ableton::Link &link);

/// Applies the commands on stdin to the session until "q" or the end of the
/// input.
void readCommands(ableton::Link &link, double quantum);

} // namespace link2midi
