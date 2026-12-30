#pragma once

#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace nawa::neural {

struct NetworkDescriptor {
  std::string id;
  std::string version;
  std::string task;
  bool shadow = true;
};

class NetworkRegistry {
 public:
  static NetworkRegistry& instance();
  bool registerNetwork(NetworkDescriptor descriptor);
  bool setShadow(const std::string& id, bool enabled);
  std::vector<NetworkDescriptor> list() const;

 private:
  mutable std::mutex mutex_;
  std::unordered_map<std::string, NetworkDescriptor> networks_;
};

}  // namespace nawa::neural
