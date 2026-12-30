#pragma once

#include <cstdint>
#include <string>

namespace nawa::neural {

struct AudioFeatures {
  float speech_activity = 0.0F;
  float acoustic_intent = 0.0F;
  int64_t timestamp_ms = 0;
};

struct SemanticSignal {
  std::string transcript;
  float direct_address = 0.0F;
  float confidence = 0.0F;
};

struct MultimodalState {
  AudioFeatures audio;
  SemanticSignal semantic;
  bool person_visible = false;
  bool looking = false;
  bool recent_dialogue = false;
};

struct AddressingCandidate {
  bool candidate = false;
  float confidence = 0.0F;
  bool shadow = true;
  std::string model_id = "addressing-detector";
};

// Pure fusion of model outputs. It does not inspect or interpret transcript text.
AddressingCandidate fuseAddressing(const MultimodalState& state, bool shadow = true);

}  // namespace nawa::neural
