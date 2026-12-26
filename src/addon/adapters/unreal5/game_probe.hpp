#pragma once

namespace fw {
// Expedition 33 (current Steam build): UE's Streamline plugin made to tag its buffers always. The target is checked
// against its expected bytes first, so a different game build is simply left alone.
void force_streamline_tags();
}
