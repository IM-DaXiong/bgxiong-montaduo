#pragma once
#include <nlohmann/json.hpp>
#include <memory>

namespace manduo::application {
class ToolCatalog {
public:
    ToolCatalog();
    ~ToolCatalog();
    nlohmann::json rpc(const nlohmann::json& request);
    nlohmann::json list();
    nlohmann::json call(const std::string& name,const nlohmann::json& args);
    void cancel() noexcept;
private:
    struct Impl;
    std::unique_ptr<Impl> state_;
};
}
