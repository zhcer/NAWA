#include "nawa/neural/network_registry.h"

namespace nawa::neural {

NetworkRegistry& NetworkRegistry::instance() {
  static NetworkRegistry registry;
  return registry;
}

bool NetworkRegistry::registerNetwork(NetworkDescriptor descriptor) {
  if (descriptor.id.empty()) return false;
  std::lock_guard lock(mutex_);
  return networks_.emplace(descriptor.id, std::move(descriptor)).second;
}

bool NetworkRegistry::setShadow(const std::string& id, bool enabled) {
  std::lock_guard lock(mutex_);
  auto it = networks_.find(id);
  if (it == networks_.end()) return false;
  it->second.shadow = enabled;
  return true;
}

std::vector<NetworkDescriptor> NetworkRegistry::list() const {
  std::lock_guard lock(mutex_);
  std::vector<NetworkDescriptor> result;
  result.reserve(networks_.size());
  for (const auto& [_, descriptor] : networks_) result.push_back(descriptor);
  return result;
}

}  // namespace nawa::neural
