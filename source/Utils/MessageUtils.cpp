#include "MessageUtils.h"
#include <stdexcept>
#include <algorithm>

std::vector<uint8_t> BinaryProtocol::encode(const std::string& msg_id, MessageType type, const std::string& content){
    if(msg_id.size() != MSG_ID_SIZE){
        throw std::invalid_argument("MSG_ID must be exactly 14 bytes");
    }
    
    uint32_t total_length = MSG_ID_SIZE + TYPE_SIZE + content.size();
    
    if(total_length > MAX_MESSAGE_SIZE){
        throw std::invalid_argument("Message too large");
    }
    
    std::vector<uint8_t> buffer;
    buffer.reserve(LENGTH_SIZE + total_length);
    
    // 1. LENGTH (4 bytes, network order)
    uint32_t length_network = htonl(total_length);
    const uint8_t* length_ptr = reinterpret_cast<const uint8_t*>(&length_network);
    buffer.insert(buffer.end(), length_ptr, length_ptr + LENGTH_SIZE);
    
    // 2. MSG_ID (14 bytes)
    buffer.insert(buffer.end(), msg_id.begin(), msg_id.end());
    
    // 3. TYPE (1 byte)
    buffer.push_back(static_cast<uint8_t>(type));
    
    // 4. CONTENT (variable)
    buffer.insert(buffer.end(), content.begin(), content.end());
    
    return buffer;
}

std::string BinaryProtocol::encodeString(const std::string& msg_id, MessageType type, const std::string& content){
    std::vector<uint8_t> binary = encode(msg_id, type, content);
    return std::string(binary.begin(), binary.end());
}

bool BinaryProtocol::isValidMsgId(const std::string& msg_id){
    if(msg_id.size() != MSG_ID_SIZE){
        return false;
    }
    
    if(msg_id.substr(0, 4) != "MSG_"){
        return false;
    }

    for(size_t i = 4; i < MSG_ID_SIZE; i++){
        if(!std::isdigit(msg_id[i])) {
            return false;
        }
    }
    return true;
}

std::string BinaryProtocol::typeToString(MessageType type){
    switch(type){
        case MessageType::ACK:             return "ACK";
        case MessageType::PRIVATE_MESSAGE: return "PRIVATE";
        case MessageType::BROADCAST:       return "BROADCAST";
        case MessageType::ERROR:           return "ERROR";
        case MessageType::RESPONSE:        return "RESPONSE";
        case MessageType::NOTIFICATION:    return "NOTIFICATION";
        case MessageType::UNKNOWN:         return "UNKNOWN";
        case MessageType::COMMAND:         return "COMMAND";
        default:                           return "INVALID";
    }
}

void MessageParser::appendData(const uint8_t* data, size_t len){
    buffer.insert(buffer.end(), data, data + len);
}

void MessageParser::appendData(const char* data, size_t len){
    const uint8_t* byte_data = reinterpret_cast<const uint8_t*>(data);
    appendData(byte_data, len);
}

std::optional<ParsedMessage> MessageParser::extractMessage(){
    if(buffer.size() < BinaryProtocol::LENGTH_SIZE) {
        return std::nullopt;
    }
    
    uint32_t length_network;
    std::memcpy(&length_network, buffer.data(), BinaryProtocol::LENGTH_SIZE);
    uint32_t total_length = ntohl(length_network);
    
    if(total_length > BinaryProtocol::MAX_MESSAGE_SIZE){
        buffer.clear();
        throw std::runtime_error("Message length exceeds maximum");
    }
    
    size_t full_message_size = BinaryProtocol::LENGTH_SIZE + total_length;
    if(buffer.size() < full_message_size){
        return std::nullopt;
    }
    
    size_t msg_id_offset = BinaryProtocol::LENGTH_SIZE;
    std::string msg_id(reinterpret_cast<char*>(buffer.data() + msg_id_offset), BinaryProtocol::MSG_ID_SIZE);
    
    if(!BinaryProtocol::isValidMsgId(msg_id)){
        // Special case
        if(msg_id != BinaryProtocol::BROADCAST_MSG_ID && msg_id != BinaryProtocol::ACK_MSG_ID){
            buffer.erase(buffer.begin(), buffer.begin() + full_message_size);
            throw std::runtime_error("Invalid MSG_ID format");
        }
    }
    
    // Extract TYPE (1 byte after MSG_ID)
    size_t type_offset = msg_id_offset + BinaryProtocol::MSG_ID_SIZE;
    uint8_t type_byte = buffer[type_offset];
    MessageType type = static_cast<MessageType>(type_byte);
    
    // Validate TYPE
    if(type > MessageType::NOTIFICATION && type != MessageType::UNKNOWN){
        type = MessageType::UNKNOWN;
    }
    
    // Extract CONTENT (remaining bytes)
    size_t content_offset = type_offset + BinaryProtocol::TYPE_SIZE;
    size_t content_length = total_length - BinaryProtocol::MSG_ID_SIZE - BinaryProtocol::TYPE_SIZE;
    
    std::string content;
    if(content_length > 0){
        content = std::string(reinterpret_cast<char*>(buffer.data() + content_offset),content_length);
    }
    
    buffer.erase(buffer.begin(), buffer.begin() + full_message_size);
    
    return ParsedMessage(msg_id, type, content);
}