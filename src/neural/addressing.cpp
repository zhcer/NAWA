#include "nawa/neural/addressing.h"
#include <algorithm>

namespace nawa::neural {
AddressingCandidate fuseAddressing(const MultimodalState& s, bool shadow) {
  const float context = (s.person_visible ? 0.12F : 0.0F) +
                        (s.looking ? 0.10F : 0.0F) +
                        (s.recent_dialogue ? 0.12F : 0.0F);
  const float confidence = std::clamp(0.55F * s.semantic.direct_address +
                                     0.30F * s.audio.acoustic_intent + context,
                                     0.0F, 1.0F);
  return {s.audio.speech_activity >= 0.5F && confidence >= 0.6F,
          confidence, shadow, "addressing-detector"};
}
}  // namespace nawa::neural
