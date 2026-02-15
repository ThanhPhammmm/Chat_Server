#pragma once

#include <string>
#include <vector>
#include <cstdint>
#include <optional>
#include <arpa/inet.h>
#include <cstring>
#include "Message.h"

struct ParsedMessage{
    std::string msg_id;      // 14 bytes
    MessageType type;        // 1 byte
    std::string content;     // Variable: actual content
    
    ParsedMessage(const std::string& id, MessageType t, const std::string& c) : msg_id(id), type(t), content(c) {}
};

class BinaryProtocol{
    public:
        static constexpr size_t LENGTH_SIZE = 4;
        static constexpr size_t MSG_ID_SIZE = 14;
        static constexpr size_t TYPE_SIZE = 1;
        static constexpr size_t HEADER_SIZE = LENGTH_SIZE + MSG_ID_SIZE + TYPE_SIZE;
        
        static constexpr uint32_t MAX_MESSAGE_SIZE = 10 * 1024 * 1024;  // 10MB
        
        static constexpr const char* BROADCAST_MSG_ID = "MSG_9999999999";
        static constexpr const char* ACK_MSG_ID = "MSG_0000000000";
        
        /**
         * Encode a message into binary format
         * 
         * Format: [LENGTH(4)][MSG_ID(14)][TYPE(1)][CONTENT(N)]
         * 
         * @param msg_id Message identifier (14 bytes)
         * @param type Message type
         * @param content Message content (variable length)
         * @return Binary encoded message
         */
        static std::vector<uint8_t> encode(const std::string& msg_id,MessageType type,const std::string& content);
        
        /**
         * Encode a message into binary format (returns string for compatibility)
         */
        static std::string encodeString(const std::string& msg_id,MessageType type,const std::string& content);
        
        /**
         * Check if MSG_ID is valid format
         * 
         * @param msg_id String to validate
         * @return true if format is MSG_XXXXXXXXXX (10 digits)
         */
        static bool isValidMsgId(const std::string& msg_id);
        
        /**
         * Convert MessageType to string for logging
         */
        static std::string typeToString(MessageType type);
};

class MessageParser {
    private:
        std::vector<uint8_t> buffer;
        
    public:
        MessageParser() = default;
        
        /**
         * Append received data to internal buffer
         * 
         * @param data Pointer to data
         * @param len Length of data
         */
        void appendData(const uint8_t* data, size_t len);
        
        /**
         * Append received data (char* version)
         */
        void appendData(const char* data, size_t len);
        
        /**
         * Try to extract a complete message from buffer
         * 
         * @return ParsedMessage if complete, nullopt if need more data
         */
        std::optional<ParsedMessage> extractMessage();
        
        /**
         * Get current buffer size
         */
        size_t bufferSize() const { return buffer.size(); }
        
        /**
         * Clear internal buffer
         */
        void clear() { buffer.clear(); }
};