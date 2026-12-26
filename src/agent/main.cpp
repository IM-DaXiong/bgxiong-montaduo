#include "application/ToolCatalog.h"
#include <iostream>

int main() {
    std::ios::sync_with_stdio(false);
    std::string line;
    manduo::application::ToolCatalog catalog;
    while (std::getline(std::cin, line)) {
        auto response = catalog.rpc(nlohmann::json::parse(line, nullptr, false));
        if (!response.is_null()) std::cout << response.dump() << '\n' << std::flush;
    }
}
