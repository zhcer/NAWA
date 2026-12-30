#include "nawa/neural/addressing.h"
#include <cassert>

int main() {
  nawa::neural::MultimodalState state;
  state.audio.speech_activity = 1.0F;
  state.audio.acoustic_intent = 0.8F;
  state.semantic.direct_address = 0.8F;
  state.person_visible = true;
  state.looking = true;
  const auto candidate = nawa::neural::fuseAddressing(state, true);
  assert(candidate.candidate);
  assert(candidate.model_id == "addressing-detector");
  assert(candidate.shadow);
  state.semantic.direct_address = 0.0F;
  state.audio.acoustic_intent = 0.0F;
  state.person_visible = false;
  state.looking = false;
  assert(!nawa::neural::fuseAddressing(state).candidate);
  return 0;
}
