#pragma once

#include "auth/auth_service.hpp"

namespace relayim::storage { class MySqlRuntime; }

namespace relayim::auth {

class MySqlUsers final : public UserStore {
public:
    explicit MySqlUsers(storage::MySqlRuntime& runtime) : runtime_(runtime) {}
    void create(std::string name, std::string hash, Done done) override;
    void find(std::string name, Done done) override;

private:
    storage::MySqlRuntime& runtime_;
};

} // namespace relayim::auth
