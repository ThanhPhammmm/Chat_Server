#include "Config.h"

std::string ServerConfig::getLogFilePath(){
    auto log_dir = std::filesystem::path("../Record/logs");
    std::filesystem::create_directories(log_dir);
    return (log_dir / "chat_server.log").string();
}

std::string ServerConfig::getDatabasePath(){
    auto db_dir = std::filesystem::path("../Data/database");
    std::filesystem::create_directories(db_dir);
    return (db_dir / "chat_server.db").string();
}