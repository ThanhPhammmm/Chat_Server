#pragma once

#include <string>
#include <cstdint>
#include <filesystem>

namespace ServerConfig {
    // Network Configuration
    constexpr uint16_t SERVER_PORT = 8080;
    constexpr int LISTEN_BACKLOG = 4096;
    
    // Buffer Configuration  
    constexpr size_t BUFFER_SIZE = 4096;
    constexpr size_t MAX_MESSAGE_SIZE = 1024 * 1024;  // 1MB
    constexpr int MAX_EVENTS = 1024;
    
    // Queue Configuration
    constexpr int QUEUE_POP_TIMEOUT_MS = 100;
    constexpr size_t QUEUE_WARNING_THRESHOLD = 50;
    
    // Monitoring Configuration
    constexpr int MONITOR_INTERVAL_SEC = 30;
    
    // Connection Configuration
    constexpr int IDLE_TIMEOUT_MINUTES = 15;
    constexpr int RATE_LIMIT_WINDOW_SECONDS = 10;
    constexpr size_t MAX_MESSAGES_PER_RATE_LIMIT = 20;
    
    // Logging Configuration
    std::string getLogFilePath();
    std::string getDatabasePath();
    
    // Input Validation
    constexpr size_t MIN_USERNAME_LENGTH = 3;
    constexpr size_t MAX_USERNAME_LENGTH = 32;
    constexpr size_t MIN_PASSWORD_LENGTH = 6;
    constexpr size_t MAX_PASSWORD_LENGTH = 256;
}

namespace Config{
    constexpr int QUEUE_POP_TIMEOUT_MS = ServerConfig::QUEUE_POP_TIMEOUT_MS;
    constexpr int MONITOR_INTERVAL_SEC = ServerConfig::MONITOR_INTERVAL_SEC;
    constexpr size_t QUEUE_WARNING_THRESHOLD = ServerConfig::QUEUE_WARNING_THRESHOLD;
    constexpr uint16_t SERVER_PORT = ServerConfig::SERVER_PORT;
}
