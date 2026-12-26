#pragma once
#include <QStringList>
#include <nlohmann/json.hpp>

namespace manduo::application {
nlohmann::json creatorProcess(QStringList cmd,const std::string& input,bool raw);
}
